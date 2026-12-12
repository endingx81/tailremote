#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_capture_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int run_hyprctl(char *const argv[], char **out_buf, size_t *out_len) {
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execvp("hyprctl", argv);
        _exit(127);
    }

    close(pipefd[1]);

    size_t cap = 4096;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(pipefd[0]);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return -1;
    }

    for (;;) {
        if (len + 1024 >= cap) {
            if (cap >= 1024 * 1024) {
                break;
            }
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                close(pipefd[0]);
                int st = 0;
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
                return -1;
            }
            buf = nb;
        }
        ssize_t n = read(pipefd[0], buf + len, cap - len - 1);
        if (n > 0) {
            len += (size_t)n;
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(pipefd[0]);
    buf[len] = '\0';

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    if (out_buf) {
        *out_buf = buf;
    } else {
        free(buf);
    }
    if (out_len) {
        *out_len = len;
    }

    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static const char *skip_ws(const char *p) {
    while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

static const char *parse_json_string(const char *p, char *dst, size_t cap) {
    if (*p != '"') {
        return NULL;
    }
    p++;
    size_t pos = 0;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p) {
            char esc = *p++;
            switch (esc) {
                case '"':  c = '"'; break;
                case '\\': c = '\\'; break;
                case '/':  c = '/'; break;
                case 'n':  c = '\n'; break;
                case 'r':  c = '\r'; break;
                case 't':  c = '\t'; break;
                default:   c = esc; break;
            }
        }
        if (dst && cap > 0 && pos + 1 < cap) {
            dst[pos++] = c;
        }
    }
    if (dst && cap > 0) {
        dst[pos] = '\0';
    }
    return (*p == '"') ? (p + 1) : NULL;
}

static const char *skip_json_value(const char *p) {
    p = skip_ws(p);
    if (*p == '"') {
        return parse_json_string(p, NULL, 0);
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close_ch = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = parse_json_string(p, NULL, 0);
                if (!p) {
                    return NULL;
                }
                continue;
            }
            if (*p == open) {
                depth++;
            } else if (*p == close_ch) {
                depth--;
            }
            p++;
        }
        return (depth == 0) ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

int tr_capture_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return -1;
    }

    char *argv[] = {"hyprctl", "-j", "monitors", NULL};
    char *json = NULL;
    size_t json_len = 0;
    if (run_hyprctl(argv, &json, &json_len) != 0 || !json) {
        free(json);
        return -1;
    }

    int count = 0;
    bool any_primary = false;
    const char *p = skip_ws(json);
    if (*p != '[') {
        free(json);
        return -1;
    }
    p++;

    while (*p && count < max_out) {
        p = skip_ws(p);
        if (*p == ']') {
            break;
        }
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p != '{') {
            break;
        }
        p++;

        tr_display_t disp;
        memset(&disp, 0, sizeof(disp));
        disp.scale = 1.0f;
        char mon_name[64] = {0};
        char mon_desc[128] = {0};
        bool disabled = false;

        while (*p) {
            p = skip_ws(p);
            if (*p == '}') {
                p++;
                break;
            }
            if (*p == ',') {
                p++;
                continue;
            }

            char key[64] = {0};
            p = parse_json_string(p, key, sizeof(key));
            if (!p) {
                break;
            }
            p = skip_ws(p);
            if (*p != ':') {
                break;
            }
            p = skip_ws(p + 1);

            if (strcmp(key, "name") == 0 && *p == '"') {
                p = parse_json_string(p, mon_name, sizeof(mon_name));
            } else if (strcmp(key, "description") == 0 && *p == '"') {
                p = parse_json_string(p, mon_desc, sizeof(mon_desc));
            } else if (strcmp(key, "x") == 0) {
                char *end = NULL;
                disp.x = (int32_t)strtol(p, &end, 10);
                p = end;
            } else if (strcmp(key, "y") == 0) {
                char *end = NULL;
                disp.y = (int32_t)strtol(p, &end, 10);
                p = end;
            } else if (strcmp(key, "width") == 0) {
                char *end = NULL;
                disp.width = (int32_t)strtol(p, &end, 10);
                p = end;
            } else if (strcmp(key, "height") == 0) {
                char *end = NULL;
                disp.height = (int32_t)strtol(p, &end, 10);
                p = end;
            } else if (strcmp(key, "refreshRate") == 0) {
                char *end = NULL;
                double hz = strtod(p, &end);
                disp.refresh_hz = (int32_t)lround(hz);
                p = end;
            } else if (strcmp(key, "scale") == 0) {
                char *end = NULL;
                disp.scale = (float)strtod(p, &end);
                p = end;
            } else if (strcmp(key, "focused") == 0) {
                if (strncmp(p, "true", 4) == 0) {
                    disp.primary = true;
                    p += 4;
                } else if (strncmp(p, "false", 5) == 0) {
                    disp.primary = false;
                    p += 5;
                } else {
                    p = skip_json_value(p);
                }
            } else if (strcmp(key, "disabled") == 0) {
                if (strncmp(p, "true", 4) == 0) {
                    disabled = true;
                    p += 4;
                } else if (strncmp(p, "false", 5) == 0) {
                    disabled = false;
                    p += 5;
                } else {
                    p = skip_json_value(p);
                }
            } else {
                p = skip_json_value(p);
            }

            if (!p) {
                break;
            }
        }

        if (!disabled && mon_name[0] != '\0' && disp.width > 0 && disp.height > 0) {
            snprintf(disp.id, sizeof(disp.id), "%s", mon_name);
            snprintf(disp.name, sizeof(disp.name), "%s",
                     mon_desc[0] ? mon_desc : mon_name);
            disp.headless = (strcmp(mon_name, "TAILREMOTE") == 0);
            if (disp.primary) {
                any_primary = true;
            }
            out[count++] = disp;
        }
    }

    if (count > 0 && !any_primary) {
        out[0].primary = true;
    }

    free(json);
    return count;
}

