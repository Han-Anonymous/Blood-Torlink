// Native Win32 helpers for Torlink Desktop (clipboard text).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

__declspec(dllexport) int torlink_clipboard_set(const char *utf8, size_t len) {
    if (utf8 == NULL || len == 0 || len > (size_t)16 * 1024 * 1024) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, (int)len, NULL, 0);
    if (wlen <= 0) return 0;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, ((SIZE_T)wlen + 1) * sizeof(wchar_t));
    if (mem == NULL) return 0;
    wchar_t *w = (wchar_t *)GlobalLock(mem);
    if (w == NULL) {
        GlobalFree(mem);
        return 0;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, (int)len, w, wlen);
    w[wlen] = L'\0';
    GlobalUnlock(mem);
    if (!OpenClipboard(NULL)) {
        GlobalFree(mem);
        return 0;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, mem)) {
        CloseClipboard();
        GlobalFree(mem);
        return 0;
    }
    CloseClipboard();
    return 1;
}

// ---------------------------------------------------------------------------
// Seamless self-update helpers.
//
// The running app downloads the new executable to
// %LOCALAPPDATA%\torlink\data\updates\torlink-update.exe and launches it as:
//   torlink-update.exe --apply-update <parent-pid> <target-exe> <stage-dir> <relaunch> <sha256>
// The staged (new) executable waits for the old process to exit, verifies its
// own SHA-256 digest, moves itself over the target exe (Windows allows renaming
// a running image on the same volume), deletes the staging directory, and
// optionally relaunches the target. No backup or helper files are left behind.
// ---------------------------------------------------------------------------

static wchar_t *torlink_utf8_to_wide(const char *s, size_t len) {
    if (s == NULL) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *out = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, ((size_t)n + 1) * sizeof(wchar_t));
    if (out == NULL) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, out, n);
    out[n] = L'\0';
    return out;
}

static void torlink_free_wide(wchar_t *w) {
    if (w != NULL) HeapFree(GetProcessHeap(), 0, w);
}

static int torlink_ascii_ieq(const wchar_t *a, const wchar_t *b) {
    while (*a != L'\0' && *b != L'\0') {
        wchar_t ca = *a++;
        wchar_t cb = *b++;
        if (ca >= L'A' && ca <= L'Z') ca = ca - L'A' + L'a';
        if (cb >= L'A' && cb <= L'Z') cb = cb - L'A' + L'a';
        if (ca != cb) return 0;
    }
    return *a == L'\0' && *b == L'\0';
}

static int torlink_has_sha256_prefix(const wchar_t *s) {
    static const wchar_t prefix[] = L"sha256:";
    for (int i = 0; i < 7; i++) {
        wchar_t c = s[i];
        if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
        if (c != prefix[i]) return 0;
    }
    return 1;
}

static int torlink_sha256_file_hex(const wchar_t *path, wchar_t *out, size_t cap) {
    if (cap < 65) return 0;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    PUCHAR obj = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD obj_len = 0, cb = 0, got = 0;
    UCHAR digest[32];
    int ok = 0;
    do {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) break;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof(obj_len), &cb, 0) < 0) break;
        obj = (PUCHAR)HeapAlloc(GetProcessHeap(), 0, obj_len);
        if (obj == NULL) break;
        if (BCryptCreateHash(alg, &hash, obj, obj_len, NULL, 0, 0) < 0) break;
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) break;
        BYTE buf[65536];
        int read_failed = 0;
        for (;;) {
            got = 0;
            if (!ReadFile(file, buf, (DWORD)sizeof(buf), &got, NULL)) { read_failed = 1; break; }
            if (got == 0) break;
            if (BCryptHashData(hash, buf, got, 0) < 0) { read_failed = 1; break; }
        }
        if (read_failed) break;
        if (BCryptFinishHash(hash, digest, 32, 0) < 0) break;
        static const wchar_t hexd[] = L"0123456789abcdef";
        for (int i = 0; i < 32; i++) {
            out[i * 2] = hexd[digest[i] >> 4];
            out[i * 2 + 1] = hexd[digest[i] & 15];
        }
        out[64] = L'\0';
        ok = 1;
    } while (0);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (hash != NULL) BCryptDestroyHash(hash);
    if (obj != NULL) HeapFree(GetProcessHeap(), 0, obj);
    if (alg != NULL) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static void torlink_write_update_log(const wchar_t *stage_dir, const wchar_t *text) {
    wchar_t path[4096];
    if (swprintf(path, 4096, L"%ls\\update-error.log", stage_dir) <= 0) return;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[2048];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, buf, (int)sizeof(buf), NULL, NULL);
    DWORD written = 0;
    if (n > 1) WriteFile(f, buf, (DWORD)(n - 1), &written, NULL);
    CloseHandle(f);
}

