#include "tr_host_internal.h"
#include "tr_wol.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void tr_host_write_display_json(tr_jb_t *jb, const tr_display_t *d) {
    tr_jb_obj_begin(jb);
    tr_jb_kv_str(jb, "id", d->id);
    tr_jb_kv_str(jb, "name", d->name[0] ? d->name : d->id);
    float scale = (d->scale > 0.1f) ? d->scale : 1.0f;
    int32_t logical_w = (int32_t)lroundf((float)d->width / scale);
    int32_t logical_h = (int32_t)lroundf((float)d->height / scale);
    tr_jb_kv_int(jb, "width", logical_w > 0 ? logical_w : d->width);
    tr_jb_kv_int(jb, "height", logical_h > 0 ? logical_h : d->height);
    tr_jb_kv_int(jb, "pixelWidth", d->width);
    tr_jb_kv_int(jb, "pixelHeight", d->height);
    tr_jb_kv_int(jb, "refreshRate", d->refresh_hz > 0 ? d->refresh_hz : 60);
    tr_jb_kv_bool(jb, "primary", d->primary);
    tr_jb_kv_bool(jb, "isVirtual", d->headless);
    if (!d->headless) {
        tr_jb_kv_arr_begin(jb, "modes");
        tr_jb_arr_end(jb);
    }
    tr_jb_obj_end(jb);
}

static char *build_status_json(tr_host_t *host, const tailhttp_req_t *req, bool is_direct_req, size_t *out_len) {
    tr_display_t displays[TR_MAX_DISPLAYS];
    int disp_count = tr_capture_list_displays(displays, TR_MAX_DISPLAYS);
    if (disp_count < 0) disp_count = 0;

    bool local = tr_host_is_local_request(host, req, is_direct_req);
    bool hevc = tr_encoder_supports_hevc();

    tr_jb_t jb;
    tr_jb_init(&jb, 2048);
    tr_jb_obj_begin(&jb);

    pthread_mutex_lock(&host->mu);
    tr_jb_kv_str(&jb, "name", host->hostname);
    tr_jb_kv_str(&jb, "platform", "linux");
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_str(&jb, "url", host->url);
    tr_jb_kv_bool(&jb, "screenRecording", disp_count > 0);
    tr_jb_kv_bool(&jb, "accessibility", true);

    tr_jb_kv_arr_begin(&jb, "codecs");
    if (hevc) tr_jb_str(&jb, "H265");
    tr_jb_str(&jb, "H264");
    tr_jb_arr_end(&jb);

    tr_jb_kv_bool(&jb, "sameDevice", local && !host->cfg.allow_local_offer);
    tr_jb_kv_bool(&jb, "localSettings", local);

    tr_jb_kv_arr_begin(&jb, "displays");
    for (int i = 0; i < disp_count; ++i) {
        tr_host_write_display_json(&jb, &displays[i]);
    }
    tr_jb_arr_end(&jb);

    uint64_t active_count = 0;
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i]) active_count++;
    }
    tr_jb_kv_uint(&jb, "connections", active_count);
    tr_jb_kv_str(&jb, "networkError", host->ts.error);
    tr_jb_kv_bool(&jb, "launchAtLogin", false);
    tr_jb_kv_bool(&jb, "remoteUnlock", false);
    tr_jb_kv_bool(&jb, "displayModes", true);
    tr_jb_kv_bool(&jb, "virtualDisplays", true);
    tr_jb_kv_bool(&jb, "virtualDisplayDriverInstalled", true);

    tr_jb_kv_arr_begin(&jb, "sessions");
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (!s) continue;
        tailrtc_stats_t rstats;
        memset(&rstats, 0, sizeof(rstats));
        if (s->rtc) tailrtc_get_stats(s->rtc, &rstats);

        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "id", s->id);
        if (s->owner[0]) tr_jb_kv_str(&jb, "clientIp", s->owner);
        tr_jb_kv_bool(&jb, "direct", s->direct);
        tr_jb_kv_str(&jb, "connectionState", rstats.connected ? "connected" : "connecting");
        tr_jb_kv_str(&jb, "iceState", rstats.ice_connected ? "connected" : "checking");
        tr_jb_kv_uint(&jb, "width", s->frame_width);
        tr_jb_kv_uint(&jb, "height", s->frame_height);
        tr_jb_kv_int(&jb, "fps", s->fps);
        tr_jb_kv_uint(&jb, "framesEncoded", atomic_load(&s->frames_encoded));
        if (s->backend[0]) tr_jb_kv_str(&jb, "encoder", s->backend);
        tr_jb_kv_str(&jb, "capture", atomic_load(&s->capture_dmabuf) ? "dmabuf" : "shm");
        if (!s->direct) {
            char npath[96] = {0};
            if (tr_tailscale_peer_network_path(&host->ts, s->owner, npath, sizeof(npath))) {
                tr_jb_kv_str(&jb, "networkPath", npath);
            }
        }
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    if (host->last_session_error[0]) {
        tr_jb_kv_str(&jb, "lastSessionError", host->last_session_error);
    }

    tr_jb_kv_obj_begin(&jb, "update");
    tr_jb_kv_str(&jb, "current", TAILREMOTE_VERSION);
    tr_jb_kv_str(&jb, "state", "idle");
    tr_jb_obj_end(&jb);

    if (local && !host->cfg.direct_mode) {
        bool dn_enabled = (host->direct_http != NULL);
        uint16_t dn_port = dn_enabled ? host->direct_port : 7444;
        tr_jb_kv_obj_begin(&jb, "direct");
        tr_jb_kv_bool(&jb, "enabled", dn_enabled);
        tr_jb_kv_uint(&jb, "port", dn_port);
        tr_jb_kv_str(&jb, "token", host->direct_token);
        tr_jb_obj_end(&jb);
    } else if (local && host->cfg.direct_mode) {
        tr_jb_kv_obj_begin(&jb, "direct");
        tr_jb_kv_bool(&jb, "enabled", true);
        tr_jb_kv_uint(&jb, "port", host->http ? tailhttp_port(host->http) : host->cfg.port);
        tr_jb_kv_str(&jb, "token", host->direct_token);
        tr_jb_obj_end(&jb);
    }

    if (host->omarchy.detected) {
        tr_jb_kv_obj_begin(&jb, "omarchy");
        tr_jb_kv_str(&jb, "theme", host->omarchy.theme_name);
        if (host->omarchy.bg[0]) tr_jb_kv_str(&jb, "bg", host->omarchy.bg);
        if (host->omarchy.fg[0]) tr_jb_kv_str(&jb, "fg", host->omarchy.fg);
        if (host->omarchy.accent[0]) tr_jb_kv_str(&jb, "accent", host->omarchy.accent);
        if (host->omarchy.surface[0]) tr_jb_kv_str(&jb, "surface", host->omarchy.surface);
        tr_jb_obj_end(&jb);
    }
    pthread_mutex_unlock(&host->mu);

    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    tr_jb_kv_arr_begin(&jb, "lan");
    for (size_t i = 0; i < lan_n; ++i) {
        tr_jb_obj_begin(&jb);
        tr_jb_kv_str(&jb, "mac", lans[i].mac);
        tr_jb_kv_str(&jb, "ip", lans[i].ip);
        tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
        tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
        tr_jb_obj_end(&jb);
    }
    tr_jb_arr_end(&jb);

    tr_jb_obj_end(&jb);
    return tr_jb_take(&jb, out_len);
}

