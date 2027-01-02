/* Windows integration helpers for Torlink Desktop:
 * - DPAPI secret protection (TMDB key, Streamyfin credential)
 * - PBKDF2-HMAC-SHA256 password hashing for the Streamyfin server
 * - single-instance UI mutex + activating the existing window
 * - system tray icon, close-to-tray and balloon notifications
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

/* ---------------- DPAPI ---------------- */

__declspec(dllexport) int32_t torlink_dpapi_protect(const uint8_t *plain, size_t plain_len,
                                                     uint8_t *out, size_t out_cap) {
    if (!out || out_cap == 0 || (!plain && plain_len > 0)) return -1;
    if (plain_len > 1024 * 1024) return -1;
    DATA_BLOB in;
    in.pbData = (BYTE *)plain;
    in.cbData = (DWORD)plain_len;
    DATA_BLOB ent;
    ent.pbData = NULL;
    ent.cbData = 0;
    DATA_BLOB res;
    if (!CryptProtectData(&in, L"Torlink Desktop", &ent, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &res)) return -1;
    if ((size_t)res.cbData > out_cap) {
        LocalFree(res.pbData);
        return -1;
    }
    if (res.cbData > 0) memcpy(out, res.pbData, res.cbData);
    int32_t n = (int32_t)res.cbData;
    LocalFree(res.pbData);
    return n;
}

__declspec(dllexport) int32_t torlink_dpapi_unprotect(const uint8_t *blob, size_t blob_len,
                                                       uint8_t *out, size_t out_cap) {
    if (!out || out_cap == 0 || !blob || blob_len == 0) return -1;
    if (blob_len > 4 * 1024 * 1024) return -1;
    DATA_BLOB in;
    in.pbData = (BYTE *)blob;
    in.cbData = (DWORD)blob_len;
    DATA_BLOB ent;
    ent.pbData = NULL;
    ent.cbData = 0;
    DATA_BLOB res;
    if (!CryptUnprotectData(&in, NULL, &ent, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &res)) return -1;
    if ((size_t)res.cbData > out_cap) {
        LocalFree(res.pbData);
        return -1;
    }
    if (res.cbData > 0) memcpy(out, res.pbData, res.cbData);
    int32_t n = (int32_t)res.cbData;
    SecureZeroMemory(res.pbData, res.cbData);
    LocalFree(res.pbData);
    return n;
}

/* ---------------- PBKDF2-HMAC-SHA256 -> 64 lowercase hex chars ---------------- */

static int hex_nibble(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

__declspec(dllexport) int32_t torlink_pbkdf2_hex(const uint8_t *pw, size_t pw_len,
                                                  const char *salt_hex, size_t salt_hex_len,
                                                  char *out, size_t out_cap) {
    if (!out || out_cap < 65 || !salt_hex) return -1;
    uint8_t salt[64];
    size_t sn = 0;
    if (salt_hex_len % 2 != 0 || salt_hex_len > 128) return -1;
    for (size_t i = 0; i + 1 < salt_hex_len; i += 2) {
        int hi = hex_nibble((unsigned char)salt_hex[i]);
        int lo = hex_nibble((unsigned char)salt_hex[i + 1]);
        if (hi < 0 || lo < 0) return -1;
        salt[sn++] = (uint8_t)((hi << 4) | lo);
    }
    if (sn == 0) return -1;
    BCRYPT_ALG_HANDLE hAlg = NULL;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return -1;
    uint8_t dk[32];
    NTSTATUS st = BCryptDeriveKeyPBKDF2(hAlg, (PUCHAR)pw, (ULONG)pw_len,
                                        salt, (ULONG)sn, 120000ULL, dk, 32, 0);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (st != 0) return -1;
    static const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[(dk[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[dk[i] & 0xf];
    }
    out[64] = 0;
    SecureZeroMemory(dk, sizeof(dk));
    return 64;
}

__declspec(dllexport) int32_t torlink_secret_hmac_hex(const uint8_t *key, size_t key_len,
                                                       const uint8_t *msg, size_t msg_len,
                                                       char *out, size_t out_cap) {
    if (!out || out_cap < 65 || !key || key_len == 0 || key_len > 4096) return -1;
    if (!msg && msg_len > 0) return -1;
    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    int32_t result = -1;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) == 0) {
        if (BCryptCreateHash(hAlg, &hHash, NULL, 0, (PUCHAR)key, (ULONG)key_len, 0) == 0) {
            uint8_t digest[32];
            int ok = 1;
            if (msg_len > 0 && BCryptHashData(hHash, (PUCHAR)msg, (ULONG)msg_len, 0) != 0) ok = 0;
            if (ok && BCryptFinishHash(hHash, digest, 32, 0) == 0) {
                static const char *hex = "0123456789abcdef";
                for (int i = 0; i < 32; i++) {
                    out[i * 2] = hex[(digest[i] >> 4) & 0xf];
                    out[i * 2 + 1] = hex[digest[i] & 0xf];
                }
                out[64] = 0;
                result = 64;
                SecureZeroMemory(digest, sizeof(digest));
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
    return result;
}

/* ---------------- single instance ---------------- */

static HANDLE g_ui_mutex = NULL;
static const wchar_t TORLINK_WINDOW_TITLE[] = L"Torlink - Native Torrent Finder";

static HWND find_main_window_any(void) {
    HWND h = FindWindowW(NULL, TORLINK_WINDOW_TITLE);
    return h;
}

__declspec(dllexport) int32_t torlink_maximize_main(void) {
    HWND h = find_main_window_any();
    if (h == NULL || !IsWindow(h)) return 0;
    ShowWindow(h, SW_MAXIMIZE);
    return 1;
}

__declspec(dllexport) int32_t torlink_claim_single_instance(void) {
    if (!g_ui_mutex) {
        g_ui_mutex = CreateMutexW(NULL, TRUE, L"Local\\TorlinkMainUIInstance");
    }
    if (!g_ui_mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int i = 0; i < 30; i++) {
            HWND h = find_main_window_any();
            if (h) {
                ShowWindow(h, SW_SHOW);
                ShowWindow(h, SW_RESTORE);
                ShowWindow(h, SW_MAXIMIZE);
                SetForegroundWindow(h);
                break;
            }
            Sleep(100);
        }
        CloseHandle(g_ui_mutex);
        g_ui_mutex = NULL;
        return 0;
    }
    return 1;
}

/* ---------------- player file-drop queue ---------------- */

#define TORLINK_DROP_QUEUE_CAP 16
#define TORLINK_DROP_PATH_CAP 2048
static char g_drop_paths[TORLINK_DROP_QUEUE_CAP][TORLINK_DROP_PATH_CAP];
static int g_drop_head = 0;
static int g_drop_tail = 0;
static int g_drop_count = 0;

static void drop_push_utf8(const char *path) {
    if (path == NULL || path[0] == '\0') return;
    size_t len = strlen(path);
    if (len >= TORLINK_DROP_PATH_CAP) return;
    if (g_drop_count >= TORLINK_DROP_QUEUE_CAP) {
        g_drop_head = (g_drop_head + 1) % TORLINK_DROP_QUEUE_CAP;
        g_drop_count--;
    }
    memcpy(g_drop_paths[g_drop_tail], path, len + 1);
    g_drop_tail = (g_drop_tail + 1) % TORLINK_DROP_QUEUE_CAP;
    g_drop_count++;
}

__declspec(dllexport) void torlink_drop_push_hdrop(void *hdrop_ptr) {
    HDROP hdrop = (HDROP)hdrop_ptr;
    if (hdrop == NULL) return;
    UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
    for (UINT i = 0; i < count; i++) {
        wchar_t wpath[1024];
        if (DragQueryFileW(hdrop, i, wpath, 1024) <= 0) continue;
        char utf8[TORLINK_DROP_PATH_CAP];
        int n = WideCharToMultiByte(CP_UTF8, 0, wpath, -1, utf8, (int)sizeof(utf8), NULL, NULL);
        if (n > 1) drop_push_utf8(utf8);
    }
    DragFinish(hdrop);
}

__declspec(dllexport) int32_t torlink_drop_poll(uint8_t *out, size_t cap) {
    if (out == NULL || cap == 0 || g_drop_count <= 0) return 0;
    const char *path = g_drop_paths[g_drop_head];
    size_t len = strlen(path);
    if (len >= cap) len = cap - 1;
    memcpy(out, path, len);
    out[len] = '\0';
    g_drop_head = (g_drop_head + 1) % TORLINK_DROP_QUEUE_CAP;
    g_drop_count--;
    return (int32_t)len;
}

/* ---------------- tray icon, close-to-tray, notifications ---------------- */

#define TRAY_CALLBACK_MSG (WM_APP + 0x62)
#define TRAY_CMD_SHOW 1
#define TRAY_CMD_QUIT 2

static HWND g_tray_hwnd = NULL;
static WNDPROC g_tray_prev_proc = NULL;
static HICON g_tray_icon = NULL;
static NOTIFYICONDATAW g_tray_nid;
static int g_tray_added = 0;
static int g_close_to_tray = 0;
static int g_tray_quit = 0;

static LRESULT CALLBACK tray_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static int tray_subclass_window(HWND h) {
    if (!h) return 0;
    if (g_tray_hwnd == h && g_tray_prev_proc) {
        DragAcceptFiles(h, TRUE);
        return 1;
    }
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)tray_wndproc);
    if (!prev) return 0;
    g_tray_hwnd = h;
    g_tray_prev_proc = prev;
    DragAcceptFiles(h, TRUE);
    return 1;
}

static int tray_ensure_window(void) {
    if (g_tray_hwnd && IsWindow(g_tray_hwnd) && g_tray_prev_proc) return 1;
    HWND h = find_main_window_any();
    if (!h) return 0;
    return tray_subclass_window(h);
}

static void tray_show_window(HWND hwnd) {
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOW);
    ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

static void tray_remove_icon(void) {
    if (g_tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray_nid);
        g_tray_added = 0;
    }
}

