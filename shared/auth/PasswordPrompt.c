#include "PasswordAuth.h"
#include <stdio.h>
#include <string.h>

static void wipe(void *ptr, size_t len) {
    volatile unsigned char *bytes = ptr;
    while (len--) *bytes++ = 0;
}

#ifdef _WIN32
#include <windows.h>
static bool read_secret(char *buf) {
    HANDLE input = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (input == INVALID_HANDLE_VALUE) return false;
    DWORD mode, count = 0;
    wchar_t text[1027] = {0};
    if (GetConsoleMode(input, &mode) &&
        SetConsoleMode(input, (mode | ENABLE_LINE_INPUT) & ~ENABLE_ECHO_INPUT)) {
        if (!ReadConsoleW(input, text, 1026, &count, NULL)) count = 0;
        SetConsoleMode(input, mode);
    }
    CloseHandle(input);
    int n = 0;
    if (count && (text[count-1] == L'\n' || text[count-1] == L'\r')) {
        while (count && (text[count-1] == L'\n' || text[count-1] == L'\r')) count--;
        n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, (int)count, buf, 1024, NULL, NULL);
    }
    wipe(text, sizeof(text));
    return n > 0 && !memchr(buf, 0, (size_t)n);
}
#else
#include <termios.h>
#include <unistd.h>
static bool read_secret(char *buf) {
    FILE *tty = fopen("/dev/tty", "r");
    if (!tty) return false;
    int fd = fileno(tty);
    struct termios orig;
    bool ok = false;
    if (tcgetattr(fd, &orig) == 0) {
        struct termios mode = orig;
        mode.c_lflag &= ~(ECHO | ECHONL | ISIG);
        if (tcsetattr(fd, TCSAFLUSH, &mode) == 0) {
            if (fgets(buf, 1026, tty)) {
                size_t n = strlen(buf);
                if (n > 1 && buf[n-1] == '\n') {
                    buf[n-1] = 0;
                    ok = !strchr(buf, '\003');
                }
            }
            tcsetattr(fd, TCSAFLUSH, &orig);
        }
    }
    fclose(tty);
    return ok;
}
#endif

bool tr_password_prompt(char *record) {
    char first[1026] = {0}, second[1026] = {0};
    fputs("New CokacRemote password: ", stderr);
    bool ok = read_secret(first);
    if (ok) {
        fputs("\nConfirm password: ", stderr);
        ok = read_secret(second) && !strcmp(first, second) &&
             tr_password_hash(first, strlen(first), record);
    }
    wipe(first, sizeof(first));
    wipe(second, sizeof(second));
    fputs(ok ? "\n" : "\nUse a terminal and enter the same password twice (at least 8 characters).\n", stderr);
    return ok;
}