int tr_capture_ensure_headless(int width, int height, int fps, float scale,
                               char *out_name, size_t out_cap) {
    if (width <= 0)  width = 1920;
    if (height <= 0) height = 1080;
    if (fps <= 0)    fps = 60;
    if (scale <= 0.0f) scale = 1.0f;

    const char *mon_name = "TAILREMOTE";
    tr_display_t list[TR_MAX_OUTPUTS];
    int n = tr_capture_list_displays(list, TR_MAX_OUTPUTS);
    bool exists = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i].id, mon_name) == 0) {
            exists = true;
            break;
        }
    }

    if (!exists) {
        char *create_argv[] = {"hyprctl", "output", "create", "headless", "TAILREMOTE", NULL};
        if (run_hyprctl(create_argv, NULL, NULL) != 0) {
            fprintf(stderr, "[capture] hyprctl output create headless TAILREMOTE failed\n");
            return -1;
        }
    }

    char rule[128];
    snprintf(rule, sizeof(rule), "%s,%dx%d@%d,auto,%.2f",
             mon_name, width, height, fps, (double)scale);
    char *mode_argv[] = {"hyprctl", "keyword", "monitor", rule, NULL};
    char *mode_out = NULL;
    size_t mode_out_len = 0;
    int mode_rc = run_hyprctl(mode_argv, &mode_out, &mode_out_len);
    bool need_lua = (mode_rc != 0) ||
                    (mode_out && strstr(mode_out, "unknown request") != NULL);
    free(mode_out);

    if (need_lua) {
        char lua_expr[256];
        snprintf(lua_expr, sizeof(lua_expr),
                 "hl.monitor({output = \"%s\", mode = \"%dx%d@%d\", position = \"auto\", scale = %.2f})",
                 mon_name, width, height, fps, (double)scale);
        char *eval_argv[] = {"hyprctl", "eval", lua_expr, NULL};
        if (run_hyprctl(eval_argv, NULL, NULL) != 0) {
            fprintf(stderr, "[capture] hyprctl eval '%s' failed\n", lua_expr);
            return -1;
        }
    }

    /* Wait up to 1s for Hyprland to publish the headless output with the requested mode */
    for (int attempt = 0; attempt < 20; attempt++) {
        n = tr_capture_list_displays(list, TR_MAX_OUTPUTS);
        for (int i = 0; i < n; i++) {
            float ds = list[i].scale - scale;
            if (strcmp(list[i].id, mon_name) == 0 &&
                list[i].width == width && list[i].height == height &&
                ds > -0.05f && ds < 0.05f) {
                if (out_name && out_cap > 0) {
                    snprintf(out_name, out_cap, "%s", mon_name);
                }
                return 0;
            }
        }
        usleep(50000);
    }

    fprintf(stderr, "[capture] timed out waiting for %s %dx%d@%.2f\n",
            mon_name, width, height, (double)scale);
    return -1;
}