void tr_host_handle_status(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req) {
    tr_host_reap_stale_sessions(host);
    size_t jlen = 0;
    char *json = build_status_json(host, req, is_direct_req, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_index_html(tr_host_t *host, tailhttp_conn_t *conn, const tailhttp_req_t *req,
                               bool is_direct_req, bool inline_status, const char *extra_headers) {
    char idx_path[PATH_MAX];
    snprintf(idx_path, sizeof(idx_path), "%s/index.html", host->web_dir);
    if (!inline_status || strcmp(req->method, "GET") != 0) {
        if (tailhttp_send_file(conn, idx_path, "text/html; charset=utf-8",
                              extra_headers ? extra_headers : "Cache-Control: no-store\r\n") != 0) {
            tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        }
        return;
    }

    int fd = open(idx_path, O_RDONLY);
    if (fd < 0) {
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 512 * 1024) {
        close(fd);
        tailhttp_send_error(conn, 404, "Web UI index.html not found", NULL, false);
        return;
    }
    char *html = (char *)malloc((size_t)st.st_size + 1);
    if (!html) {
        close(fd);
        tailhttp_send_error(conn, 500, "Out of memory", NULL, false);
        return;
    }
    ssize_t r = read(fd, html, (size_t)st.st_size);
    close(fd);
    if (r != st.st_size) {
        free(html);
        tailhttp_send_error(conn, 500, "Failed to read index.html", NULL, false);
        return;
    }
    html[r] = '\0';

    char *script_pos = strstr(html, "<script");
    if (!script_pos) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(html);
        return;
    }

    size_t status_len = 0;
    char *status_json = build_status_json(host, req, is_direct_req, &status_len);
    size_t safe_len = 0;
    char *safe_json = status_json ? tr_json_escape_inline_script(status_json, status_len, &safe_len) : NULL;
    free(status_json);

    if (!safe_json) {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(html);
        return;
    }

    const char *prefix = "<script>window.__trInitialStatus=";
    const char *suffix = ";</script>";
    size_t head_len = (size_t)(script_pos - html);
    size_t tail_len = (size_t)r - head_len;
    size_t total = head_len + strlen(prefix) + safe_len + strlen(suffix) + tail_len;
    char *out = (char *)malloc(total + 1);
    if (out) {
        char *w = out;
        memcpy(w, html, head_len); w += head_len;
        memcpy(w, prefix, strlen(prefix)); w += strlen(prefix);
        memcpy(w, safe_json, safe_len); w += safe_len;
        memcpy(w, suffix, strlen(suffix)); w += strlen(suffix);
        memcpy(w, script_pos, tail_len); w += tail_len;
        *w = '\0';
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", out, total,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
        free(out);
    } else {
        tailhttp_send_bytes(conn, 200, "text/html; charset=utf-8", html, (size_t)r,
                           extra_headers ? extra_headers : "Cache-Control: no-store\r\n");
    }
    free(safe_json);
    free(html);
}

void tr_host_handle_device(tr_host_t *host, tailhttp_conn_t *conn,
                           const tailhttp_req_t *req, bool is_direct_req) {
    char caller[64];
    tr_host_get_caller_ip(host, req, is_direct_req, caller, sizeof(caller));
    tr_host_reap_stale_sessions(host);
    bool viewing = false;
    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        if (host->sessions[i] && strcmp(host->sessions[i]->owner, caller) == 0) {
            viewing = true;
            break;
        }
    }
    pthread_mutex_unlock(&host->mu);
    tr_jb_t jb;
    tr_jb_init(&jb, 256);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "service", "tailremote");
    tr_jb_kv_str(&jb, "name", hostname);
    tr_jb_kv_str(&jb, "deviceType", host->device_type ? host->device_type : "desktop");
    tr_jb_kv_str(&jb, "language", "en");
    tr_jb_kv_bool(&jb, "viewing", viewing);
    if (!is_direct_req) {
        tr_lan_iface_t lans[16];
        size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
        tr_jb_kv_arr_begin(&jb, "lan");
        for (size_t i = 0; i < lan_n; ++i) {
            tr_jb_obj_begin(&jb);
            tr_jb_kv_str(&jb, "mac", lans[i].mac);
            tr_jb_kv_str(&jb, "ip", lans[i].ip);
            tr_jb_kv_str(&jb, "broadcast", lans[i].broadcast);
            tr_jb_kv_str(&jb, "subnet", lans[i].subnet);
            tr_jb_obj_end(&jb);
        }
        tr_jb_arr_end(&jb);
    }
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}

