#include "tr_drop_target_internal.h"

static const char *json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    return p;
}

static const char *json_parse_string(const char *p, char *out, size_t cap) {
    if (*p != '"') {
        return NULL;
    }
    ++p;
    size_t w = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            if (!*p) return NULL;
            char esc = *p++;
            switch (esc) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'b':  c = '\b'; break;
            case 'f':  c = '\f'; break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            case 'u':
                /* Skip 4 hex digits; emit ASCII if in 0x20..0x7E else '?' */
                if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
                    isxdigit((unsigned char)p[2]) && isxdigit((unsigned char)p[3])) {
                    char hex[5] = { p[0], p[1], p[2], p[3], '\0' };
                    unsigned long cp = strtoul(hex, NULL, 16);
                    p += 4;
                    c = (cp >= 0x20 && cp <= 0x7E) ? (unsigned char)cp : (unsigned char)'?';
                } else {
                    c = '?';
                }
                break;
            default:
                c = (unsigned char)esc;
                break;
            }
        }
        if (out && cap > 0 && w + 1 < cap) {
            out[w++] = (char)c;
        }
    }
    if (*p != '"') {
        return NULL;
    }
    if (out && cap > 0) {
        out[w] = '\0';
    }
    return p + 1;
}

static const char *json_skip_value(const char *p) {
    p = json_skip_ws(p);
    if (*p == '"') {
        return json_parse_string(p, NULL, 0);
    }
    if (*p == '{' || *p == '[') {
        char open = *p++;
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = json_parse_string(p, NULL, 0);
                if (!p) return NULL;
                continue;
            }
            if (*p == open) {
                ++depth;
            } else if (*p == close) {
                --depth;
            }
            ++p;
        }
        return (depth == 0) ? p : NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        ++p;
    }
    return p;
}

static bool json_parse_int(const char *p, int *out) {
    p = json_skip_ws(p);
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    *out = (int)v;
    return true;
}

static bool json_parse_double(const char *p, double *out) {
    p = json_skip_ws(p);
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return false;
    *out = v;
    return true;
}

static bool json_parse_bool(const char *p, bool *out) {
    p = json_skip_ws(p);
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool json_parse_int_pair(const char *p, int *a_out, int *b_out) {
    p = json_skip_ws(p);
    if (*p != '[') return false;
    ++p;
    int a = 0, b = 0;
    if (!json_parse_int(p, &a)) return false;
    p = json_skip_value(p);
    if (!p) return false;
    p = json_skip_ws(p);
    if (*p != ',') return false;
    ++p;
    if (!json_parse_int(p, &b)) return false;
    *a_out = a;
    *b_out = b;
    return true;
}

/* Extract top-level "id" integer from a small object like {"id": 1, "name": "1"} */
static bool json_parse_object_id(const char *p, int *id_out) {
    p = json_skip_ws(p);
    if (*p != '{') return false;
    ++p;
    while (*p) {
        p = json_skip_ws(p);
        if (*p == '}') return false;
        char key[64];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return false;
        p = json_skip_ws(p);
        if (*p != ':') return false;
        ++p;
        p = json_skip_ws(p);
        if (strcmp(key, "id") == 0) {
            return json_parse_int(p, id_out);
        }
        p = json_skip_value(p);
        if (!p) return false;
        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return false;
}

static const char *parse_monitor_obj(const char *p, hypr_monitor_t *m) {
    memset(m, 0, sizeof(*m));
    m->scale = 1.0;

    p = json_skip_ws(p);
    if (*p != '{') return NULL;
    ++p;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == '}') return p + 1;

        char key[64];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        ++p;
        p = json_skip_ws(p);

        if (strcmp(key, "id") == 0) {
            (void)json_parse_int(p, &m->id);
        } else if (strcmp(key, "name") == 0) {
            (void)json_parse_string(p, m->name, sizeof(m->name));
        } else if (strcmp(key, "x") == 0) {
            (void)json_parse_int(p, &m->x);
        } else if (strcmp(key, "y") == 0) {
            (void)json_parse_int(p, &m->y);
        } else if (strcmp(key, "width") == 0) {
            (void)json_parse_int(p, &m->width);
        } else if (strcmp(key, "height") == 0) {
            (void)json_parse_int(p, &m->height);
        } else if (strcmp(key, "scale") == 0) {
            (void)json_parse_double(p, &m->scale);
        } else if (strcmp(key, "transform") == 0) {
            (void)json_parse_int(p, &m->transform);
        } else if (strcmp(key, "focused") == 0) {
            (void)json_parse_bool(p, &m->focused);
        } else if (strcmp(key, "activeWorkspace") == 0) {
            (void)json_parse_object_id(p, &m->active_workspace_id);
        } else if (strcmp(key, "specialWorkspace") == 0) {
            (void)json_parse_object_id(p, &m->special_workspace_id);
        }

        p = json_skip_value(p);
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return NULL;
}

bool tr_hypr_select_monitor(const char *json, const char *display_id, hypr_monitor_t *out) {
    const char *p = json_skip_ws(json);
    if (*p != '[') return false;
    ++p;

    bool have_first = false;
    hypr_monitor_t first;
    bool have_focused = false;
    hypr_monitor_t focused;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;

        hypr_monitor_t m;
        p = parse_monitor_obj(p, &m);
        if (!p) break;

        if (!have_first) {
            first = m;
            have_first = true;
        }
        if (m.focused && !have_focused) {
            focused = m;
            have_focused = true;
        }

        if (display_id && display_id[0] != '\0') {
            char id_str[32];
            snprintf(id_str, sizeof(id_str), "%d", m.id);
            if (strcmp(m.name, display_id) == 0 || strcmp(id_str, display_id) == 0) {
                *out = m;
                return true;
            }
        }

        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }

    if (have_focused) {
        *out = focused;
        return true;
    }
    if (have_first) {
        *out = first;
        return true;
    }
    return false;
}

