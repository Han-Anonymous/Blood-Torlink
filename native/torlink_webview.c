/* Torlink Desktop embedded player: WebView2 overlay window positioned over the
 * native pkg/ui window (pkg/ui uses DirectComposition + WS_EX_NOREDIRECTIONBITMAP,
 * so a WS_CHILD HWND would be hidden behind its swapchain; an owned WS_POPUP
 * overlay composites above it and looks embedded). Configured with
 * Microsoft.Web.WebView2 SDK 1.0.4443.33 (WebView2.h + WebView2LoaderStatic.lib).
 * No WebView2Loader.dll is required; the Evergreen WebView2 Runtime is used
 * from Windows 10/11.
 *
 * Blood polls simple integer FFI getters (no callbacks): progress/flags are
 * updated by the injected JS bridge through window.chrome.webview.postMessage.
 */
#define _WIN32_WINNT 0x0A00
#define CINTERFACE
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include "WebView2.h"

#define WV_FLAG_READY 1u
#define WV_FLAG_LOADING 2u
#define WV_FLAG_FAILED 4u
#define WV_FLAG_FOUND 8u
#define WV_FLAG_PLAYING 16u
#define WV_FLAG_PAUSED 32u
#define WV_FLAG_ENDED 64u
#define WV_FLAG_FULLSCREEN 128u
#define WV_FLAG_EXIT_FS 256u
#define WV_FLAG_CLOSED 512u

#define WV_FS_MODE_MAX 0
#define WV_POLL_WM (WM_APP + 0x51u)

extern void torlink_drop_push_hdrop(void *hdrop_ptr);

static HWND g_main = NULL;
static HWND g_view = NULL;
static ICoreWebView2Environment *g_env = NULL;
static ICoreWebView2Controller *g_ctl = NULL;
static ICoreWebView2 *g_wv = NULL;
static int g_class_registered = 0;
static int g_com_ready = 0;
static int g_open = 0;
static int g_want_open = 0;
static int g_env_pending = 0;
static int g_ctl_pending = 0;
static int g_session = 0;
static wchar_t g_user_data[1024];
static wchar_t g_url[4096];
static wchar_t g_folder[2048];
static wchar_t *g_html = NULL;
static int g_use_html = 0;
static wchar_t g_log_path[1024] = L"";

static void wv_log(const wchar_t *fmt, ...) {
    if (g_log_path[0] == L'\0') return;
    wchar_t msg[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(msg, 2047, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    msg[2047] = L'\0';
    char utf8[8192];
    int u = WideCharToMultiByte(CP_UTF8, 0, msg, -1, utf8, sizeof(utf8), NULL, NULL);
    if (u <= 1) return;
    HANDLE h = CreateFileW(g_log_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);
    DWORD wrote = 0;
    WriteFile(h, utf8, (DWORD)(u - 1), &wrote, NULL);
    CloseHandle(h);
}
static int g_margin_l = 194;
static int g_margin_t = 111;
static int g_margin_r = 0;
static int g_margin_b = 90;
static int g_custom_fs = 0;
static int g_os_fs = 0;
static LONG_PTR g_fs_style = 0;
static LONG_PTR g_fs_exstyle = 0;
static WINDOWPLACEMENT g_fs_place = { 0 };
static RECT g_last_view_rect = { 0, 0, 0, 0 };
static int g_have_last_rect = 0;
static int g_standalone = 0;
static int g_view_fs = 0;
static WINDOWPLACEMENT g_view_place = { 0 };
static LONG_PTR g_view_fs_style = 0;
static LONG_PTR g_view_fs_exstyle = 0;
static wchar_t g_window_title[512] = L"Torlink Player";

static volatile LONG g_v_ready = 0;
static volatile LONG g_v_loading = 0;
static volatile LONG g_v_failed = 0;
static volatile LONG g_v_found = 0;
static volatile LONG g_v_playing = 0;
static volatile LONG g_v_paused = 0;
static volatile LONG g_v_ended = 0;
static volatile LONG g_v_exit_fs = 0;
static volatile LONG g_v_closed = 0;
static volatile LONG g_v_blocked = 0;
static volatile LONG64 g_v_time_ms = 0;
static volatile LONG64 g_v_dur_ms = 0;

/* Injected into every document (top-level and iframes). Frames without a video
 * stay silent so they never overwrite the active video's progress. */
static const wchar_t PLAYER_JS[] =
L"(function(){"
L"if(window.__torlinkHooked)return;window.__torlinkHooked=true;"
L"function post(m){try{window.chrome.webview.postMessage(m);}catch(e){}}"
L"function best(){var vs=document.querySelectorAll('video');var b=null;"
L"for(var i=0;i<vs.length;i++){var v=vs[i];var d=isFinite(v.duration)?v.duration:0;"
L"if(d>0||!v.paused||v.currentTime>0){if(!b){b=v;}else{var bd=isFinite(b.duration)?b.duration:0;if(d>bd||(d===bd&&v.currentTime>b.currentTime)){b=v;}}}}"
L"if(!b&&vs.length)b=vs[0];return b;}"
L"function unmute(v){if(v&&v.muted&&!v.__torlinkUnmuted){v.__torlinkUnmuted=true;try{v.muted=false;}catch(e){}if(v.volume<0.001){try{v.volume=1;}catch(e){}}}}"
L"function send(){var v=best();if(!v)return;unmute(v);var d=isFinite(v.duration)?Math.round(v.duration*1000):0;"
L"var t=isFinite(v.currentTime)?Math.round(v.currentTime*1000):0;"
L"post('p|'+t+'|'+d+'|'+(v.paused?1:0)+'|'+(v.ended?1:0)+'|1');}"
L"window.__torlinkBestVideo=best;window.__torlinkSend=send;"
L"window.__torlinkShowExit=function(show){var id='__torlink_exit_fs';var el=document.getElementById(id);"
L"if(show){if(!el&&document.documentElement){el=document.createElement('button');el.id=id;el.textContent='Exit Fullscreen';"
L"el.style.cssText='position:fixed;top:12px;right:12px;z-index:2147483647;padding:8px 14px;border-radius:8px;border:1px solid rgba(167,139,250,.75);background:rgba(20,16,32,.9);color:#ece8f6;font:600 13px Segoe UI,sans-serif;cursor:pointer;';"
L"el.onclick=function(){post('exit_fullscreen');};document.documentElement.appendChild(el);}if(el)el.style.display='block';}"
L"else if(el){el.style.display='none';}};"
L"setInterval(send,500);"
L"document.addEventListener('play',function(e){if(e.target&&e.target.tagName==='VIDEO')send();},true);"
L"document.addEventListener('pause',send,true);document.addEventListener('ended',send,true);"
L"document.addEventListener('timeupdate',send,true);"
L"document.addEventListener('keydown',function(e){if(e.key==='Escape'||e.keyCode===27)post('exit_fullscreen');},true);"
L"})();";

/* Common blocked ad/tracker hosts (suffix match). */
static const wchar_t *BLOCKED_HOSTS[] = {
    L"doubleclick.net", L"googlesyndication.com", L"googletagmanager.com", L"google-analytics.com",
    L"googletagservices.com", L"adservice.google.com", L"cloudflareinsights.com", L"histats.com",
    L"mc.yandex.ru", L"mc.yandex.com", L"adx1.com", L"intelligenceadx.com", L"adsco.re",
    L"bvtpk.com", L"rtmark.net", L"popads.net", L"propellerads.com", L"onclickads.net",
    L"revcontent.com", L"mgid.com", L"taboola.com", L"outbrain.com", L"zedo.com", L"adnxs.com",
    L"criteo.com", L"pubmatic.com", L"rubiconproject.com", L"openx.net", L"yadro.ru",
    L"webvisor.org", L"runative-syndicate.com", L"juicyads.com", L"exoclick.com", L"adsterra.com",
    L"hilltopads.net", L"clickadu.com", L"popcash.net", L"notix.io", L"profitableratecpm.com",
    L"highperformanceformat.com", L"cloudnestra.com", L"neonhorizonworkshops.com", L"pl26708123.profitableratecpm.com",
    L"preferencenail.com", L"protrafficinspector.com", L"weirdopt.com", L"kettledroopingcontinuation.com",
    L"wayfarerorthodox.com", L"woxaglasuy.net", L"adeptspiritual.com", L"amavhxdlofklxjg.xyz",
    L"usrpubtrk.com", L"adexchangeclear.com", L"rzjzjnavztycv.online", L"hameltnoummos.com",
    L"ancillammmm.com", L"hubeamily.com", L"llvpn.com", L"d2pf0ys5xus6n.cloudfront.net",
    L"gillyspencie.com", L"soakysecrets.com", L"mdstats.info", L"ads-twitter.com", L"connatix.com",
    L"imasdk.googleapis.com", L"jwpltx.com", L"improving.duckduckgo.com", L"openfpcdn.io",
    L"phruk.org", L"welcomingexpulsion.com", L"pgo99.com", L"todditehexarch.com", L"uniolaicecaps.com",
    L"alloha.tv", L"pc.alloviewroll.com", L"getaim.org", L"rstprgapipt.com", L"veselchaga.link",
    L"gamesrevenue.com", L"shankedunwindy.cyou", L"asemquips.cfd", L"epicgameshubham.com",
    L"thatdisform.cyou", L"vdrk.site", L"aarems.org", L"aerionvel.com", L"directyp.org",
    L"fakerstoterframing.qpon", L"karthliunstagy.com", L"nresystems.com", L"sainwertapr.com",
    L"pxltag.com", L"coiffesreal.qpon", L"solarcyclonesky.com", L"bawrelcuttail.com",
    L"tabaxirethnize.cyou", L"thyriswh.cyou", L"uuidksinc.net", L"blockadsnot.com",
    L"canseealltheugline.org", L"eifitcannotke.org", L"embercascademaple.com", L"bancadeltempoidea.org",
    L"tryedesign.com", L"aelwynvel.com", L"cometslourdy.cfd", L"pusleybrand.cyou",
};

static int utf8_to_wide(const char *s, size_t len, wchar_t *out, int cap) {
    if (out == NULL || cap <= 0) return 0;
    if (s == NULL || len == 0) { out[0] = L'\0'; return 0; }
    int n = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, out, cap - 1);
    if (n < 0) n = 0;
    out[n] = L'\0';
    return n;
}

static int host_matches(const wchar_t *host, size_t host_len, const wchar_t *blocked) {
    size_t bl = wcslen(blocked);
    if (host_len < bl) return 0;
    const wchar_t *tail = host + (host_len - bl);
    for (size_t i = 0; i < bl; i++) {
        wchar_t a = tail[i], b = blocked[i];
        if (a >= L'A' && a <= L'Z') a = a - L'A' + L'a';
        if (b >= L'A' && b <= L'Z') b = b - L'A' + L'a';
        if (a != b) return 0;
    }
    return host_len == bl || host[host_len - bl - 1] == L'.';
}

static int is_blocked_url(const wchar_t *uri) {
    if (uri == NULL) return 0;
    const wchar_t *p = wcsstr(uri, L"://");
    if (p == NULL) return 0;
    p += 3;
    const wchar_t *end = p;
    while (*end != L'\0' && *end != L'/' && *end != L':' && *end != L'?' && *end != L'#') end++;
    size_t hlen = (size_t)(end - p);
    if (hlen == 0) return 0;
    size_t count = sizeof(BLOCKED_HOSTS) / sizeof(BLOCKED_HOSTS[0]);
    for (size_t i = 0; i < count; i++) {
        if (host_matches(p, hlen, BLOCKED_HOSTS[i])) return 1;
    }
    return 0;
}

static void reset_video_state(void) {
    InterlockedExchange(&g_v_found, 0);
    InterlockedExchange(&g_v_playing, 0);
    InterlockedExchange(&g_v_paused, 0);
    InterlockedExchange(&g_v_ended, 0);
    InterlockedExchange64(&g_v_time_ms, 0);
    InterlockedExchange64(&g_v_dur_ms, 0);
    InterlockedExchange(&g_v_exit_fs, 0);
    InterlockedExchange(&g_v_closed, 0);
}

static BOOL CALLBACK enum_main_cb(HWND hwnd, LPARAM lparam) {
    (void)lparam;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != NULL) return TRUE;
    wchar_t cls[64];
    if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"TorlinkWV2Host") == 0) return TRUE;
    if (GetWindowTextLengthW(hwnd) > 0) {
        g_main = hwnd;
        return FALSE;
    }
    return TRUE;
}