void tr_host_handle_wake(tr_host_t *host, tailhttp_conn_t *conn,
                         const tailhttp_req_t *req, bool is_direct_req, bool local) {
    tr_lan_iface_t lans[16];
    size_t lan_n = tr_wol_active_lan_interfaces(lans, 16);
    char mac[18] = {0};
    char bcast[16] = {0};
    char err[192] = {0};
    int status = 400;
    if (tr_wol_validate_request(is_direct_req, local,
                                req->body ? req->body : "", req->body_len,
                                lans, lan_n, mac, bcast,
                                err, sizeof(err), &status) != 0) {
        tailhttp_send_error(conn, status, err[0] ? err : "Invalid wake request.", NULL, false);
        return;
    }
    if (tr_wol_send_magic_packet(mac, bcast[0] ? bcast : NULL,
                                 lans, lan_n, err, sizeof(err), &status) != 0) {
        tailhttp_send_error(conn, status, err[0] ? err : "Could not send Wake-on-LAN packet.", NULL, false);
        return;
    }
    char hostname[128] = {0};
    pthread_mutex_lock(&host->mu);
    snprintf(hostname, sizeof(hostname), "%s", host->hostname);
    pthread_mutex_unlock(&host->mu);
    tr_jb_t jb;
    tr_jb_init(&jb, 192);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_bool(&jb, "ok", true);
    tr_jb_kv_str(&jb, "mac", mac);
    tr_jb_kv_str(&jb, "via", hostname);
    tr_jb_kv_bool(&jb, "relayed", false);
    tr_jb_obj_end(&jb);
    size_t jlen = 0;
    char *json = tr_jb_take(&jb, &jlen);
    tailhttp_send_json(conn, 200, json, jlen, NULL);
    free(json);
}
