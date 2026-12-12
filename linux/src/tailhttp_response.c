#include "tailhttp_internal.h"
#include "tr_json.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TAILHTTP_PACER_INITIAL_YIELD_CAP_BPS (2ULL * 1024ULL * 1024ULL)
#define TAILHTTP_PACER_MIN_YIELD_CAP_BPS     (512ULL * 1024ULL)
#define TAILHTTP_PACER_MAX_YIELD_CAP_BPS     (32ULL * 1024ULL * 1024ULL)
#define TAILHTTP_PACER_DECREASE_COOLDOWN_NS  500000000ULL
#define TAILHTTP_PACER_RECOVERY_DELAY_NS     2000000000ULL
#define TAILHTTP_PACER_RECOVERY_STEP_NS      1000000000ULL
#define TAILHTTP_PACER_MAX_BURST_NS          20000000ULL
#define TAILHTTP_PACER_MAX_SINGLE_WAIT_NS    250000000ULL
#define TAILHTTP_PACER_ABORT_SLICE_NS        50000000ULL

typedef struct {
    pthread_mutex_t mu;
    _Atomic uint64_t cap_bps;
    int active_sessions;
    uint64_t last_congestion_ns;
    uint64_t last_adjust_ns;
    uint64_t next_allowed_ns;
} tailhttp_pacer_t;

static tailhttp_pacer_t g_pacer = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cap_bps = 0,
    .active_sessions = 0,
    .last_congestion_ns = 0,
    .last_adjust_ns = 0,
    .next_allowed_ns = 0,
};

static uint64_t pacer_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t tailhttp_pacer_current_cap_bps(void) {
    return atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire);
}

void tailhttp_pacer_session_started(void) {
    pthread_mutex_lock(&g_pacer.mu);
    g_pacer.active_sessions++;
    pthread_mutex_unlock(&g_pacer.mu);
}

void tailhttp_pacer_session_ended(void) {
    pthread_mutex_lock(&g_pacer.mu);
    if (g_pacer.active_sessions > 0) {
        g_pacer.active_sessions--;
    }
    if (g_pacer.active_sessions == 0) {
        atomic_store_explicit(&g_pacer.cap_bps, 0, memory_order_release);
        g_pacer.last_congestion_ns = 0;
        g_pacer.last_adjust_ns = 0;
        g_pacer.next_allowed_ns = 0;
    }
    pthread_mutex_unlock(&g_pacer.mu);
}

void tailhttp_pacer_note_congestion(void) {
    uint64_t now = pacer_monotonic_ns();
    pthread_mutex_lock(&g_pacer.mu);
    if (g_pacer.active_sessions <= 0) {
        pthread_mutex_unlock(&g_pacer.mu);
        return;
    }
    g_pacer.last_congestion_ns = now;
    uint64_t cap = atomic_load_explicit(&g_pacer.cap_bps, memory_order_relaxed);
    if (cap == 0) {
        atomic_store_explicit(&g_pacer.cap_bps, TAILHTTP_PACER_INITIAL_YIELD_CAP_BPS, memory_order_release);
        g_pacer.last_adjust_ns = now;
    } else if (now >= g_pacer.last_adjust_ns &&
               (now - g_pacer.last_adjust_ns) >= TAILHTTP_PACER_DECREASE_COOLDOWN_NS) {
        uint64_t next_cap = cap / 2ULL;
        if (next_cap < TAILHTTP_PACER_MIN_YIELD_CAP_BPS) {
            next_cap = TAILHTTP_PACER_MIN_YIELD_CAP_BPS;
        }
        atomic_store_explicit(&g_pacer.cap_bps, next_cap, memory_order_release);
        g_pacer.last_adjust_ns = now;
    }
    pthread_mutex_unlock(&g_pacer.mu);
}

