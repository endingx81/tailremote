#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_auth tr_auth;
#define TR_AUTH_HEADER "X-CokacRemote-Session"
#define TR_AUTH_COOKIE "__Secure-tr_download"
#define TR_AUTH_RECORD_CAP 128
#define TR_PASSWORD_MIN 8      // bytes of UTF-8
#define TR_PASSWORD_MAX 1024

// Only the local CLI or native settings UI creates a verifier.
bool tr_password_hash(const char *password, size_t length, char record[TR_AUTH_RECORD_CAP]);
bool tr_password_prompt(char record[TR_AUTH_RECORD_CAP]);
bool tr_password_record_valid(const char *record);

tr_auth *tr_auth_create(const char *record);
void tr_auth_free(tr_auth *auth);
void tr_auth_replace(tr_auth *auth, const char *record);
bool tr_auth_live(tr_auth *auth, uint64_t id);
bool tr_auth_has_password(tr_auth *auth); // for the local settings UI only

// Routes other CokacRemote hosts on the tailnet call without a password: peer
// discovery, the reverse-control handshake and the Wake-on-LAN relay. They
// expose the device name, type and LAN addresses, act only on the caller's own
// sessions, and can make this host send a wake packet on its own LAN.
bool tr_auth_open_route(const char *method, const char *path);

// Call only after validating Serve, Host and Origin. HTTP 0 means dispatch to
// the normal API handler. The numeric id is internal and never a credential;
// it is 0 only for tr_auth_open_route() and cookie-authorized downloads.
typedef struct {
    uint64_t id;
    int retry_after;
    char cookie[192];
    char json[192];
} tr_auth_reply;
int tr_auth_route(tr_auth *auth, const char *peer, const char *method, const char *path,
                  const char *session, const char *download_cookie,
                  const char *body, size_t length, tr_auth_reply *out);

#ifdef __cplusplus
}
#endif
