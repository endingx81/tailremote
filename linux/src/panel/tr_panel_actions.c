#include "tr_panel_internal.h"
#include "tr_json.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    TR_CLIP_OP_NONE = 0,
    TR_CLIP_OP_SHARE_URL = 1,
    TR_CLIP_OP_DIRECT_URL = 2,
    TR_CLIP_OP_PEER_URL = 3,
    TR_CLIP_OP_AI_COPY = 4,
    TR_CLIP_OP_AI_TERM = 5,
    TR_CLIP_TIMEOUT_MS = 2000,
};

static bool is_valid_http_url(const char *url) {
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
    if (len <= prefix || len >= 296) return false;
    for (size_t i = prefix; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F) return false;
        switch (c) {
        case '\'': case '"': case '`': case '$': case ';': case '|':
        case '&':  case '<': case '>': case '(': case ')': case '\\':
        case '{':  case '}':
            return false;
        default:
            break;
        }
    }
    return true;
}

static bool find_in_path(const char *exe) {
    if (!exe || !exe[0]) return false;
    if (strchr(exe, '/')) return access(exe, X_OK) == 0;
    const char *path_env = getenv("PATH");
    if (!path_env || !path_env[0]) return false;
    const char *p = path_env;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        if (dlen > 0 && dlen + 1 + strlen(exe) + 1 < PATH_MAX) {
            char cand[PATH_MAX];
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            strcpy(cand + dlen + 1, exe);
            if (access(cand, X_OK) == 0) return true;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

static void spawn_detached_env(char *const argv[], bool unset_display) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid < 0) _exit(1);
        if (gpid > 0) _exit(0);
        (void)setsid();
        if (unset_display) (void)unsetenv("DISPLAY");
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        long max_fd = sysconf(_SC_OPEN_MAX);
        if (max_fd < 3 || max_fd > 4096) max_fd = 4096;
        for (int fd = 3; fd < (int)max_fd; ++fd) {
            (void)close(fd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static void launch_peer_url(const char *url) {
    if (!is_valid_http_url(url)) return;
    char url_buf[300];
    snprintf(url_buf, sizeof(url_buf), "%s", url);

    if (find_in_path("omarchy-launch-webapp")) {
        char *argv[] = { "omarchy-launch-webapp", url_buf, NULL };
        spawn_detached_env(argv, false);
        return;
    }

    static const char *const kBrowsers[] = {
        "google-chrome-stable",
        "google-chrome",
        "chromium",
        "brave",
    };
    char app_arg[320];
    snprintf(app_arg, sizeof(app_arg), "--app=%s", url_buf);
    for (size_t i = 0; i < sizeof(kBrowsers) / sizeof(kBrowsers[0]); ++i) {
        if (find_in_path(kBrowsers[i])) {
            char *argv[] = { (char *)kBrowsers[i], app_arg, NULL };
            spawn_detached_env(argv, false);
            return;
        }
    }

    char *argv[] = { "xdg-open", url_buf, NULL };
    spawn_detached_env(argv, getenv("WAYLAND_DISPLAY") != NULL);
}

void tr_panel_show_toast(tr_wl_panel_t *p, const char *msg, int64_t duration_ms) {
    snprintf(p->state.toast_text, sizeof(p->state.toast_text), "%s", msg);
    p->state.toast_until_ms = tr_panel_monotonic_ms() + duration_ms;
    p->dirty = true;
}

static void panel_finalize_ai_fix(tr_wl_panel_t *p) {
    if (!p->pending_ai_fix.active ||
        !p->pending_ai_fix.copy_done ||
        !p->pending_ai_fix.term_done) {
        return;
    }
    p->pending_ai_fix.active = false;
    if (p->pending_ai_fix.term_ok) {
        char toast[96];
        snprintf(toast, sizeof(toast), "Opened %s to troubleshoot",
                 p->pending_ai_fix.cli[0] ? p->pending_ai_fix.cli : "AI CLI");
        tr_panel_show_toast(p, toast, 2400);
    } else if (p->pending_ai_fix.copy_ok) {
        tr_panel_show_toast(p, "Copied prompt for AI", 2400);
    } else {
        tr_panel_show_toast(p, "Clipboard copy failed", 2400);
    }
}

static void panel_track_clip_copy(tr_wl_panel_t *p, pid_t pid, int kind,
                                  uint32_t gen, const char *peer_id) {
    if (!p || pid <= 0) return;
    int slot = -1;
    for (int i = 0; i < 4; ++i) {
        if (p->pending_clips[i].pid <= 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (int i = 0; i < 4; ++i) {
            if (gen != 0 && p->pending_clips[i].gen == gen) continue;
            if (slot < 0 || p->pending_clips[i].deadline_ms < p->pending_clips[slot].deadline_ms) {
                slot = i;
            }
        }
        if (slot < 0) slot = 0;
        int evicted_kind = p->pending_clips[slot].kind;
        uint32_t evicted_gen = p->pending_clips[slot].gen;
        int st = 0;
        (void)kill(p->pending_clips[slot].pid, SIGKILL);
        while (waitpid(p->pending_clips[slot].pid, &st, 0) < 0 && errno == EINTR) {}
        p->pending_clips[slot].pid = 0;
        if (p->pending_ai_fix.active && evicted_gen == p->pending_ai_fix.gen) {
            if (evicted_kind == TR_CLIP_OP_AI_COPY) {
                p->pending_ai_fix.copy_done = true;
                p->pending_ai_fix.copy_ok = false;
                panel_finalize_ai_fix(p);
            } else if (evicted_kind == TR_CLIP_OP_AI_TERM) {
                p->pending_ai_fix.term_done = true;
                p->pending_ai_fix.term_ok = false;
                panel_finalize_ai_fix(p);
            }
        }
    }
    p->pending_clips[slot].pid = pid;
    p->pending_clips[slot].kind = kind;
    p->pending_clips[slot].gen = gen;
    if (peer_id && peer_id[0]) {
        snprintf(p->pending_clips[slot].peer_id, sizeof(p->pending_clips[slot].peer_id), "%s", peer_id);
    } else {
        p->pending_clips[slot].peer_id[0] = '\0';
    }
    p->pending_clips[slot].deadline_ms = tr_panel_monotonic_ms() + TR_CLIP_TIMEOUT_MS;
}

static void panel_apply_clip_result(tr_wl_panel_t *p, int kind, uint32_t gen,
                                    const char *peer_id, bool ok, int64_t now) {
    if (kind == TR_CLIP_OP_AI_COPY || kind == TR_CLIP_OP_AI_TERM) {
        if (!p->pending_ai_fix.active || p->pending_ai_fix.gen != gen) return;
        if (kind == TR_CLIP_OP_AI_COPY) {
            p->pending_ai_fix.copy_done = true;
            p->pending_ai_fix.copy_ok = ok;
        } else {
            p->pending_ai_fix.term_done = true;
            p->pending_ai_fix.term_ok = ok;
        }
        panel_finalize_ai_fix(p);
        return;
    }
    if (!ok) {
        tr_panel_show_toast(p, "Clipboard copy failed", 2200);
        return;
    }
    if (kind == TR_CLIP_OP_SHARE_URL) {
        p->state.copied_until_ms = now + 1600;
        p->dirty = true;
    } else if (kind == TR_CLIP_OP_DIRECT_URL) {
        p->state.direct_copied_until_ms = now + 1600;
        p->dirty = true;
    } else if (kind == TR_CLIP_OP_PEER_URL) {
        if (peer_id && peer_id[0]) {
            for (size_t i = 0; i < p->state.peer_count; ++i) {
                if (strcmp(p->state.peers[i].id, peer_id) == 0) {
                    p->state.peers[i].copied_until_ms = now + 1600;
                    p->dirty = true;
                    break;
                }
            }
        }
    }
}

void tr_panel_poll_pending_clips(tr_wl_panel_t *p, int64_t now, bool *any_pending) {
    for (int i = 0; i < 4; ++i) {
        pid_t pid = p->pending_clips[i].pid;
        if (pid <= 0) continue;

        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == 0) {
            if (now >= p->pending_clips[i].deadline_ms) {
                (void)kill(pid, SIGKILL);
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                int kind = p->pending_clips[i].kind;
                uint32_t gen = p->pending_clips[i].gen;
                char peer_id[128];
                snprintf(peer_id, sizeof(peer_id), "%s", p->pending_clips[i].peer_id);
                p->pending_clips[i].pid = -1;
                p->pending_clips[i].kind = TR_CLIP_OP_NONE;
                p->pending_clips[i].peer_id[0] = '\0';
                panel_apply_clip_result(p, kind, gen, peer_id, false, now);
            } else if (any_pending) {
                *any_pending = true;
            }
            continue;
        }
        if (r < 0 && errno == EINTR) {
            if (any_pending) *any_pending = true;
            continue;
        }

        bool ok = (r == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
        int kind = p->pending_clips[i].kind;
        uint32_t gen = p->pending_clips[i].gen;
        char peer_id[128];
        snprintf(peer_id, sizeof(peer_id), "%s", p->pending_clips[i].peer_id);
        p->pending_clips[i].pid = -1;
        p->pending_clips[i].kind = TR_CLIP_OP_NONE;
        p->pending_clips[i].peer_id[0] = '\0';
        panel_apply_clip_result(p, kind, gen, peer_id, ok, now);
    }
}

void tr_panel_cleanup_pending_clips(tr_wl_panel_t *p) {
    for (int i = 0; i < 4; ++i) {
        pid_t pid = p->pending_clips[i].pid;
        if (pid <= 0) continue;
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == 0) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        }
        p->pending_clips[i].pid = -1;
        p->pending_clips[i].kind = TR_CLIP_OP_NONE;
    }
}

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool detect_hyprland(void) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig && sig[0] != '\0') return true;

    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (desktop && str_contains_ci(desktop, "hyprland")) return true;

    char hypr_dir[PATH_MAX];
    const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
    int n = (xdg_rt && xdg_rt[0] != '\0')
                ? snprintf(hypr_dir, sizeof(hypr_dir), "%s/hypr", xdg_rt)
                : snprintf(hypr_dir, sizeof(hypr_dir), "/run/user/%u/hypr", (unsigned)geteuid());
    if (n <= 0 || (size_t)n >= sizeof(hypr_dir)) return false;

    DIR *d = opendir(hypr_dir);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        char sock[PATH_MAX];
        int sn = snprintf(sock, sizeof(sock), "%s/%s/.socket.sock", hypr_dir, ent->d_name);
        if (sn > 0 && (size_t)sn < sizeof(sock) && access(sock, F_OK) == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void action_ai_fix(tr_wl_panel_t *p) {
    const char *platform_label = p->theme.detected ? "Linux/Omarchy"
                               : detect_hyprland() ? "Linux/Hyprland"
                                                   : "Linux/Wayland";
    const char *ts_status = p->state.network_error[0] ? p->state.network_error
                          : p->state.url[0]           ? p->state.url
                                                      : "not connected";
    char prompt[1024];
    snprintf(prompt, sizeof(prompt),
             "Help me troubleshoot TailRemote on %s (host: %s). "
             "Status: Tailscale=%s; tailremote host=%s%s%s. "
             "Please help get Tailscale (tailscale up / serve), hardware video encoding "
             "(NVENC / VA-API), and Hyprland screen capture working cleanly.",
             platform_label,
             p->state.hostname[0] ? p->state.hostname : "linux-host",
             ts_status,
             p->state.host_running ? "reachable" : "not reachable",
             p->state.direct_error[0] ? "; directError=" : "",
             p->state.direct_error[0] ? p->state.direct_error : "");

    char cli[32] = { 0 };
    pid_t copy_pid = -1;
    pid_t helper_pid = -1;
    (void)tr_omarchy_launch_ai_fix_async(prompt, cli, sizeof(cli), &copy_pid, &helper_pid);
    if (copy_pid <= 0 && helper_pid <= 0) {
        tr_panel_show_toast(p, "Install wl-clipboard to copy", 2400);
        return;
    }

    uint32_t gen = p->pending_ai_fix.gen + 1;
    p->pending_ai_fix.active = true;
    p->pending_ai_fix.gen = gen;
    p->pending_ai_fix.copy_done = (copy_pid <= 0);
    p->pending_ai_fix.copy_ok = false;
    p->pending_ai_fix.term_done = (helper_pid <= 0);
    p->pending_ai_fix.term_ok = false;
    snprintf(p->pending_ai_fix.cli, sizeof(p->pending_ai_fix.cli), "%s", cli);

    if (copy_pid > 0) {
        panel_track_clip_copy(p, copy_pid, TR_CLIP_OP_AI_COPY, gen, NULL);
    }
    if (helper_pid > 0) {
        panel_track_clip_copy(p, helper_pid, TR_CLIP_OP_AI_TERM, gen, NULL);
    }
}

void tr_panel_action_copy_url(tr_wl_panel_t *p) {
    if (!p->state.url[0]) {
        tr_panel_show_toast(p, "No Share URL available", 1800);
        return;
    }
    pid_t pid = tr_omarchy_copy_text_spawn(p->state.url);
    if (pid > 0) {
        panel_track_clip_copy(p, pid, TR_CLIP_OP_SHARE_URL, 0, NULL);
    } else {
        tr_panel_show_toast(p, "Install wl-clipboard to copy", 2200);
    }
}

void tr_panel_action_copy_direct_url(tr_wl_panel_t *p) {
    if (!p->state.direct_url[0]) {
        tr_panel_show_toast(p, "No Direct Network URL available", 1800);
        return;
    }
    pid_t pid = tr_omarchy_copy_text_spawn(p->state.direct_url);
    if (pid > 0) {
        panel_track_clip_copy(p, pid, TR_CLIP_OP_DIRECT_URL, 0, NULL);
    } else {
        tr_panel_show_toast(p, "Install wl-clipboard to copy", 2200);
    }
}

void tr_panel_relayout(tr_wl_panel_t *p) {
    tr_panel_compute_layout(p->width, p->height, &p->state, &p->layout);
    double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
    if (p->scroll_y > max_sc) p->scroll_y = max_sc;
    p->dirty = true;
}

static void action_toggle_direct(tr_wl_panel_t *p) {
    if (!p->state.host_running || p->state.host_port == 0) {
        tr_panel_show_toast(p, "Start TailRemote host to enable Direct Network", 2200);
        return;
    }
    p->state.port_editing = false;
    bool next = !p->state.direct_enabled;
    const char *payload = next ? "{\"enabled\":true}" : "{\"enabled\":false}";
    char err[128] = {0};
    if (!tr_panel_post_local_direct(p->state.host_port, payload, &p->state, err, sizeof(err))) {
        tr_panel_show_toast(p, err[0] ? err : "Failed to update Direct Network listener", 2200);
        return;
    }
    if (p->state.direct_enabled && p->state.direct_addr_count == 0) {
        p->state.direct_addr_count = tr_tailscale_local_ipv4s(p->state.direct_addrs, 8);
    }
    tr_panel_update_direct_url_and_qr(&p->state);
    tr_panel_relayout(p);
}

static void action_start_port_edit(tr_wl_panel_t *p) {
    p->state.port_editing = true;
    p->state.port_err = false;
    snprintf(p->state.port_buf, sizeof(p->state.port_buf), "%u",
             (unsigned)(p->state.direct_port ? p->state.direct_port : TR_DIRECT_DEFAULT_PORT));
    p->dirty = true;
}

void tr_panel_action_commit_port_edit(tr_wl_panel_t *p) {
    if (!p->state.port_editing) return;
    char *end = NULL;
    long val = strtol(p->state.port_buf, &end, 10);
    if (!p->state.port_buf[0] || !end || *end != '\0' ||
        !tr_settings_is_valid_direct_port((int)val, p->state.host_port)) {
        p->state.port_err = true;
        tr_panel_show_toast(p, "Port must be 1024-65535 (not 7443/17581)", 2400);
        return;
    }
    uint16_t cur = p->state.direct_port ? p->state.direct_port : TR_DIRECT_DEFAULT_PORT;
    if ((uint16_t)val == cur) {
        p->state.port_editing = false;
        p->state.port_err = false;
        p->dirty = true;
        return;
    }
    if (p->cfg.fuzz_steps > 0) {
        p->state.direct_port = (uint16_t)val;
        p->state.port_editing = false;
        p->state.port_err = false;
        tr_panel_update_direct_url_and_qr(&p->state);
        p->dirty = true;
        return;
    }
    if (!p->state.host_running || p->state.host_port == 0) {
        tr_panel_show_toast(p, "TailRemote host is not running", 2000);
        return;
    }
    char payload[48];
    snprintf(payload, sizeof(payload), "{\"port\":%ld}", val);
    char err[128] = {0};
    if (!tr_panel_post_local_direct(p->state.host_port, payload, &p->state, err, sizeof(err))) {
        p->state.port_err = true;
        tr_panel_show_toast(p, err[0] ? err : "Failed to update Direct Network port", 2400);
        return;
    }
    p->state.port_editing = false;
    p->state.port_err = false;
    tr_panel_update_direct_url_and_qr(&p->state);
    tr_panel_show_toast(p, "Direct Network port updated", 1800);
}

static void action_cycle_direct_addr(tr_wl_panel_t *p) {
    if (p->state.direct_addr_count <= 1) return;
    p->state.direct_addr_index = (p->state.direct_addr_index + 1) % p->state.direct_addr_count;
    tr_panel_update_direct_url_and_qr(&p->state);
    p->dirty = true;
}

static void action_rotate_direct_token(tr_wl_panel_t *p) {
    if (!p->state.host_running || p->state.host_port == 0) {
        tr_panel_show_toast(p, "TailRemote host is not running", 2000);
        return;
    }
    char err[128] = {0};
    if (!tr_panel_post_local_direct(p->state.host_port, "{\"rotate\":true}", &p->state, err, sizeof(err))) {
        tr_panel_show_toast(p, err[0] ? err : "Failed to rotate Direct Network token", 2000);
        return;
    }
    tr_panel_update_direct_url_and_qr(&p->state);
    tr_panel_show_toast(p, "Direct Network token rotated", 1600);
}

static void action_toggle_launch_at_login(tr_wl_panel_t *p) {
    bool next = !p->state.launch_at_login;
    if (tr_panel_autostart_set_enabled(next)) {
        p->state.launch_at_login = next;
        p->dirty = true;
    } else {
        tr_panel_show_toast(p, "Could not update autostart entry", 2000);
    }
}

static void action_peer_copy_url(tr_wl_panel_t *p, int idx) {
    if (idx < 0 || (size_t)idx >= p->state.peer_count) return;
    tr_panel_peer_t *peer = &p->state.peers[idx];
    if (!peer->url[0]) return;
    pid_t pid = tr_omarchy_copy_text_spawn(peer->url);
    if (pid > 0) {
        panel_track_clip_copy(p, pid, TR_CLIP_OP_PEER_URL, 0, peer->id);
    } else {
        tr_panel_show_toast(p, "Install wl-clipboard to copy", 2200);
    }
}

typedef struct {
    tr_wl_panel_t *panel;
    bool host_running;
    uint16_t host_port;
    char hostname[128];
    char peer_id[128];
    char peer_dns[256];
    char peer_query[256];
    tr_lan_iface_t wol_lans[TR_WOL_MAX_PEER_LANS];
    size_t wol_lan_count;
    tr_wol_online_peer_t online_peers[TR_TS_MAX_PEERS];
    size_t online_peer_count;
} tr_wake_job_t;

static void *wake_worker_main(void *arg) {
    tr_wake_job_t *job = (tr_wake_job_t *)arg;
    tr_wl_panel_t *p = job->panel;

    char feedback[96] = {0};
    bool is_err = false;

    if (job->host_running && job->host_port != 0 && job->peer_query[0]) {
        tr_jb_t jb;
        tr_jb_init(&jb, 128);
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "peer", job->peer_query);
        tr_jb_obj_end(&jb);
        size_t plen = 0;
        char *payload = tr_jb_take(&jb, &plen);

        char resp_buf[4096];
        const char *rbody = NULL;
        size_t rlen = 0;
        int rstatus = 0;
        bool ok = payload && tr_panel_local_http_request(job->host_port, "POST", "/api/wake",
                                                         payload, TR_WOL_WAKE_DEADLINE_MS + 3000,
                                                         resp_buf, sizeof(resp_buf),
                                                         &rbody, &rlen, &rstatus);
        free(payload);

        tr_jv_t *root = (ok && rbody && rlen > 0) ? tr_json_parse(rbody, rlen) : NULL;
        if (ok && rstatus == 200 && tr_jv_is_obj(root)) {
            bool relayed = tr_jv_bool(tr_jv_get(root, "relayed"), false);
            const char *via = tr_jv_str(tr_jv_get(root, "via"), "");
            if (relayed && via[0]) {
                snprintf(feedback, sizeof(feedback), "Wake sent via %s", via);
            } else {
                snprintf(feedback, sizeof(feedback), "Wake signal sent");
            }
            is_err = false;
        } else {
            const char *e = tr_jv_is_obj(root) ? tr_jv_str(tr_jv_get(root, "error"), NULL) : NULL;
            snprintf(feedback, sizeof(feedback), "%s", (e && e[0]) ? e : "Wake failed");
            is_err = true;
        }
        tr_json_free(root);
    } else {
        tr_wol_wake_result_t wr;
        tr_wol_wake_interfaces(job->wol_lans, job->wol_lan_count, NULL,
                               job->online_peers, job->online_peer_count, job->hostname,
                               NULL, 0, NULL, NULL, NULL, &wr);
        if (wr.ok) {
            if (wr.relayed && wr.via[0]) {
                snprintf(feedback, sizeof(feedback), "Wake sent via %s", wr.via);
            } else {
                snprintf(feedback, sizeof(feedback), "Wake signal sent");
            }
            is_err = false;
        } else {
            snprintf(feedback, sizeof(feedback), "%s", wr.error[0] ? wr.error : "Wake failed");
            is_err = true;
        }
    }

    if (p->wake_mu_init) pthread_mutex_lock(&p->wake_mu);
    snprintf(p->wake_peer_id, sizeof(p->wake_peer_id), "%s", job->peer_id);
    snprintf(p->wake_peer_dns, sizeof(p->wake_peer_dns), "%s", job->peer_dns);
    snprintf(p->wake_feedback, sizeof(p->wake_feedback), "%s", feedback);
    p->wake_is_err = is_err;
    p->wake_done = true;
    if (p->wake_mu_init) pthread_mutex_unlock(&p->wake_mu);

    if (p->wake_evfd >= 0) {
        uint64_t one = 1;
        ssize_t wr = write(p->wake_evfd, &one, sizeof(one));
        (void)wr;
    }

    free(job);
    return NULL;
}

void tr_panel_poll_wake_result(tr_wl_panel_t *p, int64_t now) {
    if (!p || !p->wake_thread_active) return;

    bool done = false;
    char pid[128] = {0};
    char pdns[256] = {0};
    char fb[96] = {0};
    bool is_err = false;

    if (p->wake_mu_init) pthread_mutex_lock(&p->wake_mu);
    if (p->wake_done) {
        done = true;
        snprintf(pid, sizeof(pid), "%s", p->wake_peer_id);
        snprintf(pdns, sizeof(pdns), "%s", p->wake_peer_dns);
        snprintf(fb, sizeof(fb), "%s", p->wake_feedback);
        is_err = p->wake_is_err;
        p->wake_done = false;
    }
    if (p->wake_mu_init) pthread_mutex_unlock(&p->wake_mu);

    if (!done) return;

    pthread_join(p->wake_thread, NULL);
    p->wake_thread_active = false;

    bool matched = false;
    for (size_t i = 0; i < p->state.peer_count; ++i) {
        tr_panel_peer_t *peer = &p->state.peers[i];
        if ((pid[0] && peer->id[0] && strcmp(peer->id, pid) == 0) ||
            (pdns[0] && peer->dns[0] && strcmp(peer->dns, pdns) == 0)) {
            peer->waking_until_ms = 0;
            snprintf(peer->wake_feedback, sizeof(peer->wake_feedback), "%s",
                     fb[0] ? fb : "Wake signal sent");
            peer->wake_feedback_is_err = is_err;
            peer->wake_feedback_until_ms = now + 4000;
            matched = true;
            break;
        }
    }
    if (!matched && fb[0]) {
        tr_panel_show_toast(p, fb, 2400);
    }
    p->dirty = true;
}

void tr_panel_cleanup_wake(tr_wl_panel_t *p) {
    if (!p) return;
    if (p->wake_thread_active) {
        pthread_join(p->wake_thread, NULL);
        p->wake_thread_active = false;
        p->wake_done = false;
    }
    if (p->wake_mu_init) {
        pthread_mutex_destroy(&p->wake_mu);
        p->wake_mu_init = false;
    }
    if (p->wake_evfd >= 0) {
        close(p->wake_evfd);
        p->wake_evfd = -1;
    }
}

static void action_peer_click(tr_wl_panel_t *p, int idx) {
    if (idx < 0 || (size_t)idx >= p->state.peer_count) return;
    tr_panel_peer_t *peer = &p->state.peers[idx];
    int64_t now = tr_panel_monotonic_ms();
    if (peer->online && peer->url[0]) {
        if (now < peer->connecting_until_ms) return;
        peer->connecting_until_ms = now + 2200;
        launch_peer_url(peer->url);
        p->dirty = true;
    } else if (!peer->online && peer->can_wake) {
        if (now < peer->waking_until_ms || p->wake_thread_active) return;
        peer->wake_feedback[0] = '\0';
        peer->wake_feedback_until_ms = 0;
        if (p->cfg.fuzz_steps > 0) {
            snprintf(peer->pending_wake_feedback, sizeof(peer->pending_wake_feedback), "Wake signal sent");
            peer->pending_wake_is_err = false;
            peer->waking_until_ms = now + 1100;
            p->dirty = true;
            return;
        }
        tr_wake_job_t *job = (tr_wake_job_t *)calloc(1, sizeof(*job));
        if (!job) {
            tr_panel_show_toast(p, "Out of memory", 2000);
            return;
        }
        job->panel = p;
        job->host_running = p->state.host_running;
        job->host_port = p->state.host_port;
        snprintf(job->hostname, sizeof(job->hostname), "%s", p->state.hostname);
        snprintf(job->peer_id, sizeof(job->peer_id), "%s", peer->id);
        snprintf(job->peer_dns, sizeof(job->peer_dns), "%s", peer->dns);
        const char *q = peer->id[0] ? peer->id : (peer->dns[0] ? peer->dns : peer->hostname);
        snprintf(job->peer_query, sizeof(job->peer_query), "%s", q);
        job->wol_lan_count = peer->wol_lan_count <= TR_WOL_MAX_PEER_LANS
                                 ? peer->wol_lan_count
                                 : TR_WOL_MAX_PEER_LANS;
        if (job->wol_lan_count > 0) {
            memcpy(job->wol_lans, peer->wol_lans, job->wol_lan_count * sizeof(peer->wol_lans[0]));
        }
        for (size_t oi = 0; oi < p->state.peer_count && job->online_peer_count < TR_TS_MAX_PEERS; ++oi) {
            const tr_panel_peer_t *op = &p->state.peers[oi];
            if (!op->online || !op->dns[0] || op->wol_lan_count == 0) continue;
            tr_wol_online_peer_t *dst = &job->online_peers[job->online_peer_count++];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->id, sizeof(dst->id), "%s", op->id);
            snprintf(dst->name, sizeof(dst->name), "%s", op->hostname);
            snprintf(dst->dns, sizeof(dst->dns), "%s", op->dns);
            dst->lan_count = op->wol_lan_count;
            memcpy(dst->lans, op->wol_lans, op->wol_lan_count * sizeof(op->wol_lans[0]));
            dst->available = true;
        }
        p->wake_done = false;
        if (pthread_create(&p->wake_thread, NULL, wake_worker_main, job) == 0) {
            p->wake_thread_active = true;
            peer->pending_wake_feedback[0] = '\0';
            peer->waking_until_ms = now + 20000;
            p->dirty = true;
        } else {
            free(job);
            tr_panel_show_toast(p, "Failed to start Wake-on-LAN worker", 2000);
        }
    }
}