static uint64_t pacer_reserve_deadline_ns(size_t bytes) {
    if (bytes == 0 || atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire) == 0) {
        return 0;
    }
    uint64_t now = pacer_monotonic_ns();
    pthread_mutex_lock(&g_pacer.mu);
    uint64_t cap = atomic_load_explicit(&g_pacer.cap_bps, memory_order_relaxed);
    if (cap == 0 || g_pacer.active_sessions <= 0) {
        pthread_mutex_unlock(&g_pacer.mu);
        return 0;
    }
    uint64_t recovery_start = g_pacer.last_congestion_ns + TAILHTTP_PACER_RECOVERY_DELAY_NS;
    if (now >= recovery_start) {
        uint64_t rbase = recovery_start - TAILHTTP_PACER_RECOVERY_STEP_NS;
        uint64_t base = g_pacer.last_adjust_ns > rbase ? g_pacer.last_adjust_ns : rbase;
        if (now >= base) {
            uint64_t steps = (now - base) / TAILHTTP_PACER_RECOVERY_STEP_NS;
            if (steps > 0) {
                for (uint64_t i = 0; i < steps; ++i) {
                    cap += cap / 2ULL;
                    if (cap >= TAILHTTP_PACER_MAX_YIELD_CAP_BPS) {
                        atomic_store_explicit(&g_pacer.cap_bps, 0, memory_order_release);
                        g_pacer.next_allowed_ns = 0;
                        pthread_mutex_unlock(&g_pacer.mu);
                        return 0;
                    }
                }
                atomic_store_explicit(&g_pacer.cap_bps, cap, memory_order_release);
                g_pacer.last_adjust_ns = base + steps * TAILHTTP_PACER_RECOVERY_STEP_NS;
            }
        }
    }
    uint64_t slot_ns = ((uint64_t)bytes > (UINT64_MAX / 1000000000ULL))
                           ? TAILHTTP_PACER_MAX_SINGLE_WAIT_NS
                           : (((uint64_t)bytes * 1000000000ULL) / cap);
    uint64_t floor_ns = now > TAILHTTP_PACER_MAX_BURST_NS ? (now - TAILHTTP_PACER_MAX_BURST_NS) : 0;
    uint64_t base_ns = floor_ns > g_pacer.next_allowed_ns ? floor_ns : g_pacer.next_allowed_ns;
    uint64_t next_ns = base_ns + slot_ns;
    g_pacer.next_allowed_ns = next_ns;
    pthread_mutex_unlock(&g_pacer.mu);
    return next_ns > now ? next_ns : 0ULL;
}

void tailhttp_pacer_pace(tailhttp_conn_t *conn, size_t bytes, bool check_rdhup) {
    uint64_t target = pacer_reserve_deadline_ns(bytes);
    if (target == 0) return;
    tailhttp_server_t *srv = conn ? conn->srv : NULL;
    int fd = conn ? conn->fd : -1;
    uint64_t slice_ns = (srv || fd >= 0) ? TAILHTTP_PACER_ABORT_SLICE_NS : TAILHTTP_PACER_MAX_SINGLE_WAIT_NS;
    for (;;) {
        if (srv && !atomic_load_explicit(&srv->running, memory_order_relaxed)) {
            return;
        }
        uint64_t now = pacer_monotonic_ns();
        if (now >= target || atomic_load_explicit(&g_pacer.cap_bps, memory_order_acquire) == 0) {
            return;
        }
        uint64_t rem = target - now;
        uint64_t wait_ns = rem < slice_ns ? rem : slice_ns;
        if (wait_ns < 1000000ULL) {
            return;
        }
        if (fd >= 0) {
            int timeout_ms = (int)(wait_ns / 1000000ULL);
            if (timeout_ms < 1) timeout_ms = 1;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = 0;
#ifdef POLLRDHUP
            if (check_rdhup) pfd.events = POLLRDHUP;
#else
            (void)check_rdhup;
#endif
            pfd.revents = 0;
            int prc = poll(&pfd, 1, timeout_ms);
            if (prc > 0) {
                short disc_mask = POLLHUP | POLLERR | POLLNVAL;
#ifdef POLLRDHUP
                if (check_rdhup) disc_mask |= POLLRDHUP;
#endif
                if (pfd.revents & disc_mask) {
                    return;
                }
            }
        } else {
            struct timespec ts;
            ts.tv_sec = (time_t)(wait_ns / 1000000000ULL);
            ts.tv_nsec = (long)(wait_ns % 1000000000ULL);
            nanosleep(&ts, NULL);
        }
    }
}

static const char *status_text(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "OK";
    }
}

static ssize_t send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t left = len;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    while (left > 0) {
        ssize_t n = send(fd, p, left, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        left -= (size_t)n;
    }
    return (ssize_t)len;
}