static HWND find_main_hwnd(void) {
    if (g_main != NULL && IsWindow(g_main)) return g_main;
    g_main = NULL;
    EnumWindows(enum_main_cb, 0);
    return g_main;
}

static void ensure_com(void) {
    if (g_com_ready) return;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (hr == S_OK || hr == S_FALSE || hr == RPC_E_CHANGED_MODE) g_com_ready = 1;
}

static void apply_bounds(void);
static void update_ctl_bounds(void);
static void set_view_fullscreen(int on);

static LRESULT CALLBACK wv_view_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_DROPFILES:
        torlink_drop_push_hdrop((void *)(uintptr_t)wp);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        if (g_ctl != NULL && w > 0 && h > 0) {
            RECT r = { 0, 0, w, h };
            ICoreWebView2Controller_put_Bounds(g_ctl, r);
        }
        return 0;
    }
    case WM_WINDOWPOSCHANGED: {
        if (g_ctl != NULL) ICoreWebView2Controller_NotifyParentWindowPositionChanged(g_ctl);
        break;
    }
    case WM_TIMER: {
        if (wp == 1u) apply_bounds();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(12, 10, 20));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE:
        if (g_standalone) {
            /* Standalone player window: hide it and let the app close the
               session cleanly on the next tick. */
            if (g_view_fs) set_view_fullscreen(0);
            ShowWindow(hwnd, SW_HIDE);
            InterlockedExchange(&g_v_closed, 1);
            return 0;
        }
        /* Alt+F4 on the player overlay should close the app, not just hide it. */
        if (g_main != NULL && IsWindow(g_main)) PostMessageW(g_main, WM_CLOSE, 0, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int ensure_view_window(void) {
    if (g_view != NULL && IsWindow(g_view)) return 1;
    if (!g_class_registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wv_view_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = L"TorlinkWV2Host";
        if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
        g_class_registered = 1;
    }
    /* Owned WS_POPUP overlay: pkg/ui's main window is WS_EX_NOREDIRECTIONBITMAP
       with a DirectComposition swapchain, which hides WS_CHILD windows. A
       borderless owned popup stays above the main window like an embedded panel
       while remaining out of the taskbar and Alt-Tab (WS_EX_TOOLWINDOW). */
    g_view = CreateWindowExW(WS_EX_TOOLWINDOW, L"TorlinkWV2Host", L"", WS_POPUP,
                             0, 0, 16, 16, g_main, NULL, GetModuleHandleW(NULL), NULL);
    if (g_view == NULL) return 0;
    DragAcceptFiles(g_view, TRUE);
    ShowWindow(g_view, SW_HIDE);
    SetTimer(g_view, 1, 16, NULL);
    return 1;
}

static void update_ctl_bounds(void) {
    if (g_view == NULL || !IsWindow(g_view)) return;
    if (g_ctl != NULL) {
        RECT br;
        GetClientRect(g_view, &br);
        ICoreWebView2Controller_put_Bounds(g_ctl, br);
        ICoreWebView2Controller_NotifyParentWindowPositionChanged(g_ctl);
    }
}

static void set_view_fullscreen(int on) {
    if (g_view == NULL || !IsWindow(g_view)) return;
    if (on) {
        if (g_view_fs) return;
        HMONITOR mon = MonitorFromWindow(g_view, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (mon == NULL || !GetMonitorInfoW(mon, &mi)) return;
        g_view_place.length = sizeof(g_view_place);
        if (!GetWindowPlacement(g_view, &g_view_place)) return;
        g_view_fs_style = GetWindowLongPtrW(g_view, GWL_STYLE);
        g_view_fs_exstyle = GetWindowLongPtrW(g_view, GWL_EXSTYLE);
        g_view_fs = 1;
        LONG_PTR st = (g_view_fs_style & ~(LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE | WS_MINIMIZE)) | WS_POPUP | WS_VISIBLE;
        SetWindowLongPtrW(g_view, GWL_STYLE, st);
        LONG_PTR ex = g_view_fs_exstyle & ~(LONG_PTR)(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE);
        SetWindowLongPtrW(g_view, GWL_EXSTYLE, ex);
        SetWindowPos(g_view, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        SetForegroundWindow(g_view);
        update_ctl_bounds();
    } else {
        if (!g_view_fs) return;
        g_view_fs = 0;
        SetWindowLongPtrW(g_view, GWL_STYLE, g_view_fs_style);
        SetWindowLongPtrW(g_view, GWL_EXSTYLE, g_view_fs_exstyle);
        SetWindowPlacement(g_view, &g_view_place);
        SetWindowPos(g_view, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        SetForegroundWindow(g_view);
        update_ctl_bounds();
    }
}

static void set_standalone_window(int on) {
    if (g_view == NULL || !IsWindow(g_view)) { g_standalone = on ? 1 : 0; return; }
    if (on) {
        if (g_standalone) return;
        if (g_view_fs) { g_custom_fs = 0; set_view_fullscreen(0); }
        g_standalone = 1;
        if (g_main == NULL) find_main_hwnd();
        HWND ref = (g_main != NULL && IsWindow(g_main)) ? g_main : g_view;
        HMONITOR mon = MonitorFromWindow(ref, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (mon == NULL || !GetMonitorInfoW(mon, &mi)) {
            mi.rcWork.left = 0; mi.rcWork.top = 0; mi.rcWork.right = 1280; mi.rcWork.bottom = 720;
        }
        int wa_w = mi.rcWork.right - mi.rcWork.left;
        int wa_h = mi.rcWork.bottom - mi.rcWork.top;
        int w = wa_w - 160;
        int h = wa_h - 160;
        if (w > 1280) w = 1280;
        if (h > 720) h = 720;
        if (w < 640 && wa_w >= 640) w = 640;
        if (h < 360 && wa_h >= 360) h = 360;
        int x = mi.rcWork.left + (wa_w - w) / 2;
        int y = mi.rcWork.top + (wa_h - h) / 2;
        SetWindowLongPtrW(g_view, GWLP_HWNDPARENT, 0);
        SetWindowLongPtrW(g_view, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowLongPtrW(g_view, GWL_EXSTYLE, WS_EX_APPWINDOW);
        SetWindowTextW(g_view, g_window_title);
        SetWindowPos(g_view, HWND_TOP, x, y, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        ShowWindow(g_view, SW_SHOWNORMAL);
        SetForegroundWindow(g_view);
        g_have_last_rect = 0;
        update_ctl_bounds();
    } else {
        if (!g_standalone) return;
        if (g_view_fs) { g_custom_fs = 0; set_view_fullscreen(0); }
        g_standalone = 0;
        ShowWindow(g_view, SW_HIDE);
        if (g_main == NULL) find_main_hwnd();
        SetWindowLongPtrW(g_view, GWLP_HWNDPARENT, (LONG_PTR)(uintptr_t)g_main);
        SetWindowLongPtrW(g_view, GWL_STYLE, WS_POPUP);
        SetWindowLongPtrW(g_view, GWL_EXSTYLE, WS_EX_TOOLWINDOW);
        g_have_last_rect = 0;
        apply_bounds();
    }
}

static void apply_bounds(void) {
    if (g_view == NULL || !IsWindow(g_view) || g_main == NULL || !IsWindow(g_main)) return;
    if (!g_open) {
        if (IsWindowVisible(g_view)) ShowWindow(g_view, SW_HIDE);
        return;
    }
    if (g_standalone) {
        /* The standalone window owns its position/size; WM_SIZE updates the
           WebView2 controller bounds when the user resizes it. */
        return;
    }
    if (IsIconic(g_main) || !IsWindowVisible(g_main)) {
        if (IsWindowVisible(g_view)) ShowWindow(g_view, SW_HIDE);
        return;
    }
    HWND fg = GetForegroundWindow();
    int active = fg == g_main || fg == g_view || (fg != NULL && IsChild(g_view, fg));
    if (!active) return; /* never force the overlay over another app's window */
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
    int visible = IsWindowVisible(g_view) ? 1 : 0;
    if (!g_have_last_rect || !visible || nr.left != g_last_view_rect.left || nr.top != g_last_view_rect.top ||
        nr.right != g_last_view_rect.right || nr.bottom != g_last_view_rect.bottom) {
        SetWindowPos(g_view, HWND_TOP, nr.left, nr.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_last_view_rect = nr;
        g_have_last_rect = 1;
    }
    if (g_ctl != NULL) {
        RECT br;
        GetClientRect(g_view, &br);
        ICoreWebView2Controller_put_Bounds(g_ctl, br);
        ICoreWebView2Controller_NotifyParentWindowPositionChanged(g_ctl);
    }
}

static void execute_js(const wchar_t *js) {
    if (g_wv == NULL || js == NULL) return;
    ICoreWebView2_ExecuteScript(g_wv, js, NULL);
}

/* ---------------- COM event handlers ---------------- */

#define HANDLER_BASE(T) \
    static HRESULT STDMETHODCALLTYPE qi_##T(T *This, REFIID riid, void **out) { (void)riid; *out = This; return S_OK; } \
    static ULONG STDMETHODCALLTYPE addref_##T(T *This) { (void)This; return 2; } \
    static ULONG STDMETHODCALLTYPE release_##T(T *This) { (void)This; return 1; }

HANDLER_BASE(ICoreWebView2NavigationStartingEventHandler)
static HRESULT STDMETHODCALLTYPE on_nav_start(ICoreWebView2NavigationStartingEventHandler *This, ICoreWebView2 *sender, ICoreWebView2NavigationStartingEventArgs *args) {
    (void)This; (void)sender;
    LPWSTR uri = NULL;
    if (SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &uri)) && uri != NULL) {
        wv_log(L"nav_start uri=%.120ls\n", uri);
        int allowed = (wcsncmp(uri, L"http://", 7) == 0) || (wcsncmp(uri, L"https://", 8) == 0) ||
            (wcscmp(uri, L"about:blank") == 0) ||
            (g_use_html && wcsncmp(uri, L"data:text/html", 14) == 0);
        if (!allowed) {
            ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        } else if (is_blocked_url(uri)) {
            ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
            InterlockedIncrement(&g_v_blocked);
        }
        CoTaskMemFree(uri);
    }
    return S_OK;
}
static ICoreWebView2NavigationStartingEventHandlerVtbl nav_start_vtbl = {
    qi_ICoreWebView2NavigationStartingEventHandler, addref_ICoreWebView2NavigationStartingEventHandler,
    release_ICoreWebView2NavigationStartingEventHandler, on_nav_start
};
static ICoreWebView2NavigationStartingEventHandler nav_start_handler = { &nav_start_vtbl };

HANDLER_BASE(ICoreWebView2NavigationCompletedEventHandler)
static HRESULT STDMETHODCALLTYPE on_nav_done(ICoreWebView2NavigationCompletedEventHandler *This, ICoreWebView2 *sender, ICoreWebView2NavigationCompletedEventArgs *args) {
    (void)This; (void)sender;
    BOOL ok = FALSE;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &ok);
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
    ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(args, &status);
    wv_log(L"nav_done ok=%d web_error_status=%d html=%d\n", (int)ok, (int)status, g_use_html);
    InterlockedExchange(&g_v_loading, 0);
    if (!ok) InterlockedExchange(&g_v_failed, 1);
    return S_OK;
}
static ICoreWebView2NavigationCompletedEventHandlerVtbl nav_done_vtbl = {
    qi_ICoreWebView2NavigationCompletedEventHandler, addref_ICoreWebView2NavigationCompletedEventHandler,
    release_ICoreWebView2NavigationCompletedEventHandler, on_nav_done
};
static ICoreWebView2NavigationCompletedEventHandler nav_done_handler = { &nav_done_vtbl };

HANDLER_BASE(ICoreWebView2NewWindowRequestedEventHandler)
static HRESULT STDMETHODCALLTYPE on_new_window(ICoreWebView2NewWindowRequestedEventHandler *This, ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *args) {
    (void)This; (void)sender;
    /* StreamBERT disables popups; player pages should stay in the embed. */
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
    InterlockedIncrement(&g_v_blocked);
    return S_OK;
}
static ICoreWebView2NewWindowRequestedEventHandlerVtbl new_win_vtbl = {
    qi_ICoreWebView2NewWindowRequestedEventHandler, addref_ICoreWebView2NewWindowRequestedEventHandler,
    release_ICoreWebView2NewWindowRequestedEventHandler, on_new_window
};
static ICoreWebView2NewWindowRequestedEventHandler new_win_handler = { &new_win_vtbl };

HANDLER_BASE(ICoreWebView2WebMessageReceivedEventHandler)
static HRESULT STDMETHODCALLTYPE on_web_message(ICoreWebView2WebMessageReceivedEventHandler *This, ICoreWebView2 *sender, ICoreWebView2WebMessageReceivedEventArgs *args) {
    (void)This; (void)sender;
    LPWSTR msg = NULL;
    if (SUCCEEDED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(args, &msg)) && msg != NULL) {
        if (wcscmp(msg, L"exit_fullscreen") == 0) {
            InterlockedExchange(&g_v_exit_fs, 1);
        } else if (wcsncmp(msg, L"verr|", 5) == 0) {
            wv_log(L"video_error %ls\n", msg);
            InterlockedExchange(&g_v_failed, 1);
            InterlockedExchange(&g_v_loading, 0);
        } else if (wcsncmp(msg, L"vmeta|", 6) == 0) {
            wv_log(L"video_meta %ls\n", msg);
        } else if (wcsncmp(msg, L"p|", 2) == 0) {
            long long t = 0, d = 0;
            int paused = 1, ended = 0, found = 0;
            if (swscanf(msg + 2, L"%lld|%lld|%d|%d|%d", &t, &d, &paused, &ended, &found) == 5) {
                if (t < 0) t = 0;
                if (d < 0) d = 0;
                InterlockedExchange64(&g_v_time_ms, (LONG64)t);
                InterlockedExchange64(&g_v_dur_ms, (LONG64)d);
                InterlockedExchange(&g_v_found, found ? 1 : 0);
                InterlockedExchange(&g_v_paused, paused ? 1 : 0);
                InterlockedExchange(&g_v_ended, ended ? 1 : 0);
                InterlockedExchange(&g_v_playing, (!paused && !ended) ? 1 : 0);
            }
        }
        CoTaskMemFree(msg);
    }
    return S_OK;
}
static ICoreWebView2WebMessageReceivedEventHandlerVtbl web_msg_vtbl = {
    qi_ICoreWebView2WebMessageReceivedEventHandler, addref_ICoreWebView2WebMessageReceivedEventHandler,
    release_ICoreWebView2WebMessageReceivedEventHandler, on_web_message
};
static ICoreWebView2WebMessageReceivedEventHandler web_msg_handler = { &web_msg_vtbl };

HANDLER_BASE(ICoreWebView2ProcessFailedEventHandler)
static HRESULT STDMETHODCALLTYPE on_proc_failed(ICoreWebView2ProcessFailedEventHandler *This, ICoreWebView2 *sender, ICoreWebView2ProcessFailedEventArgs *args) {
    (void)This; (void)sender;
    COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
    if (args != NULL) ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(args, &kind);
    wv_log(L"process_failed kind=%d\n", (int)kind);
    InterlockedExchange(&g_v_failed, 1);
    InterlockedExchange(&g_v_loading, 0);
    return S_OK;
}
static ICoreWebView2ProcessFailedEventHandlerVtbl proc_failed_vtbl = {
    qi_ICoreWebView2ProcessFailedEventHandler, addref_ICoreWebView2ProcessFailedEventHandler,
    release_ICoreWebView2ProcessFailedEventHandler, on_proc_failed
};
static ICoreWebView2ProcessFailedEventHandler proc_failed_handler = { &proc_failed_vtbl };

HANDLER_BASE(ICoreWebView2WebResourceRequestedEventHandler)
static HRESULT STDMETHODCALLTYPE on_web_resource(ICoreWebView2WebResourceRequestedEventHandler *This, ICoreWebView2 *sender, ICoreWebView2WebResourceRequestedEventArgs *args) {
    (void)This; (void)sender;
    ICoreWebView2WebResourceRequest *req = NULL;
    if (SUCCEEDED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(args, &req)) && req != NULL) {
        LPWSTR uri = NULL;
        if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Uri(req, &uri)) && uri != NULL) {
            if (is_blocked_url(uri) && g_env != NULL) {
                ICoreWebView2WebResourceResponse *resp = NULL;
                if (SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(g_env, NULL, 403, L"Blocked", L"", &resp)) && resp != NULL) {
                    ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, resp);
                    ICoreWebView2WebResourceResponse_Release(resp);
                    InterlockedIncrement(&g_v_blocked);
                }
            }
            CoTaskMemFree(uri);
        }
        ICoreWebView2WebResourceRequest_Release(req);
    }
    return S_OK;
}
static ICoreWebView2WebResourceRequestedEventHandlerVtbl web_resource_vtbl = {
    qi_ICoreWebView2WebResourceRequestedEventHandler, addref_ICoreWebView2WebResourceRequestedEventHandler,
    release_ICoreWebView2WebResourceRequestedEventHandler, on_web_resource
};
static ICoreWebView2WebResourceRequestedEventHandler web_resource_handler = { &web_resource_vtbl };

