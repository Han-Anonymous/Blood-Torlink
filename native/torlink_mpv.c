/* Native embedded mpv player bridge for Torlink Desktop.
 *
 * Torlink bundles mpv.exe (which statically includes FFmpeg, libass and the
 * hardware decode stack) in tools\mpv.exe. For Local Library files the app
 * launches mpv as an owned overlay window and talks to it through its JSON IPC
 * named pipe. mpv decodes MKV/HEVC 10-bit/AV1/EAC3 and more directly, so local
 * files start instantly without an FFmpeg remux/transcode pass.
 */
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

extern void *torlink_get_main_hwnd(void);
extern void torlink_set_os_fullscreen(int32_t on);
extern void torlink_drop_push_hdrop(void *hdrop_ptr);

/* State bits mirror torlink_webview.c so main.blood can use the same flags. */
#define MPV_FLAG_READY 1u
#define MPV_FLAG_LOADING 2u
#define MPV_FLAG_FAILED 4u
#define MPV_FLAG_FOUND 8u
#define MPV_FLAG_PLAYING 16u
#define MPV_FLAG_PAUSED 32u
#define MPV_FLAG_ENDED 64u
#define MPV_FLAG_FULLSCREEN 128u
#define MPV_FLAG_EXIT_FS 256u
#define MPV_FLAG_CLOSED 512u

static HWND g_main = NULL;
static HWND g_host = NULL;
static int g_class_registered = 0;
static int g_open = 0;
static int g_standalone = 0;
static int g_closed = 0;
static int g_focus_once = 0;
static wchar_t g_window_title[512] = L"Torlink Player";
static volatile LONG g_custom_fs = 0;
static int g_margin_l = 194;
static int g_margin_t = 111;
static int g_margin_r = 0;
static int g_margin_b = 90;
static RECT g_last_rect;
static int g_have_last_rect = 0;

static HANDLE g_proc = NULL;
static HANDLE g_thread = NULL;
static DWORD g_pid = 0;
static HANDLE g_pipe_r = INVALID_HANDLE_VALUE;
static HANDLE g_pipe_w = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_pipe_cs;
static int g_pipe_cs_ready = 0;
static volatile LONG g_pipe_stop = 0;
static wchar_t g_pipe_name[256];
static unsigned int g_pipe_seq = 0;
/* Sub-add commands issued before mpv's IPC pipe is ready are queued and
   flushed by the reader thread as soon as the pipe opens. */
static char g_pending_sub_lines[8][4096];
static int g_pending_sub_count = 0;

static volatile LONG g_loading = 0;
static volatile LONG g_failed = 0;
static volatile LONG g_found = 0;
static volatile LONG g_paused = 0;
static volatile LONG g_ended = 0;
static volatile LONG g_core_idle = 1;
static volatile LONG64 g_time_ms = 0;
static volatile LONG64 g_dur_ms = 0;
static volatile LONG g_pending_fs = -1;
static volatile LONG g_osc_shown = 0;
static POINT g_last_cursor;
static int g_have_cursor = 0;
static ULONGLONG g_last_cursor_tick = 0;
static WNDPROC g_prev_main_proc = NULL;
static HWND g_key_hook_hwnd = NULL;

static void mpv_apply_bounds(void);
static void mpv_send_line(const char *line);
static void mpv_set_fullscreen_internal(int want, int echo);
static BOOL CALLBACK mpv_focus_enum_cb(HWND hwnd, LPARAM lp);

static BOOL CALLBACK mpv_enum_main_cb(HWND hwnd, LPARAM lp) {
    (void)lp;
    if (!IsWindowVisible(hwnd)) return TRUE;
    if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    wchar_t cls[64];
    cls[0] = L'\0';
    if (GetClassNameW(hwnd, cls, 64) > 0) {
        if (wcscmp(cls, L"TorlinkWV2Host") == 0 || wcscmp(cls, L"TorlinkMpvHost") == 0) return TRUE;
    }
    if (GetWindowTextLengthW(hwnd) > 0) {
        g_main = hwnd;
        return FALSE;
    }
    return TRUE;
}

