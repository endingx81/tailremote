#include "panel/tr_panel_state.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            g_failures++;                                                        \
        }                                                                        \
    } while (0)

static bool read_file_text(const char *path, char *buf, size_t cap) {
    FILE *fp = fopen(path, "r");
    if (!fp) return false;
    size_t n = fread(buf, 1, cap - 1, fp);
    buf[n] = '\0';
    fclose(fp);
    return true;
}

static bool write_executable(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fputs(content, fp);
    fclose(fp);
    return chmod(path, 0755) == 0;
}

static void test_service_unit_file(void) {
    char buf[4096];
    CHECK(read_file_text(TAILREMOTE_SERVICE_PATH, buf, sizeof(buf)));
    CHECK(strstr(buf, "Description=TailRemote Host\n") != NULL);
    CHECK(strstr(buf, "After=graphical-session.target pipewire.service wireplumber.service\n") != NULL);
    CHECK(strstr(buf, "PartOf=graphical-session.target\n") != NULL);
    CHECK(strstr(buf, "StartLimitIntervalSec=60\n") != NULL);
    CHECK(strstr(buf, "StartLimitBurst=10\n") != NULL);
    CHECK(strstr(buf, "ExecStart=/usr/bin/tailremote up\n") != NULL);
    CHECK(strstr(buf, "Restart=on-failure\n") != NULL);
    CHECK(strstr(buf, "RestartSec=3\n") != NULL);
    CHECK(strstr(buf, "NoNewPrivileges=yes\n") != NULL);
    CHECK(strstr(buf, "WantedBy=graphical-session.target hyprland-session.target") != NULL);
    CHECK(strstr(buf, "WantedBy=default.target") == NULL);
}

static void test_systemd_autostart_flow(void) {
    char tmp_tmpl[] = "/tmp/tr-autostart-sd-XXXXXX";
    char *tmp = mkdtemp(tmp_tmpl);
    CHECK(tmp != NULL);
    if (!tmp) return;

    char bin_dir[PATH_MAX];
    char xdg_dir[PATH_MAX];
    char sd_script[PATH_MAX];
    char state_file[PATH_MAX];
    char log_file[PATH_MAX];
    char fail_reenable_file[PATH_MAX];
    char desktop_dir[PATH_MAX];
    char desktop_file[PATH_MAX];

    snprintf(bin_dir, sizeof(bin_dir), "%s/bin", tmp);
    snprintf(xdg_dir, sizeof(xdg_dir), "%s/xdg", tmp);
    snprintf(sd_script, sizeof(sd_script), "%s/systemctl", bin_dir);
    snprintf(state_file, sizeof(state_file), "%s/sd_state", tmp);
    snprintf(log_file, sizeof(log_file), "%s/sd_log", tmp);
    snprintf(fail_reenable_file, sizeof(fail_reenable_file), "%s/fail_reenable", tmp);
    snprintf(desktop_dir, sizeof(desktop_dir), "%s/autostart", xdg_dir);
    snprintf(desktop_file, sizeof(desktop_file), "%s/tailremote.desktop", desktop_dir);

    CHECK(mkdir(bin_dir, 0755) == 0);
    CHECK(mkdir(xdg_dir, 0755) == 0);
    CHECK(mkdir(desktop_dir, 0755) == 0);

    char script[2048];
    snprintf(script, sizeof(script),
             "#!/bin/sh\n"
             "printf '%%s\\n' \"$*\" >> '%s'\n"
             "case \"$2\" in\n"
             "  is-enabled)\n"
             "    st=$(cat '%s' 2>/dev/null || echo disabled)\n"
             "    printf '%%s\\n' \"$st\"\n"
             "    [ \"$st\" = \"enabled\" ] && exit 0\n"
             "    exit 1\n"
             "    ;;\n"
             "  daemon-reload)\n"
             "    exit 0\n"
             "    ;;\n"
             "  reenable)\n"
             "    if [ -f '%s' ]; then exit 1; fi\n"
             "    printf 'enabled\\n' > '%s'\n"
             "    exit 0\n"
             "    ;;\n"
             "  enable)\n"
             "    printf 'enabled\\n' > '%s'\n"
             "    exit 0\n"
             "    ;;\n"
             "  disable)\n"
             "    printf 'disabled\\n' > '%s'\n"
             "    exit 0\n"
             "    ;;\n"
             "esac\n"
             "exit 1\n",
             log_file, state_file, fail_reenable_file, state_file, state_file, state_file);
    CHECK(write_executable(sd_script, script));

    const char *orig_path = getenv("PATH");
    char saved_path[4096] = {0};
    if (orig_path) snprintf(saved_path, sizeof(saved_path), "%s", orig_path);
    const char *orig_xdg = getenv("XDG_CONFIG_HOME");
    char saved_xdg[PATH_MAX] = {0};
    if (orig_xdg) snprintf(saved_xdg, sizeof(saved_xdg), "%s", orig_xdg);

    char new_path[4608];
    snprintf(new_path, sizeof(new_path), "%s:%s", bin_dir, saved_path[0] ? saved_path : "/usr/bin:/bin");
    CHECK(setenv("PATH", new_path, 1) == 0);
    CHECK(setenv("XDG_CONFIG_HOME", xdg_dir, 1) == 0);

    /* Initially disabled */
    CHECK(!tr_panel_autostart_is_enabled());

    /* Plant stale XDG autostart file; enabling via systemd should remove it */
    FILE *fp = fopen(desktop_file, "w");
    CHECK(fp != NULL);
    if (fp) {
        fputs("[Desktop Entry]\nType=Application\nExec=tailremote up\n", fp);
        fclose(fp);
    }
    CHECK(tr_panel_autostart_is_enabled());

    CHECK(tr_panel_autostart_set_enabled(true));
    CHECK(tr_panel_autostart_is_enabled());
    CHECK(access(desktop_file, F_OK) != 0);

    char log_buf[4096] = {0};
    CHECK(read_file_text(log_file, log_buf, sizeof(log_buf)));
    CHECK(strstr(log_buf, "--user daemon-reload") != NULL);
    CHECK(strstr(log_buf, "--user reenable tailremote-host.service") != NULL);

    /* Disabling turns off systemd unit */
    CHECK(tr_panel_autostart_set_enabled(false));
    CHECK(!tr_panel_autostart_is_enabled());
    CHECK(read_file_text(log_file, log_buf, sizeof(log_buf)));
    CHECK(strstr(log_buf, "--user disable tailremote-host.service") != NULL);

    /* If reenable fails, falls back to enable */
    fp = fopen(fail_reenable_file, "w");
    if (fp) fclose(fp);
    CHECK(tr_panel_autostart_set_enabled(true));
    CHECK(tr_panel_autostart_is_enabled());
    CHECK(read_file_text(log_file, log_buf, sizeof(log_buf)));
    CHECK(strstr(log_buf, "--user enable tailremote-host.service") != NULL);

    /* Restore env */
    if (orig_path) setenv("PATH", saved_path, 1);
    else unsetenv("PATH");
    if (orig_xdg) setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    else unsetenv("XDG_CONFIG_HOME");

    /* Cleanup */
    unlink(sd_script);
    unlink(state_file);
    unlink(log_file);
    unlink(fail_reenable_file);
    unlink(desktop_file);
    rmdir(desktop_dir);
    rmdir(xdg_dir);
    rmdir(bin_dir);
    rmdir(tmp);
}

