#include "util/tr_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
            exit(1);                                                                     \
        }                                                                                \
    } while (0)

static void write_file_str(const char *path, const char *body) {
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    CHECK(fputs(body, f) >= 0);
    CHECK(fclose(f) == 0);
}

static void test_os_release_parsing(void) {
    char out[128];

    const char *ubuntu =
        "NAME=\"Ubuntu\"\n"
        "VERSION=\"24.04.5 LTS (Noble Numbat)\"\n"
        "PRETTY_NAME=\"Ubuntu 24.04.5 LTS\"\n";
    tr_diag_parse_os_release(ubuntu, out, sizeof(out));
    CHECK(strcmp(out, "Ubuntu 24.04.5 LTS") == 0);

    const char *arch =
        "NAME=\"Arch Linux\"\n"
        "PRETTY_NAME=\"Arch Linux\"\n"
        "ID=arch\n";
    tr_diag_parse_os_release(arch, out, sizeof(out));
    CHECK(strcmp(out, "Arch Linux") == 0);

    /* Single-quoted and unquoted values */
    tr_diag_parse_os_release("PRETTY_NAME='Debian GNU/Linux 12'\n", out, sizeof(out));
    CHECK(strcmp(out, "Debian GNU/Linux 12") == 0);

    tr_diag_parse_os_release("PRETTY_NAME=Fedora_41\r\n", out, sizeof(out));
    CHECK(strcmp(out, "Fedora_41") == 0);

    /* Escaped characters and control character sanitization */
    tr_diag_parse_os_release("PRETTY_NAME=\"  Custom \\\"OS\\\" \x07\x1b 2.0  \"\n", out, sizeof(out));
    CHECK(strcmp(out, "Custom \"OS\" 2.0") == 0);

    /* Fallback to NAME when PRETTY_NAME is absent or empty */
    tr_diag_parse_os_release("PRETTY_NAME=\"\"\nNAME=\"NixOS\"\n", out, sizeof(out));
    CHECK(strcmp(out, "NixOS") == 0);

    /* Fallback to Linux when empty or NULL */
    tr_diag_parse_os_release("", out, sizeof(out));
    CHECK(strcmp(out, "Linux") == 0);
    tr_diag_parse_os_release(NULL, out, sizeof(out));
    CHECK(strcmp(out, "Linux") == 0);

    /* Missing file fallback */
    tr_diag_read_os_release("/nonexistent/tailremote-os-release", out, sizeof(out));
    CHECK(strcmp(out, "Linux") == 0);
}

static void test_render_nodes_formatting(void) {
    char tmpdir[] = "/tmp/tr-diag-dri-XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);

    char out[128];
    /* Empty dir falls back to renderD128=none */
    tr_diag_format_render_nodes_in(tmpdir, out, sizeof(out));
    CHECK(strcmp(out, "renderD128=none") == 0);

    /* Single rw node */
    char n128[256], n129[256], n130[256];
    snprintf(n128, sizeof(n128), "%s/renderD128", tmpdir);
    snprintf(n129, sizeof(n129), "%s/renderD129", tmpdir);
    snprintf(n130, sizeof(n130), "%s/renderD130", tmpdir);

    write_file_str(n128, "");
    CHECK(chmod(n128, 0600) == 0);
    tr_diag_format_render_nodes_in(tmpdir, out, sizeof(out));
    CHECK(strcmp(out, "renderD128=rw") == 0);

    /* Hybrid GPU: multiple nodes including denied (skip denied check if running as root) */
    write_file_str(n129, "");
    CHECK(chmod(n129, 0600) == 0);
    tr_diag_format_render_nodes_in(tmpdir, out, sizeof(out));
    CHECK(strcmp(out, "renderD128=rw, renderD129=rw") == 0);

    if (geteuid() != 0) {
        write_file_str(n130, "");
        CHECK(chmod(n130, 0000) == 0);
        tr_diag_format_render_nodes_in(tmpdir, out, sizeof(out));
        CHECK(strcmp(out, "renderD128=rw, renderD129=rw, renderD130=denied") == 0);
        CHECK(chmod(n130, 0600) == 0);
        CHECK(unlink(n130) == 0);
    }

    CHECK(unlink(n128) == 0);
    CHECK(unlink(n129) == 0);
    CHECK(rmdir(tmpdir) == 0);
}

static void test_pkg_source_detection(void) {
    char tmpdir[] = "/tmp/tr-diag-pkg-XXXXXX";
    CHECK(mkdtemp(tmpdir) != NULL);

    char pac_dir[256], pac_pkg[300], dpkg_file[256];
    snprintf(pac_dir, sizeof(pac_dir), "%s/pacman", tmpdir);
    snprintf(pac_pkg, sizeof(pac_pkg), "%s/tailremote-2.4.0-1", pac_dir);
    snprintf(dpkg_file, sizeof(dpkg_file), "%s/dpkg_status", tmpdir);

    CHECK(mkdir(pac_dir, 0700) == 0);
    CHECK(strcmp(tr_diag_detect_pkg_source_in(pac_dir, dpkg_file), "manual") == 0);

    /* Uninstalled dpkg entry stays manual */
    write_file_str(dpkg_file,
                   "Package: tailremote\n"
                   "Status: deinstall ok config-files\n\n");
    CHECK(strcmp(tr_diag_detect_pkg_source_in(pac_dir, dpkg_file), "manual") == 0);

    /* Installed dpkg entry reports deb */
    write_file_str(dpkg_file,
                   "Package: other\n"
                   "Status: install ok installed\n\n"
                   "Package: tailremote\n"
                   "Status: install ok installed\n\n");
    CHECK(strcmp(tr_diag_detect_pkg_source_in(pac_dir, dpkg_file), "deb") == 0);

    /* Held installed dpkg entry also reports deb */
    write_file_str(dpkg_file,
                   "Package: tailremote\n"
                   "Status: hold ok installed\n\n");
    CHECK(strcmp(tr_diag_detect_pkg_source_in(pac_dir, dpkg_file), "deb") == 0);

    /* Pacman local entry reports arch */
    CHECK(mkdir(pac_pkg, 0700) == 0);
    CHECK(strcmp(tr_diag_detect_pkg_source_in(pac_dir, dpkg_file), "arch") == 0);

    CHECK(rmdir(pac_pkg) == 0);
    CHECK(rmdir(pac_dir) == 0);
    CHECK(unlink(dpkg_file) == 0);
    CHECK(rmdir(tmpdir) == 0);
}

int main(void) {
    test_os_release_parsing();
    test_render_nodes_formatting();
    test_pkg_source_detection();
    printf("[test_diag] PASS (%d checks)\n", g_checks);
    return 0;
}
