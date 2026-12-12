#include "tailhttp_internal.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define TAILHTTP_MAX_HEADER_BYTES  (64 * 1024)
#define TAILHTTP_MAX_BODY_BYTES    (4 * 1024 * 1024)
#define TAILHTTP_MAX_CONNS         64
#define TAILHTTP_KEEPALIVE_IDLE_MS 15000
#define TAILHTTP_INITIAL_IDLE_MS   30000
#define TAILHTTP_RECV_TIMEOUT_MS   30000
#define TAILHTTP_POLL_SLICE_MS     100

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static ssize_t recv_interruptible(tailhttp_conn_t *conn, void *buf, size_t len, int timeout_ms) {
    if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
        return -1;
    }
    for (;;) {
        ssize_t n = recv(conn->fd, buf, len, MSG_DONTWAIT);
        if (n >= 0) return n;
        if (errno == EINTR) continue;
        if (errno != EAGAIN && errno != EWOULDBLOCK) return -1;
        break;
    }

    int64_t deadline_ms = monotonic_ms() + timeout_ms;
    for (;;) {
        if (conn->srv && !atomic_load_explicit(&conn->srv->running, memory_order_relaxed)) {
            return -1;
        }
        int64_t rem_ms = deadline_ms - monotonic_ms();
        if (rem_ms <= 0) return -1;
        int slice = rem_ms > TAILHTTP_POLL_SLICE_MS ? TAILHTTP_POLL_SLICE_MS : (int)rem_ms;
        struct pollfd pfd;
        pfd.fd = conn->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, slice);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rc == 0) continue;
        if (pfd.revents & (POLLERR | POLLNVAL)) return -1;
        if (pfd.revents & (POLLIN | POLLHUP)) {
            for (;;) {
                ssize_t n = recv(conn->fd, buf, len, MSG_DONTWAIT);
                if (n >= 0) return n;
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                return -1;
            }
        }
    }
}

static ssize_t recv_more(tailhttp_conn_t *conn, uint8_t *dst, size_t max_len) {
    if (conn->rx_pos < conn->rx_len) {
        size_t avail = conn->rx_len - conn->rx_pos;
        size_t take = avail < max_len ? avail : max_len;
        memcpy(dst, conn->rx_buf + conn->rx_pos, take);
        conn->rx_pos += take;
        return (ssize_t)take;
    }
    return recv_interruptible(conn, dst, max_len, TAILHTTP_RECV_TIMEOUT_MS);
}

typedef enum {
    LINE_OK = 0,
    LINE_EOF = 1,
    LINE_TOO_LONG = 2,
    LINE_INVALID = 3,
} line_status_t;

static line_status_t conn_fill_line(tailhttp_conn_t *conn, char *line, size_t cap) {
    size_t out = 0;
    for (;;) {
        while (conn->rx_pos < conn->rx_len) {
            uint8_t b = conn->rx_buf[conn->rx_pos++];
            if (b == '\0') return LINE_INVALID;
            if (b == '\n') {
                if (out > 0 && line[out - 1] == '\r') out--;
                line[out] = '\0';
                return LINE_OK;
            }
            if (out + 1 >= cap) return LINE_TOO_LONG;
            line[out++] = (char)b;
        }
        conn->rx_pos = 0;
        conn->rx_len = 0;
        ssize_t n = recv_interruptible(conn, conn->rx_buf, conn->rx_cap, TAILHTTP_RECV_TIMEOUT_MS);
        if (n <= 0) {
            return LINE_EOF;
        }
        conn->rx_len = (size_t)n;
    }
}

static bool is_tchar(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
        return true;
    }
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
    case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
        return true;
    default:
        return false;
    }
}

static bool is_bad_ctl(unsigned char c) {
    return (c < 0x20 && c != '\t') || c == 0x7f;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tailhttp_percent_decode(const char *src, char *dst, size_t dst_cap) {
    if (!src || !dst || dst_cap == 0) return false;
    size_t out = 0;
    for (size_t i = 0; src[i] != '\0'; ++i) {
        char c = src[i];
        if (c == '%' && src[i + 1] && src[i + 2]) {
            int hi = hex_digit(src[i + 1]);
            int lo = hex_digit(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                char decoded = (char)((hi << 4) | lo);
                if (decoded == '\0') return false;
                if (out + 1 >= dst_cap) return false;
                dst[out++] = decoded;
                i += 2;
                continue;
            }
        }
        if (out + 1 >= dst_cap) return false;
        dst[out++] = c;
    }
    dst[out] = '\0';
    return true;
}

const char *tailhttp_header(const tailhttp_req_t *req, const char *name) {
    if (!req || !name) return NULL;
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, name) == 0) {
            return req->headers[i].value;
        }
    }
    return NULL;
}

