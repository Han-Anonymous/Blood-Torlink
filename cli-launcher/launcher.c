/* Console-subsystem launcher for Torlink AI CLI / MCP.
 * Spawns torlink.exe beside this executable with the same arguments, inherits
 * stdio handles (so MCP pipes work), waits for exit and returns its exit code. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <wchar.h>

static void append_quoted(wchar_t **buf, size_t *len, size_t *cap, const wchar_t *arg) {
    size_t need = wcslen(arg) * 2 + 8;
    if (*len + need + 2 > *cap) {
        *cap = (*cap + need + 128) * 2;
        *buf = (wchar_t *)realloc(*buf, *cap * sizeof(wchar_t));
        if (!*buf) exit(127);
    }
    wchar_t *p = *buf + *len;
    if (arg[0] == L'\0') {
        *p++ = L'"'; *p++ = L'"'; *p = L'\0'; *len = (size_t)(p - *buf); return;
    }
    int quote = wcspbrk(arg, L" \t\n\v\"") != NULL;
    if (quote) *p++ = L'"';
    for (const wchar_t *q = arg;; q++) {
        size_t backslashes = 0;
        while (*q == L'\\') { q++; backslashes++; }
        if (*q == L'\0') {
            if (quote) {
                for (size_t i = 0; i < backslashes * 2; i++) *p++ = L'\\';
                *p++ = L'"';
            } else {
                for (size_t i = 0; i < backslashes; i++) *p++ = L'\\';
            }
            *p = L'\0';
            *len = (size_t)(p - *buf);
            return;
        } else if (*q == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++) *p++ = L'\\';
            *p++ = L'"';
        } else {
            for (size_t i = 0; i < backslashes; i++) *p++ = L'\\';
            *p++ = *q;
        }
    }
}

__declspec(dllexport) int32_t torlink_cli_launch(void) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 1) return 1;
    wchar_t dir[4096];
    DWORD n = GetModuleFileNameW(NULL, dir, 4096);
    if (n == 0 || n >= 4096) { LocalFree(argv); return 1; }
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = L'\0'; else dir[0] = L'\0';
    wchar_t target[4200];
    int m = swprintf(target, 4200, L"%ls\\torlink.exe", dir);
    if (m <= 0 || m >= 4200) { LocalFree(argv); return 1; }
    if (GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES) { LocalFree(argv); return 127; }
    wchar_t *cmd = NULL;
    size_t len = 0, cap = 0;
    append_quoted(&cmd, &len, &cap, target);
    for (int i = 1; i < argc; i++) {
        if (len + 8 > cap) {
            cap = (cap + 256) * 2;
            cmd = (wchar_t *)realloc(cmd, cap * sizeof(wchar_t));
            if (!cmd) { LocalFree(argv); return 127; }
        }
        cmd[len++] = L' ';
        cmd[len] = L'\0';
        append_quoted(&cmd, &len, &cap, argv[i]);
    }
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(target, cmd, NULL, NULL, TRUE, 0, NULL, dir[0] ? dir : NULL, &si, &pi);
    LocalFree(argv);
    free(cmd);
    if (!ok) return 1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int32_t)code;
}
