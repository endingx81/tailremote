#include "tr_update.h"
#include "tr_json.h"
#include "tr_proc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int parts[4];
    int count;
    char prerelease[64];
} tr_semver_t;

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static bool validate_dot_identifiers(const char *s, size_t len) {
    if (!s || len == 0) return false;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && s[i] != '.') {
            unsigned char c = (unsigned char)s[i];
            if (!(isalnum(c) || c == '-')) return false;
            i++;
        }
        if (i == start) return false;
        if (i < len) {
            i++;
            if (i == len) return false;
        }
    }
    return true;
}

static bool parse_semver_strict(const char *raw, tr_semver_t *out,
                                char *norm_out, size_t norm_cap) {
    if (!raw || !out) return false;
    memset(out, 0, sizeof(*out));
    if (norm_out && norm_cap > 0) norm_out[0] = '\0';

    while (*raw && (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n')) {
        raw++;
    }
    if (*raw == 'v' || *raw == 'V') {
        raw++;
    }
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' ||
                       raw[len - 1] == '\r' || raw[len - 1] == '\n')) {
        len--;
    }
    if (len == 0 || len >= 64) return false;

    size_t core_end = len;
    const char *plus = (const char *)memchr(raw, '+', len);
    if (plus) {
        size_t plus_pos = (size_t)(plus - raw);
        if (!validate_dot_identifiers(raw + plus_pos + 1, len - plus_pos - 1)) return false;
        core_end = plus_pos;
    }

    const char *dash = (const char *)memchr(raw, '-', core_end);
    if (dash) {
        size_t dash_pos = (size_t)(dash - raw);
        size_t pre_len = core_end - dash_pos - 1;
        if (pre_len == 0 || pre_len >= sizeof(out->prerelease) ||
            !validate_dot_identifiers(raw + dash_pos + 1, pre_len)) {
            return false;
        }
        memcpy(out->prerelease, raw + dash_pos + 1, pre_len);
        out->prerelease[pre_len] = '\0';
        core_end = dash_pos;
    }

    if (core_end == 0) return false;

    int part_idx = 0;
    size_t i = 0;
    while (i < core_end) {
        if (part_idx >= 4) return false;
        size_t start = i;
        int val = 0;
        while (i < core_end && raw[i] != '.') {
            if (raw[i] < '0' || raw[i] > '9') return false;
            if (val > 999999) return false;
            val = val * 10 + (raw[i] - '0');
            i++;
        }
        if (i == start) return false;
        out->parts[part_idx++] = val;
        if (i < core_end) {
            i++;
            if (i == core_end) return false;
        }
    }

    if (part_idx < 2) return false;
    out->count = part_idx;

    if (norm_out && norm_cap > 0) {
        size_t copy_len = len < norm_cap - 1 ? len : norm_cap - 1;
        memcpy(norm_out, raw, copy_len);
        norm_out[copy_len] = '\0';
    }
    return true;
}