HANDLER_BASE(ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler)
static HRESULT STDMETHODCALLTYPE on_script_added(ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler *This, HRESULT hr, LPCWSTR id) {
    (void)This; (void)hr; (void)id;
    return S_OK;
}
static ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandlerVtbl script_added_vtbl = {
    qi_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, addref_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler,
    release_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler, on_script_added
};
static ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler script_added_handler = { &script_added_vtbl };

HANDLER_BASE(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)
HANDLER_BASE(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)

/* Controller completed handler carries the session id. */
typedef struct CtlDoneHandler {
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler iface;
    int session;
} CtlDoneHandler;

static void configure_webview(ICoreWebView2 *wv);
static void apply_pending_nav(void);

static HRESULT STDMETHODCALLTYPE on_ctl_done(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *This, HRESULT hr, ICoreWebView2Controller *ctl) {
    CtlDoneHandler *h = (CtlDoneHandler *)This;
    g_ctl_pending = 0;
    if (h->session != g_session || !g_want_open) {
        if (ctl != NULL) ICoreWebView2Controller_Close(ctl);
        return S_OK;
    }
    if (FAILED(hr) || ctl == NULL) {
        InterlockedExchange(&g_v_failed, 1);
        InterlockedExchange(&g_v_loading, 0);
        return S_OK;
    }
    g_ctl = ctl;
    ICoreWebView2Controller_AddRef(ctl);
    ICoreWebView2Controller_get_CoreWebView2(ctl, &g_wv);
    ICoreWebView2Controller2 *ctl2 = NULL;
    if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(ctl, &IID_ICoreWebView2Controller2, (void **)&ctl2)) && ctl2 != NULL) {
        COREWEBVIEW2_COLOR bg = { 255, 12, 10, 20 };
        ICoreWebView2Controller2_put_DefaultBackgroundColor(ctl2, bg);
        ICoreWebView2Controller2_Release(ctl2);
    }
    ICoreWebView2Controller4 *ctl4 = NULL;
    if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(ctl, &IID_ICoreWebView2Controller4, (void **)&ctl4)) && ctl4 != NULL) {
        ICoreWebView2Controller4_put_AllowExternalDrop(ctl4, FALSE);
        ICoreWebView2Controller4_Release(ctl4);
    }
    if (g_wv != NULL) configure_webview(g_wv);
    g_have_last_rect = 0;
    apply_bounds();
    RECT cr;
    GetClientRect(g_view, &cr);
    ICoreWebView2Controller_put_Bounds(ctl, cr);
    ICoreWebView2Controller_put_IsVisible(ctl, TRUE);
    ICoreWebView2Controller_NotifyParentWindowPositionChanged(ctl);
    InterlockedExchange(&g_v_ready, 1);
    apply_pending_nav();
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl ctl_done_vtbl = {
    qi_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, addref_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
    release_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, on_ctl_done
};
static CtlDoneHandler ctl_done_handler = { { &ctl_done_vtbl }, 0 };