void tr_panel_handle_click(tr_wl_panel_t *p, tr_hit_t hit) {
    if (p->state.port_editing && hit.kind != TR_HIT_DIRECT_PORT) {
        p->state.port_editing = false;
        p->state.port_err = false;
        p->dirty = true;
    }
    switch (hit.kind) {
    case TR_HIT_CLOSE_BTN:
        p->running = false;
        break;
    case TR_HIT_TAB_TAILSCALE:
        if (p->state.share_tab != TR_TAB_TAILSCALE) {
            p->state.share_tab = TR_TAB_TAILSCALE;
            if (p->cfg.fuzz_steps == 0) (void)tr_settings_save_share_tab_is_direct(false);
            tr_panel_relayout(p);
        }
        break;
    case TR_HIT_TAB_DIRECT:
        if (p->state.share_tab != TR_TAB_DIRECT) {
            p->state.share_tab = TR_TAB_DIRECT;
            if (p->cfg.fuzz_steps == 0) (void)tr_settings_save_share_tab_is_direct(true);
            tr_panel_relayout(p);
        }
        break;
    case TR_HIT_COPY_BTN:
    case TR_HIT_QR_BADGE:
        tr_panel_action_copy_url(p);
        break;
    case TR_HIT_AI_FIX:
        action_ai_fix(p);
        break;
    case TR_HIT_DIRECT_TOGGLE:
        action_toggle_direct(p);
        break;
    case TR_HIT_DIRECT_PORT:
        action_start_port_edit(p);
        break;
    case TR_HIT_DIRECT_ADDR:
        action_cycle_direct_addr(p);
        break;
    case TR_HIT_DIRECT_COPY:
    case TR_HIT_DIRECT_QR:
        tr_panel_action_copy_direct_url(p);
        break;
    case TR_HIT_DIRECT_ROTATE:
        action_rotate_direct_token(p);
        break;
    case TR_HIT_FOOTER_VERSION: {
        char msg[96];
        snprintf(msg, sizeof(msg), "TailRemote v%s — Up to date",
                 p->state.version[0] ? p->state.version : TAILREMOTE_VERSION);
        tr_panel_show_toast(p, msg, 1800);
        break;
    }
    case TR_HIT_LAUNCH_LOGIN:
        action_toggle_launch_at_login(p);
        break;
    case TR_HIT_PEER_NAME:
        action_peer_copy_url(p, hit.peer_index);
        break;
    case TR_HIT_PEER_ACTION:
    case TR_HIT_PEER_ROW:
        action_peer_click(p, hit.peer_index);
        break;
    default:
        break;
    }
}
