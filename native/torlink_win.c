// Native Win32 helpers for Torlink Desktop (clipboard text).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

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