typedef struct EnvDoneHandler {
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler iface;
    int session;
} EnvDoneHandler;

static void create_controller(int session);

static HRESULT STDMETHODCALLTYPE on_env_done(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *This, HRESULT hr, ICoreWebView2Environment *env) {
    EnvDoneHandler *h = (EnvDoneHandler *)This;
    g_env_pending = 0;
    if (h->session != g_session || !g_want_open) return S_OK;
    if (FAILED(hr) || env == NULL) {
        InterlockedExchange(&g_v_failed, 1);
        InterlockedExchange(&g_v_loading, 0);
        return S_OK;
    }
    if (g_env == NULL) {
        g_env = env;
        ICoreWebView2Environment_AddRef(env);
    }
    create_controller(h->session);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl env_done_vtbl = {
    qi_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, addref_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
    release_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, on_env_done
};
static EnvDoneHandler env_done_handler = { { &env_done_vtbl }, 0 };

static void create_controller(int session) {
    if (g_env == NULL || g_view == NULL || g_ctl_pending) return;
    g_ctl_pending = 1;
    ctl_done_handler.session = session;
    HRESULT hr = ICoreWebView2Environment_CreateCoreWebView2Controller(g_env, g_view,
        (ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *)&ctl_done_handler);
    if (FAILED(hr)) {
        g_ctl_pending = 0;
        InterlockedExchange(&g_v_failed, 1);
        InterlockedExchange(&g_v_loading, 0);
    }
}

static void configure_webview(ICoreWebView2 *wv) {
    ICoreWebView2Settings *st = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Settings(wv, &st)) && st != NULL) {
        ICoreWebView2Settings_put_IsStatusBarEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(st, FALSE);
        ICoreWebView2Settings_put_AreDevToolsEnabled(st, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(st, FALSE);
        ICoreWebView2Settings_put_IsBuiltInErrorPageEnabled(st, TRUE);
        ICoreWebView2Settings_Release(st);
    }
    EventRegistrationToken tok;
    ICoreWebView2_add_NavigationStarting(wv, &nav_start_handler, &tok);
    ICoreWebView2_add_NavigationCompleted(wv, &nav_done_handler, &tok);
    ICoreWebView2_add_NewWindowRequested(wv, &new_win_handler, &tok);
    ICoreWebView2_add_WebMessageReceived(wv, &web_msg_handler, &tok);
    ICoreWebView2_add_ProcessFailed(wv, &proc_failed_handler, &tok);
    ICoreWebView2_AddWebResourceRequestedFilter(wv, L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    ICoreWebView2_add_WebResourceRequested(wv, &web_resource_handler, &tok);
    ICoreWebView2_AddScriptToExecuteOnDocumentCreated(wv, PLAYER_JS, &script_added_handler);
}

static void ensure_user_data_dir(void) {
    if (g_user_data[0] != L'\0') return;
    wchar_t local[512];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 512);
    if (n == 0 || n >= 512) {
        wcscpy(local, L".");
    }
    wchar_t d1[600], d2[800];
    swprintf(d1, 600, L"%ls\\torlink", local);
    CreateDirectoryW(d1, NULL);
    swprintf(d2, 800, L"%ls\\torlink\\data", local);
    CreateDirectoryW(d2, NULL);
    swprintf(g_user_data, 1024, L"%ls\\torlink\\data\\webview2", local);
    CreateDirectoryW(g_user_data, NULL);
    swprintf(g_log_path, 1024, L"%ls\\torlink\\data\\webview-player.log", local);
}

