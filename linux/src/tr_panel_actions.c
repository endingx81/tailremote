#include "tr_panel_internal.h"
#include "tr_json.h"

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

static void action_ai_fix(tr_wl_panel_t *p) {
    const char *ts_status = p->state.network_error[0] ? p->state.network_error
                          : p->state.url[0]           ? p->state.url
                                                      : "not connected";
    char prompt[1024];
    snprintf(prompt, sizeof(prompt),
             "Help me troubleshoot TailRemote on Linux/Omarchy (host: %s). "
             "Status: Tailscale=%s; tailremote host=%s%s%s. "
             "Please help get Tailscale (tailscale up / serve), hardware video encoding "
             "(NVENC / VA-API), and Hyprland screen capture working cleanly.",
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

static void action_toggle_direct(tr_wl_panel_t *p) {
    if (!p->state.host_running || p->state.host_port == 0) {
        tr_panel_show_toast(p, "Start TailRemote host to enable Direct Network", 2200);
        return;
    }
    bool next = !p->state.direct_enabled;
    const char *payload = next ? "{\"enabled\":true}" : "{\"enabled\":false}";
    if (!tr_panel_post_local_direct(p->state.host_port, payload, &p->state)) {
        tr_panel_show_toast(p, "Failed to update Direct Network listener", 2200);
        return;
    }
    if (p->state.direct_enabled && p->state.direct_addr_count == 0) {
        p->state.direct_addr_count = tr_tailscale_local_ipv4s(p->state.direct_addrs, 8);
    }
    tr_panel_update_direct_url_and_qr(&p->state);
    tr_panel_compute_layout(p->width, p->height, &p->state, &p->layout);
    double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
    if (p->scroll_y > max_sc) p->scroll_y = max_sc;
    p->dirty = true;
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
    if (!tr_panel_post_local_direct(p->state.host_port, "{\"rotate\":true}", &p->state)) {
        tr_panel_show_toast(p, "Failed to rotate Direct Network token", 2000);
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
        if (now < peer->waking_until_ms) return;
        peer->wake_feedback[0] = '\0';
        peer->wake_feedback_until_ms = 0;
        if (p->cfg.fuzz_steps > 0) {
            snprintf(peer->pending_wake_feedback, sizeof(peer->pending_wake_feedback), "Wake signal sent");
            peer->pending_wake_is_err = false;
            peer->waking_until_ms = now + 1100;
        } else {
            tr_lan_iface_t lans[16];
            size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
            char last_err[128] = { 0 };
            size_t sent_ok = 0;
            for (size_t li = 0; li < peer->wol_lan_count && li < TR_PEER_MAX_WOL_LANS; ++li) {
                if (!peer->wol_lans[li].mac[0]) continue;
                const char *bcast = peer->wol_lans[li].broadcast[0]
                    ? peer->wol_lans[li].broadcast
                    : "255.255.255.255";
                char err[128] = { 0 };
                int http_st = 0;
                if (tr_wol_send_magic_packet(peer->wol_lans[li].mac, bcast, lans, lan_n,
                                             err, sizeof(err), &http_st) == 0) {
                    sent_ok++;
                } else if (err[0]) {
                    snprintf(last_err, sizeof(last_err), "%s", err);
                }
            }
            if (sent_ok > 0) {
                snprintf(peer->pending_wake_feedback, sizeof(peer->pending_wake_feedback), "Wake signal sent");
                peer->pending_wake_is_err = false;
            } else {
                snprintf(peer->pending_wake_feedback, sizeof(peer->pending_wake_feedback), "%s",
                         last_err[0] ? last_err : "Wake failed");
                peer->pending_wake_is_err = true;
            }
            peer->waking_until_ms = now + 600;
        }
        p->dirty = true;
    }
}

void tr_panel_handle_click(tr_wl_panel_t *p, tr_hit_t hit) {
    switch (hit.kind) {
    case TR_HIT_CLOSE_BTN:
        p->running = false;
        break;
    case TR_HIT_TAB_TAILSCALE:
        if (p->state.share_tab != TR_TAB_TAILSCALE) {
            p->state.share_tab = TR_TAB_TAILSCALE;
            tr_panel_compute_layout(p->width, p->height, &p->state, &p->layout);
            double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
            if (p->scroll_y > max_sc) p->scroll_y = max_sc;
            p->dirty = true;
        }
        break;
    case TR_HIT_TAB_DIRECT:
        if (p->state.share_tab != TR_TAB_DIRECT) {
            p->state.share_tab = TR_TAB_DIRECT;
            tr_panel_compute_layout(p->width, p->height, &p->state, &p->layout);
            double max_sc = tr_panel_max_peers_scroll(&p->layout, p->state.peer_count);
            if (p->scroll_y > max_sc) p->scroll_y = max_sc;
            p->dirty = true;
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