bool tailhttp_query_param(const tailhttp_req_t *req, const char *key, char *out, size_t out_cap) {
    if (!req || !key || !out || out_cap == 0) return false;
    size_t klen = strlen(key);
    const char *p = req->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg_len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', seg_len);
        if (eq) {
            size_t nlen = (size_t)(eq - p);
            if (nlen == klen && memcmp(p, key, klen) == 0) {
                size_t vlen = seg_len - nlen - 1;
                char tmp[1024];
                if (vlen >= sizeof(tmp)) return false;
                for (size_t i = 0; i < vlen; ++i) {
                    tmp[i] = (eq[1 + i] == '+') ? ' ' : eq[1 + i];
                }
                tmp[vlen] = '\0';
                return tailhttp_percent_decode(tmp, out, out_cap);
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
    return false;
}

bool tailhttp_cookie(const tailhttp_req_t *req, const char *name, char *out, size_t out_cap) {
    const char *hdr = tailhttp_header(req, "Cookie");
    if (!hdr || !name || !out || out_cap == 0) return false;
    size_t nlen = strlen(name);
    const char *p = hdr;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';') p++;
        if (!*p) break;
        const char *semi = strchr(p, ';');
        size_t seg_len = semi ? (size_t)(semi - p) : strlen(p);
        const char *eq = memchr(p, '=', seg_len);
        if (eq) {
            size_t klen = (size_t)(eq - p);
            while (klen > 0 && (p[klen - 1] == ' ' || p[klen - 1] == '\t')) klen--;
            if (klen == nlen && memcmp(p, name, nlen) == 0) {
                const char *v = eq + 1;
                size_t vlen = seg_len - (size_t)(v - p);
                while (vlen > 0 && (*v == ' ' || *v == '\t')) { v++; vlen--; }
                while (vlen > 0 && (v[vlen - 1] == ' ' || v[vlen - 1] == '\t')) vlen--;
                if (vlen + 1 > out_cap) return false;
                memcpy(out, v, vlen);
                out[vlen] = '\0';
                return true;
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

bool tailhttp_const_time_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t maxl = la > lb ? la : lb;
    volatile uint8_t diff = (uint8_t)(la ^ lb);
    for (size_t i = 0; i < maxl; ++i) {
        uint8_t ca = i < la ? (uint8_t)a[i] : 0;
        uint8_t cb = i < lb ? (uint8_t)b[i] : 0;
        diff |= (uint8_t)(ca ^ cb);
    }
    return diff == 0 && la > 0;
}

bool tailhttp_origin_matches(const char *origin_hdr, const char *expected_origin) {
    if (!origin_hdr || !origin_hdr[0]) return true;
    if (!expected_origin || !expected_origin[0]) return false;
    return strcasecmp(origin_hdr, expected_origin) == 0;
}

int tailhttp_stream_body(tailhttp_conn_t *conn, tailhttp_body_chunk_cb cb, void *userdata) {
    if (!conn || !cb) return -1;
    uint8_t buf[65536];

    if (conn->chunked) {
        char line[128];
        for (;;) {
            if (conn_fill_line(conn, line, sizeof(line)) != LINE_OK) {
                conn->keep_alive = false;
                return -1;
            }
            char *semi = strchr(line, ';');
            if (semi) *semi = '\0';
            size_t llen = strlen(line);
            while (llen > 0 && (line[llen - 1] == ' ' || line[llen - 1] == '\t')) {
                line[--llen] = '\0';
            }
            if (llen == 0 || !isxdigit((unsigned char)line[0])) {
                conn->keep_alive = false;
                return -1;
            }
            errno = 0;
            char *ep = NULL;
            unsigned long long chunk_size = strtoull(line, &ep, 16);
            if (errno == ERANGE || !ep || ep == line || *ep != '\0') {
                conn->keep_alive = false;
                return -1;
            }
            if (chunk_size == 0) {
                for (;;) {
                    line_status_t ls = conn_fill_line(conn, line, sizeof(line));
                    if (ls != LINE_OK) {
                        conn->keep_alive = false;
                        return -1;
                    }
                    if (line[0] == '\0') {
                        conn->body_complete = true;
                        return 0;
                    }
                }
            }
            unsigned long long rem = chunk_size;
            while (rem > 0) {
                size_t want = rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
                ssize_t n = recv_more(conn, buf, want);
                if (n <= 0) {
                    conn->keep_alive = false;
                    return -1;
                }
                if (!cb(buf, (size_t)n, userdata)) {
                    conn->keep_alive = false;
                    return -1;
                }
                rem -= (unsigned long long)n;
            }
            if (conn_fill_line(conn, line, sizeof(line)) != LINE_OK || line[0] != '\0') {
                conn->keep_alive = false;
                return -1;
            }
        }
    }

    if (conn->content_length <= 0) {
        conn->body_complete = true;
        return 0;
    }

    int64_t rem = conn->content_length;
    while (rem > 0) {
        size_t want = (uint64_t)rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
        ssize_t n = recv_more(conn, buf, want);
        if (n <= 0) {
            conn->keep_alive = false;
            return -1;
        }
        if (!cb(buf, (size_t)n, userdata)) {
            conn->keep_alive = false;
            return -1;
        }
        rem -= (int64_t)n;
    }
    conn->body_complete = true;
    return 0;
}

static void free_req(tailhttp_req_t *req) {
    for (size_t i = 0; i < req->header_count; ++i) {
        free(req->headers[i].name);
        free(req->headers[i].value);
    }
    free(req->body);
    memset(req, 0, sizeof(*req));
}

typedef enum {
    PARSE_OK = 0,
    PARSE_EOF = 1,
    PARSE_BAD_REQUEST = 2,
    PARSE_HEADER_TOO_LARGE = 3,
} parse_status_t;

static bool connection_has_token(const tailhttp_req_t *req, const char *token) {
    size_t tlen = strlen(token);
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, "Connection") != 0) continue;
        const char *p = req->headers[i].value;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
            if (!*p) break;
            const char *start = p;
            while (*p && *p != ',') p++;
            const char *end = p;
            while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
            if ((size_t)(end - start) == tlen && strncasecmp(start, token, tlen) == 0) {
                return true;
            }
        }
    }
    return false;
}