static void tray_add_icon(void) {
    if (g_tray_added || !g_tray_hwnd) return;
    if (!g_tray_icon) {
        wchar_t exe[4096];
        DWORD n = GetModuleFileNameW(NULL, exe, 4096);
        if (n > 0 && n < 4096) {
            g_tray_icon = ExtractIconW(GetModuleHandleW(NULL), exe, 0);
            if (g_tray_icon == (HICON)1 || !g_tray_icon) g_tray_icon = NULL;
        }
        if (!g_tray_icon) g_tray_icon = LoadIconW(NULL, IDI_APPLICATION);
    }
    ZeroMemory(&g_tray_nid, sizeof(g_tray_nid));
    g_tray_nid.cbSize = sizeof(g_tray_nid);
    g_tray_nid.hWnd = g_tray_hwnd;
    g_tray_nid.uID = 1;
    g_tray_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_tray_nid.uCallbackMessage = TRAY_CALLBACK_MSG;
    g_tray_nid.hIcon = g_tray_icon;
    wcsncpy(g_tray_nid.szTip, L"Torlink Desktop", 127);
    if (Shell_NotifyIconW(NIM_ADD, &g_tray_nid)) g_tray_added = 1;
}

static void tray_show_menu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, TRAY_CMD_SHOW, L"Open Torlink");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, TRAY_CMD_QUIT, L"Quit Torlink");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(menu);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    if (cmd == TRAY_CMD_SHOW) tray_show_window(hwnd);
    else if (cmd == TRAY_CMD_QUIT) {
        g_tray_quit = 1;
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
}

static LRESULT CALLBACK tray_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DROPFILES) {
        torlink_drop_push_hdrop((void *)(uintptr_t)wp);
        return 0;
    }
    if (msg == TRAY_CALLBACK_MSG) {
        UINT ev = LOWORD(lp);
        if (ev == WM_LBUTTONDBLCLK || ev == WM_LBUTTONUP) {
            tray_show_window(hwnd);
        } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            tray_show_menu(hwnd);
        }
        return 0;
    }
    if (msg == WM_CLOSE) {
        if (g_close_to_tray && !g_tray_quit) {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        tray_remove_icon();
        return CallWindowProcW(g_tray_prev_proc, hwnd, msg, wp, lp);
    }
    if (msg == WM_DESTROY) {
        tray_remove_icon();
        return CallWindowProcW(g_tray_prev_proc, hwnd, msg, wp, lp);
    }
    return CallWindowProcW(g_tray_prev_proc, hwnd, msg, wp, lp);
}

__declspec(dllexport) int32_t torlink_tray_configure(int32_t on) {
    g_close_to_tray = on != 0;
    if (!tray_ensure_window()) return 0;
    tray_add_icon();
    return 1;
}

__declspec(dllexport) int32_t torlink_notify(const uint8_t *title, size_t title_len,
                                             const uint8_t *body, size_t body_len) {
    if (!tray_ensure_window()) return 0;
    tray_add_icon();
    if (!g_tray_added) return 0;
    NOTIFYICONDATAW nid = g_tray_nid;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    nid.szInfoTitle[0] = 0;
    nid.szInfo[0] = 0;
    if (title && title_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)title_len,
                                    nid.szInfoTitle, 63);
        if (n < 0) n = 0;
        nid.szInfoTitle[n] = 0;
    }
    if (body && body_len > 0) {
        int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)body, (int)body_len,
                                    nid.szInfo, 255);
        if (n < 0) n = 0;
        nid.szInfo[n] = 0;
    }
    return Shell_NotifyIconW(NIM_MODIFY, &nid) ? 1 : 0;
}

/* ---------------- optional FFmpeg remux helper ---------------- */

static int find_ffmpeg_w(wchar_t *out, size_t cap) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, 4096);
    if (n > 0 && n < 4096) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) *slash = 0;
        wchar_t cand[4200];
        swprintf(cand, 4200, L"%ls\\tools\\ffmpeg.exe", exe);
        if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) { wcsncpy(out, cand, cap - 1); out[cap - 1] = 0; return 1; }
        swprintf(cand, 4200, L"%ls\\ffmpeg.exe", exe);
        if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) { wcsncpy(out, cand, cap - 1); out[cap - 1] = 0; return 1; }
    }
    if (SearchPathW(NULL, L"ffmpeg.exe", NULL, (DWORD)cap, out, NULL) > 0) return 1;
    return 0;
}

__declspec(dllexport) int32_t torlink_ffmpeg_available(void) {
    wchar_t f[4096];
    return find_ffmpeg_w(f, 4096) ? 1 : 0;
}

typedef struct RemuxJob {
    wchar_t ffmpeg[4096];
    wchar_t input[2048];
    wchar_t output[2048];
} RemuxJob;