void tr_hypr_monitor_logical_size(const hypr_monitor_t *mon, double *out_w, double *out_h) {
    const double scale = (mon->scale > 0.05) ? mon->scale : 1.0;
    const bool rotated = (mon->transform & 1) != 0;
    *out_w = (double)(rotated ? mon->height : mon->width) / scale;
    *out_h = (double)(rotated ? mon->width : mon->height) / scale;
}

static const char *parse_client_obj(const char *p, hypr_client_t *c) {
    memset(c, 0, sizeof(*c));
    c->monitor_id = -1;
    c->focus_history_id = INT_MAX;

    p = json_skip_ws(p);
    if (*p != '{') return NULL;
    ++p;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == '}') return p + 1;

        char key[64];
        p = json_parse_string(p, key, sizeof(key));
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        ++p;
        p = json_skip_ws(p);

        if (strcmp(key, "address") == 0) {
            (void)json_parse_string(p, c->address, sizeof(c->address));
        } else if (strcmp(key, "monitor") == 0) {
            (void)json_parse_int(p, &c->monitor_id);
        } else if (strcmp(key, "at") == 0) {
            (void)json_parse_int_pair(p, &c->x, &c->y);
        } else if (strcmp(key, "size") == 0) {
            (void)json_parse_int_pair(p, &c->w, &c->h);
        } else if (strcmp(key, "workspace") == 0) {
            (void)json_parse_object_id(p, &c->workspace_id);
        } else if (strcmp(key, "mapped") == 0) {
            (void)json_parse_bool(p, &c->mapped);
        } else if (strcmp(key, "hidden") == 0) {
            (void)json_parse_bool(p, &c->hidden);
        } else if (strcmp(key, "floating") == 0) {
            (void)json_parse_bool(p, &c->floating);
        } else if (strcmp(key, "pinned") == 0) {
            (void)json_parse_bool(p, &c->pinned);
        } else if (strcmp(key, "fullscreen") == 0) {
            int fs_int = 0;
            bool fs_bool = false;
            if (json_parse_int(p, &fs_int)) {
                c->fullscreen = fs_int;
            } else if (json_parse_bool(p, &fs_bool)) {
                c->fullscreen = fs_bool ? 1 : 0;
            }
        } else if (strcmp(key, "focusHistoryID") == 0) {
            (void)json_parse_int(p, &c->focus_history_id);
        } else if (strcmp(key, "pid") == 0) {
            (void)json_parse_int(p, &c->pid);
        } else if (strcmp(key, "class") == 0) {
            (void)json_parse_string(p, c->cls, sizeof(c->cls));
        } else if (strcmp(key, "title") == 0) {
            (void)json_parse_string(p, c->title, sizeof(c->title));
        }

        p = json_skip_value(p);
        if (!p) return NULL;
        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return NULL;
}

void tr_hypr_collect_visible_workspaces(const char *monitors_json, hypr_visible_ws_t *out) {
    memset(out, 0, sizeof(*out));
    if (!monitors_json) return;
    const char *p = json_skip_ws(monitors_json);
    if (*p != '[') return;
    ++p;
    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;
        hypr_monitor_t m;
        p = parse_monitor_obj(p, &m);
        if (!p) break;
        if (m.active_workspace_id != 0 && out->ws_n < 32) {
            out->ws_ids[out->ws_n++] = m.active_workspace_id;
        }
        if (m.special_workspace_id != 0 && out->sp_n < 32) {
            out->sp_ids[out->sp_n++] = m.special_workspace_id;
        }
        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
}

static bool ws_in_list(int ws_id, const int *list, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (list[i] == ws_id) return true;
    }
    return false;
}

