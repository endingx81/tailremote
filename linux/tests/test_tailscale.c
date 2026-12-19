#include "tr_tailscale.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int tr_tailscale_query_with_bin(const char *ts_bin, tr_ts_status_t *out, uint16_t https_port);
extern int tr_tailscale_serve_start_with_bin(const char *ts_bin, uint16_t local_port,
                                             uint16_t https_port, char *err_out, size_t err_cap);

#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                           \
        }                                                                       \
    } while (0)

static int write_script(const char *dir, const char *name, const char *body, char *out_path, size_t cap) {
    int n = snprintf(out_path, cap, "%s/%s", dir, name);
    if (n <= 0 || (size_t)n >= cap) return -1;
    FILE *f = fopen(out_path, "w");
    if (!f) return -1;
    if (fputs(body, f) == EOF) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) return -1;
    return chmod(out_path, 0700);
}

int main(void) {
    char tmpdir[] = "/tmp/tr-tailscale-test-XXXXXX";
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }

    char path[512];

    /* 1. Valid status JSON on stdout + version warning on stderr, exit 0 */
    const char *ok_warn_script =
        "#!/bin/sh\n"
        "echo 'Warning: client version \"1.104.7\" != tailscaled server version \"1.106.4\"' >&2\n"
        "cat <<'EOF'\n"
        "{\n"
        "  \"BackendState\": \"Running\",\n"
        "  \"Self\": {\n"
        "    \"HostName\": \"arch-box\",\n"
        "    \"DNSName\": \"arch-box.tailnet.ts.net.\",\n"
        "    \"TailscaleIPs\": [\"100.64.0.10\", \"fd7a:115c:a1e0::10\"]\n"
        "  },\n"
        "  \"Peer\": {\n"
        "    \"peer1\": {\n"
        "      \"ID\": \"p1\",\n"
        "      \"HostName\": \"laptop\",\n"
        "      \"DNSName\": \"laptop.tailnet.ts.net.\",\n"
        "      \"OS\": \"macOS\",\n"
        "      \"TailscaleIPs\": [\"100.64.0.11\"],\n"
        "      \"CurAddr\": \"192.168.1.5:41641\",\n"
        "      \"Online\": true\n"
        "    }\n"
        "  }\n"
        "}\n"
        "EOF\n";
    CHECK(write_script(tmpdir, "ts_ok_warn.sh", ok_warn_script, path, sizeof(path)) == 0);
    tr_ts_status_t st;
    CHECK(tr_tailscale_query_with_bin(path, &st, 7443) == 0);
    CHECK(st.available);
    CHECK(st.running);
    CHECK(strcmp(st.hostname, "arch-box") == 0);
    CHECK(strcmp(st.dns, "arch-box.tailnet.ts.net") == 0);
    CHECK(strcmp(st.ipv4, "100.64.0.10") == 0);
    CHECK(strcmp(st.url, "https://arch-box.tailnet.ts.net:7443") == 0);
    CHECK(st.peer_count == 1);
    CHECK(strcmp(st.peers[0].hostname, "laptop") == 0);
    CHECK(st.peers[0].online);
    unlink(path);

    /* 2. Malformed stdout, exit 0 */
    const char *bad_json_script =
        "#!/bin/sh\n"
        "echo 'not valid json'\n";
    CHECK(write_script(tmpdir, "ts_bad_json.sh", bad_json_script, path, sizeof(path)) == 0);
    CHECK(tr_tailscale_query_with_bin(path, &st, 7443) == -1);
    CHECK(st.available);
    CHECK(strcmp(st.error, "Invalid tailscale status JSON") == 0);
    unlink(path);

    /* 3. Nonzero exit (1 and 127) with stderr text and no stdout */
    const char *fail_script =
        "#!/bin/sh\n"
        "echo 'failed to connect to local tailscaled' >&2\n"
        "exit 1\n";
    CHECK(write_script(tmpdir, "ts_fail.sh", fail_script, path, sizeof(path)) == 0);
    CHECK(tr_tailscale_query_with_bin(path, &st, 7443) == -1);
    CHECK(strcmp(st.error, "tailscale is not running") == 0);
    unlink(path);

    const char *notfound_script =
        "#!/bin/sh\n"
        "exit 127\n";
    CHECK(write_script(tmpdir, "ts_127.sh", notfound_script, path, sizeof(path)) == 0);
    CHECK(tr_tailscale_query_with_bin(path, &st, 7443) == -1);
    CHECK(strcmp(st.error, "tailscale CLI not found") == 0);
    unlink(path);

    /* 4. Serve failure preserves stderr diagnostics with trailing newlines stripped */
    const char *serve_fail_script =
        "#!/bin/sh\n"
        "printf 'sending serve config: 401 Unauthorized: must be root to serve a path or Unix socket\\n\\n' >&2\n"
        "exit 1\n";
    CHECK(write_script(tmpdir, "ts_serve_fail.sh", serve_fail_script, path, sizeof(path)) == 0);
    char err[256] = {0};
    CHECK(tr_tailscale_serve_start_with_bin(path, 7442, 7443, err, sizeof(err)) == -1);
    CHECK(strcmp(err, "sending serve config: 401 Unauthorized: must be root to serve a path or Unix socket") == 0);
    unlink(path);

    /* 5. Serve success with stderr warning, exit 0 */
    const char *serve_ok_script =
        "#!/bin/sh\n"
        "echo 'Warning: client version mismatch' >&2\n"
        "exit 0\n";
    CHECK(write_script(tmpdir, "ts_serve_ok.sh", serve_ok_script, path, sizeof(path)) == 0);
    err[0] = '\0';
    CHECK(tr_tailscale_serve_start_with_bin(path, 7442, 7443, err, sizeof(err)) == 0);
    unlink(path);

    rmdir(tmpdir);

    /* 6. Smart Tailscale peer display name resolution */
    char buf[128];
    CHECK(tr_tailscale_sanitize_hostname("", buf, sizeof(buf)) == 0 && strcmp(buf, "") == 0);
    CHECK(tr_tailscale_sanitize_hostname(" ", buf, sizeof(buf)) == 0 && strcmp(buf, "") == 0);
    tr_tailscale_sanitize_hostname("OBERON", buf, sizeof(buf));
    CHECK(strcmp(buf, "oberon") == 0);
    tr_tailscale_sanitize_hostname("Lewis's MacBook Pro", buf, sizeof(buf));
    CHECK(strcmp(buf, "lewiss-macbook-pro") == 0);
    tr_tailscale_sanitize_hostname("Lewis\xE2\x80\x99s MacBook Pro", buf, sizeof(buf));
    CHECK(strcmp(buf, "lewiss-macbook-pro") == 0);
    tr_tailscale_sanitize_hostname("Avery's iPhone 4(SE)", buf, sizeof(buf));
    CHECK(strcmp(buf, "averys-iphone-4se") == 0);
    tr_tailscale_sanitize_hostname("mon.ipn.dev", buf, sizeof(buf));
    CHECK(strcmp(buf, "mon-ipn-dev") == 0);
    tr_tailscale_sanitize_hostname("admin@example.com", buf, sizeof(buf));
    CHECK(strcmp(buf, "admin-example-com") == 0);
    tr_tailscale_sanitize_hostname(".bound.ary.", buf, sizeof(buf));
    CHECK(strcmp(buf, "bound-ary") == 0);
    tr_tailscale_sanitize_hostname("-a-", buf, sizeof(buf));
    CHECK(strcmp(buf, "a") == 0);
    tr_tailscale_sanitize_hostname("computer.local", buf, sizeof(buf));
    CHECK(strcmp(buf, "computer") == 0);
    tr_tailscale_sanitize_hostname("computer.localdomain", buf, sizeof(buf));
    CHECK(strcmp(buf, "computer") == 0);
    tr_tailscale_sanitize_hostname("computer.lan", buf, sizeof(buf));
    CHECK(strcmp(buf, "computer") == 0);
    tr_tailscale_sanitize_hostname("\xE6\xB5\x8B\xE8\xAF\x95\xE7\x94\xB5\xE8\x84\x91", buf, sizeof(buf));
    CHECK(strcmp(buf, "") == 0);
    tr_tailscale_sanitize_hostname("Lewis\xE7\x9A\x84MacBook", buf, sizeof(buf));
    CHECK(strcmp(buf, "lewismacbook") == 0);
    char overlong[101];
    for (int i = 0; i < 20; ++i) memcpy(overlong + i * 5, "test.", 5);
    overlong[100] = '\0';
    tr_tailscale_sanitize_hostname(overlong, buf, sizeof(buf));
    CHECK(strcmp(buf, "test-test-test-test-test-test-test-test-test-test-test-test-tes") == 0);

    tr_tailscale_resolve_peer_name("HotPixel-Alpha", "hotpixel-alpha.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "HotPixel-Alpha") == 0);
    tr_tailscale_resolve_peer_name("Lewis's MacBook Pro", "lewiss-macbook-pro.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis's MacBook Pro") == 0);
    tr_tailscale_resolve_peer_name("Lewis\xE2\x80\x99s MacBook Pro", "lewiss-macbook-pro.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis\xE2\x80\x99s MacBook Pro") == 0);
    tr_tailscale_resolve_peer_name("Lewis's MacBook Pro", "lewiss-macbook-pro-1.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis's MacBook Pro") == 0);
    tr_tailscale_resolve_peer_name("Lewis's MacBook Pro", "lewiss-macbook-pro-2.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis's MacBook Pro") == 0);
    tr_tailscale_resolve_peer_name("mac-mini.local", "mac-mini.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "mac-mini.local") == 0);
    tr_tailscale_resolve_peer_name("Lewis's Studio", "mac-studio.tailnet.ts.net.", "Mac-Studio", buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis's Studio") == 0);

    tr_tailscale_resolve_peer_name("DESKTOP-9F8A7B", "work-pc.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "work-pc") == 0);
    tr_tailscale_resolve_peer_name("Lewis's MacBook Pro", "studio-mac.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "studio-mac") == 0);
    tr_tailscale_resolve_peer_name("server", "server-prod.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "server-prod") == 0);
    tr_tailscale_resolve_peer_name("server-1", "server-2.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "server-2") == 0);
    tr_tailscale_resolve_peer_name("\xE6\xB5\x8B\xE8\xAF\x95\xE7\x94\xB5\xE8\x84\x91", "my-mac.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "my-mac") == 0);
    tr_tailscale_resolve_peer_name("Lewis\xE7\x9A\x84MacBook", "lewismacbook.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "Lewis\xE7\x9A\x84MacBook") == 0);
    tr_tailscale_resolve_peer_name("Lewis\xE7\x9A\x84MacBook", "office-mac.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "office-mac") == 0);
    tr_tailscale_resolve_peer_name("", "work-mac.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "work-mac") == 0);
    tr_tailscale_resolve_peer_name("   ", "work-mac.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "work-mac") == 0);
    tr_tailscale_resolve_peer_name("bad\nname", "badname.tailnet.ts.net.", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "badname") == 0);
    tr_tailscale_resolve_peer_name("MyPC", "", NULL, buf, sizeof(buf));
    CHECK(strcmp(buf, "MyPC") == 0);

    puts("test_tailscale: all checks passed");
    return 0;
}