const char *tailhttp_mime_for_path(const char *path) {
    if (!path) return "application/octet-stream";
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0) return "application/javascript; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcasecmp(dot, ".png") == 0) return "image/png";
    if (strcasecmp(dot, ".ico") == 0) return "image/x-icon";
    if (strcasecmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (strcasecmp(dot, ".webmanifest") == 0) return "application/manifest+json; charset=utf-8";
    if (strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    return "application/octet-stream";
}

int tailhttp_send_bytes(tailhttp_conn_t *conn, int status, const char *content_type,
                       const void *data, size_t len, const char *extra_headers) {
    if (!conn) return -1;
    conn->response_sent = true;
    char hdr[4096];
    int n = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\n"
        "%s"
        "\r\n",
        status, status_text(status),
        content_type ? content_type : "application/octet-stream",
        len,
        extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr)) return -1;
    if (send_all(conn->fd, hdr, (size_t)n) < 0) return -1;
    if (data && len > 0) {
        if (send_all(conn->fd, data, len) < 0) return -1;
    }
    return 0;
}

int tailhttp_send_json(tailhttp_conn_t *conn, int status, const char *json, size_t len,
                      const char *extra_headers) {
    char combined[2048];
    snprintf(combined, sizeof(combined),
             "Cache-Control: no-store\r\n%s",
             extra_headers ? extra_headers : "");
    return tailhttp_send_bytes(conn, status, "application/json; charset=utf-8",
                              json ? json : "{}", json ? len : 2, combined);
}

int tailhttp_send_error(tailhttp_conn_t *conn, int status, const char *message,
                       const char *code, bool auth_required) {
    tr_jb_t jb;
    tr_jb_init(&jb, 192);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "error", message ? message : "Error");
    if (code && code[0]) tr_jb_kv_str(&jb, "code", code);
    if (auth_required) tr_jb_kv_bool(&jb, "authRequired", true);
    tr_jb_obj_end(&jb);
    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    int rc = tailhttp_send_json(conn, status, json ? json : "{\"error\":\"Error\"}",
                               json ? len : 17, NULL);
    free(json);
    return rc;
}

int tailhttp_send_file(tailhttp_conn_t *conn, const char *filepath, const char *content_type,
                      const char *extra_headers) {
    if (!conn || !filepath) return -1;
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }

    conn->response_sent = true;
    char hdr[4096];
    int n = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %llu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\n"
        "%s"
        "\r\n",
        content_type ? content_type : "application/octet-stream",
        (unsigned long long)st.st_size,
        extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(hdr) || send_all(conn->fd, hdr, (size_t)n) < 0) {
        close(fd);
        return -1;
    }

    bool pace_transfer = (st.st_size >= (256 * 1024));
    uint8_t buf[65536];
    for (;;) {
        if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
            close(fd);
            return -1;
        }
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        if (pace_transfer) {
            tailhttp_pacer_pace(conn, (size_t)r, false);
            if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
                close(fd);
                return -1;
            }
        }
        if (send_all(conn->fd, buf, (size_t)r) < 0) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    return 0;
}

int tailhttp_serve_static(tailhttp_conn_t *conn, const char *web_dir, const char *req_path) {
    if (!conn || !web_dir || !req_path) return -1;
    if (strstr(req_path, "..") != NULL || strchr(req_path, '\\') != NULL) {
        return tailhttp_send_error(conn, 403, "Forbidden", NULL, false);
    }
    const char *rel = req_path;
    while (*rel == '/') rel++;
    if (*rel == '\0') rel = "index.html";

    char root_real[PATH_MAX];
    if (!realpath(web_dir, root_real)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    char full[PATH_MAX];
    int n = snprintf(full, sizeof(full), "%s/%s", root_real, rel);
    if (n <= 0 || (size_t)n >= sizeof(full)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    char resolved[PATH_MAX];
    if (!realpath(full, resolved)) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    size_t root_len = strlen(root_real);
    if (strncmp(resolved, root_real, root_len) != 0 ||
        (resolved[root_len] != '/' && resolved[root_len] != '\0')) {
        return tailhttp_send_error(conn, 403, "Forbidden", NULL, false);
    }

    const char *mime = tailhttp_mime_for_path(resolved);
    const char *extra = "Cache-Control: no-cache\r\n";
    if (tailhttp_send_file(conn, resolved, mime, extra) != 0) {
        return tailhttp_send_error(conn, 404, "Not found", NULL, false);
    }
    return 0;
}