bool tr_hypr_client_visible_on_monitor(const hypr_client_t *c, const hypr_monitor_t *mon,
                                      const hypr_visible_ws_t *vis) {
    if (!c->mapped || c->hidden || c->w <= 0 || c->h <= 0) {
        return false;
    }
    if (c->pinned) {
        return true;
    }
    if (c->floating && vis) {
        if (ws_in_list(c->workspace_id, vis->sp_ids, vis->sp_n) ||
            ws_in_list(c->workspace_id, vis->ws_ids, vis->ws_n)) {
            return true;
        }
    }
    if (mon->special_workspace_id != 0 && c->workspace_id == mon->special_workspace_id) {
        return true;
    }
    return c->workspace_id == mon->active_workspace_id;
}

static int client_z_rank(const hypr_client_t *c, const hypr_monitor_t *mon,
                         const hypr_visible_ws_t *vis) {
    if (c->pinned) return 6;
    if ((mon->special_workspace_id != 0 && c->workspace_id == mon->special_workspace_id) ||
        (c->floating && vis && ws_in_list(c->workspace_id, vis->sp_ids, vis->sp_n))) {
        if (c->fullscreen != 0) return 5;
        return c->floating ? 4 : 3;
    }
    if (c->fullscreen != 0) return 2;
    return c->floating ? 1 : 0;
}

bool tr_hypr_find_client_by_address(const char *json, const char *address, hypr_client_t *out) {
    if (!address || !address[0]) return false;
    const char *p = json_skip_ws(json);
    if (*p != '[') return false;
    ++p;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;

        hypr_client_t c;
        p = parse_client_obj(p, &c);
        if (!p) break;

        if (c.address[0] != '\0' && strcmp(c.address, address) == 0) {
            *out = c;
            return true;
        }

        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return false;
}

bool tr_hypr_has_ambiguous_occluder(const char *json, const hypr_monitor_t *mon,
                                   const hypr_visible_ws_t *vis,
                                   const hypr_client_t *target,
                                   double px, double py) {
    const int target_rank = client_z_rank(target, mon, vis);
    const char *p = json_skip_ws(json);
    if (*p != '[') return false;
    ++p;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;

        hypr_client_t c;
        p = parse_client_obj(p, &c);
        if (!p) break;

        if (tr_hypr_client_visible_on_monitor(&c, mon, vis) &&
            (c.address[0] == '\0' || strcmp(c.address, target->address) != 0) &&
            px >= (double)c.x && px < (double)(c.x + c.w) &&
            py >= (double)c.y && py < (double)(c.y + c.h)) {
            int other_rank = client_z_rank(&c, mon, vis);
            if (other_rank >= target_rank || (target->fullscreen != 0 && c.floating)) {
                return true;
            }
        }

        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return false;
}

bool tr_hypr_find_monitor_containing_point(const char *monitors_json, int px, int py,
                                          hypr_monitor_t *out) {
    if (!monitors_json) return false;
    const char *p = json_skip_ws(monitors_json);
    if (*p != '[') return false;
    ++p;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;

        hypr_monitor_t m;
        p = parse_monitor_obj(p, &m);
        if (!p) break;

        double lw = 0.0, lh = 0.0;
        tr_hypr_monitor_logical_size(&m, &lw, &lh);
        const int mon_lw = (int)llround(lw);
        const int mon_lh = (int)llround(lh);
        if (mon_lw > 0 && mon_lh > 0 &&
            px >= m.x && px < m.x + mon_lw &&
            py >= m.y && py < m.y + mon_lh) {
            *out = m;
            return true;
        }

        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }
    return false;
}

bool tr_hypr_hit_test_clients(const char *json, const hypr_monitor_t *mon,
                             const hypr_visible_ws_t *vis,
                             double px, double py,
                             hypr_client_t *best_out) {
    const char *p = json_skip_ws(json);
    if (*p != '[') return false;
    ++p;

    bool found = false;
    hypr_client_t best;

    while (*p) {
        p = json_skip_ws(p);
        if (*p == ']') break;

        hypr_client_t c;
        p = parse_client_obj(p, &c);
        if (!p) break;

        if (tr_hypr_client_visible_on_monitor(&c, mon, vis) &&
            px >= (double)c.x && px < (double)(c.x + c.w) &&
            py >= (double)c.y && py < (double)(c.y + c.h)) {
            if (!found) {
                best = c;
                found = true;
            } else {
                int r_new = client_z_rank(&c, mon, vis);
                int r_old = client_z_rank(&best, mon, vis);
                if (r_new > r_old ||
                    (r_new == r_old && c.focus_history_id < best.focus_history_id)) {
                    best = c;
                }
            }
        }

        p = json_skip_ws(p);
        if (*p == ',') ++p;
    }

    if (found) {
        *best_out = best;
    }
    return found;
}

/* ---------- Terminal / File-Manager CWD Probing via /proc ---------- */

