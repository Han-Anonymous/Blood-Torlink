// Native Win32 helpers for Torlink Desktop (clipboard text).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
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
    if (len == 0) {
        wchar_t *empty = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(wchar_t));
        if (empty != NULL) empty[0] = L'\0';
        return empty;
    }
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
                BOOL moved = MoveFileExW(self_w, target_w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                DWORD err = moved ? 0 : GetLastError();
                wchar_t old_w[4200];
                old_w[0] = L'\0';
                if (!moved) {
                    /* A background --serve or --prefetch process may still be running the
                     * installed exe. Windows blocks replacing a running image, but allows
                     * renaming it aside on the same volume; then move the new exe in. */
                    swprintf(old_w, 4200, L"%ls.old", target_w);
                    if (GetFileAttributesW(old_w) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(old_w)) {
                        swprintf(old_w, 4200, L"%ls.old2", target_w);
                        DeleteFileW(old_w);
                    }
                    if (GetFileAttributesW(target_w) != INVALID_FILE_ATTRIBUTES &&
                        MoveFileExW(target_w, old_w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                        if (MoveFileExW(self_w, target_w, MOVEFILE_WRITE_THROUGH)) {
                            moved = TRUE;
                        } else {
                            err = GetLastError();
                            MoveFileExW(old_w, target_w, MOVEFILE_REPLACE_EXISTING);
                            old_w[0] = L'\0';
                        }
                    } else {
                        err = GetLastError();
                    }
                }
                if (moved) {
                    wchar_t logpath[4096];
                    if (swprintf(logpath, 4096, L"%ls\\update-error.log", stage_w) > 0) DeleteFileW(logpath);
                    wchar_t infopath[4096];
                    if (swprintf(infopath, 4096, L"%ls\\stage.json", stage_w) > 0) DeleteFileW(infopath);
                    RemoveDirectoryW(stage_w);
                    if (old_w[0] != L'\0') DeleteFileW(old_w);
                    if (relaunch != 0) {
                        result = torlink_launch_exe(target_w) ? 1 : 3;
                    } else {
                        result = 1;
                    }
                } else {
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

// ---------------------------------------------------------------------------
// Installed-app helpers: network cost (metered detection), autostart,
// background prefetch launcher and cache management.
// ---------------------------------------------------------------------------

typedef struct TorlinkCostVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, const GUID *riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetCost)(void *This, uint32_t *cost, void *dest);
} TorlinkCostVtbl;

static const GUID TORLINK_CLSID_NetworkListManager =
    { 0xdcb00c01, 0x570f, 0x4a9b, { 0x8d, 0x69, 0x19, 0x9f, 0xdb, 0xa5, 0x72, 0x3b } };
static const GUID TORLINK_IID_INetworkCostManager =
    { 0xdcb00008, 0x570f, 0x4a9b, { 0x8d, 0x69, 0x19, 0x9f, 0xdb, 0xa5, 0x72, 0x3b } };

/// Returns Windows Network List Manager NLM_CONNECTION_COST flags, or 0xFFFFFFFF on failure.
__declspec(dllexport) uint32_t torlink_net_cost(void) {
    HRESULT ci = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    uint32_t result = 0xFFFFFFFFu;
    void *mgr = NULL;
    HRESULT hr = CoCreateInstance(&TORLINK_CLSID_NetworkListManager, NULL, CLSCTX_ALL,
                                  &TORLINK_IID_INetworkCostManager, &mgr);
    if (SUCCEEDED(hr) && mgr != NULL) {
        TorlinkCostVtbl *vt = *(TorlinkCostVtbl **)mgr;
        uint32_t cost = 0u;
        if (SUCCEEDED(vt->GetCost(mgr, &cost, NULL))) result = cost;
        vt->Release(mgr);
    }
    if (ci == S_OK || ci == S_FALSE) CoUninitialize();
    return result;
}

static int torlink_exe_dir(wchar_t *out, size_t cap) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (n == 0 || n >= 4096) return 0;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash == NULL) return 0;
    *slash = L'\0';
    if (wcslen(exe) >= cap) return 0;
    wcscpy(out, exe);
    return 1;
}

static void torlink_trim_trailing_slashes(wchar_t *s) {
    size_t n = wcslen(s);
    while (n > 0 && (s[n - 1] == L'\\' || s[n - 1] == L'/')) {
        s[n - 1] = L'\0';
        n--;
    }
}