/* ---------------- WebView2 environment options ---------------- */

/* Minimal ICoreWebView2EnvironmentOptions implementation. We only need
 * AdditionalBrowserArguments so embedded videos may autoplay with audio
 * instead of Chromium muting them until a user gesture. */
typedef struct WvEnvOptions {
    ICoreWebView2EnvironmentOptions iface;
} WvEnvOptions;

static HRESULT opt_copy_string(const wchar_t *s, LPWSTR *out) {
    if (out == NULL) return E_POINTER;
    size_t n = wcslen(s) + 1;
    LPWSTR buf = (LPWSTR)CoTaskMemAlloc(n * sizeof(wchar_t));
    if (buf == NULL) return E_OUTOFMEMORY;
    memcpy(buf, s, n * sizeof(wchar_t));
    *out = buf;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE wvopt_qi(ICoreWebView2EnvironmentOptions *This, REFIID riid, void **out) {
    if (out == NULL) return E_POINTER;
    *out = NULL;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_ICoreWebView2EnvironmentOptions)) {
        *out = This;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE wvopt_addref(ICoreWebView2EnvironmentOptions *This) { (void)This; return 2; }
static ULONG STDMETHODCALLTYPE wvopt_release(ICoreWebView2EnvironmentOptions *This) { (void)This; return 1; }
static HRESULT STDMETHODCALLTYPE wvopt_get_args(ICoreWebView2EnvironmentOptions *This, LPWSTR *value) {
    (void)This;
    return opt_copy_string(L"--autoplay-policy=no-user-gesture-required", value);
}
static HRESULT STDMETHODCALLTYPE wvopt_put_args(ICoreWebView2EnvironmentOptions *This, LPCWSTR value) {
    (void)This; (void)value;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wvopt_get_lang(ICoreWebView2EnvironmentOptions *This, LPWSTR *value) {
    (void)This;
    return opt_copy_string(L"", value);
}
static HRESULT STDMETHODCALLTYPE wvopt_put_lang(ICoreWebView2EnvironmentOptions *This, LPCWSTR value) {
    (void)This; (void)value;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wvopt_get_target(ICoreWebView2EnvironmentOptions *This, LPWSTR *value) {
    (void)This;
    return opt_copy_string(L"160.0.4443.33", value);
}
static HRESULT STDMETHODCALLTYPE wvopt_put_target(ICoreWebView2EnvironmentOptions *This, LPCWSTR value) {
    (void)This; (void)value;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wvopt_get_sso(ICoreWebView2EnvironmentOptions *This, BOOL *allow) {
    (void)This;
    if (allow == NULL) return E_POINTER;
    *allow = FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wvopt_put_sso(ICoreWebView2EnvironmentOptions *This, BOOL allow) {
    (void)This; (void)allow;
    return S_OK;
}

static ICoreWebView2EnvironmentOptionsVtbl wvopt_vtbl = {
    wvopt_qi, wvopt_addref, wvopt_release,
    wvopt_get_args, wvopt_put_args,
    wvopt_get_lang, wvopt_put_lang,
    wvopt_get_target, wvopt_put_target,
    wvopt_get_sso, wvopt_put_sso
};
static WvEnvOptions wv_env_options = { { &wvopt_vtbl } };

/* ---------------- OS-level fullscreen ---------------- */

static void set_os_fullscreen(int on) {
    if (on) {
        if (g_os_fs) return;
        if (g_main == NULL || !IsWindow(g_main)) return;
        HMONITOR mon = MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (mon == NULL || !GetMonitorInfoW(mon, &mi)) return;
        g_fs_place.length = sizeof(WINDOWPLACEMENT);
        if (!GetWindowPlacement(g_main, &g_fs_place)) return;
        g_fs_style = GetWindowLongPtrW(g_main, GWL_STYLE);
        g_fs_exstyle = GetWindowLongPtrW(g_main, GWL_EXSTYLE);
        g_os_fs = 1;
        LONG_PTR st = (g_fs_style & ~(LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE | WS_MINIMIZE)) | WS_POPUP | WS_VISIBLE;
        SetWindowLongPtrW(g_main, GWL_STYLE, st);
        LONG_PTR ex = g_fs_exstyle & ~(LONG_PTR)(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE);
        SetWindowLongPtrW(g_main, GWL_EXSTYLE, ex);
        SetWindowPos(g_main, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        SetForegroundWindow(g_main);
        SetActiveWindow(g_main);
    } else {
        if (!g_os_fs) return;
        g_os_fs = 0;
        if (g_main != NULL && IsWindow(g_main)) {
            SetWindowLongPtrW(g_main, GWL_STYLE, g_fs_style);
            SetWindowLongPtrW(g_main, GWL_EXSTYLE, g_fs_exstyle);
            SetWindowPlacement(g_main, &g_fs_place);
            SetWindowPos(g_main, HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            SetForegroundWindow(g_main);
        }
    }
}

/* ---------------- Windows audio session unmute ----------------
 * WebView2 audio runs in an msedgewebview2.exe audio-service child process and
 * Windows stores per-app volume/mute for msedgewebview2.exe in the Volume Mixer.
 * If that shared entry is muted (for example muted earlier for Teams or another
 * WebView2 app), the video plays silently even when the page is unmuted. We
 * locate our own WebView2 audio session (descendant of torlink.exe) on the
 * default render endpoint and, once per session process, clear mute / zero
 * volume so Torlink playback is audible. Subsequent user changes are respected
 * because each session PID is fixed at most once. */

static const GUID TORLINK_CLSID_MMDeviceEnumerator =
    { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const GUID TORLINK_IID_IMMDeviceEnumerator =
    { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const GUID TORLINK_IID_IAudioSessionManager2 =
    { 0x77aa99a0, 0x1bd6, 0x484f, { 0x8b, 0xc7, 0x2c, 0x65, 0x4c, 0x9a, 0x9b, 0x6f } };
static const GUID TORLINK_IID_ISimpleAudioVolume =
    { 0x87ce5498, 0x68d6, 0x44e5, { 0x92, 0x15, 0x6d, 0xa4, 0x7e, 0xf8, 0x83, 0xd8 } };

typedef struct AudioEnumVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *EnumAudioEndpoints)(void *This, int dataFlow, uint32_t stateMask, void **devices);
    HRESULT (STDMETHODCALLTYPE *GetDefaultAudioEndpoint)(void *This, int dataFlow, int role, void **endpoint);
    HRESULT (STDMETHODCALLTYPE *GetDevice)(void *This, const wchar_t *id, void **device);
    HRESULT (STDMETHODCALLTYPE *RegisterEndpointNotificationCallback)(void *This, void *client);
    HRESULT (STDMETHODCALLTYPE *UnregisterEndpointNotificationCallback)(void *This, void *client);
} AudioEnumVtbl;

typedef struct AudioDeviceVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *Activate)(void *This, REFIID iid, uint32_t clsCtx, void *activationParams, void **iface);
    HRESULT (STDMETHODCALLTYPE *OpenPropertyStore)(void *This, uint32_t stgmAccess, void **props);
    HRESULT (STDMETHODCALLTYPE *GetId)(void *This, wchar_t **id);
    HRESULT (STDMETHODCALLTYPE *GetState)(void *This, uint32_t *state);
} AudioDeviceVtbl;

typedef struct AudioSessionMgrVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetAudioSessionControl)(void *This, const GUID *sessionGuid, uint32_t streamFlags, void **sessionControl);
    HRESULT (STDMETHODCALLTYPE *GetSimpleAudioVolume)(void *This, const GUID *sessionGuid, uint32_t streamFlags, void **simpleVolume);
    HRESULT (STDMETHODCALLTYPE *GetSessionEnumerator)(void *This, void **sessionEnum);
} AudioSessionMgrVtbl;

typedef struct AudioSessionEnumVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetCount)(void *This, int *count);
    HRESULT (STDMETHODCALLTYPE *GetSession)(void *This, int index, void **session);
} AudioSessionEnumVtbl;

typedef struct AudioSessionCtrlVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetState)(void *This, int *state);
    HRESULT (STDMETHODCALLTYPE *GetDisplayName)(void *This, wchar_t **name);
    HRESULT (STDMETHODCALLTYPE *SetDisplayName)(void *This, const wchar_t *name, const GUID *ctx);
    HRESULT (STDMETHODCALLTYPE *GetIconPath)(void *This, wchar_t **path);
    HRESULT (STDMETHODCALLTYPE *SetIconPath)(void *This, const wchar_t *path, const GUID *ctx);
    HRESULT (STDMETHODCALLTYPE *GetGroupingParam)(void *This, GUID *param);
    HRESULT (STDMETHODCALLTYPE *SetGroupingParam)(void *This, const GUID *param, const GUID *ctx);
    HRESULT (STDMETHODCALLTYPE *RegisterAudioSessionNotification)(void *This, void *notify);
    HRESULT (STDMETHODCALLTYPE *UnregisterAudioSessionNotification)(void *This, void *notify);
    HRESULT (STDMETHODCALLTYPE *GetSessionIdentifier)(void *This, wchar_t **id);
    HRESULT (STDMETHODCALLTYPE *GetSessionInstanceIdentifier)(void *This, wchar_t **id);
    HRESULT (STDMETHODCALLTYPE *GetProcessId)(void *This, uint32_t *pid);
    HRESULT (STDMETHODCALLTYPE *IsSystemSoundsSession)(void *This);
    HRESULT (STDMETHODCALLTYPE *SetDuckingPreference)(void *This, int optOut);
} AudioSessionCtrlVtbl;