static bool is_all_digits(const char *s, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static int compare_numeric_ident(const char *a, size_t alen, const char *b, size_t blen) {
    while (alen > 1 && *a == '0') { a++; alen--; }
    while (blen > 1 && *b == '0') { b++; blen--; }
    if (alen != blen) return alen > blen ? 1 : -1;
    int cmp = memcmp(a, b, alen);
    return cmp > 0 ? 1 : (cmp < 0 ? -1 : 0);
}

static int compare_prerelease(const char *a, const char *b) {
    const char *pa = a;
    const char *pb = b;
    while (*pa && *pb) {
        const char *da = strchr(pa, '.');
        const char *db = strchr(pb, '.');
        size_t alen = da ? (size_t)(da - pa) : strlen(pa);
        size_t blen = db ? (size_t)(db - pb) : strlen(pb);

        bool anum = is_all_digits(pa, alen);
        bool bnum = is_all_digits(pb, blen);
        int cmp = 0;
        if (anum && bnum) {
            cmp = compare_numeric_ident(pa, alen, pb, blen);
        } else if (anum != bnum) {
            cmp = anum ? -1 : 1;
        } else {
            size_t min_len = alen < blen ? alen : blen;
            cmp = memcmp(pa, pb, min_len);
            if (cmp == 0 && alen != blen) {
                cmp = alen > blen ? 1 : -1;
            }
        }
        if (cmp != 0) return cmp > 0 ? 1 : -1;

        pa = da ? (da + 1) : (pa + alen);
        pb = db ? (db + 1) : (pb + blen);
    }
    if (*pa) return 1;
    if (*pb) return -1;
    return 0;
}

bool tr_update_semver_is_newer(const char *remote, const char *local) {
    tr_semver_t r, l;
    if (!parse_semver_strict(remote, &r, NULL, 0)) return false;
    if (!parse_semver_strict(local, &l, NULL, 0)) return false;

    for (int i = 0; i < 4; ++i) {
        if (r.parts[i] != l.parts[i]) {
            return r.parts[i] > l.parts[i];
        }
    }
    bool r_pre = r.prerelease[0] != '\0';
    bool l_pre = l.prerelease[0] != '\0';
    if (!r_pre && !l_pre) return false;
    if (!r_pre && l_pre) return true;
    if (r_pre && !l_pre) return false;
    return compare_prerelease(r.prerelease, l.prerelease) > 0;
}

bool tr_update_is_safe_url(const char *url) {
    if (!url) return false;
    size_t prefix = 0;
    if (strncmp(url, "https://", 8) == 0) {
        prefix = 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        prefix = 7;
    } else {
        return false;
    }
    size_t len = strlen(url);
    if (len <= prefix || len >= 312) return false;
    for (size_t i = prefix; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F) return false;
        switch (c) {
        case '\'': case '"': case '`': case '$': case ';': case '|':
        case '&':  case '<': case '>': case '(': case ')': case '\\':
        case '{':  case '}': case '*': case '[': case ']':
            return false;
        default:
            break;
        }
    }
    return true;
}

static bool is_trusted_pkg_url(const char *url) {
    if (!tr_update_is_safe_url(url)) return false;
    if (strchr(url, '\'') != NULL) return false;
    return strncmp(url, "https://github.com/LewisOrton/tailremote/releases/download/", 59) == 0 ||
           strncmp(url, "https://dl.tailremote.com/releases/", 35) == 0;
}

bool tr_update_parse_manifest(const char *json, size_t json_len,
                              const char *current_version,
                              tr_update_info_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (current_version && current_version[0]) {
        snprintf(out->current, sizeof(out->current), "%s", current_version);
    }
    if (!json || json_len == 0) return false;

    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    const tr_jv_t *platforms = tr_jv_get(root, "platforms");
    const tr_jv_t *linux_plat = tr_jv_is_obj(platforms)
                                    ? tr_jv_get(platforms, "linux-arch-x86_64")
                                    : NULL;

    const char *raw_ver = NULL;
    if (tr_jv_is_obj(linux_plat)) {
        const char *pv = tr_jv_str(tr_jv_get(linux_plat, "version"), NULL);
        if (pv && pv[0]) raw_ver = pv;
    }
    if (!raw_ver) {
        const char *tv = tr_jv_str(tr_jv_get(root, "version"), NULL);
        if (tv && tv[0]) raw_ver = tv;
    }

    tr_semver_t parsed_ver;
    char norm_ver[64];
    if (!raw_ver || !parse_semver_strict(raw_ver, &parsed_ver, norm_ver, sizeof(norm_ver))) {
        tr_json_free(root);
        return false;
    }

    snprintf(out->latest, sizeof(out->latest), "%s", norm_ver);
    out->available = current_version && tr_update_semver_is_newer(norm_ver, current_version);

    const char *notes = tr_jv_str(tr_jv_get(root, "notes"), NULL);
    if (notes && notes[0]) {
        snprintf(out->notes, sizeof(out->notes), "%s", notes);
    }

    const char *rel_url = tr_jv_str(tr_jv_get(root, "releaseUrl"), NULL);
    if (rel_url && tr_update_is_safe_url(rel_url)) {
        snprintf(out->release_url, sizeof(out->release_url), "%s", rel_url);
    } else {
        snprintf(out->release_url, sizeof(out->release_url),
                 "https://github.com/LewisOrton/tailremote/releases/tag/v%s", norm_ver);
    }

    if (tr_jv_is_obj(linux_plat)) {
        const char *pkg = NULL;
        const tr_jv_t *urls = tr_jv_get(linux_plat, "urls");
        if (tr_jv_is_arr(urls) && tr_jv_len(urls) > 0) {
            pkg = tr_jv_str(tr_jv_at(urls, 0), NULL);
        }
        if (!pkg || !pkg[0]) {
            pkg = tr_jv_str(tr_jv_get(linux_plat, "url"), NULL);
        }
        if (pkg && tr_update_is_safe_url(pkg)) {
            snprintf(out->pkg_url, sizeof(out->pkg_url), "%s", pkg);
        }
    }

    tr_json_free(root);
    return true;
}

