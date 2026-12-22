#include "PasswordAuth.h"
#include "argon2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
typedef SRWLOCK auth_lock;
#define LOCK(a) AcquireSRWLockExclusive(&(a)->lock)
#define UNLOCK(a) ReleaseSRWLockExclusive(&(a)->lock)
static bool random_bytes(unsigned char *p, size_t n) {
    return BCryptGenRandom(NULL, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
static uint64_t seconds_now(void) { return GetTickCount64() / 1000; }
#else
#include <pthread.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/random.h> // macOS declares getentropy() here, not in <unistd.h>
#endif
typedef pthread_mutex_t auth_lock;
#define LOCK(a) pthread_mutex_lock(&(a)->lock)
#define UNLOCK(a) pthread_mutex_unlock(&(a)->lock)
static bool random_bytes(unsigned char *p, size_t n) { return getentropy(p, n) == 0; }
static uint64_t seconds_now(void) {
    struct timespec ts;
#ifdef __APPLE__
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_BOOTTIME, &ts);
#endif
    return (uint64_t)ts.tv_sec;
}
#endif

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define SESSION_IDLE 120
#define SESSION_LIMIT (12 * 3600)

typedef struct {
    uint64_t id, issued, last, download_until;
    char peer[64], token[65], download[65];
} grant;
typedef struct {
    char peer[64];
    unsigned count;
    uint64_t last, until;
} failures;

struct tr_auth {
    auth_lock lock;
    bool checking;
    uint64_t generation, next_id;
    char record[TR_AUTH_RECORD_CAP];
    grant sessions[64];
    failures limits[128];
    failures global;
};

bool tr_password_hash(const char *password, size_t length, char *record) {
    unsigned char salt[16];
    if (!password || length < TR_PASSWORD_MIN || length > TR_PASSWORD_MAX || memchr(password, 0, length)) return false;
    if (!random_bytes(salt, sizeof(salt))) return false;
    return argon2id_hash_encoded(3, 65536, 1, password, length, salt, sizeof(salt),
                                 32, record, TR_AUTH_RECORD_CAP) == ARGON2_OK;
}

// Pin the PHC parameters before handing a persisted string to the verifier.
bool tr_password_record_valid(const char *s) {
    static const char prefix[] = "$argon2id$v=19$m=65536,t=3,p=1$";
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!s || strncmp(s, prefix, sizeof(prefix)-1)) return false;
    s += sizeof(prefix)-1;
    return strlen(s) == 66 && strspn(s, alphabet) == 22 && s[22] == '$' &&
           strspn(s+23, alphabet) == 43;
}

tr_auth *tr_auth_create(const char *record) {
    tr_auth *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
#ifdef _WIN32
    InitializeSRWLock(&a->lock);
#else
    if (pthread_mutex_init(&a->lock, NULL)) { free(a); return NULL; }
#endif
    tr_auth_replace(a, record);
    return a;
}

void tr_auth_free(tr_auth *a) {
    if (!a) return;
#ifndef _WIN32
    pthread_mutex_destroy(&a->lock);
#endif
    free(a);
}

void tr_auth_replace(tr_auth *a, const char *record) {
    LOCK(a);
    a->generation++;
    snprintf(a->record, sizeof(a->record), "%s", tr_password_record_valid(record) ? record : "");
    memset(a->sessions, 0, sizeof(a->sessions));
    memset(a->limits, 0, sizeof(a->limits));
    memset(&a->global, 0, sizeof(a->global));
    UNLOCK(a);
}

bool tr_auth_has_password(tr_auth *a) {
    if (!a) return false;
    LOCK(a);
    bool set = a->record[0] != 0;
    UNLOCK(a);
    return set;
}

static bool live(const grant *g, uint64_t now) {
    return g->id && now - g->last < SESSION_IDLE && now - g->issued < SESSION_LIMIT;
}

bool tr_auth_live(tr_auth *a, uint64_t id) {
    if (!a || !id) return false;
    bool ok = false;
    LOCK(a);
    for (size_t i = 0; i < COUNT(a->sessions); i++) {
        grant *g = &a->sessions[i];
        if (g->id == id) { ok = live(g, seconds_now()); break; }
    }
    UNLOCK(a);
    return ok;
}

static bool new_token(char *out) {
    unsigned char bytes[32];
    static const char hex[] = "0123456789abcdef";
    if (!random_bytes(bytes, sizeof(bytes))) return false;
    for (size_t i = 0; i < sizeof(bytes); i++) {
        out[2*i] = hex[bytes[i] >> 4];
        out[2*i+1] = hex[bytes[i] & 15];
    }
    out[64] = 0;
    return true;
}

static bool matches(const char *token, const char *given) {
    if (!token[0] || !given || strlen(given) != 64) return false;
    volatile unsigned diff = 0;
    for (size_t i = 0; i < 64; i++) diff |= token[i] ^ given[i];
    return diff == 0;
}