typedef struct SimpleAudioVolumeVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *SetMasterVolume)(void *This, float level, const GUID *ctx);
    HRESULT (STDMETHODCALLTYPE *GetMasterVolume)(void *This, float *level);
    HRESULT (STDMETHODCALLTYPE *SetMute)(void *This, int mute, const GUID *ctx);
    HRESULT (STDMETHODCALLTYPE *GetMute)(void *This, int *mute);
} SimpleAudioVolumeVtbl;

static uint32_t g_audio_fixed_pids[64];
static int g_audio_fixed_count = 0;

static int audio_pid_already_fixed(uint32_t pid) {
    for (int i = 0; i < g_audio_fixed_count && i < 64; i++) {
        if (g_audio_fixed_pids[i] == pid) return 1;
    }
    return 0;
}

static void audio_mark_fixed(uint32_t pid) {
    if (audio_pid_already_fixed(pid)) return;
    if (g_audio_fixed_count < 64) {
        g_audio_fixed_pids[g_audio_fixed_count++] = pid;
    } else {
        g_audio_fixed_pids[(g_audio_fixed_count++) % 64] = pid;
    }
}

static int audio_pid_is_ours(uint32_t pid) {
    DWORD self = GetCurrentProcessId();
    if (pid == self) return 1;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    static struct { DWORD pid; DWORD ppid; } procs[1024];
    int n = 0;
    PROCESSENTRY32W pe;
    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (n < 1024) { procs[n].pid = pe.th32ProcessID; procs[n].ppid = pe.th32ParentProcessID; n++; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    DWORD cur = pid;
    for (int depth = 0; depth < 16 && cur != 0; depth++) {
        if (cur == self) return 1;
        DWORD parent = 0;
        for (int i = 0; i < n; i++) {
            if (procs[i].pid == cur) { parent = procs[i].ppid; break; }
        }
        if (parent == 0 || parent == cur) break;
        cur = parent;
    }
    return 0;
}

static void unmute_our_audio_sessions(void) {
    static int busy = 0;
    if (busy) return;
    busy = 1;
    void *en = NULL;
    HRESULT hr = CoCreateInstance(&TORLINK_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                                  &TORLINK_IID_IMMDeviceEnumerator, &en);
    if (SUCCEEDED(hr) && en != NULL) {
        AudioEnumVtbl *ve = *(AudioEnumVtbl **)en;
        void *dev = NULL;
        if (SUCCEEDED(ve->GetDefaultAudioEndpoint(en, 0, 0, &dev)) && dev != NULL) {
            AudioDeviceVtbl *vd = *(AudioDeviceVtbl **)dev;
            void *mgr = NULL;
            if (SUCCEEDED(vd->Activate(dev, &TORLINK_IID_IAudioSessionManager2, CLSCTX_ALL, NULL, &mgr)) && mgr != NULL) {
                AudioSessionMgrVtbl *vm = *(AudioSessionMgrVtbl **)mgr;
                void *sen = NULL;
                if (SUCCEEDED(vm->GetSessionEnumerator(mgr, &sen)) && sen != NULL) {
                    AudioSessionEnumVtbl *vs = *(AudioSessionEnumVtbl **)sen;
                    int count = 0;
                    if (SUCCEEDED(vs->GetCount(sen, &count))) {
                        if (count > 256) count = 256;
                        for (int i = 0; i < count; i++) {
                            void *ctrl = NULL;
                            if (FAILED(vs->GetSession(sen, i, &ctrl)) || ctrl == NULL) continue;
                            AudioSessionCtrlVtbl *vc = *(AudioSessionCtrlVtbl **)ctrl;
                            uint32_t pid = 0;
                            int state = 0;
                            if (SUCCEEDED(vc->GetProcessId(ctrl, &pid)) && SUCCEEDED(vc->GetState(ctrl, &state)) &&
                                state == 1 && pid != 0 && audio_pid_is_ours(pid) && !audio_pid_already_fixed(pid)) {
                                void *sav = NULL;
                                if (SUCCEEDED(vc->QueryInterface(ctrl, &TORLINK_IID_ISimpleAudioVolume, &sav)) && sav != NULL) {
                                    SimpleAudioVolumeVtbl *vv = *(SimpleAudioVolumeVtbl **)sav;
                                    int mute = 0;
                                    float vol = 1.0f;
                                    vv->GetMute(sav, &mute);
                                    vv->GetMasterVolume(sav, &vol);
                                    if (mute) vv->SetMute(sav, 0, NULL);
                                    if (vol < 0.01f) vv->SetMasterVolume(sav, 1.0f, NULL);
                                    audio_mark_fixed(pid);
                                    vv->Release(sav);
                                }
                            }
                            vc->Release(ctrl);
                        }
                    }
                    vs->Release(sen);
                }
                vm->Release(mgr);
            }
            vd->Release(dev);
        }
        ve->Release(en);
    }
    busy = 0;
}

/* ---------------- exported FFI ---------------- */

__declspec(dllexport) void *torlink_get_main_hwnd(void) {
    return (void *)find_main_hwnd();
}

__declspec(dllexport) void torlink_set_os_fullscreen(int32_t on) {
    find_main_hwnd();
    set_os_fullscreen(on ? 1 : 0);
}

__declspec(dllexport) void torlink_wv_ensure_audio(void) {
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    if (last != 0 && now - last < 500ULL) return;
    last = now;
    unmute_our_audio_sessions();
}

__declspec(dllexport) int32_t torlink_wv_available(void) {
    LPWSTR ver = NULL;
    HRESULT hr = GetAvailableCoreWebView2BrowserVersionString(NULL, &ver);
    if (FAILED(hr) || ver == NULL) return 0;
    int ok = ver[0] != L'\0';
    CoTaskMemFree(ver);
    return ok ? 1 : 0;
}

static void apply_pending_nav(void) {
    if (g_wv == NULL) return;
    if (!g_use_html) {
        if (g_url[0] != L'\0') ICoreWebView2_Navigate(g_wv, g_url);
        return;
    }
    if (g_folder[0] != L'\0') {
        ICoreWebView2_3 *wv3 = NULL;
        HRESULT qhr = ICoreWebView2_QueryInterface(g_wv, &IID_ICoreWebView2_3, (void **)&wv3);
        if (SUCCEEDED(qhr) && wv3 != NULL) {
            HRESULT mhr = ICoreWebView2_3_SetVirtualHostNameToFolderMapping(wv3, L"torlink.media", g_folder,
                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
            wv_log(L"virtual_host map hr=0x%08lx folder=%ls\n", (unsigned long)mhr, g_folder);
            ICoreWebView2_3_Release(wv3);
        } else {
            wv_log(L"virtual_host query hr=0x%08lx\n", (unsigned long)qhr);
        }
    }
    if (g_html != NULL) {
        HRESULT nhr = ICoreWebView2_NavigateToString(g_wv, g_html);
        wv_log(L"navigate_to_string hr=0x%08lx\n", (unsigned long)nhr);
    }
}

static int wv_begin_session(void) {
    g_want_open = 1;
    g_open = 1;
    g_session++;
    reset_video_state();
    InterlockedExchange(&g_v_failed, 0);
    InterlockedExchange(&g_v_loading, 1);
    InterlockedExchange(&g_v_ready, 0);
    ensure_user_data_dir();
    if (g_ctl != NULL && g_wv != NULL) {
        InterlockedExchange(&g_v_ready, 1);
        g_have_last_rect = 0;
        apply_bounds();
        apply_pending_nav();
        return 1;
    }
    if (g_env != NULL) {
        create_controller(g_session);
        return 1;
    }
    if (!g_env_pending) {
        g_env_pending = 1;
        env_done_handler.session = g_session;
        HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(NULL, g_user_data, &wv_env_options.iface,
            (ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *)&env_done_handler);
        if (FAILED(hr)) {
            g_env_pending = 0;
            InterlockedExchange(&g_v_failed, 1);
            InterlockedExchange(&g_v_loading, 0);
            return 0;
        }
    }
    return 1;
}

__declspec(dllexport) int32_t torlink_wv_open(const char *url, size_t len) {
    if (url == NULL || len == 0 || len > 4000) return 0;
    ensure_com();
    if (find_main_hwnd() == NULL) return 0;
    if (!ensure_view_window()) return 0;
    utf8_to_wide(url, len, g_url, 4096);
    if (g_url[0] == L'\0') return 0;
    g_use_html = 0;
    g_folder[0] = L'\0';
    if (g_html != NULL) { free(g_html); g_html = NULL; }
    return wv_begin_session();
}

__declspec(dllexport) int32_t torlink_wv_open_html(const char *html, size_t html_len,
                                                    const char *folder, size_t folder_len) {
    if (html == NULL || html_len == 0 || html_len > 1024 * 1024) return 0;
    ensure_com();
    if (find_main_hwnd() == NULL) return 0;
    if (!ensure_view_window()) return 0;
    if (folder != NULL && folder_len > 0) {
        if (utf8_to_wide(folder, folder_len, g_folder, 2048) <= 0) return 0;
    } else {
        g_folder[0] = L'\0';
    }
    int wn = MultiByteToWideChar(CP_UTF8, 0, html, (int)html_len, NULL, 0);
    if (wn <= 0) return 0;
    wchar_t *wh = (wchar_t *)malloc(((size_t)wn + 1) * sizeof(wchar_t));
    if (wh == NULL) return 0;
    MultiByteToWideChar(CP_UTF8, 0, html, (int)html_len, wh, wn);
    wh[wn] = L'\0';
    if (g_html != NULL) free(g_html);
    g_html = wh;
    g_use_html = 1;
    g_url[0] = L'\0';
    HANDLE lh = CreateFileW(g_log_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (lh != INVALID_HANDLE_VALUE) CloseHandle(lh);
    wv_log(L"open_html html_len=%zu folder=%ls\n", html_len, g_folder);
    return wv_begin_session();
}

__declspec(dllexport) void torlink_wv_close(void) {
    g_want_open = 0;
    g_open = 0;
    if (g_view_fs) set_view_fullscreen(0);
    if (g_os_fs) set_os_fullscreen(0);
    if (g_standalone) {
        g_standalone = 0;
        if (g_view != NULL && IsWindow(g_view)) {
            if (g_main == NULL) find_main_hwnd();
            SetWindowLongPtrW(g_view, GWLP_HWNDPARENT, (LONG_PTR)(uintptr_t)g_main);
            SetWindowLongPtrW(g_view, GWL_STYLE, WS_POPUP);
            SetWindowLongPtrW(g_view, GWL_EXSTYLE, WS_EX_TOOLWINDOW);
        }
    }
    g_custom_fs = 0;
    g_session++;
    InterlockedExchange(&g_v_ready, 0);
    InterlockedExchange(&g_v_loading, 0);
    InterlockedExchange(&g_v_failed, 0);
    reset_video_state();
    if (g_ctl != NULL) {
        ICoreWebView2Controller_put_IsVisible(g_ctl, FALSE);
        ICoreWebView2Controller_Close(g_ctl);
        ICoreWebView2Controller_Release(g_ctl);
        g_ctl = NULL;
    }
    if (g_wv != NULL) {
        ICoreWebView2_Release(g_wv);
        g_wv = NULL;
    }
    if (g_view != NULL && IsWindow(g_view)) ShowWindow(g_view, SW_HIDE);
    g_have_last_rect = 0;
    g_url[0] = L'\0';
    g_folder[0] = L'\0';
    g_use_html = 0;
    if (g_html != NULL) { free(g_html); g_html = NULL; }
}

__declspec(dllexport) void torlink_wv_set_standalone(int32_t on) {
    set_standalone_window(on ? 1 : 0);
}

__declspec(dllexport) void torlink_wv_focus(void) {
    if (g_view == NULL || !IsWindow(g_view)) return;
    if (!IsWindowVisible(g_view)) ShowWindow(g_view, SW_SHOW);
    BringWindowToTop(g_view);
    SetForegroundWindow(g_view);
}

__declspec(dllexport) void torlink_wv_set_title(const char *title, size_t len) {
    if (title != NULL && len > 0 && len < 500) {
        utf8_to_wide(title, len, g_window_title, 512);
        if (g_window_title[0] == L'\0') wcscpy(g_window_title, L"Torlink Player");
    } else {
        wcscpy(g_window_title, L"Torlink Player");
    }
    if (g_view != NULL && IsWindow(g_view) && g_standalone) SetWindowTextW(g_view, g_window_title);
}

__declspec(dllexport) void torlink_wv_set_bounds(int32_t left, int32_t top, int32_t right, int32_t bottom) {
    g_margin_l = left;
    g_margin_t = top;
    g_margin_r = right;
    g_margin_b = bottom;
    apply_bounds();
}

__declspec(dllexport) void torlink_wv_set_fullscreen(int32_t on) {
    int want = on ? 1 : 0;
    if (want && !g_custom_fs && g_open) {
        if (g_standalone) {
            set_view_fullscreen(1);
        } else {
            find_main_hwnd();
            set_os_fullscreen(1);
        }
    }
    g_custom_fs = want;
    if (!want) {
        if (g_view_fs) set_view_fullscreen(0);
        if (g_os_fs) set_os_fullscreen(0);
    }
    g_have_last_rect = 0;
    apply_bounds();
    execute_js(g_custom_fs ? L"window.__torlinkShowExit&&window.__torlinkShowExit(true)" : L"window.__torlinkShowExit&&window.__torlinkShowExit(false)");
}

__declspec(dllexport) void torlink_wv_clear_exit_fullscreen(void) {
    InterlockedExchange(&g_v_exit_fs, 0);
}

static int wv_js_sq_append(char *out, size_t cap, size_t *len, const uint8_t *s, size_t slen) {
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = s[i];
        if (c == '\0') return 0;
        if (c == '\\' || c == '\'') {
            if (*len + 2 >= cap) return 0;
            out[(*len)++] = '\\';
            out[(*len)++] = (char)c;
        } else if (c == '\n') {
            if (*len + 2 >= cap) return 0;
            out[(*len)++] = '\\'; out[(*len)++] = 'n';
        } else if (c == '\r') {
            if (*len + 2 >= cap) return 0;
            out[(*len)++] = '\\'; out[(*len)++] = 'r';
        } else {
            if (*len + 1 >= cap) return 0;
            out[(*len)++] = (char)c;
        }
    }
    return 1;
}

static int wv_js_raw_append(char *out, size_t cap, size_t *len, const char *s) {
    size_t n = strlen(s);
    if (*len + n >= cap) return 0;
    memcpy(out + *len, s, n);
    *len += n;
    return 1;
}

__declspec(dllexport) int32_t torlink_wv_add_sub(const uint8_t *label, size_t label_len,
                                                 const uint8_t *lang, size_t lang_len,
                                                 const uint8_t *data_url, size_t data_url_len) {
    if (g_wv == NULL || data_url == NULL || data_url_len == 0) return 0;
    size_t cap = label_len * 6u + lang_len * 6u + data_url_len * 2u + 2048u;
    char *js = (char *)malloc(cap);
    if (js == NULL) return 0;
    size_t len = 0;
    int ok = 1;
    ok = ok && wv_js_raw_append(js, cap, &len,
        "(function(){var v=document.getElementById('torlink_local_video');if(!v&&window.__torlinkBestVideo)v=window.__torlinkBestVideo();if(!v)return;var t=document.createElement('track');t.kind='subtitles';t.label='");
    if (ok) ok = wv_js_sq_append(js, cap, &len, label ? label : (const uint8_t *)"", label ? label_len : 0u);
    if (ok) ok = wv_js_raw_append(js, cap, &len, "';t.srclang='");
    if (ok) ok = wv_js_sq_append(js, cap, &len, lang ? lang : (const uint8_t *)"", lang ? lang_len : 0u);
    if (ok) ok = wv_js_raw_append(js, cap, &len, "';t.src='");
    if (ok) ok = wv_js_sq_append(js, cap, &len, data_url, data_url_len);
    if (ok) ok = wv_js_raw_append(js, cap, &len,
        "';t.default=true;v.appendChild(t);if(t.track){t.track.mode='showing';var ts=v.textTracks;for(var i=0;i<ts.length;i++){if(ts[i]!==t.track)ts[i].mode='disabled';}}})()");
    int result = 0;
    if (ok && len > 0) {
        int wn = MultiByteToWideChar(CP_UTF8, 0, js, (int)len, NULL, 0);
        if (wn > 0) {
            wchar_t *wjs = (wchar_t *)malloc(((size_t)wn + 1u) * sizeof(wchar_t));
            if (wjs != NULL) {
                MultiByteToWideChar(CP_UTF8, 0, js, (int)len, wjs, wn);
                wjs[wn] = L'\0';
                execute_js(wjs);
                free(wjs);
                result = 1;
            }
        }
    }
    free(js);
    return result;
}

__declspec(dllexport) void torlink_wv_command(const char *cmd, size_t len) {
    wchar_t wcmd[512];
    if (cmd == NULL || len == 0) return;
    utf8_to_wide(cmd, len, wcmd, 512);
    if (wcscmp(wcmd, L"reload") == 0) {
        if (g_wv != NULL) {
            InterlockedExchange(&g_v_failed, 0);
            InterlockedExchange(&g_v_loading, 1);
            ICoreWebView2_Reload(g_wv);
        }
        return;
    }
    if (wcscmp(wcmd, L"play") == 0) {
        execute_js(L"(function(){var vs=document.querySelectorAll('video');for(var i=0;i<vs.length;i++){var v=vs[i];if(v.muted&&!v.__torlinkUnmuted){v.__torlinkUnmuted=true;try{v.muted=false;}catch(e){}}try{v.play();}catch(e){}}})()");
        return;
    }
    if (wcscmp(wcmd, L"pause") == 0) {
        execute_js(L"(function(){var vs=document.querySelectorAll('video');for(var i=0;i<vs.length;i++){try{vs[i].pause();}catch(e){}}})()");
        return;
    }
    if (wcscmp(wcmd, L"toggle") == 0) {
        execute_js(L"(function(){var vs=document.querySelectorAll('video');var b=null;for(var i=0;i<vs.length;i++){var v=vs[i];var d=isFinite(v.duration)?v.duration:0;if(d>0||!v.paused){if(!b||d>(isFinite(b.duration)?b.duration:0))b=v;}}if(!b&&vs.length)b=vs[0];if(b){if(b.paused){if(b.muted&&!b.__torlinkUnmuted){b.__torlinkUnmuted=true;try{b.muted=false;}catch(e){}}try{b.play();}catch(e){}}else{b.pause();}}})()");
        return;
    }
    if (wcsncmp(wcmd, L"seek:", 5) == 0) {
        long long ms = _wtoi64(wcmd + 5);
        if (ms < 0) ms = 0;
        wchar_t js[256];
        swprintf(js, 256, L"(function(){var vs=document.querySelectorAll('video');for(var i=0;i<vs.length;i++){try{vs[i].currentTime=%lld/1000.0;}catch(e){}}})()", ms);
        execute_js(js);
        return;
    }
    if (wcscmp(wcmd, L"show_exit") == 0) {
        execute_js(L"window.__torlinkShowExit&&window.__torlinkShowExit(true)");
        return;
    }
    if (wcscmp(wcmd, L"hide_exit") == 0) {
        execute_js(L"window.__torlinkShowExit&&window.__torlinkShowExit(false)");
        return;
    }
}

__declspec(dllexport) uint32_t torlink_wv_flags(void) {
    uint32_t f = 0;
    if (g_v_ready) f |= WV_FLAG_READY;
    if (g_v_loading) f |= WV_FLAG_LOADING;
    if (g_v_failed) f |= WV_FLAG_FAILED;
    if (g_v_found) f |= WV_FLAG_FOUND;
    if (g_v_playing) f |= WV_FLAG_PLAYING;
    if (g_v_paused) f |= WV_FLAG_PAUSED;
    if (g_v_ended) f |= WV_FLAG_ENDED;
    if (g_custom_fs) f |= WV_FLAG_FULLSCREEN;
    if (g_v_exit_fs) f |= WV_FLAG_EXIT_FS;
    if (g_v_closed) f |= WV_FLAG_CLOSED;
    return f;
}

__declspec(dllexport) uint64_t torlink_wv_time_ms(void) {
    return (uint64_t)(g_v_time_ms < 0 ? 0 : g_v_time_ms);
}

__declspec(dllexport) uint64_t torlink_wv_duration_ms(void) {
    return (uint64_t)(g_v_dur_ms < 0 ? 0 : g_v_dur_ms);
}

__declspec(dllexport) uint32_t torlink_wv_blocked(void) {
    return (uint32_t)(g_v_blocked < 0 ? 0 : g_v_blocked);
}