int tr_capture_remove_headless(const char *name) {
    const char *target = (name && name[0]) ? name : "TAILREMOTE";
    char target_copy[64];
    snprintf(target_copy, sizeof(target_copy), "%s", target);
    char *argv[] = {"hyprctl", "output", "remove", target_copy, NULL};
    return run_hyprctl(argv, NULL, NULL);
}

static bool json_has_dpms_off(const char *json) {
    const char *p = json;
    while ((p = strstr(p, "\"dpmsStatus\"")) != NULL) {
        p += 12;
        p = skip_ws(p);
        if (*p != ':') {
            continue;
        }
        p = skip_ws(p + 1);
        if (strncmp(p, "false", 5) == 0 && !isalnum((unsigned char)p[5]) && p[5] != '_') {
            return true;
        }
        if (*p == '0' && !isdigit((unsigned char)p[1])) {
            return true;
        }
    }
    return false;
}

void tr_capture_wake_dpms(void) {
    char *argv_mon[] = {"hyprctl", "-j", "monitors", NULL};
    char *json = NULL;
    if (run_hyprctl(argv_mon, &json, NULL) == 0 && json) {
        bool any_off = json_has_dpms_off(json);
        free(json);
        if (!any_off) {
            return;
        }
    } else {
        free(json);
    }

    char *argv_lua[] = {"hyprctl", "dispatch", "hl.dsp.dpms(\"on\")", NULL};
    if (run_hyprctl(argv_lua, NULL, NULL) == 0) {
        return;
    }
    char *argv_legacy[] = {"hyprctl", "dispatch", "dpms", "on", NULL};
    (void)run_hyprctl(argv_legacy, NULL, NULL);
}

static pthread_mutex_t g_cursor_hide_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_cursor_hide_refs = 0;

static void hypr_set_cursor_invisible(bool invisible) {
    char *kw_argv[] = {"hyprctl", "keyword", "cursor:invisible",
                       invisible ? "true" : "false", NULL};
    char *kw_out = NULL;
    size_t kw_out_len = 0;
    int kw_rc = run_hyprctl(kw_argv, &kw_out, &kw_out_len);
    bool need_lua = (kw_rc != 0) ||
                    (kw_out && strstr(kw_out, "unknown request") != NULL);
    free(kw_out);

    if (need_lua) {
        char *eval_argv[] = {
            "hyprctl", "eval",
            invisible ? "hl.config({cursor = {invisible = true}})"
                      : "hl.config({cursor = {invisible = false}})",
            NULL
        };
        (void)run_hyprctl(eval_argv, NULL, NULL);
    }
}

static void tr_hypr_headless_cursor_hide_acquire_locked(tr_capture_t *cap) {
    if (!cap->cursor_hidden_acquired) {
        cap->cursor_hidden_acquired = true;
        if (g_cursor_hide_refs++ == 0) {
            hypr_set_cursor_invisible(true);
        }
    }
}

static void tr_hypr_headless_cursor_hide_release_locked(tr_capture_t *cap) {
    if (cap->cursor_hidden_acquired) {
        cap->cursor_hidden_acquired = false;
        if (g_cursor_hide_refs > 0 && --g_cursor_hide_refs == 0) {
            hypr_set_cursor_invisible(false);
        }
    }
}

void tr_capture_release_cursor_hide(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    pthread_mutex_lock(&g_cursor_hide_mu);
    tr_hypr_headless_cursor_hide_release_locked(cap);
    pthread_mutex_unlock(&g_cursor_hide_mu);
}

void tr_capture_sync_cursor_hide(tr_capture_t *cap) {
    if (!cap) {
        return;
    }
    pthread_mutex_lock(&g_cursor_hide_mu);
    bool want_hide = atomic_load(&cap->active) &&
                     atomic_load(&cap->is_headless) &&
                     !atomic_load(&cap->show_cursor);
    if (want_hide) {
        tr_hypr_headless_cursor_hide_acquire_locked(cap);
    } else {
        tr_hypr_headless_cursor_hide_release_locked(cap);
    }
    pthread_mutex_unlock(&g_cursor_hide_mu);
}