static void test_xdg_fallback_flow(void) {
    char tmp_tmpl[] = "/tmp/tr-autostart-xdg-XXXXXX";
    char *tmp = mkdtemp(tmp_tmpl);
    CHECK(tmp != NULL);
    if (!tmp) return;

    char bin_dir[PATH_MAX];
    char xdg_dir[PATH_MAX];
    char sd_script[PATH_MAX];
    char desktop_dir[PATH_MAX];
    char desktop_file[PATH_MAX];

    snprintf(bin_dir, sizeof(bin_dir), "%s/bin", tmp);
    snprintf(xdg_dir, sizeof(xdg_dir), "%s/nested/xdg", tmp);
    snprintf(sd_script, sizeof(sd_script), "%s/systemctl", bin_dir);
    snprintf(desktop_dir, sizeof(desktop_dir), "%s/autostart", xdg_dir);
    snprintf(desktop_file, sizeof(desktop_file), "%s/tailremote.desktop", desktop_dir);

    CHECK(mkdir(bin_dir, 0755) == 0);
    /* Fake systemctl simulates unavailable user D-Bus (empty stdout, exit 1) */
    CHECK(write_executable(sd_script, "#!/bin/sh\nexit 1\n"));

    const char *orig_path = getenv("PATH");
    char saved_path[4096] = {0};
    if (orig_path) snprintf(saved_path, sizeof(saved_path), "%s", orig_path);
    const char *orig_xdg = getenv("XDG_CONFIG_HOME");
    char saved_xdg[PATH_MAX] = {0};
    if (orig_xdg) snprintf(saved_xdg, sizeof(saved_xdg), "%s", orig_xdg);

    char new_path[4608];
    snprintf(new_path, sizeof(new_path), "%s:%s", bin_dir, saved_path[0] ? saved_path : "/usr/bin:/bin");
    CHECK(setenv("PATH", new_path, 1) == 0);
    CHECK(setenv("XDG_CONFIG_HOME", xdg_dir, 1) == 0);

    CHECK(!tr_panel_autostart_is_enabled());
    CHECK(tr_panel_autostart_set_enabled(true));
    CHECK(tr_panel_autostart_is_enabled());

    char buf[1024] = {0};
    CHECK(read_file_text(desktop_file, buf, sizeof(buf)));
    CHECK(strstr(buf, "[Desktop Entry]\n") != NULL);
    CHECK(strstr(buf, "tailremote up\n") != NULL);

    /* Hidden=true disables autostart detection */
    FILE *fp = fopen(desktop_file, "a");
    CHECK(fp != NULL);
    if (fp) {
        fputs("Hidden=true\n", fp);
        fclose(fp);
    }
    CHECK(!tr_panel_autostart_is_enabled());

    CHECK(tr_panel_autostart_set_enabled(false));
    CHECK(access(desktop_file, F_OK) != 0);

    if (orig_path) setenv("PATH", saved_path, 1);
    else unsetenv("PATH");
    if (orig_xdg) setenv("XDG_CONFIG_HOME", saved_xdg, 1);
    else unsetenv("XDG_CONFIG_HOME");

    char nested_dir[PATH_MAX];
    snprintf(nested_dir, sizeof(nested_dir), "%s/nested", tmp);
    unlink(sd_script);
    unlink(desktop_file);
    rmdir(desktop_dir);
    rmdir(xdg_dir);
    rmdir(nested_dir);
    rmdir(bin_dir);
    rmdir(tmp);
}

int main(void) {
    test_service_unit_file();
    test_systemd_autostart_flow();
    test_xdg_fallback_flow();
    if (g_failures > 0) {
        fprintf(stderr, "test_systemd_autostart: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_systemd_autostart: ok\n");
    return 0;
}