static int ffmpeg_capture_info(const wchar_t *ff, const wchar_t *input, char *buf, size_t cap) {
    if (!ff || !input || !buf || cap == 0) return 0;
    buf[0] = 0;
    wchar_t cmd[9000];
    swprintf(cmd, 9000, L"\"%ls\" -hide_banner -i \"%ls\"", ff, input);
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(ff, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); return 0; }
    WaitForSingleObject(pi.hProcess, 6000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    size_t len = 0;
    for (;;) {
        DWORD got = 0;
        if (len + 1 >= cap) break;
        if (!ReadFile(rd, buf + len, (DWORD)(cap - 1 - len), &got, NULL) || got == 0) break;
        len += got;
    }
    CloseHandle(rd);
    buf[len] = 0;
    return (int)len;
}

static int media_needs_transcode_buf(const char *buf) {
    const char *v = strstr(buf, "Video: ");
    if (!v) return 2;
    v += 7;
    while (*v == ' ') v++;
    char codec[32];
    size_t cl = 0;
    while (*v && *v != ' ' && *v != ',' && *v != '\r' && *v != '\n' && cl + 1 < sizeof(codec)) {
        codec[cl++] = (char)tolower((unsigned char)*v++);
    }
    codec[cl] = 0;
    if (cl == 0) return 2;
    char pix[32] = "";
    const char *line_end = strchr(v, '\n');
    const char *comma = strchr(v, ',');
    if (comma && (!line_end || comma < line_end)) {
        const char *q = comma + 1;
        while (*q == ' ') q++;
        size_t pl = 0;
        while (*q && *q != ',' && *q != ' ' && *q != '(' && *q != '\r' && *q != '\n' && pl + 1 < sizeof(pix)) {
            pix[pl++] = (char)tolower((unsigned char)*q++);
        }
        pix[pl] = 0;
    }
    int compatible = 0;
    if (strcmp(codec, "h264") == 0) {
        compatible = (strncmp(pix, "yuv420p", 7) == 0 || strncmp(pix, "yuvj420p", 8) == 0);
    } else if (strcmp(codec, "vp8") == 0 || strcmp(codec, "vp9") == 0 || strcmp(codec, "av1") == 0) {
        compatible = (strncmp(pix, "yuv420p", 7) == 0 && strstr(pix, "10") == NULL && strstr(pix, "12") == NULL);
    }
    return compatible ? 0 : 1;
}

static int64_t media_parse_duration_ms(const char *buf) {
    const char *d = strstr(buf, "Duration: ");
    if (!d) return 0;
    d += 10;
    int h = 0, m = 0;
    double sec = 0.0;
    if (sscanf(d, "%d:%d:%lf", &h, &m, &sec) != 3) return 0;
    if (h < 0 || m < 0 || sec < 0.0) return 0;
    return ((int64_t)h * 3600 + (int64_t)m * 60) * 1000 + (int64_t)(sec * 1000.0);
}

static int media_probe_w(const wchar_t *ff, const wchar_t *input, int64_t *duration_ms) {
    char buf[32768];
    if (duration_ms) *duration_ms = 0;
    if (ffmpeg_capture_info(ff, input, buf, sizeof(buf)) <= 0) return 2;
    if (duration_ms) *duration_ms = media_parse_duration_ms(buf);
    return media_needs_transcode_buf(buf);
}

static int media_needs_transcode_w(const wchar_t *ff, const wchar_t *input) {
    return media_probe_w(ff, input, NULL);
}

__declspec(dllexport) int32_t torlink_media_needs_transcode(const uint8_t *input, size_t input_len) {
    if (!input || input_len == 0) return 2;
    wchar_t ff[4096];
    if (!find_ffmpeg_w(ff, 4096)) return 2;
    wchar_t win[2048];
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)input, (int)input_len, win, 2047);
    if (n <= 0) return 2;
    win[n] = 0;
    return media_needs_transcode_w(ff, win);
}

/* ---------------- remux/transcode progress ---------------- */

static volatile LONG g_rm_active = 0;
static volatile LONG g_rm_done = 0;
static volatile LONG g_rm_failed = 0;
static volatile LONG g_rm_percent = 0;
static volatile LONG g_rm_out_sec = 0;
static volatile LONG g_rm_dur_sec = 0;
static volatile LONG g_rm_speed_x100 = 0;
static volatile LONG g_rm_fps_x10 = 0;
static volatile LONG g_rm_eta_sec = 0;
static volatile LONG g_rm_mode = 0; /* 0 copy, 1 CPU x264, 2 GPU encoder, 3 audio normalize */

static void remux_progress_reset(void) {
    InterlockedExchange(&g_rm_active, 1);
    InterlockedExchange(&g_rm_done, 0);
    InterlockedExchange(&g_rm_failed, 0);
    InterlockedExchange(&g_rm_percent, 0);
    InterlockedExchange(&g_rm_out_sec, 0);
    InterlockedExchange(&g_rm_speed_x100, 0);
    InterlockedExchange(&g_rm_fps_x10, 0);
    InterlockedExchange(&g_rm_eta_sec, 0);
}

__declspec(dllexport) int32_t torlink_ffmpeg_progress(uint8_t *out, size_t cap) {
    if (!out || cap == 0) return 0;
    int n = snprintf((char *)out, cap, "%ld\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld\t%ld",
                     (long)g_rm_active, (long)g_rm_done, (long)g_rm_failed,
                     (long)g_rm_percent, (long)g_rm_out_sec, (long)g_rm_dur_sec,
                     (long)g_rm_speed_x100, (long)g_rm_fps_x10, (long)g_rm_eta_sec,
                     (long)g_rm_mode);
    return n > 0 ? n : 0;
}

typedef struct {
    HANDLE h;
    int dur_sec;
} RemuxProgressReader;

static void remux_progress_line(const char *line, int dur_sec) {
    if (strncmp(line, "out_time_us=", 12) == 0 || strncmp(line, "out_time_ms=", 12) == 0) {
        long long us = atoll(line + 12);
        long sec = (long)(us / 1000000LL);
        if (sec >= 0) InterlockedExchange(&g_rm_out_sec, sec);
    } else if (strncmp(line, "speed=", 6) == 0) {
        double sp = atof(line + 6);
        if (sp > 0.0 && sp < 1000.0) InterlockedExchange(&g_rm_speed_x100, (LONG)(sp * 100.0));
    } else if (strncmp(line, "fps=", 4) == 0) {
        double fps = atof(line + 4);
        if (fps > 0.0 && fps < 1000.0) InterlockedExchange(&g_rm_fps_x10, (LONG)(fps * 10.0));
    }
    if (dur_sec > 0) {
        long out = (long)g_rm_out_sec;
        long pct = out * 100L / dur_sec;
        if (pct < 0) pct = 0;
        if (pct > 99) pct = 99;
        InterlockedExchange(&g_rm_percent, pct);
        long spx = (long)g_rm_speed_x100;
        if (spx > 0) {
            double sp = (double)spx / 100.0;
            long rem = dur_sec - out;
            if (rem < 0) rem = 0;
            long eta = (long)((double)rem / sp);
            InterlockedExchange(&g_rm_eta_sec, eta);
        }
    }
}

static DWORD WINAPI remux_progress_thread(LPVOID arg) {
    RemuxProgressReader *r = (RemuxProgressReader *)arg;
    char chunk[4096];
    char line[1024];
    size_t ll = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(r->h, chunk, sizeof(chunk), &got, NULL) || got == 0) break;
        for (DWORD i = 0; i < got; i++) {
            char c = chunk[i];
            if (c == '\r') continue;
            if (c == '\n') {
                line[ll] = 0;
                if (ll > 0) remux_progress_line(line, r->dur_sec);
                ll = 0;
            } else if (ll + 1 < sizeof(line)) {
                line[ll++] = c;
            }
        }
    }
    if (ll > 0) {
        line[ll] = 0;
        remux_progress_line(line, r->dur_sec);
    }
    return 0;
}