static LRESULT CALLBACK mpv_main_key_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_open && msg == WM_KEYDOWN) {
        int repeat = (lp & 0x40000000) != 0;
        if (wp == VK_SPACE && !repeat) {
            mpv_send_line("{\"command\":[\"cycle\",\"pause\"]}");
            return 0;
        }
        if (wp == VK_LEFT && !repeat) {
            mpv_send_line("{\"command\":[\"seek\",-10,\"relative+exact\"]}");
            return 0;
        }
        if (wp == VK_RIGHT && !repeat) {
            mpv_send_line("{\"command\":[\"seek\",10,\"relative+exact\"]}");
            return 0;
        }
        if (wp == VK_ESCAPE && InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0) {
            InterlockedExchange(&g_pending_fs, 0);
            return 0;
        }
    }
    if (g_prev_main_proc != NULL) return CallWindowProcW(g_prev_main_proc, hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void mpv_install_key_hook(HWND main) {
    if (main == NULL || !IsWindow(main)) return;
    if (g_key_hook_hwnd == main) return;
    if (g_key_hook_hwnd != NULL && IsWindow(g_key_hook_hwnd) && g_prev_main_proc != NULL) {
        SetWindowLongPtrW(g_key_hook_hwnd, GWLP_WNDPROC, (LONG_PTR)g_prev_main_proc);
    }
    g_prev_main_proc = (WNDPROC)SetWindowLongPtrW(main, GWLP_WNDPROC, (LONG_PTR)mpv_main_key_proc);
    g_key_hook_hwnd = main;
}

static HWND mpv_find_main_hwnd(void) {
    if (g_main != NULL && IsWindow(g_main)) return g_main;
    g_main = (HWND)torlink_get_main_hwnd();
    if (g_main != NULL && IsWindow(g_main)) return g_main;
    g_main = NULL;
    EnumWindows(mpv_enum_main_cb, 0);
    return g_main;
}

static int mpv_file_ok(const wchar_t *path) {
    if (path == NULL || path[0] == L'\0') return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return 0;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 0;
    uint64_t size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    if (size < 10u * 1024u * 1024u) return 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    unsigned char hdr[2] = { 0, 0 };
    DWORD got = 0;
    BOOL ok = ReadFile(h, hdr, 2, &got, NULL);
    CloseHandle(h);
    return ok && got == 2 && hdr[0] == 'M' && hdr[1] == 'Z';
}

static int mpv_find_exe(wchar_t *out, size_t cap) {
    if (out == NULL || cap < 16) return 0;
    out[0] = L'\0';
    wchar_t env[4096];
    DWORD n = GetEnvironmentVariableW(L"TORLINK_MPV", env, 4096);
    if (n > 0 && n < 4096 && mpv_file_ok(env)) {
        wcsncpy(out, env, cap - 1);
        out[cap - 1] = L'\0';
        return 1;
    }
    wchar_t exe[4096];
    DWORD m = GetModuleFileNameW(NULL, exe, 4096);
    if (m > 0 && m < 4096) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash != NULL) {
            *slash = L'\0';
            wchar_t cand[4096];
            swprintf(cand, 4096, L"%ls\\tools\\mpv.exe", exe);
            if (mpv_file_ok(cand)) { wcsncpy(out, cand, cap - 1); out[cap - 1] = L'\0'; return 1; }
            swprintf(cand, 4096, L"%ls\\mpv.exe", exe);
            if (mpv_file_ok(cand)) { wcsncpy(out, cand, cap - 1); out[cap - 1] = L'\0'; return 1; }
        }
    }
    wchar_t local[4096];
    DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 4096);
    if (ln > 0 && ln < 4096) {
        wchar_t cand[4096];
        swprintf(cand, 4096, L"%ls\\torlink\\tools\\mpv.exe", local);
        if (mpv_file_ok(cand)) { wcsncpy(out, cand, cap - 1); out[cap - 1] = L'\0'; return 1; }
    }
    return 0;
}

static int mpv_utf8_to_wide(const char *s, size_t len, wchar_t *out, size_t cap) {
    if (s == NULL || len == 0 || out == NULL || cap < 2) return 0;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, (int)len, out, (int)(cap - 1));
    if (n <= 0) return 0;
    out[n] = L'\0';
    return n;
}

