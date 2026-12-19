#include "PasswordAuth.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static tr_auth_reply reply;
static const char *peer = "100.64.0.1";

static int request(tr_auth *auth, const char *method, const char *path, const char *token,
                   const char *cookie, const char *body) {
    return tr_auth_route(auth, peer, method, path, token, cookie, body, body ? strlen(body) : 0, &reply);
}

static int login(tr_auth *auth, const char *password) {
    return request(auth, "POST", "/api/auth/password", NULL, NULL, password);
}

int main(void) {
    const char *password = "  long phrase with spaces  ";
    char verifier[TR_AUTH_RECORD_CAP], other[TR_AUTH_RECORD_CAP], token[65], cookie[65];
    assert(!tr_password_hash("", 0, verifier));
    assert(!tr_password_hash("short77", 7, verifier));
    assert(!tr_password_record_valid("") && !tr_password_record_valid(NULL));
    assert(tr_password_hash(password, strlen(password), verifier));
    assert(tr_password_hash(password, strlen(password), other));
    assert(strcmp(verifier, other) && !strstr(verifier, password));
    assert(tr_password_record_valid(verifier));
    tr_auth *auth = tr_auth_create("invalid");
    assert(!tr_auth_has_password(auth) && !tr_auth_has_password(NULL));
    assert(login(auth, password) == 401 && strstr(reply.json, "password-unset"));
    // Peer discovery and the reverse-control handshake need no password, even before one is set.
    assert(request(auth, "GET", "/api/device", NULL, NULL, NULL) == 0 && !reply.id);
    assert(request(auth, "POST", "/api/control-state", NULL, NULL, NULL) == 0 && !reply.id);
    assert(request(auth, "POST", "/api/device", NULL, NULL, NULL) == 401);
    assert(request(auth, "DELETE", "/api/control-state", NULL, NULL, NULL) == 401);
    assert(request(auth, "GET", "/api/device/", NULL, NULL, NULL) == 401);
    tr_auth_replace(auth, verifier);
    assert(request(auth, "GET", "/api/device", NULL, NULL, NULL) == 0 && !reply.id);
    assert(request(auth, "GET", "/api/control-state", NULL, NULL, NULL) == 0 && !reply.id);
    assert(request(auth, "POST", "/api/wake", NULL, NULL, NULL) == 0 && !reply.id);
    assert(request(auth, "GET", "/api/wake", NULL, NULL, NULL) == 401);
    assert(tr_auth_has_password(auth));
    const char *blocked[] = {"/api/status", "/api/offer", "/api/clipboard", "/api/displays", "/api/settings",
                             "/api/files/upload", "/api/files/download", "/api/sessions/id",
                             "/api/auth/ping", "/api/auth/logout", "/api/auth/download", "/api/password"};
    const char *methods[] = {"GET", "POST", "DELETE", "PUT", "HEAD"};
    for (unsigned i = 0; i < sizeof(blocked)/sizeof(*blocked); ++i)
        for (unsigned m = 0; m < sizeof(methods)/sizeof(*methods); ++m)
            assert(request(auth, methods[m], blocked[i], NULL, NULL, NULL) == 401);
    assert(login(auth, "long phrase with spaces") == 401);
    assert(login(auth, password) == 200);
    assert(sscanf(reply.json, "{\"session\":\"%64[0-9a-f]", token) == 1 && strlen(token) == 64);
    assert(request(auth, "POST", "/api/offer", token, NULL, NULL) == 0);
    uint64_t id = reply.id;
    assert(id && tr_auth_live(auth, id));
    peer = "100.64.0.2";
    assert(request(auth, "GET", "/api/status", token, NULL, NULL) == 401);
    peer = "100.64.0.1";
    assert(request(auth, "POST", "/api/auth/ping", token, NULL, NULL) == 200);
    assert(request(auth, "POST", "/api/auth/download", token, NULL, NULL) == 200);
    assert(sscanf(reply.cookie, TR_AUTH_COOKIE "=%64[0-9a-f]", cookie) == 1);
    assert(strstr(reply.cookie, "Secure; HttpOnly; SameSite=Strict"));
    assert(request(auth, "GET", "/api/files/download", NULL, cookie, NULL) == 0);
    assert(request(auth, "GET", "/api/status", NULL, cookie, NULL) == 401);
    assert(request(auth, "POST", "/api/auth/logout", token, NULL, NULL) == 200);
    assert(!tr_auth_live(auth, id));
    assert(request(auth, "GET", "/api/files/download", NULL, cookie, NULL) == 401);
    assert(request(auth, "GET", "/api/status", token, NULL, NULL) == 401);
    assert(login(auth, password) == 200);
    assert(sscanf(reply.json, "{\"session\":\"%64[0-9a-f]", token) == 1);
    assert(request(auth, "GET", "/api/status", token, NULL, NULL) == 0);
    id = reply.id;
    tr_auth_replace(auth, other);
    assert(!tr_auth_live(auth, id));
    assert(request(auth, "GET", "/api/status", token, NULL, NULL) == 401);
    for (int i = 0; i < 5; ++i) assert(login(auth, "wrong") == 401);
    assert(login(auth, password) == 429 && reply.retry_after > 0);
    tr_auth_free(auth);
    puts("Password authentication passed");
}