static failures *limit_for(tr_auth *a, const char *peer) {
    failures *oldest = a->limits;
    for (size_t i = 0; i < COUNT(a->limits); i++) {
        failures *f = &a->limits[i];
        if (!strcmp(f->peer, peer)) return f;
        if (f->last < oldest->last) oldest = f;
    }
    memset(oldest, 0, sizeof(*oldest));
    snprintf(oldest->peer, sizeof(oldest->peer), "%s", peer);
    return oldest;
}

static void failed(failures *f, unsigned threshold, uint64_t now) {
    if (now - f->last >= 600) f->count = 0;
    f->last = now;
    if (f->count < threshold + 5) f->count++;
    if (f->count >= threshold) f->until = now + (2u << (f->count - threshold));
}

static int reject(tr_auth_reply *out, int status, const char *code) {
    snprintf(out->json, sizeof(out->json),
             "{\"authRequired\":true,\"code\":\"%s\",\"error\":\"Password required.\"}", code);
    return status;
}

static int login(tr_auth *a, const char *peer, const char *body, size_t len, tr_auth_reply *out) {
    uint64_t now = seconds_now();
    failures *f = limit_for(a, peer);
    uint64_t until = f->until > a->global.until ? f->until : a->global.until;
    if (a->checking || until > now) {
        out->retry_after = until > now ? (int)(until - now) : 1;
        return reject(out, 429, "password-wait");
    }
    if (!body || !len || len > TR_PASSWORD_MAX) return reject(out, 400, "password-invalid");
    // Only one expensive verification per host. Allow ongoing session traffic
    // and password changes during the KDF, then recheck the generation.
    char record[TR_AUTH_RECORD_CAP];
    memcpy(record, a->record, sizeof(record));
    uint64_t generation = a->generation;
    a->checking = true;
    UNLOCK(a);
    bool ok = argon2id_verify(record, body, len) == ARGON2_OK;
    LOCK(a);
    a->checking = false;
    if (generation != a->generation) return reject(out, 401, "password-required");
    now = seconds_now();
    f = limit_for(a, peer);
    if (!ok) {
        failed(f, 5, now);
        failed(&a->global, 25, now);
        return reject(out, 401, "password-invalid");
    }
    memset(f, 0, sizeof(*f));
    memset(&a->global, 0, sizeof(a->global));
    for (size_t i = 0; i < COUNT(a->sessions); i++) {
        grant *g = &a->sessions[i];
        if (live(g, now)) continue;
        memset(g, 0, sizeof(*g));
        if (!new_token(g->token)) break;
        g->id = ++a->next_id;
        g->issued = g->last = now;
        snprintf(g->peer, sizeof(g->peer), "%s", peer);
        snprintf(out->json, sizeof(out->json), "{\"session\":\"%s\"}", g->token);
        return 200;
    }
    return reject(out, 503, "password-busy");
}

bool tr_auth_open_route(const char *method, const char *path) {
    if (!method || !path) return false;
    bool get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    if (get && !strcmp(path, "/api/device")) return true;
    if (post && !strcmp(path, "/api/wake")) return true;
    return (get || post) && !strcmp(path, "/api/control-state");
}

static int route_locked(tr_auth *a, const char *peer, const char *method, const char *path,
                        const char *session, const char *cookie, const char *body,
                        size_t len, tr_auth_reply *out) {
    bool post = !strcmp(method, "POST");
    if (tr_auth_open_route(method, path)) return 0;
    if (!a->record[0]) return reject(out, 401, "password-unset");
    if (post && !strcmp(path, "/api/auth/password")) return login(a, peer, body, len, out);
    uint64_t now = seconds_now();
    for (size_t i = 0; i < COUNT(a->sessions); i++) {
        grant *g = &a->sessions[i];
        if (!live(g, now) || strcmp(g->peer, peer)) continue;
        // Native browser download links cannot set a custom request header.
        if (!strcmp(method, "GET") && !strcmp(path, "/api/files/download") &&
            g->download_until > now && matches(g->download, cookie)) return 0;
        if (!matches(g->token, session)) continue;
        g->last = now;
        out->id = g->id;
        if (post && !strcmp(path, "/api/auth/logout")) {
            memset(g, 0, sizeof(*g));
        } else if (post && !strcmp(path, "/api/auth/download")) {
            if (!new_token(g->download)) return reject(out, 503, "password-busy");
            g->download_until = now + 30;
            snprintf(out->cookie, sizeof(out->cookie), TR_AUTH_COOKIE
                     "=%s; Path=/api/files/download; Max-Age=30; Secure; HttpOnly; SameSite=Strict", g->download);
        } else if (!post || strcmp(path, "/api/auth/ping")) {
            return 0;
        }
        snprintf(out->json, sizeof(out->json), "{\"ok\":true}");
        return 200;
    }
    return reject(out, 401, "password-required");
}

int tr_auth_route(tr_auth *a, const char *peer, const char *method, const char *path,
                  const char *session, const char *cookie, const char *body, size_t length,
                  tr_auth_reply *out) {
    memset(out, 0, sizeof(*out));
    if (!a || !peer || !*peer || strlen(peer) >= 64 || !method || !path)
        return reject(out, 403, "password-required");
    LOCK(a);
    int status = route_locked(a, peer, method, path, session, cookie, body, length, out);
    UNLOCK(a);
    return status;
}