static int ffmpeg_has_encoder(const wchar_t *ff, const char *name) {
    wchar_t cmd[4200];
    swprintf(cmd, 4200, L"\"%ls\" -hide_banner -encoders", ff);
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(ff, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); return 0; }
    WaitForSingleObject(pi.hProcess, 6000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    char buf[32768];
    size_t len = 0;
    for (;;) {
        DWORD got = 0;
        if (len + 1 >= sizeof(buf)) break;
        if (!ReadFile(rd, buf + len, (DWORD)(sizeof(buf) - 1 - len), &got, NULL) || got == 0) break;
        len += got;
    }
    CloseHandle(rd);
    buf[len] = 0;
    return strstr(buf, name) != NULL;
}

static const wchar_t *ffmpeg_pick_hw_encoder(const wchar_t *ff) {
    if (ffmpeg_has_encoder(ff, "h264_nvenc")) return L"h264_nvenc";
    if (ffmpeg_has_encoder(ff, "h264_qsv")) return L"h264_qsv";
    if (ffmpeg_has_encoder(ff, "h264_amf")) return L"h264_amf";
    if (ffmpeg_has_encoder(ff, "h264_mf")) return L"h264_mf";
    return NULL;
}

static int remux_run_attempt(const wchar_t *ff, const wchar_t *cmd, const wchar_t *temp, const wchar_t *logp, int dur_sec, LONG mode) {
    DeleteFileW(temp);
    DeleteFileW(logp);
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE out_r = NULL, out_w = NULL;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) return 0;
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    HANDLE logh = CreateFileW(logp, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = out_w;
    si.hStdError = (logh != INVALID_HANDLE_VALUE) ? logh : out_w;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessW(NULL, (LPWSTR)cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(out_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        CloseHandle(out_r);
        if (logh != INVALID_HANDLE_VALUE) CloseHandle(logh);
        return 0;
    }
    InterlockedExchange(&g_rm_mode, mode);
    InterlockedExchange(&g_rm_out_sec, 0);
    InterlockedExchange(&g_rm_percent, 0);
    InterlockedExchange(&g_rm_speed_x100, 0);
    InterlockedExchange(&g_rm_fps_x10, 0);
    InterlockedExchange(&g_rm_eta_sec, 0);
    RemuxProgressReader rd;
    rd.h = out_r;
    rd.dur_sec = dur_sec;
    HANDLE rth = CreateThread(NULL, 0, remux_progress_thread, &rd, 0, NULL);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (rth) { WaitForSingleObject(rth, 4000); CloseHandle(rth); }
    CloseHandle(out_r);
    if (logh != INVALID_HANDLE_VALUE) CloseHandle(logh);
    int result = (code == 0 && GetFileAttributesW(temp) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    if (!result) DeleteFileW(temp);
    return result;
}

static DWORD WINAPI remux_thread_proc(LPVOID arg) {
    RemuxJob *job = (RemuxJob *)arg;
    wchar_t temp[2200], failed[2200], logp[2200], cmd[9000];
    swprintf(temp, 2200, L"%ls.part.mp4", job->output);
    swprintf(failed, 2200, L"%ls.failed", job->output);
    swprintf(logp, 2200, L"%ls.log", job->output);
    DeleteFileW(failed);
    DeleteFileW(temp);
    DeleteFileW(logp);
    int64_t dur_ms = 0;
    int transcode = media_probe_w(job->ffmpeg, job->input, &dur_ms);
    int dur_sec = (int)(dur_ms / 1000);
    if (dur_sec < 0) dur_sec = 0;
    InterlockedExchange(&g_rm_dur_sec, dur_sec);
    remux_progress_reset();
    int ok = 0;
    if (transcode == 0) {
        swprintf(cmd, 9000,
                 L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v copy -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                 job->ffmpeg, job->input, temp);
        ok = remux_run_attempt(job->ffmpeg, cmd, temp, logp, dur_sec, 0);
    } else {
        const wchar_t *hw = ffmpeg_pick_hw_encoder(job->ffmpeg);
        if (hw != NULL) {
            if (wcscmp(hw, L"h264_nvenc") == 0) {
                swprintf(cmd, 9000,
                         L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v h264_nvenc -preset p4 -tune hq -rc vbr -cq 23 -b:v 0 -pix_fmt yuv420p -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                         job->ffmpeg, job->input, temp);
            } else if (wcscmp(hw, L"h264_qsv") == 0) {
                swprintf(cmd, 9000,
                         L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v h264_qsv -global_quality 23 -pix_fmt nv12 -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                         job->ffmpeg, job->input, temp);
            } else if (wcscmp(hw, L"h264_amf") == 0) {
                swprintf(cmd, 9000,
                         L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v h264_amf -quality balanced -rc cqp -qp_i 23 -qp_p 23 -pix_fmt yuv420p -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                         job->ffmpeg, job->input, temp);
            } else {
                swprintf(cmd, 9000,
                         L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v h264_mf -rate_control quality -quality 70 -pix_fmt yuv420p -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                         job->ffmpeg, job->input, temp);
            }
            ok = remux_run_attempt(job->ffmpeg, cmd, temp, logp, dur_sec, 2);
            if (!ok) DeleteFileW(logp);
        }
        if (!ok) {
            swprintf(cmd, 9000,
                     L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" -map 0:v:0? -map 0:a:0? -sn -dn -c:v libx264 -preset veryfast -crf 20 -pix_fmt yuv420p -profile:v high -c:a aac -b:a 192k -ac 2 -movflags +faststart \"%ls\"",
                     job->ffmpeg, job->input, temp);
            ok = remux_run_attempt(job->ffmpeg, cmd, temp, logp, dur_sec, 1);
        }
    }
    if (ok) {
        if (MoveFileExW(temp, job->output, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(logp);
            InterlockedExchange(&g_rm_percent, 100);
            InterlockedExchange(&g_rm_active, 0);
            InterlockedExchange(&g_rm_done, 1);
            InterlockedExchange(&g_rm_failed, 0);
        } else {
            DeleteFileW(temp);
            ok = 0;
        }
    }
    if (!ok) {
        HANDLE h = CreateFileW(failed, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        InterlockedExchange(&g_rm_active, 0);
        InterlockedExchange(&g_rm_done, 0);
        InterlockedExchange(&g_rm_failed, 1);
    }
    free(job);
    return 0;
}

__declspec(dllexport) int32_t torlink_ffmpeg_remux(const uint8_t *input, size_t input_len,
                                                    const uint8_t *output, size_t output_len) {
    if (!input || input_len == 0 || !output || output_len == 0) return 0;
    if (input_len > 1800 || output_len > 1800) return 0;
    wchar_t win[2048], wout[2048];
    int n1 = MultiByteToWideChar(CP_UTF8, 0, (const char *)input, (int)input_len, win, 2047);
    int n2 = MultiByteToWideChar(CP_UTF8, 0, (const char *)output, (int)output_len, wout, 2047);
    if (n1 <= 0 || n2 <= 0) return 0;
    win[n1] = 0; wout[n2] = 0;
    if (GetFileAttributesW(wout) != INVALID_FILE_ATTRIBUTES) return 2;
    RemuxJob *job = (RemuxJob *)calloc(1, sizeof(RemuxJob));
    if (!job) return 0;
    if (!find_ffmpeg_w(job->ffmpeg, 4096)) { free(job); return 0; }
    wcsncpy(job->input, win, 2047);
    wcsncpy(job->output, wout, 2047);
    remux_progress_reset();
    HANDLE th = CreateThread(NULL, 0, remux_thread_proc, job, 0, NULL);
    if (!th) { free(job); return 0; }
    CloseHandle(th);
    return 1;
}

/* ---------------- optional FFmpeg audio loudness normalization ---------------- */

typedef struct {
    wchar_t ffmpeg[4096];
    wchar_t input[2048];
    wchar_t output[2048];
    int fmt; /* 0 matroska, 1 mp4, 2 mov */
} NormalizeJob;

static int normalize_fmt_from_input(const wchar_t *input) {
    const wchar_t *dot = wcsrchr(input, L'.');
    if (!dot) return -1;
    if (_wcsicmp(dot, L".mkv") == 0) return 0;
    if (_wcsicmp(dot, L".mp4") == 0 || _wcsicmp(dot, L".m4v") == 0) return 1;
    if (_wcsicmp(dot, L".mov") == 0) return 2;
    return -1;
}

static void normalize_fail_marker(const wchar_t *failed) {
    HANDLE h = CreateFileW(failed, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    InterlockedExchange(&g_rm_active, 0);
    InterlockedExchange(&g_rm_done, 0);
    InterlockedExchange(&g_rm_failed, 1);
}

static DWORD WINAPI normalize_thread_proc(LPVOID arg) {
    NormalizeJob *job = (NormalizeJob *)arg;
    wchar_t temp[2200], failed[2200], logp[2200], cmd[12000];
    swprintf(temp, 2200, L"%ls.part", job->output);
    swprintf(failed, 2200, L"%ls.failed", job->output);
    swprintf(logp, 2200, L"%ls.log", job->output);
    DeleteFileW(failed);
    DeleteFileW(temp);
    DeleteFileW(logp);
    char info[32768];
    int probe_len = ffmpeg_capture_info(job->ffmpeg, job->input, info, sizeof(info));
    int has_audio = probe_len > 0 && strstr(info, "Audio: ") != NULL;
    int64_t dur_ms = probe_len > 0 ? media_parse_duration_ms(info) : 0;
    int dur_sec = (int)(dur_ms / 1000);
    if (dur_sec < 0) dur_sec = 0;
    InterlockedExchange(&g_rm_dur_sec, dur_sec);
    remux_progress_reset();
    if (!has_audio) {
        HANDLE lh = CreateFileW(logp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (lh != INVALID_HANDLE_VALUE) {
            const char *msg = "No audio stream found in this file.\r\n";
            DWORD wrote = 0;
            WriteFile(lh, msg, (DWORD)strlen(msg), &wrote, NULL);
            CloseHandle(lh);
        }
        normalize_fail_marker(failed);
        free(job);
        return 0;
    }
    const wchar_t *fmt = job->fmt == 1 ? L"mp4" : (job->fmt == 2 ? L"mov" : L"matroska");
    const wchar_t *extra = job->fmt == 0 ? L"" : L"-movflags +faststart";
    /* Downmix before processing so multichannel sources cannot clip after the limiter.
       dynaudnorm with a target RMS evens out quiet dialogue and loud action peaks;
       the look-ahead limiter catches transients, then loudnorm brings every movie to
       a consistent -16 LUFS / -2 dBTP TV & mobile target. */
    const wchar_t *filter = L"aresample=48000:ochl=stereo,dynaudnorm=f=300:g=11:p=0.90:m=40:r=0.135,alimiter=limit=0.75:attack=5:release=80:level=0,loudnorm=I=-16:TP=-2.0:LRA=11";
    InterlockedExchange(&g_rm_mode, 3);
    int ok = 0;
    swprintf(cmd, 12000,
             L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" "
             L"-map 0:v:0? -map 0:a? -map 0:s? -map_metadata 0 -map_chapters 0 -c:v copy "
             L"-af \"%ls\" -c:a aac -b:a 192k -ar 48000 -ac 2 -c:s copy "
             L"-max_muxing_queue_size 4096 %ls -f %ls \"%ls\"",
             job->ffmpeg, job->input, filter, extra, fmt, temp);
    ok = remux_run_attempt(job->ffmpeg, cmd, temp, logp, dur_sec, 3);
    if (!ok) {
        DeleteFileW(temp);
        swprintf(cmd, 12000,
                 L"\"%ls\" -y -hide_banner -loglevel error -nostats -progress pipe:1 -i \"%ls\" "
                 L"-map 0:v:0? -map 0:a? -map_metadata 0 -map_chapters 0 -c:v copy "
                 L"-af \"%ls\" -c:a aac -b:a 192k -ar 48000 -ac 2 "
                 L"-max_muxing_queue_size 4096 %ls -f %ls \"%ls\"",
                 job->ffmpeg, job->input, filter, extra, fmt, temp);
        ok = remux_run_attempt(job->ffmpeg, cmd, temp, logp, dur_sec, 3);
    }
    if (ok) {
        if (MoveFileExW(temp, job->output, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(logp);
            InterlockedExchange(&g_rm_percent, 100);
            InterlockedExchange(&g_rm_active, 0);
            InterlockedExchange(&g_rm_done, 1);
            InterlockedExchange(&g_rm_failed, 0);
        } else {
            DeleteFileW(temp);
            ok = 0;
        }
    }
    if (!ok) normalize_fail_marker(failed);
    free(job);
    return 0;
}

__declspec(dllexport) int32_t torlink_ffmpeg_normalize(const uint8_t *input, size_t input_len,
                                                       const uint8_t *output, size_t output_len) {
    if (!input || input_len == 0 || !output || output_len == 0) return 0;
    if (input_len > 1800 || output_len > 1800) return 0;
    wchar_t win[2048], wout[2048];
    int n1 = MultiByteToWideChar(CP_UTF8, 0, (const char *)input, (int)input_len, win, 2047);
    int n2 = MultiByteToWideChar(CP_UTF8, 0, (const char *)output, (int)output_len, wout, 2047);
    if (n1 <= 0 || n2 <= 0) return 0;
    win[n1] = 0; wout[n2] = 0;
    int fmt = normalize_fmt_from_input(win);
    if (fmt < 0) return 0;
    if (GetFileAttributesW(win) == INVALID_FILE_ATTRIBUTES) return 0;
    if (_wcsicmp(win, wout) == 0) return 0;
    NormalizeJob *job = (NormalizeJob *)calloc(1, sizeof(NormalizeJob));
    if (!job) return 0;
    if (!find_ffmpeg_w(job->ffmpeg, 4096)) { free(job); return 0; }
    wcsncpy(job->input, win, 2047);
    wcsncpy(job->output, wout, 2047);
    job->fmt = fmt;
    remux_progress_reset();
    HANDLE th = CreateThread(NULL, 0, normalize_thread_proc, job, 0, NULL);
    if (!th) { free(job); return 0; }
    CloseHandle(th);
    return 1;
}

__declspec(dllexport) int32_t torlink_replace_file(const uint8_t *src, size_t src_len,
                                                  const uint8_t *dst, size_t dst_len) {
    if (!src || src_len == 0 || !dst || dst_len == 0) return 0;
    if (src_len > 1800 || dst_len > 1800) return 0;
    wchar_t sw[2048], dw[2048];
    int n1 = MultiByteToWideChar(CP_UTF8, 0, (const char *)src, (int)src_len, sw, 2047);
    int n2 = MultiByteToWideChar(CP_UTF8, 0, (const char *)dst, (int)dst_len, dw, 2047);
    if (n1 <= 0 || n2 <= 0) return 0;
    sw[n1] = 0; dw[n2] = 0;
    return MoveFileExW(sw, dw, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_open_external(const uint8_t *path, size_t path_len) {
    if (!path || path_len == 0) return 0;
    wchar_t wpath[2048];
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)path_len, wpath, 2047);
    if (n <= 0) return 0;
    wpath[n] = 0;
    if (GetFileAttributesW(wpath) == INVALID_FILE_ATTRIBUTES) return 0;
    HINSTANCE r = ShellExecuteW(NULL, L"open", wpath, NULL, NULL, SW_SHOWNORMAL);
    return ((INT_PTR)r > 32) ? 1 : 0;
}

/* ---------------- AI CLI / MCP stdio helpers ---------------- */

static HANDLE g_cli_in = INVALID_HANDLE_VALUE;
static HANDLE g_cli_out = INVALID_HANDLE_VALUE;
static unsigned char g_cli_line_buf[262144];
static size_t g_cli_line_len = 0;
static size_t g_cli_line_pos = 0;
static int g_cli_in_eof = 0;

static HANDLE cli_std_handle(DWORD which, DWORD access, const wchar_t *console_name) {
    HANDLE h = GetStdHandle(which);
    if (h != NULL && h != INVALID_HANDLE_VALUE) {
        DWORD t = GetFileType(h);
        if (t != FILE_TYPE_UNKNOWN) return h;
    }
    AttachConsole(ATTACH_PARENT_PROCESS);
    h = GetStdHandle(which);
    if (h != NULL && h != INVALID_HANDLE_VALUE) {
        DWORD t = GetFileType(h);
        if (t != FILE_TYPE_UNKNOWN) return h;
    }
    return CreateFileW(console_name, access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
}

__declspec(dllexport) int32_t torlink_cli_write(const uint8_t *buf, size_t len) {
    if (g_cli_out == INVALID_HANDLE_VALUE) {
        g_cli_out = cli_std_handle(STD_OUTPUT_HANDLE, GENERIC_WRITE, L"CONOUT$");
    }
    if (g_cli_out == INVALID_HANDLE_VALUE || g_cli_out == NULL) return 0;
    if (!buf || len == 0) return 1;
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (DWORD)((len - off) > 65536 ? 65536 : (len - off));
        DWORD wrote = 0;
        if (!WriteFile(g_cli_out, buf + off, chunk, &wrote, NULL) || wrote == 0) return 0;
        off += wrote;
    }
    return 1;
}

__declspec(dllexport) int32_t torlink_cli_read_line(uint8_t *out, size_t cap) {
    if (g_cli_in == INVALID_HANDLE_VALUE) {
        g_cli_in = cli_std_handle(STD_INPUT_HANDLE, GENERIC_READ, L"CONIN$");
    }
    if (g_cli_in == INVALID_HANDLE_VALUE || g_cli_in == NULL) return -1;
    if (!out || cap == 0) return -2;
    for (;;) {
        size_t scan = g_cli_line_pos;
        while (scan < g_cli_line_len) {
            if (g_cli_line_buf[scan] == '\n') {
                size_t n = scan - g_cli_line_pos;
                if (n > 0 && g_cli_line_buf[g_cli_line_pos + n - 1] == '\r') n--;
                if (n >= cap) {
                    g_cli_line_pos = scan + 1;
                    return -2;
                }
                if (n > 0) memcpy(out, g_cli_line_buf + g_cli_line_pos, n);
                g_cli_line_pos = scan + 1;
                return (int32_t)n;
            }
            scan++;
        }
        if (g_cli_line_pos > 0) {
            size_t rem = g_cli_line_len - g_cli_line_pos;
            if (rem > 0) memmove(g_cli_line_buf, g_cli_line_buf + g_cli_line_pos, rem);
            g_cli_line_len = rem;
            g_cli_line_pos = 0;
        }
        if (g_cli_in_eof) {
            if (g_cli_line_len > 0) {
                size_t n = g_cli_line_len;
                if (n > 0 && g_cli_line_buf[n - 1] == '\r') n--;
                if (n >= cap) { g_cli_line_len = 0; return -2; }
                if (n > 0) memcpy(out, g_cli_line_buf, n);
                g_cli_line_len = 0;
                return (int32_t)n;
            }
            return -1;
        }
        if (g_cli_line_len >= sizeof(g_cli_line_buf) - 1) {
            g_cli_line_len = 0;
            return -2;
        }
        DWORD got = 0;
        if (!ReadFile(g_cli_in, g_cli_line_buf + g_cli_line_len,
                      (DWORD)(sizeof(g_cli_line_buf) - 1 - g_cli_line_len), &got, NULL) || got == 0) {
            g_cli_in_eof = 1;
        } else {
            g_cli_line_len += got;
        }
    }
}

__declspec(dllexport) int32_t torlink_ui_running(void) {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\TorlinkMainUIInstance");
    if (h == NULL) return 0;
    CloseHandle(h);
    return 1;
}

__declspec(dllexport) int32_t torlink_launch_gui(void) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, 4096);
    if (n == 0 || n >= 4096) return 0;
    wchar_t cmd[4200];
    int m = swprintf(cmd, 4200, L"\"%ls\"", exe);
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
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL,
                        cwd[0] != L'\0' ? cwd : NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

/* ---------------- AI subscription bridge helpers (OpenCode / Hermes) ---------------- */

static int ai_path_utf8(const wchar_t *path, uint8_t *out, size_t cap) {
    if (!path || !path[0] || !out || cap == 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)out, (int)cap, NULL, NULL);
    if (n <= 0) return 0;
    return n - 1;
}

static int ai_try_file(const wchar_t *cand, uint8_t *out, size_t cap) {
    if (!cand || !cand[0]) return 0;
    if (GetFileAttributesW(cand) == INVALID_FILE_ATTRIBUTES) return 0;
    return ai_path_utf8(cand, out, cap);
}

static int ai_search_path(const wchar_t *name, uint8_t *out, size_t cap) {
    wchar_t found[4096];
    DWORD n = SearchPathW(NULL, name, NULL, 4096, found, NULL);
    if (n == 0 || n >= 4096) return 0;
    return ai_try_file(found, out, cap);
}

__declspec(dllexport) int32_t torlink_ai_find_bridge(const uint8_t *kind, size_t kind_len,
                                                      uint8_t *out, size_t out_cap) {
    if (!kind || kind_len == 0 || !out || out_cap == 0) return 0;
    char k[32];
    size_t kn = kind_len < 31 ? kind_len : 31;
    memcpy(k, kind, kn);
    k[kn] = 0;
    if (_stricmp(k, "opencode") == 0) {
        if (ai_search_path(L"opencode-cli.exe", out, out_cap) > 0) return (int32_t)strlen((char *)out);
        if (ai_search_path(L"opencode.exe", out, out_cap) > 0) return (int32_t)strlen((char *)out);
        wchar_t appdata[2048];
        DWORD an = GetEnvironmentVariableW(L"APPDATA", appdata, 2048);
        if (an > 0 && an < 2048) {
            wchar_t root[2300];
            swprintf(root, 2300, L"%ls\\rune-opencode.stable\\cli", appdata);
            wchar_t pat[2400];
            swprintf(pat, 2400, L"%ls\\*", root);
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW(pat, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                wchar_t best[512];
                best[0] = 0;
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                    if (fd.cFileName[0] == L'.') continue;
                    if (wcscmp(fd.cFileName, best) > 0) wcscpy(best, fd.cFileName);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
                if (best[0]) {
                    wchar_t cand[2600];
                    swprintf(cand, 2600, L"%ls\\%ls\\opencode-cli.exe", root, best);
                    if (ai_try_file(cand, out, out_cap) > 0) return (int32_t)strlen((char *)out);
                }
            }
        }
        wchar_t local[2048];
        DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 2048);
        if (ln > 0 && ln < 2048) {
            wchar_t cand[2300];
            swprintf(cand, 2300, L"%ls\\Programs\\opencode\\opencode.exe", local);
            if (ai_try_file(cand, out, out_cap) > 0) return (int32_t)strlen((char *)out);
            swprintf(cand, 2300, L"%ls\\Programs\\OpenCode\\opencode.exe", local);
            if (ai_try_file(cand, out, out_cap) > 0) return (int32_t)strlen((char *)out);
        }
        wchar_t home[2048];
        DWORD hn = GetEnvironmentVariableW(L"USERPROFILE", home, 2048);
        if (hn > 0 && hn < 2048) {
            wchar_t cand[2300];
            swprintf(cand, 2300, L"%ls\\.local\\bin\\opencode.exe", home);
            if (ai_try_file(cand, out, out_cap) > 0) return (int32_t)strlen((char *)out);
        }
        return 0;
    }
    if (_stricmp(k, "hermes") == 0) {
        if (ai_search_path(L"hermes.exe", out, out_cap) > 0) return (int32_t)strlen((char *)out);
        if (ai_search_path(L"hermes-agent.exe", out, out_cap) > 0) return (int32_t)strlen((char *)out);
        wchar_t local[2048];
        DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 2048);
        if (ln > 0 && ln < 2048) {
            const wchar_t *rels[] = {
                L"Microsoft\\WindowsApps\\hermes.exe",
                L"Programs\\Hermes\\hermes.exe",
                L"Programs\\Hermes Agent\\hermes.exe",
                L"hermes\\bin\\hermes.exe",
            };
            for (int i = 0; i < 4; i++) {
                wchar_t cand[2300];
                swprintf(cand, 2300, L"%ls\\%ls", local, rels[i]);
                if (ai_try_file(cand, out, out_cap) > 0) return (int32_t)strlen((char *)out);
            }
        }
        return 0;
    }
    return 0;
}

typedef struct {
    HANDLE h;
    uint8_t *buf;
    size_t cap;
} AiPipeReader;

static DWORD WINAPI ai_pipe_reader(LPVOID arg) {
    AiPipeReader *r = (AiPipeReader *)arg;
    size_t len = 0;
    for (;;) {
        if (len + 1 >= r->cap) {
            uint8_t sink[4096];
            DWORD got = 0;
            if (!ReadFile(r->h, sink, sizeof(sink), &got, NULL) || got == 0) break;
            continue;
        }
        DWORD want = (DWORD)((r->cap - 1 - len) > 8192 ? 8192 : (r->cap - 1 - len));
        DWORD got = 0;
        if (!ReadFile(r->h, r->buf + len, want, &got, NULL) || got == 0) break;
        len += got;
    }
    if (r->cap > 0) r->buf[len] = 0;
    return 0;
}

__declspec(dllexport) int32_t torlink_ai_exec(const uint8_t *exe, size_t exe_len,
                                               const uint8_t *args, size_t args_len,
                                               uint8_t *out, size_t out_cap,
                                               uint8_t *err, size_t err_cap,
                                               int32_t timeout_ms) {
    if (!exe || exe_len == 0 || !out || out_cap == 0 || !err || err_cap == 0) return -1;
    if (out_cap > 0) out[0] = 0;
    if (err_cap > 0) err[0] = 0;
    if (timeout_ms <= 0 || timeout_ms > 600000) timeout_ms = 90000;
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)exe, (int)exe_len, NULL, 0);
    if (wn <= 0) return -1;
    wchar_t *wexe = (wchar_t *)malloc(((size_t)wn + 1) * sizeof(wchar_t));
    if (!wexe) return -1;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)exe, (int)exe_len, wexe, wn);
    wexe[wn] = 0;
    wchar_t *wargs = NULL;
    if (args && args_len > 0) {
        int an = MultiByteToWideChar(CP_UTF8, 0, (const char *)args, (int)args_len, NULL, 0);
        if (an > 0) {
            wargs = (wchar_t *)malloc(((size_t)an + 1) * sizeof(wchar_t));
            if (wargs) {
                MultiByteToWideChar(CP_UTF8, 0, (const char *)args, (int)args_len, wargs, an);
                wargs[an] = 0;
            }
        }
    }
    size_t cmd_cap = wcslen(wexe) + (wargs ? wcslen(wargs) : 0) + 32;
    wchar_t *cmd = (wchar_t *)malloc(cmd_cap * sizeof(wchar_t));
    if (!cmd) { free(wexe); free(wargs); return -1; }
    if (wargs && wargs[0]) swprintf(cmd, cmd_cap, L"\"%ls\" %ls", wexe, wargs);
    else swprintf(cmd, cmd_cap, L"\"%ls\"", wexe);
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) {
        if (out_r) CloseHandle(out_r);
        if (out_w) CloseHandle(out_w);
        if (err_r) CloseHandle(err_r);
        if (err_w) CloseHandle(err_w);
        free(cmd); free(wexe); free(wargs);
        return -1;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(out_w);
    CloseHandle(err_w);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    free(cmd);
    free(wargs);
    if (!ok) {
        CloseHandle(out_r);
        CloseHandle(err_r);
        free(wexe);
        return -1;
    }
    AiPipeReader ro;
    ro.h = out_r; ro.buf = out; ro.cap = out_cap;
    AiPipeReader re;
    re.h = err_r; re.buf = err; re.cap = err_cap;
    HANDLE tho = CreateThread(NULL, 0, ai_pipe_reader, &ro, 0, NULL);
    HANDLE the = CreateThread(NULL, 0, ai_pipe_reader, &re, 0, NULL);
    DWORD wr = WaitForSingleObject(pi.hProcess, (DWORD)timeout_ms);
    int32_t result = 0;
    if (wr == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 3000);
        result = -2;
    } else {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        result = (int32_t)code;
    }
    if (tho) { WaitForSingleObject(tho, 3000); CloseHandle(tho); }
    if (the) { WaitForSingleObject(the, 3000); CloseHandle(the); }
    CloseHandle(out_r);
    CloseHandle(err_r);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    free(wexe);
    if (out_cap > 0 && out[0] == 0) out[0] = 0;
    if (err_cap > 0 && err[0] == 0) err[0] = 0;
    return result;
}