/// 1 when Torlink is running from the directory written by the installer.
__declspec(dllexport) int32_t torlink_is_installed(void) {
    wchar_t install_dir[4096];
    DWORD size = (DWORD)(sizeof(install_dir));
    DWORD type = 0;
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Torlink", L"InstallDir",
                           RRF_RT_REG_SZ, &type, install_dir, &size);
    if (rc != ERROR_SUCCESS) return 0;
    wchar_t exe_dir[4096];
    if (!torlink_exe_dir(exe_dir, 4096)) return 0;
    torlink_trim_trailing_slashes(install_dir);
    torlink_trim_trailing_slashes(exe_dir);
    return _wcsicmp(install_dir, exe_dir) == 0 ? 1 : 0;
}

static const wchar_t TORLINK_RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t TORLINK_RUN_VALUE[] = L"Torlink Background";

__declspec(dllexport) int32_t torlink_autostart_enabled(void) {
    wchar_t cmd[4096];
    DWORD size = (DWORD)(sizeof(cmd));
    DWORD type = 0;
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, TORLINK_RUN_KEY, TORLINK_RUN_VALUE,
                           RRF_RT_REG_SZ, &type, cmd, &size);
    return (rc == ERROR_SUCCESS && cmd[0] != L'\0') ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_set_autostart(int32_t on) {
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, TORLINK_RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return 0;
    }
    LONG rc = ERROR_SUCCESS;
    if (on != 0) {
        wchar_t exe[4096];
        DWORD n = GetModuleFileNameW(NULL, exe, 4096);
        if (n == 0 || n >= 4096) {
            RegCloseKey(key);
            return 0;
        }
        wchar_t cmd[4200];
        int m = swprintf(cmd, 4200, L"\"%ls\" --prefetch", exe);
        if (m <= 0 || m >= 4200) {
            RegCloseKey(key);
            return 0;
        }
        rc = RegSetValueExW(key, TORLINK_RUN_VALUE, 0, REG_SZ, (const BYTE *)cmd,
                            (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(key, TORLINK_RUN_VALUE);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 1 : 0;
}

/// Launches the current executable with `--prefetch` (and `--force` when force != 0).
__declspec(dllexport) int32_t torlink_launch_prefetch(int32_t force) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, 4096);
    if (n == 0 || n >= 4096) return 0;
    wchar_t cmd[4200];
    int m = swprintf(cmd, 4200, L"\"%ls\" --prefetch%s", exe, force != 0 ? L" --force" : L"");
    if (m <= 0 || m >= 4200) return 0;
    wchar_t cwd[4096];
    wcscpy(cwd, exe);
    wchar_t *slash = wcsrchr(cwd, L'\\');
    if (slash != NULL) *slash = L'\0'; else cwd[0] = L'\0';
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, cwd[0] != L'\0' ? cwd : NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

static void torlink_delete_tree(const wchar_t *dir) {
    wchar_t pattern[4096];
    if (swprintf(pattern, 4096, L"%ls\\*", dir) <= 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[4096];
            if (swprintf(child, 4096, L"%ls\\%ls", dir, fd.cFileName) <= 0) continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                torlink_delete_tree(child);
                RemoveDirectoryW(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

static void torlink_cache_root(wchar_t *out, size_t cap) {
    wchar_t local[1024];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 1024);
    if (n == 0 || n >= 1024) local[0] = L'\0';
    if (local[0] != L'\0') {
        swprintf(out, cap, L"%ls\\torlink\\cache", local);
    } else {
        swprintf(out, cap, L"torlink-cache");
    }
}

/// Deletes the entire %LOCALAPPDATA%\torlink\cache tree.
__declspec(dllexport) int32_t torlink_clear_cache(void) {
    wchar_t root[2048];
    torlink_cache_root(root, 2048);
    torlink_delete_tree(root);
    return 1;
}

/// Deletes only cached TMDB metadata (keeps cached images).
__declspec(dllexport) int32_t torlink_clear_tmdb_cache(void) {
    wchar_t root[2048];
    torlink_cache_root(root, 2048);
    wchar_t meta[2100];
    swprintf(meta, 2100, L"%ls\\meta", root);
    torlink_delete_tree(meta);
    return 1;
}
