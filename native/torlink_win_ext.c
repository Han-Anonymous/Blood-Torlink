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

/* ---------------- single instance ---------------- */

static HANDLE g_ui_mutex = NULL;
static const wchar_t TORLINK_WINDOW_TITLE[] = L"Torlink - Native Torrent Finder";

static HWND find_main_window_any(void) {
    HWND h = FindWindowW(NULL, TORLINK_WINDOW_TITLE);
    return h;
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
    if (g_tray_hwnd == h && g_tray_prev_proc) return 1;
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)tray_wndproc);
    if (!prev) return 0;
    g_tray_hwnd = h;
    g_tray_prev_proc = prev;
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