__declspec(dllexport) int32_t torlink_ai_open_login(const uint8_t *kind, size_t kind_len) {
    uint8_t path[2048];
    int n = torlink_ai_find_bridge(kind, kind_len, path, sizeof(path));
    if (n <= 0) return 0;
    char k[32];
    size_t kn = kind_len < 31 ? kind_len : 31;
    memcpy(k, kind, kn);
    k[kn] = 0;
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)path, n, NULL, 0);
    if (wn <= 0) return 0;
    wchar_t wexe[2048];
    if (wn >= 2048) return 0;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)path, n, wexe, wn);
    wexe[wn] = 0;
    wchar_t inner[4096];
    if (_stricmp(k, "opencode") == 0) swprintf(inner, 4096, L"\"%ls\" auth login", wexe);
    else swprintf(inner, 4096, L"\"%ls\" model", wexe);
    wchar_t cmd[4300];
    swprintf(cmd, 4300, L"cmd.exe /k \"%ls\"", inner);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

/* ---------------- AI cover generation + media audio language probe ---------------- */

static int32_t cover_write_bmp(const wchar_t *path, const uint8_t *bits, int w, int h) {
    int stride = (w * 3 + 3) & ~3;
    DWORD img = (DWORD)(stride * h);
    BITMAPFILEHEADER fh;
    ZeroMemory(&fh, sizeof(fh));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + img;
    BITMAPINFOHEADER ih;
    ZeroMemory(&ih, sizeof(ih));
    ih.biSize = sizeof(BITMAPINFOHEADER);
    ih.biWidth = w;
    ih.biHeight = h;
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biCompression = BI_RGB;
    ih.biSizeImage = img;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, &fh, sizeof(fh), &wrote, NULL) && WriteFile(f, &ih, sizeof(ih), &wrote, NULL) && WriteFile(f, bits, img, &wrote, NULL);
    CloseHandle(f);
    return ok ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_generate_cover(const uint8_t *path, size_t path_len,
                                                      const uint8_t *title, size_t title_len,
                                                      const uint8_t *subtitle, size_t subtitle_len,
                                                      int32_t hue) {
    if (!path || path_len == 0) return 0;
    wchar_t wpath[1024];
    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)path_len, wpath, 1023);
    if (wn <= 0) return 0;
    wpath[wn] = 0;
    wchar_t wtitle[256] = L"";
    if (title && title_len > 0) {
        int tn = MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)title_len, wtitle, 255);
        if (tn > 0) wtitle[tn] = 0; else wtitle[0] = 0;
    }
    wchar_t wsub[128] = L"";
    if (subtitle && subtitle_len > 0) {
        int sn = MultiByteToWideChar(CP_UTF8, 0, (const char *)subtitle, (int)subtitle_len, wsub, 127);
        if (sn > 0) wsub[sn] = 0; else wsub[0] = 0;
    }
    const int W = 300, H = 450;
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP hbm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dc || !hbm || !bits) {
        if (hbm) DeleteObject(hbm);
        if (dc) DeleteDC(dc);
        return 0;
    }
    HBITMAP old = (HBITMAP)SelectObject(dc, hbm);
    int pal = ((hue % 5) + 5) % 5;
    static const int accents[5][3] = {{126, 72, 214}, {52, 122, 224}, {32, 172, 154}, {226, 124, 44}, {204, 62, 136}};
    int ar = accents[pal][0], ag = accents[pal][1], ab = accents[pal][2];
    int stride = (W * 3 + 3) & ~3;
    uint8_t *px = (uint8_t *)bits;
    for (int y = 0; y < H; y++) {
        double t = (double)y / (double)(H - 1);
        int r = (int)(ar * (0.55 - 0.40 * t) + 10 * t);
        int g = (int)(ag * (0.55 - 0.40 * t) + 9 * t);
        int b = (int)(ab * (0.55 - 0.40 * t) + 20 * t);
        for (int x = 0; x < W; x++) {
            uint8_t *p = px + (size_t)y * (size_t)stride + (size_t)x * 3;
            p[0] = (uint8_t)b; p[1] = (uint8_t)g; p[2] = (uint8_t)r;
        }
    }
    for (int y = H - 26; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint8_t *p = px + (size_t)y * (size_t)stride + (size_t)x * 3;
            p[0] = (uint8_t)(ab * 0.45); p[1] = (uint8_t)(ag * 0.45); p[2] = (uint8_t)(ar * 0.45);
        }
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    HFONT tf = CreateFontW(-34, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT sf = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT bf = CreateFontW(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    RECT rc;
    rc.left = 22; rc.top = 120; rc.right = W - 22; rc.bottom = 300;
    if (wtitle[0]) {
        SelectObject(dc, tf);
        DrawTextW(dc, wtitle, -1, &rc, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
    }
    SetTextColor(dc, RGB(225, 225, 235));
    rc.left = 22; rc.top = 312; rc.right = W - 22; rc.bottom = 370;
    if (wsub[0]) {
        SelectObject(dc, sf);
        DrawTextW(dc, wsub, -1, &rc, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
    }
    SetTextColor(dc, RGB(255, 255, 255));
    rc.left = 0; rc.top = H - 22; rc.right = W - 10; rc.bottom = H - 4;
    SelectObject(dc, bf);
    DrawTextW(dc, L"AI COVER  -  TORLINK", -1, &rc, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    GdiFlush();
    int32_t ok = cover_write_bmp(wpath, (const uint8_t *)bits, W, H);
    SelectObject(dc, old);
    DeleteObject(tf); DeleteObject(sf); DeleteObject(bf);
    DeleteObject(hbm);
    DeleteDC(dc);
    return ok;
}

__declspec(dllexport) int32_t torlink_probe_audio_langs(const uint8_t *input, size_t input_len,
                                                         uint8_t *out, size_t out_cap) {
    if (!input || input_len == 0 || !out || out_cap == 0) return 0;
    if (out_cap > 0) out[0] = 0;
    wchar_t ff[4096];
    if (!find_ffmpeg_w(ff, 4096)) return 0;
    wchar_t win[2048];
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)input, (int)input_len, win, 2047);
    if (n <= 0) return 0;
    win[n] = 0;
    wchar_t cmd[9000];
    swprintf(cmd, 9000, L"\"%ls\" -hide_banner -i \"%ls\"", ff, win);
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(ff, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); return 0; }
    WaitForSingleObject(pi.hProcess, 6000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    char buf[65536];
    size_t len = 0;
    for (;;) {
        DWORD got = 0;
        if (len + 1 >= sizeof(buf)) break;
        if (!ReadFile(rd, buf + len, (DWORD)(sizeof(buf) - 1 - len), &got, NULL) || got == 0) break;
        len += got;
    }
    CloseHandle(rd);
    buf[len] = 0;
    char langs[256] = "";
    const char *p = buf;
    while ((p = strstr(p, "Audio:")) != NULL) {
        const char *eol = strchr(p, '\n');
        if (!eol) eol = p + strlen(p);
        for (const char *q = p; q + 4 < eol; q++) {
            if (q[0] != '(') continue;
            if (!isalpha((unsigned char)q[1]) || !isalpha((unsigned char)q[2]) || !isalpha((unsigned char)q[3]) || q[4] != ')') continue;
            char code[4] = { (char)tolower((unsigned char)q[1]), (char)tolower((unsigned char)q[2]), (char)tolower((unsigned char)q[3]), 0 };
            if (strstr(langs, code) == NULL) {
                if (langs[0]) strncat(langs, ",", sizeof(langs) - strlen(langs) - 1);
                strncat(langs, code, sizeof(langs) - strlen(langs) - 1);
            }
            break;
        }
        p = eol;
    }
    if (!langs[0]) {
        if (strstr(buf, "Audio:") != NULL) strcpy(langs, "und");
    }
    if (!langs[0]) return 0;
    size_t l = strlen(langs);
    if (l >= out_cap) l = out_cap - 1;
    memcpy(out, langs, l);
    out[l] = 0;
    return (int32_t)l;
}