static parse_status_t parse_request_head(tailhttp_conn_t *conn, tailhttp_req_t *req) {
    memset(req, 0, sizeof(*req));
    req->content_length = -1;
    snprintf(req->peer_ip, sizeof(req->peer_ip), "%s", conn->peer_ip);

    char line[4096];
    line_status_t rls = conn_fill_line(conn, line, sizeof(line));
    if (rls == LINE_EOF) return PARSE_EOF;
    if (rls == LINE_TOO_LONG) return PARSE_HEADER_TOO_LARGE;
    if (rls == LINE_INVALID) return PARSE_BAD_REQUEST;

    char *sp1 = strchr(line, ' ');
    if (!sp1 || sp1 == line) return PARSE_BAD_REQUEST;
    *sp1++ = '\0';
    char *sp2 = strchr(sp1, ' ');
    if (!sp2 || sp2 == sp1) return PARSE_BAD_REQUEST;
    *sp2++ = '\0';

    bool is_http11 = (strcmp(sp2, "HTTP/1.1") == 0);
    if (!is_http11 && strcmp(sp2, "HTTP/1.0") != 0) {
        return PARSE_BAD_REQUEST;
    }

    size_t mlen = strlen(line);
    if (mlen == 0 || mlen >= sizeof(req->method)) return PARSE_BAD_REQUEST;
    for (size_t i = 0; i < mlen; ++i) {
        if (line[i] < 'A' || line[i] > 'Z') return PARSE_BAD_REQUEST;
    }
    if (sp1[0] != '/' || strlen(sp1) >= sizeof(req->raw_target)) return PARSE_BAD_REQUEST;
    for (const char *p = sp1; *p; ++p) {
        unsigned char uc = (unsigned char)*p;
        if (uc < 0x20 || uc == 0x7f) return PARSE_BAD_REQUEST;
    }

    snprintf(req->method, sizeof(req->method), "%s", line);
    snprintf(req->raw_target, sizeof(req->raw_target), "%s", sp1);

    char *q = strchr(sp1, '?');
    if (q) {
        *q++ = '\0';
        if (strlen(q) >= sizeof(req->query)) return PARSE_BAD_REQUEST;
        snprintf(req->query, sizeof(req->query), "%s", q);
    }
    if (!tailhttp_percent_decode(sp1, req->path, sizeof(req->path))) {
        return PARSE_BAD_REQUEST;
    }

    size_t total_hdr = 0;
    for (;;) {
        line_status_t ls = conn_fill_line(conn, line, sizeof(line));
        if (ls == LINE_EOF) {
            free_req(req);
            return PARSE_EOF;
        }
        if (ls == LINE_TOO_LONG) {
            free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        if (ls == LINE_INVALID) {
            free_req(req);
            return PARSE_BAD_REQUEST;
        }
        if (line[0] == '\0') break;
        total_hdr += strlen(line) + 2;
        if (total_hdr > TAILHTTP_MAX_HEADER_BYTES) {
            free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        char *colon = strchr(line, ':');
        if (!colon || colon == line) {
            free_req(req);
            return PARSE_BAD_REQUEST;
        }
        *colon++ = '\0';
        for (const char *p = line; *p; ++p) {
            if (!is_tchar((unsigned char)*p)) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
        }
        while (*colon == ' ' || *colon == '\t') colon++;
        size_t vlen = strlen(colon);
        while (vlen > 0 && (colon[vlen - 1] == ' ' || colon[vlen - 1] == '\t')) {
            colon[--vlen] = '\0';
        }
        for (size_t i = 0; i < vlen; ++i) {
            if (is_bad_ctl((unsigned char)colon[i])) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
        }
        if (req->header_count >= TAILHTTP_MAX_HEADERS) {
            free_req(req);
            return PARSE_HEADER_TOO_LARGE;
        }
        char *hname = strdup(line);
        char *hval = strdup(colon);
        if (!hname || !hval) {
            free(hname);
            free(hval);
            free_req(req);
            return PARSE_BAD_REQUEST;
        }
        req->headers[req->header_count].name = hname;
        req->headers[req->header_count].value = hval;
        req->header_count++;
    }

    bool seen_cl = false;
    bool seen_te = false;
    for (size_t i = 0; i < req->header_count; ++i) {
        if (strcasecmp(req->headers[i].name, "Content-Length") == 0) {
            const char *cl = req->headers[i].value;
            if (!cl[0]) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
            for (const char *p = cl; *p; ++p) {
                if (*p < '0' || *p > '9') {
                    free_req(req);
                    return PARSE_BAD_REQUEST;
                }
            }
            errno = 0;
            char *ep = NULL;
            long long v = strtoll(cl, &ep, 10);
            if (errno == ERANGE || !ep || ep == cl || *ep != '\0' || v < 0) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
            if (seen_cl && req->content_length != (int64_t)v) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
            req->content_length = (int64_t)v;
            seen_cl = true;
        } else if (strcasecmp(req->headers[i].name, "Transfer-Encoding") == 0) {
            const char *te = req->headers[i].value;
            if (seen_te || strcasecmp(te, "chunked") != 0) {
                free_req(req);
                return PARSE_BAD_REQUEST;
            }
            req->chunked = true;
            seen_te = true;
        }
    }
    if (req->chunked && seen_cl) {
        free_req(req);
        return PARSE_BAD_REQUEST;
    }

    bool wants_close = connection_has_token(req, "close");
    bool wants_keep = connection_has_token(req, "keep-alive");
    conn->keep_alive = wants_close ? false : (is_http11 ? true : wants_keep);
    conn->content_length = req->content_length;
    conn->chunked = req->chunked;
    conn->body_complete = (!req->chunked && req->content_length <= 0);
    conn->is_head = (strcmp(req->method, "HEAD") == 0);
    return PARSE_OK;
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} body_accum_t;

static bool accum_chunk(const uint8_t *data, size_t len, void *userdata) {
    body_accum_t *a = (body_accum_t *)userdata;
    if (a->len + len > TAILHTTP_MAX_BODY_BYTES) {
        a->overflow = true;
        return false;
    }
    if (a->len + len + 1 > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 4096;
        while (ncap < a->len + len + 1) ncap *= 2;
        if (ncap > TAILHTTP_MAX_BODY_BYTES + 1) ncap = TAILHTTP_MAX_BODY_BYTES + 1;
        char *nb = (char *)realloc(a->buf, ncap);
        if (!nb) {
            a->overflow = true;
            return false;
        }
        a->buf = nb;
        a->cap = ncap;
    }
    memcpy(a->buf + a->len, data, len);
    a->len += len;
    a->buf[a->len] = '\0';
    return true;
}

static int wait_for_request_bytes(tailhttp_conn_t *conn, int timeout_ms) {
    if (conn->rx_pos < conn->rx_len) return 1;
    ssize_t n = recv_interruptible(conn, conn->rx_buf, conn->rx_cap, timeout_ms);
    if (n > 0) {
        conn->rx_pos = 0;
        conn->rx_len = (size_t)n;
        return 1;
    }
    return 0;
}

static void *conn_worker(void *arg) {
    tailhttp_conn_t *conn = (tailhttp_conn_t *)arg;
    tailhttp_server_t *srv = conn->srv;

    sigset_t pipe_mask;
    sigemptyset(&pipe_mask);
    sigaddset(&pipe_mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_mask, NULL);

    struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(conn->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(conn->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(conn->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    int nodelay = 1;
    setsockopt(conn->fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    int req_count = 0;
    while (atomic_load_explicit(&srv->running, memory_order_relaxed)) {
        if (conn->rx_pos >= conn->rx_len) {
            int idle_ms = (req_count == 0) ? TAILHTTP_INITIAL_IDLE_MS : TAILHTTP_KEEPALIVE_IDLE_MS;
            if (wait_for_request_bytes(conn, idle_ms) <= 0) {
                break;
            }
        }

        conn->content_length = -1;
        conn->chunked = false;
        conn->response_sent = false;
        conn->keep_alive = false;
        conn->body_complete = true;
        conn->send_failed = false;
        conn->is_head = false;

        tailhttp_req_t req;
        parse_status_t ps = parse_request_head(conn, &req);
        if (ps == PARSE_EOF) {
            break;
        }
        if (ps == PARSE_BAD_REQUEST) {
            conn->keep_alive = false;
            tailhttp_send_error(conn, 400, "Bad request", NULL, false);
            break;
        }
        if (ps == PARSE_HEADER_TOO_LARGE) {
            conn->keep_alive = false;
            tailhttp_send_error(conn, 431, "Request header fields too large", NULL, false);
            break;
        }

        req_count++;
        bool streaming = srv->is_streaming && srv->is_streaming(&req, srv->userdata);
        bool body_ok = true;
        if (!streaming && (req.chunked || req.content_length > 0)) {
            if (!req.chunked && req.content_length > TAILHTTP_MAX_BODY_BYTES) {
                conn->keep_alive = false;
                tailhttp_send_error(conn, 413, "Payload too large", NULL, false);
                body_ok = false;
            } else {
                body_accum_t acc = {0};
                if (tailhttp_stream_body(conn, accum_chunk, &acc) != 0) {
                    free(acc.buf);
                    conn->keep_alive = false;
                    tailhttp_send_error(conn, acc.overflow ? 413 : 400,
                                        acc.overflow ? "Payload too large" : "Invalid request body",
                                        NULL, false);
                    body_ok = false;
                } else {
                    req.body = acc.buf;
                    req.body_len = acc.len;
                }
            }
        }
        if (body_ok && srv->on_request) {
            srv->on_request(conn, &req, srv->userdata);
            if (!conn->response_sent) {
                conn->keep_alive = false;
                tailhttp_send_error(conn, 404, "Not found", NULL, false);
            }
        }
        free_req(&req);

        if (!body_ok || !conn->keep_alive || !conn->body_complete || conn->send_failed) {
            break;
        }
    }

    if (!conn->body_complete && conn->response_sent && !conn->send_failed) {
        shutdown(conn->fd, SHUT_WR);
    }
    close(conn->fd);
    free(conn->rx_buf);
    free(conn);
    atomic_fetch_sub(&srv->active_conns, 1);
    return NULL;
}

static void *accept_loop(void *arg) {
    tailhttp_server_t *srv = (tailhttp_server_t *)arg;
    struct pollfd pfds[2];
    pfds[0].fd = srv->listen_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = srv->wake_pipe[0];
    pfds[1].events = POLLIN;

    while (atomic_load(&srv->running)) {
        int rc = poll(pfds, 2, 500);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if (pfds[1].revents & POLLIN) {
            char drain[16];
            ssize_t ign = read(srv->wake_pipe[0], drain, sizeof(drain));
            (void)ign;
            if (!atomic_load(&srv->running)) break;
        }
        if (pfds[0].revents & POLLIN) {
            struct sockaddr_storage ss;
            socklen_t slen = sizeof(ss);
            int cfd = accept(srv->listen_fd, (struct sockaddr *)&ss, &slen);
            if (cfd < 0) continue;

            if (atomic_load(&srv->active_conns) >= TAILHTTP_MAX_CONNS) {
                close(cfd);
                continue;
            }

            tailhttp_conn_t *conn = (tailhttp_conn_t *)calloc(1, sizeof(*conn));
            if (!conn) {
                close(cfd);
                continue;
            }
            conn->fd = cfd;
            conn->srv = srv;
            conn->rx_cap = 16384;
            conn->rx_buf = (uint8_t *)malloc(conn->rx_cap);
            if (!conn->rx_buf) {
                close(cfd);
                free(conn);
                continue;
            }
            if (ss.ss_family == AF_INET) {
                struct sockaddr_in *s4 = (struct sockaddr_in *)&ss;
                inet_ntop(AF_INET, &s4->sin_addr, conn->peer_ip, sizeof(conn->peer_ip));
            } else if (ss.ss_family == AF_INET6) {
                struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
                inet_ntop(AF_INET6, &s6->sin6_addr, conn->peer_ip, sizeof(conn->peer_ip));
            }

            atomic_fetch_add(&srv->active_conns, 1);
            pthread_t th;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &attr, conn_worker, conn) != 0) {
                atomic_fetch_sub(&srv->active_conns, 1);
                close(cfd);
                free(conn->rx_buf);
                free(conn);
            }
            pthread_attr_destroy(&attr);
        }
    }
    return NULL;
}

tailhttp_server_t *tailhttp_create(const tailhttp_config_t *cfg) {
    if (!cfg || !cfg->on_request) return NULL;
    tailhttp_server_t *srv = (tailhttp_server_t *)calloc(1, sizeof(*srv));
    if (!srv) return NULL;
    snprintf(srv->bind_addr, sizeof(srv->bind_addr), "%s",
             (cfg->bind_addr && cfg->bind_addr[0]) ? cfg->bind_addr : "127.0.0.1");
    srv->port = cfg->port;
    srv->listen_fd = -1;
    srv->wake_pipe[0] = -1;
    srv->wake_pipe[1] = -1;
    srv->on_request = cfg->on_request;
    srv->is_streaming = cfg->is_streaming;
    srv->userdata = cfg->userdata;
    atomic_init(&srv->running, false);
    atomic_init(&srv->active_conns, 0);
    return srv;
}

int tailhttp_start(tailhttp_server_t *srv) {
    if (!srv || srv->started) return -1;
    if (pipe(srv->wake_pipe) != 0) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(srv->port);
    if (inet_pton(AF_INET, srv->bind_addr, &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 64) != 0) {
        close(fd);
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }

    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) == 0) {
        srv->port = ntohs(addr.sin_port);
    }

    srv->listen_fd = fd;
    atomic_store(&srv->running, true);
    if (pthread_create(&srv->accept_thread, NULL, accept_loop, srv) != 0) {
        atomic_store(&srv->running, false);
        close(fd);
        srv->listen_fd = -1;
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }
    srv->started = true;
    return 0;
}

void tailhttp_stop(tailhttp_server_t *srv) {
    if (!srv || !srv->started) return;
    atomic_store(&srv->running, false);
    if (srv->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t ign = write(srv->wake_pipe[1], &b, 1);
        (void)ign;
    }
    pthread_join(srv->accept_thread, NULL);
    while (atomic_load(&srv->active_conns) > 0) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 5000000L };
        nanosleep(&ts, NULL);
    }
    srv->started = false;
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->wake_pipe[0] >= 0) {
        close(srv->wake_pipe[0]);
        srv->wake_pipe[0] = -1;
    }
    if (srv->wake_pipe[1] >= 0) {
        close(srv->wake_pipe[1]);
        srv->wake_pipe[1] = -1;
    }
}

void tailhttp_destroy(tailhttp_server_t *srv) {
    if (!srv) return;
    tailhttp_stop(srv);
    free(srv);
}

uint16_t tailhttp_port(const tailhttp_server_t *srv) {
    return srv ? srv->port : 0;
}