bool tr_update_format_command(const char *latest_version, const char *pkg_url,
                              char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    tr_semver_t parsed;
    char norm_ver[64];
    if (!latest_version || !parse_semver_strict(latest_version, &parsed, norm_ver, sizeof(norm_ver))) {
        return false;
    }

    char url_buf[320];
    if (pkg_url && is_trusted_pkg_url(pkg_url)) {
        snprintf(url_buf, sizeof(url_buf), "%s", pkg_url);
    } else {
        snprintf(url_buf, sizeof(url_buf),
                 "https://github.com/LewisOrton/tailremote/releases/download/v%s/tailremote-%s-1-x86_64.pkg.tar.zst",
                 norm_ver, norm_ver);
    }

    int n = snprintf(out, cap,
                     "sudo pacman -U '%s' && systemctl --user restart tailremote-host.service",
                     url_buf);
    return n > 0 && (size_t)n < cap;
}

bool tr_update_build_terminal_argv(const char *term, const char *cmd, const char *script,
                                   const char *argv_out[8]) {
    if (!term || !term[0] || !cmd || !cmd[0] || !script || !script[0] || !argv_out) {
        return false;
    }
    int argc = 0;
    if (strcmp(term, "omarchy-launch-floating-terminal-with-presentation") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = cmd;
        argv_out[argc] = NULL;
        return true;
    }
    if (strcmp(term, "xdg-terminal-exec") == 0 || strcmp(term, "foot") == 0) {
        argv_out[argc++] = term;
    } else if (strcmp(term, "ghostty") == 0 || strcmp(term, "alacritty") == 0 ||
               strcmp(term, "konsole") == 0 || strcmp(term, "xterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-e";
    } else if (strcmp(term, "kitty") == 0 || strcmp(term, "gnome-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "--";
    } else if (strcmp(term, "wezterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "start";
        argv_out[argc++] = "--";
    } else if (strcmp(term, "xfce4-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-x";
    } else {
        return false;
    }
    argv_out[argc++] = "bash";
    argv_out[argc++] = "-c";
    argv_out[argc++] = script;
    argv_out[argc] = NULL;
    return true;
}

static bool spawn_terminal_detached(const char *const *argv) {
    if (!argv || !argv[0]) return false;

    int sp[2];
    if (pipe(sp) != 0) return false;
    (void)fcntl(sp[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(sp[1], F_SETFD, FD_CLOEXEC);

    pid_t mid = fork();
    if (mid < 0) {
        close(sp[0]);
        close(sp[1]);
        return false;
    }
    if (mid == 0) {
        close(sp[0]);
        int ep[2];
        if (pipe(ep) != 0) {
            unsigned char res = 0;
            (void)write(sp[1], &res, 1);
            close(sp[1]);
            _exit(0);
        }
        (void)fcntl(ep[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(ep[1], F_SETFD, FD_CLOEXEC);

        pid_t child = fork();
        if (child < 0) {
            close(ep[0]);
            close(ep[1]);
            unsigned char res = 0;
            (void)write(sp[1], &res, 1);
            close(sp[1]);
            _exit(0);
        }
        if (child == 0) {
            close(sp[1]);
            close(ep[0]);
            (void)setsid();
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                (void)dup2(devnull, STDIN_FILENO);
                (void)dup2(devnull, STDOUT_FILENO);
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > 2) close(devnull);
            }
            int keep_ep = dup(ep[1]);
            if (keep_ep >= 0) {
                (void)fcntl(keep_ep, F_SETFD, FD_CLOEXEC);
            }
            close(ep[1]);
            if (keep_ep >= 3) {
                for (int fd = 3; fd < keep_ep; ++fd) close(fd);
                tr_proc_close_fds_from(keep_ep + 1);
            } else {
                tr_proc_close_fds_from(3);
            }
            execvp(argv[0], (char *const *)argv);
            if (keep_ep >= 0) {
                unsigned char err_b = 1;
                (void)write(keep_ep, &err_b, 1);
                close(keep_ep);
            }
            _exit(127);
        }

        close(ep[1]);
        unsigned char exec_err = 0;
        ssize_t en = 0;
        do {
            en = read(ep[0], &exec_err, 1);
        } while (en < 0 && errno == EINTR);
        close(ep[0]);

        unsigned char res = (en == 0) ? 1 : 0;
        int st = 0;
        if (res == 1) {
            for (int i = 0; i < 25; ++i) {
                pid_t r = waitpid(child, &st, WNOHANG);
                if (r == child) {
                    res = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
                    break;
                }
                if (r < 0 && errno != EINTR) {
                    res = 0;
                    break;
                }
                struct timespec nap = { 0, 10 * 1000 * 1000 };
                nanosleep(&nap, NULL);
            }
        } else {
            while (waitpid(child, &st, 0) < 0 && errno == EINTR) {}
        }
        (void)write(sp[1], &res, 1);
        close(sp[1]);
        _exit(0);
    }

    close(sp[1]);
    unsigned char res = 0;
    ssize_t n = 0;
    do {
        n = read(sp[0], &res, 1);
    } while (n < 0 && errno == EINTR);
    close(sp[0]);

    int mid_st = 0;
    while (waitpid(mid, &mid_st, 0) < 0 && errno == EINTR) {}
    return n == 1 && res == 1;
}

bool tr_update_launch_terminal(const char *latest_version, const char *pkg_url) {
    char cmd[512];
    if (!tr_update_format_command(latest_version, pkg_url, cmd, sizeof(cmd))) {
        return false;
    }
    char script[640];
    int sn = snprintf(script, sizeof(script),
                      "%s || { echo ''; read -rp 'Press Enter to close...'; }",
                      cmd);
    if (sn <= 0 || (size_t)sn >= sizeof(script)) return false;

    static const char *const k_terms[] = {
        "omarchy-launch-floating-terminal-with-presentation",
        "xdg-terminal-exec",
        "ghostty",
        "alacritty",
        "kitty",
        "foot",
        "wezterm",
        "gnome-terminal",
        "konsole",
        "xfce4-terminal",
        "xterm",
        NULL
    };
    for (size_t i = 0; k_terms[i]; ++i) {
        if (!tr_proc_find_in_path(k_terms[i])) continue;
        const char *argv[8];
        if (!tr_update_build_terminal_argv(k_terms[i], cmd, script, argv)) continue;
        if (spawn_terminal_detached(argv)) {
            return true;
        }
    }
    return false;
}

static void kill_and_reap(pid_t pid) {
    if (pid <= 0) return;
    int st = 0;
    if (waitpid(pid, &st, WNOHANG) == pid) return;
    (void)kill(pid, SIGTERM);
    int64_t term_deadline = monotonic_ms() + 150;
    while (monotonic_ms() < term_deadline) {
        if (waitpid(pid, &st, WNOHANG) == pid) return;
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static int capture_cancellable(const char *const *argv,
                               int timeout_ms,
                               size_t max_bytes,
                               const atomic_bool *stop_flag,
                               char **out_buf,
                               size_t *out_len,
                               int *out_exit_code) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_exit_code) *out_exit_code = -1;
    if (!argv || !argv[0]) return -1;
    if (stop_flag && atomic_load(stop_flag)) return -1;

    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    int rflags = fcntl(pfd[0], F_GETFL, 0);
    if (rflags >= 0) (void)fcntl(pfd[0], F_SETFL, rflags | O_NONBLOCK);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        (void)dup2(pfd[1], STDOUT_FILENO);
        tr_proc_close_fds_from(3);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(pfd[1]);
    size_t cap = 4096;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(pfd[0]);
        kill_and_reap(pid);
        return -1;
    }

    int64_t deadline = monotonic_ms() + timeout_ms;
    bool failed = false;
    for (;;) {
        if (stop_flag && atomic_load(stop_flag)) {
            failed = true;
            break;
        }
        int64_t rem = deadline - monotonic_ms();
        if (rem <= 0) {
            failed = true;
            break;
        }
        int wait_ms = (rem > 50) ? 50 : (int)rem;
        struct pollfd fds = { .fd = pfd[0], .events = POLLIN };
        int pr = poll(&fds, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            failed = true;
            break;
        }
        if (pr == 0) continue;

        char chunk[4096];
        ssize_t n = read(pfd[0], chunk, sizeof(chunk));
        if (n > 0) {
            if (len + (size_t)n > max_bytes) {
                failed = true;
                break;
            }
            if (len + (size_t)n + 1 > cap) {
                size_t next_cap = cap * 2;
                while (next_cap < len + (size_t)n + 1) next_cap *= 2;
                char *nb = (char *)realloc(buf, next_cap);
                if (!nb) {
                    failed = true;
                    break;
                }
                buf = nb;
                cap = next_cap;
            }
            memcpy(buf + len, chunk, (size_t)n);
            len += (size_t)n;
        } else if (n == 0) {
            break;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            failed = true;
            break;
        }
    }

    close(pfd[0]);
    if (failed) {
        free(buf);
        kill_and_reap(pid);
        return -1;
    }

    int st = 0;
    pid_t wr = 0;
    while ((wr = waitpid(pid, &st, WNOHANG)) == 0) {
        if ((stop_flag && atomic_load(stop_flag)) || monotonic_ms() >= deadline) {
            free(buf);
            kill_and_reap(pid);
            return -1;
        }
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (wr != pid || !WIFEXITED(st)) {
        free(buf);
        return -1;
    }

    buf[len] = '\0';
    if (out_buf) *out_buf = buf;
    else free(buf);
    if (out_len) *out_len = len;
    if (out_exit_code) *out_exit_code = WEXITSTATUS(st);
    return 0;
}

bool tr_update_fetch(const char *current_version, const atomic_bool *stop_flag,
                     tr_update_info_t *out) {
    if (!out || !current_version || !current_version[0]) return false;
    if (stop_flag && atomic_load(stop_flag)) return false;

    const char *url = getenv("TAILREMOTE_UPDATE_URL");
    if (!url || !url[0]) {
        url = TR_UPDATE_DEFAULT_URL;
    }
    if (!tr_update_is_safe_url(url)) return false;

    char ua[96];
    snprintf(ua, sizeof(ua), "TailRemote-Updater/%s", current_version);

    const char *argv[] = {
        "curl",
        "-fsSL",
        "--max-time", "8",
        "--connect-timeout", "5",
        "-H", "Accept: application/json",
        "-H", "Cache-Control: no-cache",
        "-A", ua,
        "--", url,
        NULL
    };

    char *body = NULL;
    size_t body_len = 0;
    int exit_code = -1;
    if (capture_cancellable(argv, 10000, 256 * 1024, stop_flag,
                            &body, &body_len, &exit_code) != 0) {
        free(body);
        return false;
    }
    if (exit_code != 0 || !body || body_len == 0) {
        free(body);
        return false;
    }

    bool ok = tr_update_parse_manifest(body, body_len, current_version, out);
    free(body);
    return ok;
}