static int torlink_launch_exe(const wchar_t *path) {
    wchar_t cmd[8192];
    if (swprintf(cmd, 8192, L"\"%ls\"", path) <= 0) return 0;
    wchar_t cwd[4096];
    wcsncpy(cwd, path, 4095);
    cwd[4095] = L'\0';
    wchar_t *slash = wcsrchr(cwd, L'\\');
    if (slash != NULL) *slash = L'\0'; else cwd[0] = L'\0';
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, cwd[0] != L'\0' ? cwd : NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

__declspec(dllexport) int32_t torlink_update_spawn_helper(
    const char *staged, size_t staged_len,
    const char *stage_dir, size_t stage_dir_len,
    int32_t relaunch,
    const char *digest, size_t digest_len
) {
    wchar_t *staged_w = torlink_utf8_to_wide(staged, staged_len);
    wchar_t *stage_w = torlink_utf8_to_wide(stage_dir, stage_dir_len);
    wchar_t *digest_w = torlink_utf8_to_wide(digest, digest_len);
    int32_t result = 0;
    if (staged_w != NULL && stage_w != NULL && digest_w != NULL) {
        wchar_t exe_w[4096];
        DWORD n = GetModuleFileNameW(NULL, exe_w, 4096);
        if (n > 0 && n < 4096) {
            wchar_t cmd[16384];
            int m = swprintf(cmd, 16384, L"\"%ls\" --apply-update %lu \"%ls\" \"%ls\" %d \"%ls\"",
                staged_w, (unsigned long)GetCurrentProcessId(), exe_w, stage_w, relaunch != 0 ? 1 : 0, digest_w);
            if (m > 0 && m < 16384) {
                STARTUPINFOW si;
                ZeroMemory(&si, sizeof(si));
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi;
                ZeroMemory(&pi, sizeof(pi));
                if (CreateProcessW(staged_w, cmd, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, NULL, &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    result = 1;
                }
            }
        }
    }
    torlink_free_wide(staged_w);
    torlink_free_wide(stage_w);
    torlink_free_wide(digest_w);
    return result;
}

__declspec(dllexport) int32_t torlink_update_wait_parent(uint64_t pid, uint32_t timeout_ms) {
    if (pid == 0u) return 1;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (h == NULL) return 1;
    DWORD wr = WaitForSingleObject(h, (DWORD)timeout_ms);
    CloseHandle(h);
    return wr == WAIT_OBJECT_0 ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_update_swap(
    const char *target, size_t target_len,
    const char *stage_dir, size_t stage_dir_len,
    int32_t relaunch,
    const char *digest, size_t digest_len
) {
    wchar_t *target_w = torlink_utf8_to_wide(target, target_len);
    wchar_t *stage_w = torlink_utf8_to_wide(stage_dir, stage_dir_len);
    wchar_t *digest_w = torlink_utf8_to_wide(digest, digest_len);
    int32_t result = 0;
    if (target_w != NULL && stage_w != NULL && digest_w != NULL) {
        wchar_t self_w[4096];
        DWORD n = GetModuleFileNameW(NULL, self_w, 4096);
        if (n > 0 && n < 4096) {
            int digest_ok = 1;
            const wchar_t *want = digest_w;
            if (torlink_has_sha256_prefix(digest_w)) want = digest_w + 7;
            if (*want != L'\0') {
                wchar_t got[65];
                if (!torlink_sha256_file_hex(self_w, got, 65) || !torlink_ascii_ieq(got, want)) digest_ok = 0;
            }
            if (!digest_ok) {
                torlink_write_update_log(stage_w, L"Update digest verification failed; keeping the current version.");
                if (relaunch != 0) torlink_launch_exe(target_w);
                result = 2;
            } else {
                Sleep(120);
                if (MoveFileExW(self_w, target_w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                    wchar_t logpath[4096];
                    if (swprintf(logpath, 4096, L"%ls\\update-error.log", stage_w) > 0) DeleteFileW(logpath);
                    RemoveDirectoryW(stage_w);
                    if (relaunch != 0) {
                        result = torlink_launch_exe(target_w) ? 1 : 3;
                    } else {
                        result = 1;
                    }
                } else {
                    DWORD err = GetLastError();
                    wchar_t msg[512];
                    swprintf(msg, 512, L"Could not replace %ls (Win32 error %lu).", target_w, (unsigned long)err);
                    torlink_write_update_log(stage_w, msg);
                    if (relaunch != 0) torlink_launch_exe(target_w);
                    result = 0;
                }
            }
        }
    }
    torlink_free_wide(target_w);
    torlink_free_wide(stage_w);
    torlink_free_wide(digest_w);
    return result;
}