static BOOL CALLBACK mpv_fit_child_cb(HWND child, LPARAM lp) {
    RECT *rc = (RECT *)lp;
    /* mpv's embedded video window starts disabled (WS_DISABLED), which makes
       WindowFromPoint skip it and sends OSC mouse clicks to the host instead.
       Enable it so on-screen controls receive mouse input. */
    if (!IsWindowEnabled(child)) EnableWindow(child, TRUE);
    if (rc != NULL && rc->right > 0 && rc->bottom > 0) {
        RECT cr;
        if (!GetClientRect(child, &cr) || cr.right != rc->right || cr.bottom != rc->bottom) {
            SetWindowPos(child, NULL, 0, 0, rc->right, rc->bottom, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
    return TRUE;
}

static void mpv_fit_children(void) {
    if (g_host == NULL || !IsWindow(g_host)) return;
    RECT rc;
    GetClientRect(g_host, &rc);
    if (rc.right > 0 && rc.bottom > 0) EnumChildWindows(g_host, mpv_fit_child_cb, (LPARAM)&rc);
}

static LRESULT CALLBACK mpv_host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_DROPFILES:
        torlink_drop_push_hdrop((void *)(uintptr_t)wp);
        return 0;
    case WM_SIZE:
        mpv_fit_children();
        return 0;
    case WM_TIMER:
        if (wp == 1u) {
            mpv_apply_bounds();
            mpv_fit_children();
        }
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE:
        if (g_main != NULL && IsWindow(g_main)) PostMessageW(g_main, WM_CLOSE, 0, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int mpv_ensure_host(void) {
    if (g_host != NULL && IsWindow(g_host)) return 1;
    if (g_main == NULL || !IsWindow(g_main)) return 0;
    if (!g_class_registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = mpv_host_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"TorlinkMpvHost";
        if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
        g_class_registered = 1;
    }
    /* Owned WS_POPUP overlay like the WebView2 host. WS_EX_NOACTIVATE keeps
       keyboard focus on the main Torlink window (Esc exits fullscreen) while
       mpv still receives mouse input for its OSC controls. */
    g_host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TorlinkMpvHost", L"", WS_POPUP,
                             0, 0, 16, 16, g_main, NULL, GetModuleHandleW(NULL), NULL);
    if (g_host == NULL) return 0;
    DragAcceptFiles(g_host, TRUE);
    ShowWindow(g_host, SW_HIDE);
    SetTimer(g_host, 1, 16, NULL);
    return 1;
}

static void mpv_apply_bounds(void) {
    if (g_standalone) {
        if (g_host != NULL && IsWindow(g_host) && IsWindowVisible(g_host)) ShowWindow(g_host, SW_HIDE);
        return;
    }
    if (g_host == NULL || !IsWindow(g_host) || g_main == NULL || !IsWindow(g_main)) return;
    if (!g_open) {
        if (IsWindowVisible(g_host)) ShowWindow(g_host, SW_HIDE);
        return;
    }
    if (IsIconic(g_main) || !IsWindowVisible(g_main)) {
        if (IsWindowVisible(g_host)) ShowWindow(g_host, SW_HIDE);
        return;
    }
    HWND fg = GetForegroundWindow();
    int active = fg == g_main || fg == g_host || (fg != NULL && IsChild(g_host, fg));
    if (!active) return;
    RECT cr;
    GetClientRect(g_main, &cr);
    int cw = cr.right - cr.left;
    int ch = cr.bottom - cr.top;
    if (cw < 1 || ch < 1) return;
    UINT dpi = 96;
    typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
    PFN_GetDpiForWindow fn = (PFN_GetDpiForWindow)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (fn != NULL) {
        UINT d = fn(g_main);
        if (d >= 72) dpi = d;
    }
    float scale = (float)dpi / 96.0f;
    int x = 0, y = 0, w = cw, h = ch;
    if (!g_custom_fs) {
        x = (int)((float)g_margin_l * scale + 0.5f);
        y = (int)((float)g_margin_t * scale + 0.5f);
        int rw = (int)((float)(g_margin_l + g_margin_r) * scale + 0.5f);
        int rh = (int)((float)(g_margin_t + g_margin_b) * scale + 0.5f);
        w = cw - rw;
        h = ch - rh;
        if (w < 100) w = 100;
        if (h < 100) h = 100;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    POINT pt = { x, y };
    ClientToScreen(g_main, &pt);
    RECT nr = { pt.x, pt.y, pt.x + w, pt.y + h };
    int visible = IsWindowVisible(g_host) ? 1 : 0;
    if (!g_have_last_rect || !visible || nr.left != g_last_rect.left || nr.top != g_last_rect.top ||
        nr.right != g_last_rect.right || nr.bottom != g_last_rect.bottom) {
        SetWindowPos(g_host, HWND_TOP, nr.left, nr.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_last_rect = nr;
        g_have_last_rect = 1;
        mpv_fit_children();
    }
}

static void mpv_write_handle(HANDLE h, const char *line) {
    if (h == INVALID_HANDLE_VALUE || line == NULL) return;
    DWORD wrote = 0;
    WriteFile(h, line, (DWORD)strlen(line), &wrote, NULL);
    char nl = '\n';
    WriteFile(h, &nl, 1, &wrote, NULL);
}

static void mpv_send_line(const char *line) {
    if (line == NULL || !g_pipe_cs_ready) return;
    EnterCriticalSection(&g_pipe_cs);
    if (g_pipe_w != INVALID_HANDLE_VALUE) {
        mpv_write_handle(g_pipe_w, line);
        /* Drain command replies so the reply pipe buffer can never fill. */
        DWORD avail = 0;
        while (PeekNamedPipe(g_pipe_w, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            char tmp[512];
            DWORD want = avail < (DWORD)sizeof(tmp) ? avail : (DWORD)sizeof(tmp);
            DWORD got = 0;
            if (!ReadFile(g_pipe_w, tmp, want, &got, NULL) || got == 0) break;
        }
    }
    LeaveCriticalSection(&g_pipe_cs);
}

static const char *mpv_data_after(const char *line, const char *name) {
    const char *p = strstr(line, name);
    if (p == NULL) return NULL;
    const char *d = strstr(p, "\"data\":");
    if (d == NULL) return NULL;
    d += 7;
    while (*d == ' ' || *d == '\t') d++;
    return d;
}

static int mpv_json_bool(const char *line, const char *name, int *out) {
    const char *d = mpv_data_after(line, name);
    if (d == NULL) return 0;
    if (strncmp(d, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(d, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}

static int mpv_json_num(const char *line, const char *name, double *out) {
    const char *d = mpv_data_after(line, name);
    if (d == NULL || strncmp(d, "null", 4) == 0) return 0;
    char *end = NULL;
    double v = strtod(d, &end);
    if (end == d) return 0;
    *out = v;
    return 1;
}

static void mpv_handle_line(const char *line) {
    if (line == NULL || line[0] == '\0') return;
    if (strstr(line, "\"event\":\"file-loaded\"") != NULL) {
        InterlockedExchange(&g_loading, 0);
        InterlockedExchange(&g_failed, 0);
        InterlockedExchange(&g_found, 1);
        InterlockedExchange(&g_ended, 0);
        return;
    }
    if (strstr(line, "\"event\":\"start-file\"") != NULL) {
        InterlockedExchange(&g_loading, 1);
        InterlockedExchange(&g_failed, 0);
        InterlockedExchange(&g_found, 0);
        InterlockedExchange(&g_paused, 0);
        InterlockedExchange(&g_ended, 0);
        InterlockedExchange(&g_core_idle, 1);
        InterlockedExchange64(&g_time_ms, 0);
        InterlockedExchange64(&g_dur_ms, 0);
        return;
    }
    if (strstr(line, "\"event\":\"end-file\"") != NULL) {
        InterlockedExchange(&g_loading, 0);
        InterlockedExchange(&g_core_idle, 1);
        if (strstr(line, "\"reason\":\"error\"") != NULL) {
            InterlockedExchange(&g_failed, 1);
            InterlockedExchange(&g_found, 0);
        } else if (strstr(line, "\"reason\":\"eof\"") != NULL) {
            InterlockedExchange(&g_ended, 1);
        }
        return;
    }
    if (strstr(line, "\"event\":\"property-change\"") == NULL) return;
    double num = 0.0;
    int b = 0;
    if (mpv_json_num(line, "\"name\":\"time-pos\"", &num)) {
        if (num < 0.0) num = 0.0;
        InterlockedExchange64(&g_time_ms, (LONG64)(num * 1000.0 + 0.5));
    } else if (mpv_json_num(line, "\"name\":\"duration\"", &num)) {
        if (num < 0.0) num = 0.0;
        InterlockedExchange64(&g_dur_ms, (LONG64)(num * 1000.0 + 0.5));
    } else if (mpv_json_bool(line, "\"name\":\"pause\"", &b)) {
        InterlockedExchange(&g_paused, b ? 1 : 0);
    } else if (mpv_json_bool(line, "\"name\":\"eof-reached\"", &b)) {
        InterlockedExchange(&g_ended, b ? 1 : 0);
        if (!b) InterlockedExchange(&g_failed, 0);
    } else if (mpv_json_bool(line, "\"name\":\"core-idle\"", &b)) {
        InterlockedExchange(&g_core_idle, b ? 1 : 0);
    } else if (mpv_json_bool(line, "\"name\":\"fullscreen\"", &b)) {
        int want = b ? 1 : 0;
        int cur = InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0 ? 1 : 0;
        if (want != cur) InterlockedExchange(&g_pending_fs, want);
    }
}

typedef struct MpvReaderArg {
    wchar_t pipe[256];
} MpvReaderArg;

static DWORD WINAPI mpv_reader_thread(LPVOID arg) {
    MpvReaderArg *a = (MpvReaderArg *)arg;
    if (a == NULL) return 0;
    wchar_t pipe_name[256];
    wcsncpy(pipe_name, a->pipe, 255);
    pipe_name[255] = L'\0';
    free(a);

    HANDLE h = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 200; i++) {
        if (InterlockedCompareExchange(&g_pipe_stop, 0, 0) != 0) break;
        h = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        Sleep(50);
    }
    if (h == INVALID_HANDLE_VALUE) return 0;

    HANDLE wh = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 40; i++) {
        wh = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (wh != INVALID_HANDLE_VALUE) break;
        if (InterlockedCompareExchange(&g_pipe_stop, 0, 0) != 0) break;
        Sleep(25);
    }
    if (wh == INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return 0;
    }

    EnterCriticalSection(&g_pipe_cs);
    if (InterlockedCompareExchange(&g_pipe_stop, 0, 0) != 0) {
        LeaveCriticalSection(&g_pipe_cs);
        CloseHandle(wh);
        CloseHandle(h);
        return 0;
    }
    g_pipe_r = h;
    g_pipe_w = wh;
    for (int i = 0; i < g_pending_sub_count; i++) {
        mpv_write_handle(h, g_pending_sub_lines[i]);
    }
    g_pending_sub_count = 0;
    LeaveCriticalSection(&g_pipe_cs);

    static const char *obs[] = {
        "{\"command\":[\"observe_property\",1,\"time-pos\"]}",
        "{\"command\":[\"observe_property\",2,\"duration\"]}",
        "{\"command\":[\"observe_property\",3,\"pause\"]}",
        "{\"command\":[\"observe_property\",4,\"eof-reached\"]}",
        "{\"command\":[\"observe_property\",5,\"core-idle\"]}",
        "{\"command\":[\"observe_property\",6,\"fullscreen\"]}",
    };
    for (size_t i = 0; i < sizeof(obs) / sizeof(obs[0]); i++) {
        mpv_write_handle(h, obs[i]);
    }
    mpv_write_handle(h, "{\"command\":[\"script-message\",\"osc-show\"]}");
    InterlockedExchange(&g_osc_shown, 1);
    g_last_cursor_tick = GetTickCount64();
    g_have_cursor = 0;

    char line[8192];
    size_t len = 0;
    char chunk[1024];
    for (;;) {
        if (InterlockedCompareExchange(&g_pipe_stop, 0, 0) != 0) break;
        DWORD got = 0;
        BOOL ok = ReadFile(h, chunk, (DWORD)sizeof(chunk), &got, NULL);
        if (!ok || got == 0) break;
        for (DWORD i = 0; i < got; i++) {
            char c = chunk[i];
            if (c == '\n') {
                line[len] = '\0';
                if (len > 0 && line[len - 1] == '\r') line[len - 1] = '\0';
                mpv_handle_line(line);
                len = 0;
            } else if (len + 1 < sizeof(line)) {
                line[len++] = c;
            } else {
                len = 0;
            }
        }
    }

    EnterCriticalSection(&g_pipe_cs);
    int close_h = (g_pipe_r == h);
    if (close_h) g_pipe_r = INVALID_HANDLE_VALUE;
    int close_w = (wh != INVALID_HANDLE_VALUE && g_pipe_w == wh);
    if (close_w) g_pipe_w = INVALID_HANDLE_VALUE;
    LeaveCriticalSection(&g_pipe_cs);
    if (close_w) CloseHandle(wh);
    if (close_h) CloseHandle(h);
    return 0;
}

static void mpv_reset_state(void) {
    InterlockedExchange(&g_pending_fs, -1);
    InterlockedExchange(&g_osc_shown, 0);
    g_have_cursor = 0;
    g_last_cursor_tick = 0;
    InterlockedExchange(&g_loading, 0);
    InterlockedExchange(&g_failed, 0);
    InterlockedExchange(&g_found, 0);
    InterlockedExchange(&g_paused, 0);
    InterlockedExchange(&g_ended, 0);
    InterlockedExchange(&g_core_idle, 1);
    InterlockedExchange64(&g_time_ms, 0);
    InterlockedExchange64(&g_dur_ms, 0);
    g_pending_sub_count = 0;
    g_closed = 0;
    g_focus_once = 0;
}

static void mpv_stop_process(void) {
    InterlockedExchange(&g_pipe_stop, 1);
    if (g_pipe_w != INVALID_HANDLE_VALUE) {
        mpv_send_line("{\"command\":[\"quit\"]}");
    }
    if (g_proc != NULL) {
        if (WaitForSingleObject(g_proc, 700) != WAIT_OBJECT_0) {
            TerminateProcess(g_proc, 0);
            WaitForSingleObject(g_proc, 500);
        }
    }
    if (g_thread != NULL) {
        WaitForSingleObject(g_thread, 1200);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    if (g_pipe_cs_ready) {
        EnterCriticalSection(&g_pipe_cs);
        if (g_pipe_r != INVALID_HANDLE_VALUE) {
            CloseHandle(g_pipe_r);
            g_pipe_r = INVALID_HANDLE_VALUE;
        }
        if (g_pipe_w != INVALID_HANDLE_VALUE) {
            CloseHandle(g_pipe_w);
            g_pipe_w = INVALID_HANDLE_VALUE;
        }
        LeaveCriticalSection(&g_pipe_cs);
    }
    if (g_proc != NULL) {
        CloseHandle(g_proc);
        g_proc = NULL;
    }
    g_pid = 0;
    g_pipe_name[0] = L'\0';
    mpv_reset_state();
}

static int mpv_append_w(wchar_t *buf, size_t cap, size_t *len, const wchar_t *text) {
    size_t n = wcslen(text);
    if (*len + n + 1 >= cap) return 0;
    wmemcpy(buf + *len, text, n);
    *len += n;
    buf[*len] = L'\0';
    return 1;
}

static int mpv_append_quoted(wchar_t *buf, size_t cap, size_t *len, const wchar_t *text) {
    if (!mpv_append_w(buf, cap, len, L"\"")) return 0;
    if (!mpv_append_w(buf, cap, len, text)) return 0;
    return mpv_append_w(buf, cap, len, L"\"");
}

static int mpv_json_escape(const uint8_t *src, size_t len, char *out, size_t cap) {
    if (out == NULL || cap < 2) return 0;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = src[i];
        if (c == '"' || c == '\\') {
            if (o + 2 >= cap) return 0;
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c == '\n') {
            if (o + 2 >= cap) return 0;
            out[o++] = '\\'; out[o++] = 'n';
        } else if (c == '\r') {
            if (o + 2 >= cap) return 0;
            out[o++] = '\\'; out[o++] = 'r';
        } else if (c == '\t') {
            if (o + 2 >= cap) return 0;
            out[o++] = '\\'; out[o++] = 't';
        } else if (c < 0x20u) {
            if (o + 6 >= cap) return 0;
            snprintf(out + o, cap - o, "\\u%04x", (unsigned)c);
            o += 6;
        } else {
            if (o + 1 >= cap) return 0;
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
    return 1;
}

/* ---------------- exported FFI ---------------- */

__declspec(dllexport) int32_t torlink_mpv_available(void) {
    wchar_t exe[4096];
    return mpv_find_exe(exe, 4096) ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_mpv_play(const uint8_t *path, size_t path_len,
                                               uint64_t start_ms,
                                               const uint8_t *alang, size_t alang_len,
                                               const uint8_t *subs, size_t subs_len) {
    if (path == NULL || path_len == 0 || path_len > 1800) return 0;
    if (!g_pipe_cs_ready) {
        InitializeCriticalSection(&g_pipe_cs);
        g_pipe_cs_ready = 1;
    }
    wchar_t file_w[2048];
    if (mpv_utf8_to_wide((const char *)path, path_len, file_w, 2048) <= 0) return 0;
    wchar_t mpv_exe[4096];
    if (!mpv_find_exe(mpv_exe, 4096)) return 0;
    HWND main = mpv_find_main_hwnd();
    if (main == NULL) return 0;
    g_main = main;
    mpv_install_key_hook(main);
    if (!mpv_ensure_host()) return 0;

    mpv_stop_process();
    if (InterlockedExchange(&g_custom_fs, 0) != 0 && !g_standalone) torlink_set_os_fullscreen(0);
    g_open = 1;
    g_have_last_rect = 0;
    InterlockedExchange(&g_pipe_stop, 0);
    mpv_reset_state();
    InterlockedExchange(&g_loading, 1);

    g_pipe_seq += 1u;
    swprintf(g_pipe_name, 256, L"\\\\.\\pipe\\torlink-mpv-%lu-%u", (unsigned long)GetCurrentProcessId(), g_pipe_seq);

    wchar_t cmd[12000];
    size_t clen = 0;
    cmd[0] = L'\0';
    if (!mpv_append_quoted(cmd, 12000, &clen, mpv_exe)) return 0;
    if (!mpv_append_w(cmd, 12000, &clen,
                      L" --no-config --no-terminal --idle=yes --keep-open=yes --force-window=yes"
                      L" --no-resume-playback --save-position-on-quit=no --hwdec=auto-safe"
                      L" --sub-auto=fuzzy --osc=yes --cursor-autohide=1000"
                      L" --drag-and-drop=no --input-builtin-drag-and-drop=no"
                      L" --script-opts=osc-visibility=auto")) return 0;

    wchar_t opt[512];
    if (g_standalone) {
        if (!mpv_append_w(cmd, 12000, &clen, L" --autofit=1280x720 --title=")) return 0;
        wchar_t safe_title[512];
        size_t ti = 0;
        for (; ti + 1 < 512 && g_window_title[ti] != L'\0'; ti++) {
            wchar_t c = g_window_title[ti];
            if (c == L'"' || c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
            safe_title[ti] = c;
        }
        safe_title[ti] = L'\0';
        if (ti == 0) wcscpy(safe_title, L"Torlink Player");
        if (!mpv_append_quoted(cmd, 12000, &clen, safe_title)) return 0;
    } else {
        swprintf(opt, 512, L" --wid=%llu", (unsigned long long)(uintptr_t)g_host);
        if (!mpv_append_w(cmd, 12000, &clen, opt)) return 0;
    }
    swprintf(opt, 512, L" --input-ipc-server=%ls", g_pipe_name);
    if (!mpv_append_w(cmd, 12000, &clen, opt)) return 0;
    if (start_ms > 5000ULL) {
        swprintf(opt, 512, L" --start=%.3f", (double)start_ms / 1000.0);
        if (!mpv_append_w(cmd, 12000, &clen, opt)) return 0;
    }
    if (alang != NULL && alang_len > 0 && alang_len < 200) {
        wchar_t alang_w[256];
        if (mpv_utf8_to_wide((const char *)alang, alang_len, alang_w, 256) > 0) {
            if (!mpv_append_w(cmd, 12000, &clen, L" --alang=")) return 0;
            if (!mpv_append_w(cmd, 12000, &clen, alang_w)) return 0;
        }
    }
    if (subs != NULL && subs_len > 0) {
        size_t pos = 0;
        int added_subs = 0;
        while (pos < subs_len && added_subs < 16) {
            size_t end = pos;
            while (end < subs_len && subs[end] != '\n' && subs[end] != '\r') end++;
            size_t sl = end - pos;
            if (sl > 0 && sl < 1800) {
                wchar_t sub_w[2048];
                if (mpv_utf8_to_wide((const char *)subs + pos, sl, sub_w, 2048) > 0) {
                    if (!mpv_append_w(cmd, 12000, &clen, L" --sub-file=")) return 0;
                    if (!mpv_append_quoted(cmd, 12000, &clen, sub_w)) return 0;
                    added_subs++;
                }
            }
            if (end >= subs_len) break;
            pos = end + 1;
            while (pos < subs_len && (subs[pos] == '\n' || subs[pos] == '\r')) pos++;
        }
    }
    if (!mpv_append_w(cmd, 12000, &clen, L" -- ")) return 0;
    if (!mpv_append_quoted(cmd, 12000, &clen, file_w)) return 0;

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(mpv_exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!ok) {
        g_open = 0;
        mpv_reset_state();
        InterlockedExchange(&g_failed, 1);
        return 0;
    }
    CloseHandle(pi.hThread);
    g_proc = pi.hProcess;
    g_pid = pi.dwProcessId;

    MpvReaderArg *arg = (MpvReaderArg *)calloc(1, sizeof(MpvReaderArg));
    if (arg != NULL) {
        wcsncpy(arg->pipe, g_pipe_name, 255);
        arg->pipe[255] = L'\0';
        g_thread = CreateThread(NULL, 0, mpv_reader_thread, arg, 0, NULL);
        if (g_thread == NULL) free(arg);
    }

    if (!g_standalone) {
        mpv_apply_bounds();
    } else if (g_host != NULL && IsWindow(g_host) && IsWindowVisible(g_host)) {
        ShowWindow(g_host, SW_HIDE);
    }
    return 1;
}

__declspec(dllexport) int32_t torlink_mpv_add_sub(const uint8_t *path, size_t path_len, int32_t select) {
    if (path == NULL || path_len == 0 || path_len > 1800) return 0;
    if (!g_pipe_cs_ready) {
        InitializeCriticalSection(&g_pipe_cs);
        g_pipe_cs_ready = 1;
    }
    char esc[4096];
    if (!mpv_json_escape(path, path_len, esc, sizeof(esc))) return 0;
    char line[4600];
    int n = snprintf(line, sizeof(line), "{\"command\":[\"sub-add\",\"%s\",\"%s\"]}",
                     esc, select ? "select" : "auto");
    if (n <= 0 || (size_t)n >= sizeof(line)) return 0;
    int queued = 0;
    EnterCriticalSection(&g_pipe_cs);
    if (g_pipe_w != INVALID_HANDLE_VALUE) {
        mpv_write_handle(g_pipe_w, line);
        LeaveCriticalSection(&g_pipe_cs);
        return 1;
    }
    if (g_pending_sub_count < 8) {
        memcpy(g_pending_sub_lines[g_pending_sub_count], line, (size_t)n + 1);
        g_pending_sub_count++;
        queued = 1;
    }
    LeaveCriticalSection(&g_pipe_cs);
    return queued;
}

__declspec(dllexport) void torlink_mpv_set_standalone(int32_t on) {
    g_standalone = on ? 1 : 0;
}

__declspec(dllexport) void torlink_mpv_set_title(const uint8_t *title, size_t title_len) {
    if (title != NULL && title_len > 0 && title_len < 500) {
        if (mpv_utf8_to_wide((const char *)title, title_len, g_window_title, 512) <= 0) {
            wcscpy(g_window_title, L"Torlink Player");
        }
    } else {
        wcscpy(g_window_title, L"Torlink Player");
    }
}

static BOOL CALLBACK mpv_focus_enum_cb(HWND hwnd, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != g_pid || pid == 0) return TRUE;
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    wchar_t cls[64];
    if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"ConsoleWindowClass") == 0) return TRUE;
    *(HWND *)lp = hwnd;
    return FALSE;
}

__declspec(dllexport) void torlink_mpv_focus(void) {
    if (!g_standalone || g_pid == 0) return;
    HWND wnd = NULL;
    EnumWindows(mpv_focus_enum_cb, (LPARAM)&wnd);
    if (wnd != NULL) {
        if (IsIconic(wnd)) ShowWindow(wnd, SW_RESTORE);
        BringWindowToTop(wnd);
        SetForegroundWindow(wnd);
    }
}

__declspec(dllexport) void torlink_mpv_close(void) {
    g_open = 0;
    if (InterlockedExchange(&g_custom_fs, 0) != 0 && !g_standalone) {
        torlink_set_os_fullscreen(0);
    }
    mpv_stop_process();
    g_have_last_rect = 0;
    if (g_host != NULL && IsWindow(g_host)) {
        ShowWindow(g_host, SW_HIDE);
    }
    g_standalone = 0;
}

__declspec(dllexport) void torlink_mpv_command(const char *cmd, size_t len) {
    if (cmd == NULL || len == 0 || len > 400) return;
    char c[512];
    size_t n = len < sizeof(c) - 1 ? len : sizeof(c) - 1;
    memcpy(c, cmd, n);
    c[n] = '\0';
    if (strcmp(c, "play") == 0) {
        mpv_send_line("{\"command\":[\"set_property\",\"pause\",false]}");
    } else if (strcmp(c, "pause") == 0) {
        mpv_send_line("{\"command\":[\"set_property\",\"pause\",true]}");
    } else if (strcmp(c, "toggle") == 0) {
        mpv_send_line("{\"command\":[\"cycle\",\"pause\"]}");
    } else if (strcmp(c, "reload") == 0) {
        mpv_send_line("{\"command\":[\"seek\",0,\"absolute\"]}");
        mpv_send_line("{\"command\":[\"set_property\",\"pause\",false]}");
    } else if (strncmp(c, "seek:", 5) == 0) {
        long long ms = _atoi64(c + 5);
        if (ms < 0) ms = 0;
        char json[128];
        snprintf(json, sizeof(json), "{\"command\":[\"seek\",%.3f,\"absolute\"]}", (double)ms / 1000.0);
        mpv_send_line(json);
    } else if (strcmp(c, "show_exit") == 0) {
        mpv_send_line("{\"command\":[\"show-text\",\"Press Esc to exit fullscreen\",2500]}");
    } else if (strcmp(c, "hide_exit") == 0) {
        mpv_send_line("{\"command\":[\"show-text\",\"\",1]}");
    }
}

static int mpv_foreground_is_ours(void) {
    HWND fg = GetForegroundWindow();
    if (fg == NULL) return 0;
    if (g_main != NULL && fg == g_main) return 1;
    if (g_host != NULL && (fg == g_host || IsChild(g_host, fg))) return 1;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (g_pid != 0 && pid == g_pid) return 1;
    return pid == GetCurrentProcessId();
}

__declspec(dllexport) uint32_t torlink_mpv_flags(void) {
    LONG pf = InterlockedExchange(&g_pending_fs, -1);
    if (pf >= 0) {
        int want = pf ? 1 : 0;
        int cur = InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0 ? 1 : 0;
        if (want != cur) mpv_set_fullscreen_internal(want, 1);
    }
    /* Escape exits native fullscreen even though the mpv child window owns
       mouse input; poll the async key state and consume the "pressed since
       last call" bit every tick so earlier presses cannot leak in. */
    SHORT esc = GetAsyncKeyState(VK_ESCAPE);
    if ((esc & 0x0001) != 0 && InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0
        && mpv_foreground_is_ours()) {
        InterlockedExchange(&g_pending_fs, 0);
    }
    if (g_open && !g_standalone && g_host != NULL && IsWindow(g_host) && g_pipe_w != INVALID_HANDLE_VALUE) {
        POINT pt;
        RECT hr;
        if (GetCursorPos(&pt) && GetWindowRect(g_host, &hr)) {
            int inside = PtInRect(&hr, pt) ? 1 : 0;
            int moved = !g_have_cursor || pt.x != g_last_cursor.x || pt.y != g_last_cursor.y;
            if (moved) {
                g_last_cursor = pt;
                g_have_cursor = 1;
            }
            ULONGLONG now = GetTickCount64();
            if (inside && moved) {
                g_last_cursor_tick = now;
                if (InterlockedExchange(&g_osc_shown, 1) == 0) {
                    mpv_send_line("{\"command\":[\"script-message\",\"osc-show\"]}");
                }
            } else if (inside) {
                if (InterlockedCompareExchange(&g_osc_shown, 0, 0) != 0 && now - g_last_cursor_tick >= 1000ULL) {
                    if (InterlockedExchange(&g_osc_shown, 0) != 0) {
                        mpv_send_line("{\"command\":[\"script-message\",\"osc-hide\"]}");
                    }
                }
            } else {
                if (InterlockedExchange(&g_osc_shown, 0) != 0) {
                    mpv_send_line("{\"command\":[\"script-message\",\"osc-hide\"]}");
                }
            }
        }
    }
    uint32_t f = 0;
    int alive = 0;
    if (g_proc != NULL) {
        alive = WaitForSingleObject(g_proc, 0) == WAIT_TIMEOUT;
        if (!alive && g_open && g_standalone) {
            g_closed = 1;
        } else if (!alive && InterlockedCompareExchange(&g_found, 0, 0) != 0 &&
            InterlockedCompareExchange(&g_ended, 0, 0) == 0 &&
            InterlockedCompareExchange(&g_failed, 0, 0) == 0) {
            InterlockedExchange(&g_failed, 1);
            InterlockedExchange(&g_loading, 0);
        }
    }
    if (g_open && g_standalone && !g_focus_once && g_pid != 0) {
        HWND wnd = NULL;
        EnumWindows(mpv_focus_enum_cb, (LPARAM)&wnd);
        if (wnd != NULL) {
            ShowWindow(wnd, SW_SHOW);
            BringWindowToTop(wnd);
            SetForegroundWindow(wnd);
            g_focus_once = 1;
        }
    }
    if (g_closed) f |= MPV_FLAG_CLOSED;
    if (g_open && alive) f |= MPV_FLAG_READY;
    if (InterlockedCompareExchange(&g_loading, 0, 0) != 0) f |= MPV_FLAG_LOADING;
    if (InterlockedCompareExchange(&g_failed, 0, 0) != 0) f |= MPV_FLAG_FAILED;
    if (InterlockedCompareExchange(&g_found, 0, 0) != 0) f |= MPV_FLAG_FOUND;
    int paused = InterlockedCompareExchange(&g_paused, 0, 0) != 0;
    int ended = InterlockedCompareExchange(&g_ended, 0, 0) != 0;
    int idle = InterlockedCompareExchange(&g_core_idle, 0, 0) != 0;
    int loading = InterlockedCompareExchange(&g_loading, 0, 0) != 0;
    int failed = InterlockedCompareExchange(&g_failed, 0, 0) != 0;
    int found = InterlockedCompareExchange(&g_found, 0, 0) != 0;
    if (found && !paused && !ended && !loading && !failed && !idle) f |= MPV_FLAG_PLAYING;
    if (found && paused) f |= MPV_FLAG_PAUSED;
    if (ended) f |= MPV_FLAG_ENDED;
    if (InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0) f |= MPV_FLAG_FULLSCREEN;
    return f;
}

__declspec(dllexport) uint64_t torlink_mpv_time_ms(void) {
    LONG64 v = InterlockedCompareExchange64(&g_time_ms, 0, 0);
    return v < 0 ? 0ULL : (uint64_t)v;
}

__declspec(dllexport) uint64_t torlink_mpv_duration_ms(void) {
    LONG64 v = InterlockedCompareExchange64(&g_dur_ms, 0, 0);
    return v < 0 ? 0ULL : (uint64_t)v;
}

__declspec(dllexport) uint32_t torlink_mpv_blocked(void) {
    return 0;
}

__declspec(dllexport) void torlink_mpv_ensure_audio(void) {
}

__declspec(dllexport) void torlink_mpv_clear_exit_fullscreen(void) {
}

__declspec(dllexport) void torlink_mpv_set_bounds(int32_t left, int32_t top, int32_t right, int32_t bottom) {
    g_margin_l = left;
    g_margin_t = top;
    g_margin_r = right;
    g_margin_b = bottom;
    mpv_apply_bounds();
}

static void mpv_set_fullscreen_internal(int want, int echo) {
    int cur = InterlockedCompareExchange(&g_custom_fs, 0, 0) != 0 ? 1 : 0;
    if (want == cur) {
        if (echo) {
            mpv_send_line(want ? "{\"command\":[\"set_property\",\"fullscreen\",true]}"
                               : "{\"command\":[\"set_property\",\"fullscreen\",false]}");
        }
        return;
    }
    if (want) {
        InterlockedExchange(&g_custom_fs, 1);
        if (!g_standalone) {
            mpv_find_main_hwnd();
            torlink_set_os_fullscreen(1);
        }
        mpv_send_line("{\"command\":[\"show-text\",\"Press Esc to exit fullscreen\",2500]}");
        if (echo) mpv_send_line("{\"command\":[\"set_property\",\"fullscreen\",true]}");
    } else {
        InterlockedExchange(&g_custom_fs, 0);
        if (!g_standalone) torlink_set_os_fullscreen(0);
        if (echo) mpv_send_line("{\"command\":[\"set_property\",\"fullscreen\",false]}");
    }
    g_have_last_rect = 0;
    mpv_apply_bounds();
}

__declspec(dllexport) void torlink_mpv_set_fullscreen(int32_t on) {
    mpv_set_fullscreen_internal(on ? 1 : 0, 1);
}
