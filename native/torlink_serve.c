/* Torlink Desktop "Streamyfin server": a compact Jellyfin-compatible HTTP API
 * served from a background process (`torlink.exe --serve`). It exposes video
 * files from Torlink's download folder as a small Movies / TV Shows library,
 * supports password login, direct-play streaming with HTTP Range, playback
 * progress, session reporting and the WebSocket endpoint Streamyfin expects.
 *
 * The native side owns all server state and writes a small status file that the
 * Blood UI reads for the Settings card (active clients, library count, errors).
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <ctype.h>
#include <time.h>
#include "qrcodegen.h"

#ifndef BCRYPT_USE_SYSTEM_PREFERRED_RNG
#define BCRYPT_USE_SYSTEM_PREFERRED_RNG 0x00000002
#endif

#define TSERVER_MAX_FILES 4096
#define TSERVER_MAX_SESSIONS 64
#define TSERVER_MAX_STATES 1024
#define TSERVER_MAX_HEADERS 64
#define TSERVER_MAX_SEGS 16
#define TSERVER_MAX_DISPLAY_PREFS 64

#define LIB_MOVIES_ID "10000000000000000000000000000001"
#define LIB_TV_ID     "10000000000000000000000000000002"
#define LIB_COLLECTIONS_ID "10000000000000000000000000000003"

#define TSERVER_TOKEN_TTL_SECS (30LL * 24LL * 3600LL)
#define TSERVER_API_VERSION 13
#define TSERVER_PBKDF2_ITERS 120000ULL

typedef struct {
    int enabled;
    int port;
    char username[64];
    char password[64];        /* legacy plaintext config, migrated by the UI */
    char password_hash[65];   /* 64 hex PBKDF2-HMAC-SHA256 */
    char password_salt[33];   /* 32 hex salt */
    int allow_lan;
    char server_id[64];
    char server_name[96];
    char machine_name[96];
    char media_dir[1024];
    char library_dir[1024];
} ServeCfg;

typedef struct {
    int type; /* 0 movie, 1 series, 2 season, 3 episode */
    char id[33];
    char name[256];
    char sort_name[256];
    char series_id[33];
    char series_name[256];
    char season_id[33];
    int season_num;
    int ep_num;
    int year;
    char overview[512];
    int64_t mtime;
    int64_t file_size;
    char container[16];
    char path_utf8[2048];
    int child_count;
    int recursive_count;
    char meta_title[256];
    char meta_overview[512];
    int meta_year;
    int64_t meta_runtime_ticks;
    double meta_rating;
    char meta_genres[256];
    char meta_poster[1024];
    char meta_backdrop[1024];
    char meta_media_type[16];
    char meta_tmdb_id[32];
    char meta_people[4096];
    char meta_studios[512];
    char meta_tagline[512];
    int enhanced_audio;
} Item;

typedef struct {
    char id[33];
    char title[256];
    char overview[512];
    int year;
    int64_t runtime_ticks;
    double rating;
    char genres[256];
    char poster[1024];
    char backdrop[1024];
    char media_type[16];
    char tmdb_id[32];
    char people[4096];
    char studios[512];
    char tagline[512];
} MetaEntry;

typedef struct {
    char item_id[33];
    char path[1024];
    char lang[8];
    char codec[8];
    char title[80];
    char suffix[256];   /* filename suffix after the video stem, e.g. ".en.tinyasr.srt" */
    char hash[17];      /* FNV-1a 64-bit content hash, 16 lowercase hex */
    uint64_t size;
    uint64_t mtime;     /* Unix seconds */
} SubEntry;

typedef struct {
    char item_id[33];
    int64_t position_ticks;
    int played;
    int favorite;
    int64_t last_played;
} UserState;

typedef struct {
    int used;
    char token[33];
    char user_id[33];
    char username[64];
    char device_id[128];
    char client[64];
    char device_name[128];
    char version[32];
    char ip[64];
    int64_t created;
    int64_t last_seen;
    int ws_active;
    int playing;
    char item_id[33];
    char item_name[256];
    int64_t position_ticks;
    int paused;
    int64_t playback_start;
    int64_t hist_last_pos;
    int64_t hist_last_ts;
    SOCKET ws_sock;
    int ws_has_sock;
} Session;

typedef struct {
    char id[33];
    char name[256];
    char overview[512];
    char items[4096];
    int item_count;
} Collection;

typedef struct {
    char key[300];
    char json[12288];
} DisplayPref;

typedef struct {
    char method[12];
    char target[4096];
    char path[2048];
    char query[2048];
    char version[16];
    char header_name[TSERVER_MAX_HEADERS][64];
    char header_val[TSERVER_MAX_HEADERS][2048];
    int header_count;
    char *body;
    size_t body_len;
    char remote_ip[64];
    SOCKET sock;
} Req;

typedef struct {
    char *p;
    size_t n;
    size_t cap;
} SB;

static CRITICAL_SECTION g_lock;
static int g_lock_init = 0;
static ServeCfg g_cfg;
static ServeCfg g_prev_cfg;
static Session g_sessions[TSERVER_MAX_SESSIONS];
static UserState g_states[TSERVER_MAX_STATES];
static int g_state_count = 0;
static Item *g_items = NULL;
static int g_item_count = 0;
static int g_scan_ok = 1;
static char g_scan_error[256] = "";
static time_t g_last_scan = 0;
static char g_started_iso[40] = "";
static time_t g_started_at = 0;
static MetaEntry *g_meta = NULL;
static int g_meta_count = 0;
static Collection *g_collections = NULL;
static int g_collection_count = 0;
static DisplayPref g_display_prefs[TSERVER_MAX_DISPLAY_PREFS];
static int g_display_pref_count = 0;
static SubEntry *g_subs = NULL;
static int g_sub_count = 0;
static int g_sub_cap = 0;
static char g_data_dir[1024] = "";
static char g_cfg_path[1200] = "";
static char g_catalog_path[1200] = "";
static char g_library_tsv_path[1200] = "";
static char g_library_subs_path[1200] = "";
static char g_meta_path[1200] = "";
static char g_art_dir[1200] = "";
static char g_status_path[1200] = "";
static char g_tokens_path[1200] = "";
static char g_state_path[1200] = "";
static char g_history_path[1200] = "";
static char g_search_history_path[1200] = "";
static char g_collections_path[1200] = "";
static char g_watchlists_path[1200] = "";
static char g_watchlist_items_path[1200] = "";
static char g_display_prefs_path[1200] = "";
static char g_managed_media_path[1200] = "";
static char g_control_path[1200] = "";
static char g_status_error[256] = "";
static int peer_status_counts(int *total, int *online);
static SOCKET g_listen_sock = INVALID_SOCKET;
static volatile LONG g_stop_flag = 0;

/* ---------------- small string / file helpers ---------------- */

static int streqi(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static int starts_withi(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

static void copy_str(char *dst, size_t cap, const char *src) {
    if (cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int url_decode_n(const char *src, size_t len, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        int c = (unsigned char)src[i];
        if (c == '+') c = ' ';
        else if (c == '%' && i + 2 < len) {
            int h = hexval((unsigned char)src[i + 1]);
            int l = hexval((unsigned char)src[i + 2]);
            if (h >= 0 && l >= 0) {
                c = (h << 4) | l;
                i += 2;
            }
        }
        if (o + 1 < cap) out[o++] = (char)c;
    }
    if (cap) out[o] = 0;
    return (int)o;
}

static void json_escape(SB *b, const char *s);
static void sb_init(SB *b) {
    b->cap = 1024;
    b->n = 0;
    b->p = (char *)malloc(b->cap);
    if (b->p) b->p[0] = 0;
}
static void sb_free(SB *b) {
    if (b->p) free(b->p);
    b->p = NULL; b->n = 0; b->cap = 0;
}
static void sb_reserve(SB *b, size_t extra) {
    if (!b->p) sb_init(b);
    if (b->n + extra + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 1024;
        while (b->n + extra + 1 > nc) nc *= 2;
        char *np = (char *)realloc(b->p, nc);
        if (!np) return;
        b->p = np; b->cap = nc;
    }
}
static void sb_addn(SB *b, const char *s, size_t n) {
    sb_reserve(b, n);
    if (b->p && b->n + n + 1 <= b->cap) {
        memcpy(b->p + b->n, s, n);
        b->n += n;
        b->p[b->n] = 0;
    }
}
static void sb_add(SB *b, const char *s) { if (s) sb_addn(b, s, strlen(s)); }
static void sb_ch(SB *b, char c) { sb_addn(b, &c, 1); }
static void sb_ll(SB *b, long long v) {
    char tmp[48];
    snprintf(tmp, sizeof(tmp), "%lld", v);
    sb_add(b, tmp);
}
static void sb_jstr(SB *b, const char *s) { json_escape(b, s ? s : ""); }
static void sb_kv_str(SB *b, const char *key, const char *val, int comma) {
    if (comma) sb_ch(b, ',');
    json_escape(b, key);
    sb_ch(b, ':');
    json_escape(b, val ? val : "");
}
static void sb_kv_ll(SB *b, const char *key, long long val, int comma) {
    if (comma) sb_ch(b, ',');
    json_escape(b, key);
    sb_ch(b, ':');
    sb_ll(b, val);
}
static void sb_kv_raw(SB *b, const char *key, const char *raw, int comma) {
    if (comma) sb_ch(b, ',');
    json_escape(b, key);
    sb_ch(b, ':');
    sb_add(b, raw);
}
static void sb_kv_bool(SB *b, const char *key, int val, int comma) {
    if (comma) sb_ch(b, ',');
    json_escape(b, key);
    sb_ch(b, ':');
    sb_add(b, val ? "true" : "false");
}

static void json_escape(SB *b, const char *s) {
    sb_ch(b, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            unsigned char c = *p;
            if (c == '"') sb_add(b, "\\\"");
            else if (c == '\\') sb_add(b, "\\\\");
            else if (c == '\n') sb_add(b, "\\n");
            else if (c == '\r') sb_add(b, "\\r");
            else if (c == '\t') sb_add(b, "\\t");
            else if (c < 0x20) {
                char tmp[8];
                snprintf(tmp, sizeof(tmp), "\\u%04x", c);
                sb_add(b, tmp);
            } else sb_ch(b, (char)c);
        }
    }
    sb_ch(b, '"');
}

static int read_file_utf8(const char *path, char **out, size_t *out_len) {
    *out = NULL;
    if (out_len) *out_len = 0;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return 0;
    }
    size_t len = (size_t)sz.QuadPart;
    char *buf = (char *)malloc(len + 1);
    if (!buf) { CloseHandle(h); return 0; }
    size_t got = 0;
    while (got < len) {
        DWORD n = 0;
        if (!ReadFile(h, buf + got, (DWORD)(len - got), &n, NULL) || n == 0) break;
        got += n;
    }
    CloseHandle(h);
    buf[got] = 0;
    *out = buf;
    if (out_len) *out_len = got;
    return 1;
}

static int write_file_atomic_utf8(const char *path, const char *data, size_t len) {
    char tmp[1400];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", path, (unsigned long)GetCurrentProcessId());
    HANDLE h = CreateFileA(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    size_t sent = 0;
    while (sent < len) {
        DWORD n = 0;
        if (!WriteFile(h, data + sent, (DWORD)(len - sent), &n, NULL) || n == 0) {
            CloseHandle(h);
            DeleteFileA(tmp);
            return 0;
        }
        sent += n;
    }
    CloseHandle(h);
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(tmp);
        return 0;
    }
    return 1;
}

static void iso_time(time_t t, char *out, size_t cap) {
    struct tm tmv;
    if (t <= 0) {
        if (cap) out[0] = 0;
        return;
    }
    gmtime_s(&tmv, &t);
    snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02d.0000000Z",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

static uint64_t fnv1a(const char *s, uint64_t seed) {
    uint64_t h = seed;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static void hash32(const char *s, char out[33]) {
    uint64_t a = fnv1a(s, 1469598103934665603ULL);
    uint64_t b = fnv1a(s, 1099511628211ULL ^ 0x9e3779b97f4a7c15ULL);
    snprintf(out, 33, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
    out[32] = 0;
}

static int random_bytes(unsigned char *out, int n) {
    return BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}
static void random_hex(char *out, int hex_chars) {
    static const char *hex = "0123456789abcdef";
    unsigned char buf[64];
    if (hex_chars > 128) hex_chars = 128;
    int bytes = (hex_chars + 1) / 2;
    if (!random_bytes(buf, bytes)) {
        uint64_t r = (uint64_t)GetTickCount64() ^ ((uint64_t)GetCurrentProcessId() << 32);
        for (int i = 0; i < bytes; i++) buf[i] = (unsigned char)((r >> ((i & 7) * 8)) & 0xff);
    }
    for (int i = 0; i < hex_chars; i++) {
        unsigned char v = buf[i / 2];
        int nib = (i & 1) ? (v & 0x0f) : (v >> 4);
        out[i] = hex[nib];
    }
    out[hex_chars] = 0;
}

static int utf8_to_wide_alloc(const char *s, wchar_t **out) {
    *out = NULL;
    if (!s) return 0;
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return 0;
    wchar_t *w = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!w) return 0;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, need);
    *out = w;
    return 1;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (cap == 0) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w ? w : L"", -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = 0;
    out[cap - 1] = 0;
}

/* ---------------- JSON value helpers (flat objects) ---------------- */

static const char *json_value_ptr(const char *json, const char *key) {
    if (!json) return NULL;
    char pat[160];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t pl = strlen(pat);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + pl;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q == ':') {
            q++;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            return q;
        }
        p += pl;
    }
    return NULL;
}

static int json_str_value(const char *json, const char *key, char *out, size_t cap) {
    if (cap) out[0] = 0;
    const char *p = json_value_ptr(json, key);
    if (!p || *p != '"') return 0;
    p++;
    size_t o = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            char c = *p;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == 'u' && p[1] && p[2] && p[3] && p[4]) {
                int h0 = hexval((unsigned char)p[1]);
                int h1 = hexval((unsigned char)p[2]);
                int h2 = hexval((unsigned char)p[3]);
                int h3 = hexval((unsigned char)p[4]);
                if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                    unsigned int code = (unsigned int)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    if (code < 0x80) c = (char)code;
                    else c = '?';
                    p += 4;
                } else c = '?';
            }
            if (o + 1 < cap) out[o++] = c;
            p++;
        } else {
            if (o + 1 < cap) out[o++] = *p;
            p++;
        }
    }
    if (cap) out[o] = 0;
    return *p == '"';
}

static int json_int_value(const char *json, const char *key, int *out) {
    const char *p = json_value_ptr(json, key);
    if (!p) return 0;
    if (*p != '-' && !isdigit((unsigned char)*p)) return 0;
    *out = (int)strtol(p, NULL, 10);
    return 1;
}

static int json_i64_value(const char *json, const char *key, int64_t *out) {
    const char *p = json_value_ptr(json, key);
    if (!p) return 0;
    if (*p != '-' && !isdigit((unsigned char)*p)) return 0;
    *out = (int64_t)strtoll(p, NULL, 10);
    return 1;
}

static int json_bool_value(const char *json, const char *key, int *out) {
    const char *p = json_value_ptr(json, key);
    if (!p) return 0;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}

/* ---------------- config / data paths ---------------- */

static void get_local_app_data(char *out, size_t cap) {
    wchar_t w[1024];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 1024);
    if (n > 0 && n < 1024) wide_to_utf8(w, out, cap);
    else copy_str(out, cap, ".");
}

static void app_library_dir(char *out, size_t cap) {
    char local[1024];
    get_local_app_data(local, sizeof(local));
    snprintf(out, cap, "%s\\torlink\\library", local);
}

static void init_paths(void) {
    char local[1024];
    get_local_app_data(local, sizeof(local));
    snprintf(g_data_dir, sizeof(g_data_dir), "%s\\torlink\\data", local);
    snprintf(g_cfg_path, sizeof(g_cfg_path), "%s\\serve.json", g_data_dir);
    snprintf(g_status_path, sizeof(g_status_path), "%s\\serve-status.json", g_data_dir);
    snprintf(g_tokens_path, sizeof(g_tokens_path), "%s\\serve-tokens.tsv", g_data_dir);
    snprintf(g_state_path, sizeof(g_state_path), "%s\\serve-state.tsv", g_data_dir);
    snprintf(g_history_path, sizeof(g_history_path), "%s\\watch-history.tsv", g_data_dir);
    snprintf(g_search_history_path, sizeof(g_search_history_path), "%s\\serve-search-history.tsv", g_data_dir);
    snprintf(g_collections_path, sizeof(g_collections_path), "%s\\serve-collections.tsv", g_data_dir);
    snprintf(g_watchlists_path, sizeof(g_watchlists_path), "%s\\serve-watchlists.tsv", g_data_dir);
    snprintf(g_watchlist_items_path, sizeof(g_watchlist_items_path), "%s\\serve-watchlist-items.tsv", g_data_dir);
    snprintf(g_display_prefs_path, sizeof(g_display_prefs_path), "%s\\serve-display-prefs.tsv", g_data_dir);
    snprintf(g_managed_media_path, sizeof(g_managed_media_path), "%s\\managed-media.txt", g_data_dir);
    snprintf(g_control_path, sizeof(g_control_path), "%s\\serve-control.txt", g_data_dir);
    snprintf(g_catalog_path, sizeof(g_catalog_path), "%s\\serve-catalog.tsv", g_data_dir);
    snprintf(g_library_tsv_path, sizeof(g_library_tsv_path), "%s\\serve-library.tsv", g_data_dir);
    snprintf(g_library_subs_path, sizeof(g_library_subs_path), "%s\\serve-library-subs.tsv", g_data_dir);
    snprintf(g_meta_path, sizeof(g_meta_path), "%s\\serve-metadata.tsv", g_data_dir);
    snprintf(g_art_dir, sizeof(g_art_dir), "%s\\serve-art", g_data_dir);
    wchar_t wpath[1400];
    wchar_t *tmp = NULL;
    if (utf8_to_wide_alloc(g_data_dir, &tmp)) {
        wcscpy(wpath, tmp);
        free(tmp);
        CreateDirectoryW(wpath, NULL);
    }
}

static void ensure_dir_for_data(void) {
    wchar_t w[1024];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 1024);
    if (n > 0 && n < 1024) {
        wcscat(w, L"\\torlink");
        CreateDirectoryW(w, NULL);
        wcscat(w, L"\\data");
        CreateDirectoryW(w, NULL);
    }
}

/* Touch the event wake marker consumed by the Blood peer daemon loop so
 * Streamyfin/Jellyfin playback and watchlist changes sync near-realtime. */
static void peer_wake_event(void) {
    if (!g_data_dir[0]) init_paths();
    char peers_path[1300];
    snprintf(peers_path, sizeof(peers_path), "%s\\peers.tsv", g_data_dir);
    if (GetFileAttributesA(peers_path) == INVALID_FILE_ATTRIBUTES) return;
    char wake_path[1300];
    snprintf(wake_path, sizeof(wake_path), "%s\\peer-sync-wake-event.txt", g_data_dir);
    HANDLE h = CreateFileA(wake_path, GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

static int load_cfg_file(ServeCfg *out) {
    memset(out, 0, sizeof(*out));
    out->enabled = 0;
    out->port = 8096;
    copy_str(out->username, sizeof(out->username), "torlink");
    copy_str(out->password, sizeof(out->password), "");
    copy_str(out->server_id, sizeof(out->server_id), "");
    copy_str(out->server_name, sizeof(out->server_name), "Torlink Stream");
    copy_str(out->machine_name, sizeof(out->machine_name), "");
    out->media_dir[0] = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_cfg_path, &txt, NULL)) return 0;
    json_bool_value(txt, "enabled", &out->enabled);
    int port = 8096;
    if (json_int_value(txt, "port", &port) && port >= 1024 && port <= 65535) out->port = port;
    json_str_value(txt, "username", out->username, sizeof(out->username));
    json_str_value(txt, "password", out->password, sizeof(out->password));
    json_str_value(txt, "password_hash", out->password_hash, sizeof(out->password_hash));
    json_str_value(txt, "password_salt", out->password_salt, sizeof(out->password_salt));
    json_bool_value(txt, "allow_lan", &out->allow_lan);
    json_str_value(txt, "server_id", out->server_id, sizeof(out->server_id));
    json_str_value(txt, "server_name", out->server_name, sizeof(out->server_name));
    json_str_value(txt, "machine_name", out->machine_name, sizeof(out->machine_name));
    free(txt);
    if (out->username[0] == 0) copy_str(out->username, sizeof(out->username), "torlink");
    if (out->server_name[0] == 0) copy_str(out->server_name, sizeof(out->server_name), "Torlink Stream");
    if (strlen(out->server_id) != 32) hash32("torlink-streamyfin-server", out->server_id);
    /* Privacy: remote clients only ever see Torlink's own app library, never media folders. */
    out->media_dir[0] = 0;
    app_library_dir(out->library_dir, sizeof(out->library_dir));
    return 1;
}

static int cfg_equal(const ServeCfg *a, const ServeCfg *b) {
    return a->enabled == b->enabled && a->port == b->port &&
           strcmp(a->username, b->username) == 0 &&
           strcmp(a->password, b->password) == 0 &&
           strcmp(a->password_hash, b->password_hash) == 0 &&
           strcmp(a->password_salt, b->password_salt) == 0 &&
           a->allow_lan == b->allow_lan &&
           strcmp(a->server_id, b->server_id) == 0 &&
           strcmp(a->server_name, b->server_name) == 0 &&
           strcmp(a->machine_name, b->machine_name) == 0 &&
           strcmp(a->media_dir, b->media_dir) == 0 &&
           strcmp(a->library_dir, b->library_dir) == 0;
}

/* ---------------- user state (played / progress / favorite) ---------------- */

static UserState *state_find_or_add(const char *item_id, int *is_new) {
    if (is_new) *is_new = 0;
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, item_id) == 0) return &g_states[i];
    }
    if (g_state_count >= TSERVER_MAX_STATES) return NULL;
    if (is_new) *is_new = 1;
    UserState *st = &g_states[g_state_count++];
    memset(st, 0, sizeof(*st));
    copy_str(st->item_id, sizeof(st->item_id), item_id);
    return st;
}

static int state_favorite_locked(const char *item_id) {
    if (!item_id || !item_id[0]) return 0;
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, item_id) == 0) return g_states[i].favorite ? 1 : 0;
    }
    return 0;
}

static void save_states_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < g_state_count; i++) {
        UserState *st = &g_states[i];
        char line[256];
        snprintf(line, sizeof(line), "%s\t%lld\t%d\t%d\t%lld\n", st->item_id,
                 (long long)st->position_ticks, st->played, st->favorite, (long long)st->last_played);
        sb_add(&b, line);
    }
    write_file_atomic_utf8(g_state_path, b.p ? b.p : "", b.n);
    sb_free(&b);
    peer_wake_event();
}

static void load_states_locked(void) {
    g_state_count = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_state_path, &txt, NULL)) return;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    while (line && g_state_count < TSERVER_MAX_STATES) {
        char *parts[5] = {0};
        int np = 0;
        char *p = line;
        while (np < 5) {
            parts[np++] = p;
            char *tab = strchr(p, '\t');
            if (!tab) break;
            *tab = 0;
            p = tab + 1;
        }
        if (np >= 4 && strlen(parts[0]) == 32) {
            UserState *st = &g_states[g_state_count++];
            memset(st, 0, sizeof(*st));
            copy_str(st->item_id, sizeof(st->item_id), parts[0]);
            st->position_ticks = (int64_t)strtoll(parts[1], NULL, 10);
            st->played = atoi(parts[2]);
            st->favorite = atoi(parts[3]);
            st->last_played = np >= 5 ? (int64_t)strtoll(parts[4], NULL, 10) : 0;
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
}

/* ---------------- display preferences (Jellyfin clients) ---------------- */

static void display_pref_key(const char *id, const char *client, char *out, size_t cap) {
    if (cap) out[0] = 0;
    char clean_id[128], clean_client[128];
    copy_str(clean_id, sizeof(clean_id), id ? id : "");
    copy_str(clean_client, sizeof(clean_client), client ? client : "");
    for (char *p = clean_id; *p; p++) if (*p == '\t' || *p == '\r' || *p == '\n' || *p == '|') *p = '_';
    for (char *p = clean_client; *p; p++) if (*p == '\t' || *p == '\r' || *p == '\n' || *p == '|') *p = '_';
    snprintf(out, cap, "%s|%s", clean_id, clean_client);
}

static DisplayPref *display_pref_find_locked(const char *key) {
    for (int i = 0; i < g_display_pref_count; i++) {
        if (strcmp(g_display_prefs[i].key, key) == 0) return &g_display_prefs[i];
    }
    return NULL;
}

static void load_display_prefs_locked(void) {
    g_display_pref_count = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_display_prefs_path, &txt, NULL)) return;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    while (line && g_display_pref_count < TSERVER_MAX_DISPLAY_PREFS) {
        char *tab = strchr(line, '\t');
        if (!tab) { line = strtok_s(NULL, "\r\n", &save); continue; }
        *tab = 0;
        if (line[0] && tab[1]) {
            DisplayPref *d = &g_display_prefs[g_display_pref_count++];
            memset(d, 0, sizeof(*d));
            copy_str(d->key, sizeof(d->key), line);
            copy_str(d->json, sizeof(d->json), tab + 1);
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
}

static void save_display_prefs_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < g_display_pref_count; i++) {
        sb_add(&b, g_display_prefs[i].key);
        sb_ch(&b, '\t');
        sb_add(&b, g_display_prefs[i].json);
        sb_ch(&b, '\n');
    }
    write_file_atomic_utf8(g_display_prefs_path, b.p ? b.p : "", b.n);
    sb_free(&b);
    peer_wake_event();
}

/* ---------------- sessions ---------------- */

static int session_find_token_locked(const char *token) {
    if (!token || !token[0]) return -1;
    for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
        if (g_sessions[i].used && strcmp(g_sessions[i].token, token) == 0) return i;
    }
    return -1;
}

static void save_tokens_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
        Session *s = &g_sessions[i];
        if (!s->used) continue;
        char line[768];
        snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%lld\n",
                 s->token, s->user_id, s->username, s->device_id, s->client, s->device_name,
                 s->version, (long long)s->created);
        sb_add(&b, line);
    }
    write_file_atomic_utf8(g_tokens_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void clear_sessions_locked(void) {
    memset(g_sessions, 0, sizeof(g_sessions));
    DeleteFileA(g_tokens_path);
}

static void load_tokens_locked(const ServeCfg *cfg) {
    memset(g_sessions, 0, sizeof(g_sessions));
    char *txt = NULL;
    if (!read_file_utf8(g_tokens_path, &txt, NULL)) return;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    int count = 0;
    while (line && count < TSERVER_MAX_SESSIONS) {
        char *parts[8] = {0};
        int np = 0;
        char *p = line;
        while (np < 8) {
            parts[np++] = p;
            char *tab = strchr(p, '\t');
            if (!tab) break;
            *tab = 0;
            p = tab + 1;
        }
        if (np >= 4 && parts[0][0]) {
            Session *s = &g_sessions[count++];
            memset(s, 0, sizeof(*s));
            s->used = 1;
            copy_str(s->token, sizeof(s->token), parts[0]);
            copy_str(s->user_id, sizeof(s->user_id), parts[1]);
            copy_str(s->username, sizeof(s->username), parts[2]);
            copy_str(s->device_id, sizeof(s->device_id), parts[3]);
            if (np > 4) copy_str(s->client, sizeof(s->client), parts[4]);
            if (np > 5) copy_str(s->device_name, sizeof(s->device_name), parts[5]);
            if (np > 6) copy_str(s->version, sizeof(s->version), parts[6]);
            if (np > 7) s->created = (int64_t)strtoll(parts[7], NULL, 10);
            s->last_seen = 0;
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
}

static Session *session_for_login_locked(const char *username, const char *user_id,
                                         const char *device_id, const char *client,
                                         const char *device_name, const char *version,
                                         const char *ip) {
    Session *slot = NULL;
    if (device_id && device_id[0]) {
        for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
            if (g_sessions[i].used && strcmp(g_sessions[i].device_id, device_id) == 0 &&
                strcmp(g_sessions[i].username, username) == 0) {
                slot = &g_sessions[i];
                break;
            }
        }
    }
    if (!slot) {
        for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
            if (!g_sessions[i].used) { slot = &g_sessions[i]; break; }
        }
    }
    if (!slot) {
        /* evict the least recently seen slot */
        int oldest = 0;
        for (int i = 1; i < TSERVER_MAX_SESSIONS; i++) {
            if (g_sessions[i].last_seen < g_sessions[oldest].last_seen) oldest = i;
        }
        slot = &g_sessions[oldest];
    }
    if (!slot->used || !slot->token[0]) {
        memset(slot, 0, sizeof(*slot));
        slot->used = 1;
        random_hex(slot->token, 32);
        slot->created = (int64_t)time(NULL);
    }
    slot->used = 1;
    copy_str(slot->user_id, sizeof(slot->user_id), user_id);
    copy_str(slot->username, sizeof(slot->username), username);
    copy_str(slot->device_id, sizeof(slot->device_id), device_id);
    copy_str(slot->client, sizeof(slot->client), client);
    copy_str(slot->device_name, sizeof(slot->device_name), device_name);
    copy_str(slot->version, sizeof(slot->version), version);
    copy_str(slot->ip, sizeof(slot->ip), ip);
    slot->last_seen = (int64_t)time(NULL);
    return slot;
}

static int session_active(const Session *s, int64_t now) {
    if (!s->used) return 0;
    return s->ws_active || s->playing || (s->last_seen > 0 && now - s->last_seen <= 120);
}

/* ---------------- library scan ---------------- */

typedef struct {
    char *path;
    int64_t mtime;
    int64_t size;
    uint64_t id;
    int prio;
} PathItem;

typedef struct {
    PathItem items[TSERVER_MAX_FILES];
    int count;
} PathList;

static int is_video_ext(const char *ext) {
    static const char *exts[] = {
        "mp4", "mkv", "webm", "avi", "mov", "m4v", "wmv", "flv", "ts", "m2ts",
        "mpg", "mpeg", "ogv", "3gp", "mts", NULL
    };
    for (int i = 0; exts[i]; i++) if (streqi(ext, exts[i])) return 1;
    return 0;
}

static int has_enhanced_marker_utf8(const char *video_path) {
    if (!video_path || !video_path[0]) return 0;
    wchar_t *w = NULL;
    if (!utf8_to_wide_alloc(video_path, &w)) return 0;
    wchar_t marker[2200];
    int n = swprintf(marker, 2200, L"%ls.torlink-enhanced", w);
    free(w);
    if (n <= 0) return 0;
    return GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES;
}

static uint64_t file_id_of_w(const wchar_t *path) {
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION fi;
    uint64_t id = 0;
    if (GetFileInformationByHandle(h, &fi)) {
        uint64_t idx = ((uint64_t)fi.nFileIndexHigh << 32) | fi.nFileIndexLow;
        id = (idx * 0x9e3779b97f4a7c15ULL) ^ ((uint64_t)fi.dwVolumeSerialNumber * 0xbf58476d1ce4e5b9ULL);
        if (id == 0) id = 1;
    }
    CloseHandle(h);
    return id;
}

static int wide_has_token_i(const wchar_t *s, const wchar_t *tok) {
    size_t tl = wcslen(tok);
    for (const wchar_t *p = s; *p; p++) {
        int ok = 1;
        for (size_t i = 0; i < tl; i++) {
            wchar_t a = p[i], b = tok[i];
            if (a >= L'A' && a <= L'Z') a = a - L'A' + L'a';
            if (b >= L'A' && b <= L'Z') b = b - L'A' + L'a';
            if (a != b) { ok = 0; break; }
        }
        if (!ok) continue;
        int before = (p == s) || !(iswalnum(p[-1]) || p[-1] == L'_');
        int after = (p[tl] == 0) || !(iswalnum(p[tl]) || p[tl] == L'_');
        if (before && after) return 1;
    }
    return 0;
}

static int wide_is_junk_media(const wchar_t *name) {
    return wide_has_token_i(name, L"sample") || wide_has_token_i(name, L"trailer") ||
           wide_has_token_i(name, L"extras") || wide_has_token_i(name, L"featurette") ||
           wide_has_token_i(name, L"featurettes") || wide_has_token_i(name, L"bonus");
}

static void scan_dir_w(const wchar_t *dir, int depth, PathList *pl, int prio) {
    if (depth > 8 || pl->count >= TSERVER_MAX_FILES) return;
    wchar_t pat[2048];
    if (swprintf(pat, 2048, L"%ls\\*", dir) <= 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (pl->count >= TSERVER_MAX_FILES) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.cFileName[0] == L'.') continue;
        if (wcscmp(fd.cFileName, L"System Volume Information") == 0 ||
            wcscmp(fd.cFileName, L"$RECYCLE.BIN") == 0) continue;
        wchar_t child[2048];
        if (swprintf(child, 2048, L"%ls\\%ls", dir, fd.cFileName) <= 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (wide_is_junk_media(fd.cFileName)) continue;
            scan_dir_w(child, depth + 1, pl, prio);
        } else {
            if (wide_is_junk_media(fd.cFileName)) continue;
            const wchar_t *dot = wcsrchr(fd.cFileName, L'.');
            if (!dot || dot[1] == 0) continue;
            char ext[32];
            wide_to_utf8(dot + 1, ext, sizeof(ext));
            if (!is_video_ext(ext)) continue;
            int need = WideCharToMultiByte(CP_UTF8, 0, child, -1, NULL, 0, NULL, NULL);
            if (need <= 0) continue;
            char *u = (char *)malloc((size_t)need);
            if (!u) continue;
            WideCharToMultiByte(CP_UTF8, 0, child, -1, u, need, NULL, NULL);
            PathItem *pi = &pl->items[pl->count++];
            pi->path = u;
            ULARGE_INTEGER sz;
            sz.LowPart = fd.nFileSizeLow;
            sz.HighPart = fd.nFileSizeHigh;
            pi->size = (int64_t)sz.QuadPart;
            ULARGE_INTEGER ft;
            ft.LowPart = fd.ftLastWriteTime.dwLowDateTime;
            ft.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            pi->mtime = (int64_t)((ft.QuadPart / 10000000ULL) - 11644473600ULL);
            pi->id = file_id_of_w(child);
            pi->prio = prio;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static int path_cmp(const void *a, const void *b) {
    const PathItem *pa = (const PathItem *)a;
    const PathItem *pb = (const PathItem *)b;
    return _stricmp(pa->path, pb->path);
}

static void clean_title(char *s) {
    char tmp[512];
    size_t o = 0;
    int last_space = 1;
    for (size_t i = 0; s[i] && o + 1 < sizeof(tmp); i++) {
        char c = s[i];
        if (c == '.' || c == '_') c = ' ';
        if (c == ' ') {
            if (last_space) continue;
            last_space = 1;
        } else {
            last_space = 0;
        }
        tmp[o++] = c;
    }
    while (o > 0 && (tmp[o - 1] == ' ' || tmp[o - 1] == '-' || tmp[o - 1] == '(')) o--;
    size_t start = 0;
    while (start < o && (tmp[start] == ' ' || tmp[start] == '-')) start++;
    tmp[o] = 0;
    copy_str(s, 512, tmp + start);
}

static const char *base_name_of(const char *path) {
    const char *last = path;
    for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') last = p + 1;
    return last;
}

static void parent_dir_name(const char *path, char *out, size_t cap) {
    out[0] = 0;
    const char *last = path;
    for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') last = p + 1;
    if (last == path) return;
    const char *end = last - 1;
    if (end > path && (*(end) == '\\' || *(end) == '/')) end--;
    const char *start = end;
    while (start > path && *(start - 1) != '\\' && *(start - 1) != '/') start--;
    size_t n = (size_t)(end - start + 1);
    if (n >= cap) n = cap - 1;
    memcpy(out, start, n);
    out[n] = 0;
}

static int find_se_pattern(const char *s, size_t *pos, size_t *len, int *season, int *ep) {
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        char c = (char)tolower((unsigned char)s[i]);
        if (c == 's' && (i == 0 || !isalnum((unsigned char)s[i - 1]))) {
            size_t j = i + 1;
            int sn = 0, sd = 0;
            while (j < n && isdigit((unsigned char)s[j]) && sd < 2) { sn = sn * 10 + (s[j] - '0'); j++; sd++; }
            if (sd >= 1 && j < n && (s[j] == 'e' || s[j] == 'E')) {
                size_t k = j + 1;
                int en = 0, ed = 0;
                while (k < n && isdigit((unsigned char)s[k]) && ed < 3) { en = en * 10 + (s[k] - '0'); k++; ed++; }
                if (ed >= 1 && (k == n || !isalnum((unsigned char)s[k]) || s[k] == '.' || s[k] == ' ' || s[k] == '_' || s[k] == '-')) {
                    *pos = i; *len = k - i; *season = sn; *ep = en;
                    return 1;
                }
            }
        }
        if (isdigit((unsigned char)s[i]) && (i == 0 || !isalnum((unsigned char)s[i - 1]))) {
            size_t j = i;
            int sn = 0, sd = 0;
            while (j < n && isdigit((unsigned char)s[j]) && sd < 2) { sn = sn * 10 + (s[j] - '0'); j++; sd++; }
            if (sd >= 1 && j < n && (s[j] == 'x' || s[j] == 'X')) {
                size_t k = j + 1;
                int en = 0, ed = 0;
                while (k < n && isdigit((unsigned char)s[k]) && ed < 3) { en = en * 10 + (s[k] - '0'); k++; ed++; }
                if (ed >= 2 && (k == n || !isalnum((unsigned char)s[k]) || s[k] == '.' || s[k] == ' ')) {
                    *pos = i; *len = k - i; *season = sn; *ep = en;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int token_is_quality(const char *tok) {
    static const char *q[] = {
        "1080p", "720p", "2160p", "480p", "4k", "uhd", "webrip", "web-dl", "web", "bluray",
        "blu-ray", "brrip", "bdrip", "hdtv", "dvdrip", "hdrip", "remux", "x264", "x265",
        "h264", "h265", "hevc", "xvid", "divx", "aac", "ac3", "eac3", "dts", "truehd",
        "atmos", "ddp5", "dd5", "hdr", "hdr10", "dv", "proper", "repack", "internal",
        "nf", "amzn", "dsnp", "hulu", "max", "multi", "dual", "subbed", "dubbed", NULL
    };
    for (int i = 0; q[i]; i++) if (streqi(tok, q[i])) return 1;
    return 0;
}

static int parse_year_token(const char *s, size_t *pos, int *year) {
    size_t n = strlen(s);
    for (size_t i = 0; i + 4 <= n; i++) {
        if (i > 0 && isalnum((unsigned char)s[i - 1])) continue;
        if (i + 4 < n && isalnum((unsigned char)s[i + 4])) continue;
        if ((s[i] == '1' && s[i + 1] == '9') || (s[i] == '2' && s[i + 1] == '0')) {
            if (isdigit((unsigned char)s[i + 2]) && isdigit((unsigned char)s[i + 3])) {
                *pos = i;
                *year = (s[i] - '0') * 1000 + (s[i + 1] - '0') * 100 + (s[i + 2] - '0') * 10 + (s[i + 3] - '0');
                return 1;
            }
        }
    }
    return 0;
}

static void cut_quality_tokens(char *s) {
    size_t n = strlen(s);
    size_t o = 0;
    int last_space = 1;
    size_t i = 0;
    while (i < n) {
        size_t start = i;
        while (i < n && s[i] != ' ') i++;
        size_t len = i - start;
        char tok[64];
        if (len >= sizeof(tok)) len = sizeof(tok) - 1;
        memcpy(tok, s + start, len);
        tok[len] = 0;
        if (token_is_quality(tok)) break;
        if (!last_space && o + 1 < 512) s[o++] = ' ';
        for (size_t k = 0; k < len && o + 1 < 512; k++) s[o++] = tok[k];
        last_space = 0;
        while (i < n && s[i] == ' ') i++;
    }
    s[o] = 0;
}

static Item *items_find(Item *arr, int n, const char *id) {
    for (int i = 0; i < n; i++) if (strcmp(arr[i].id, id) == 0) return &arr[i];
    return NULL;
}

static void items_push(Item **arr, int *n, int *cap, const Item *it) {
    if (*n >= *cap) {
        int nc = *cap ? *cap * 2 : 64;
        Item *na = (Item *)realloc(*arr, (size_t)nc * sizeof(Item));
        if (!na) return;
        *arr = na; *cap = nc;
    }
    (*arr)[*n] = *it;
    (*n)++;
}

static void load_metadata_locked(void);
static void apply_metadata_locked(void);
static void load_collections_locked(void);
static void load_watchlists_locked(void);
static void history_append_item(const Item *it, const char *event, const Session *sess,
                               int64_t watched_secs, int64_t pos_ticks, int completion);
static void send_session_command(const char *key, const char *cmd, long long seek_ticks);
static Collection *collection_find_locked(const char *id);
static void write_catalog_locked(void);
static void write_library_files_locked(void);
static void collect_all_sidecars_locked(void);

static int scan_library_locked(const char *media_dir) {
    (void)media_dir;
    PathList *pl = (PathList *)calloc(1, sizeof(PathList));
    if (!pl) return 0;
    /* Privacy: only scan Torlink's app-owned organized library directory.
       Never walk the download folder, user media folders or any other PC path. */
    char lib_dir[1024];
    app_library_dir(lib_dir, sizeof(lib_dir));
    copy_str(g_cfg.library_dir, sizeof(g_cfg.library_dir), lib_dir);
    wchar_t *wlib = NULL;
    if (utf8_to_wide_alloc(lib_dir, &wlib)) {
        scan_dir_w(wlib, 0, pl, 0);
        free(wlib);
    }
    /* De-duplicate hardlinked copies: the organized library copy (prio 0) wins. */
    if (pl->count > 1) {
        int w = 0;
        for (int i = 0; i < pl->count; i++) {
            int dup = 0;
            if (pl->items[i].id != 0) {
                for (int j = 0; j < w; j++) {
                    if (pl->items[j].id == pl->items[i].id) {
                        if (pl->items[i].prio < pl->items[j].prio) {
                            free(pl->items[j].path);
                            pl->items[j] = pl->items[i];
                        } else {
                            free(pl->items[i].path);
                        }
                        dup = 1;
                        break;
                    }
                }
            }
            if (!dup) {
                if (w != i) pl->items[w] = pl->items[i];
                w++;
            }
        }
        pl->count = w;
    }
    qsort(pl->items, (size_t)pl->count, sizeof(PathItem), path_cmp);

    Item *arr = NULL;
    int n = 0, cap = 0;
    int ok = 1;
    for (int i = 0; i < pl->count; i++) {
        const char *path = pl->items[i].path;
        int enhanced_audio = has_enhanced_marker_utf8(path);
        const char *base = base_name_of(path);
        char stem[512];
        copy_str(stem, sizeof(stem), base);
        char *dot = strrchr(stem, '.');
        char ext[32] = "";
        if (dot) {
            copy_str(ext, sizeof(ext), dot + 1);
            *dot = 0;
        }
        char base_clean[512];
        copy_str(base_clean, sizeof(base_clean), stem);
        clean_title(base_clean);

        size_t se_pos = 0, se_len = 0;
        int season = 0, ep = 0;
        int is_ep = find_se_pattern(stem, &se_pos, &se_len, &season, &ep);
        if (is_ep) {
            char show[256];
            size_t sl = se_pos;
            while (sl > 0 && (stem[sl - 1] == '.' || stem[sl - 1] == ' ' || stem[sl - 1] == '-' || stem[sl - 1] == '_')) sl--;
            if (sl == 0) {
                char parent[256];
                parent_dir_name(path, parent, sizeof(parent));
                copy_str(show, sizeof(show), parent);
            } else {
                memset(show, 0, sizeof(show));
                size_t cpy = sl < sizeof(show) - 1 ? sl : sizeof(show) - 1;
                memcpy(show, stem, cpy);
            }
            clean_title(show);
            if (show[0] == 0) copy_str(show, sizeof(show), "Unknown Series");
            char show_lower[256];
            copy_str(show_lower, sizeof(show_lower), show);
            for (char *p = show_lower; *p; p++) *p = (char)tolower((unsigned char)*p);
            char key[320];
            snprintf(key, sizeof(key), "series:%s", show_lower);
            char series_id[33];
            hash32(key, series_id);
            Item *series = items_find(arr, n, series_id);
            if (!series) {
                Item it;
                memset(&it, 0, sizeof(it));
                it.type = 1;
                copy_str(it.id, sizeof(it.id), series_id);
                copy_str(it.name, sizeof(it.name), show);
                copy_str(it.sort_name, sizeof(it.sort_name), show_lower);
                copy_str(it.overview, sizeof(it.overview), "TV series served from your Torlink library.");
                items_push(&arr, &n, &cap, &it);
            }
            char skey[128];
            snprintf(skey, sizeof(skey), "season:%s:%d", series_id, season);
            char season_id[33];
            hash32(skey, season_id);
            Item *se = items_find(arr, n, season_id);
            if (!se) {
                char sname[64];
                if (season == 0) copy_str(sname, sizeof(sname), "Specials");
                else snprintf(sname, sizeof(sname), "Season %d", season);
                Item it;
                memset(&it, 0, sizeof(it));
                it.type = 2;
                copy_str(it.id, sizeof(it.id), season_id);
                copy_str(it.name, sizeof(it.name), sname);
                copy_str(it.sort_name, sizeof(it.sort_name), sname);
                copy_str(it.series_id, sizeof(it.series_id), series_id);
                copy_str(it.series_name, sizeof(it.series_name), show);
                it.season_num = season;
                items_push(&arr, &n, &cap, &it);
            }
            char ename[256];
            size_t ep_start = se_pos + se_len;
            while (stem[ep_start] == '.' || stem[ep_start] == ' ' || stem[ep_start] == '-' || stem[ep_start] == '_') ep_start++;
            copy_str(ename, sizeof(ename), stem + ep_start);
            clean_title(ename);
            cut_quality_tokens(ename);
            if (ename[0] == 0) snprintf(ename, sizeof(ename), "Episode %d", ep);
            Item e;
            memset(&e, 0, sizeof(e));
            e.type = 3;
            hash32(path, e.id);
            copy_str(e.name, sizeof(e.name), ename);
            copy_str(e.sort_name, sizeof(e.sort_name), ename);
            copy_str(e.series_id, sizeof(e.series_id), series_id);
            copy_str(e.series_name, sizeof(e.series_name), show);
            copy_str(e.season_id, sizeof(e.season_id), season_id);
            e.season_num = season;
            e.ep_num = ep;
            copy_str(e.container, sizeof(e.container), ext);
            for (char *p = e.container; *p; p++) *p = (char)tolower((unsigned char)*p);
            copy_str(e.path_utf8, sizeof(e.path_utf8), path);
            e.mtime = pl->items[i].mtime;
            e.file_size = pl->items[i].size;
            e.enhanced_audio = enhanced_audio;
            copy_str(e.overview, sizeof(e.overview), "Episode from your Torlink library.");
            items_push(&arr, &n, &cap, &e);
        } else {
            char title[512];
            copy_str(title, sizeof(title), stem);
            size_t yp = 0;
            int year = 0;
            int has_year = parse_year_token(title, &yp, &year);
            if (has_year) {
                title[yp] = 0;
            } else {
                char parent[256];
                parent_dir_name(path, parent, sizeof(parent));
                size_t pp = 0;
                int py = 0;
                if (parse_year_token(parent, &pp, &py)) {
                    copy_str(title, sizeof(title), parent);
                    title[pp] = 0;
                    year = py;
                    has_year = 1;
                }
            }
            clean_title(title);
            if (!has_year) cut_quality_tokens(title);
            if (title[0] == 0) copy_str(title, sizeof(title), base_clean);
            if (title[0] == 0) copy_str(title, sizeof(title), "Untitled");
            Item m;
            memset(&m, 0, sizeof(m));
            m.type = 0;
            hash32(path, m.id);
            copy_str(m.name, sizeof(m.name), title);
            char lower[256];
            copy_str(lower, sizeof(lower), title);
            for (char *p = lower; *p; p++) *p = (char)tolower((unsigned char)*p);
            copy_str(m.sort_name, sizeof(m.sort_name), lower);
            m.year = has_year ? year : 0;
            copy_str(m.container, sizeof(m.container), ext);
            for (char *p = m.container; *p; p++) *p = (char)tolower((unsigned char)*p);
            copy_str(m.path_utf8, sizeof(m.path_utf8), path);
            m.mtime = pl->items[i].mtime;
            m.file_size = pl->items[i].size;
            m.enhanced_audio = enhanced_audio;
            copy_str(m.overview, sizeof(m.overview), "Movie served from your Torlink library.");
            items_push(&arr, &n, &cap, &m);
        }
        free(pl->items[i].path);
    }
    free(pl);

    for (int i = 0; i < n; i++) {
        if (arr[i].type == 1) {
            int seasons = 0, eps = 0;
            for (int j = 0; j < n; j++) {
                if (arr[j].type == 2 && strcmp(arr[j].series_id, arr[i].id) == 0) seasons++;
                if (arr[j].type == 3 && strcmp(arr[j].series_id, arr[i].id) == 0) eps++;
            }
            arr[i].child_count = seasons;
            arr[i].recursive_count = eps;
        } else if (arr[i].type == 2) {
            int eps = 0;
            for (int j = 0; j < n; j++) {
                if (arr[j].type == 3 && strcmp(arr[j].season_id, arr[i].id) == 0) eps++;
            }
            arr[i].child_count = eps;
            arr[i].recursive_count = eps;
        }
    }

    Item *old = g_items;
    g_items = arr;
    g_item_count = n;
    g_last_scan = time(NULL);
    g_scan_ok = ok;
    g_scan_error[0] = 0;
    if (old) free(old);
    load_metadata_locked();
    apply_metadata_locked();
    load_collections_locked();
    collect_all_sidecars_locked();
    write_catalog_locked();
    write_library_files_locked();
    return n;
}

static int copy_item_locked(const char *id, Item *out) {
    for (int i = 0; i < g_item_count; i++) {
        if (strcmp(g_items[i].id, id) == 0) {
            *out = g_items[i];
            return 1;
        }
    }
    return 0;
}

static void sanitize_field(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t o = 0;
    if (src) {
        for (const char *p = src; *p && o + 1 < cap; p++) {
            char c = *p;
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
            dst[o++] = c;
        }
    }
    dst[o] = 0;
}

static int split_tabs(char *line, char **fields, int maxf) {
    int n = 0;
    char *p = line;
    while (n < maxf) {
        fields[n++] = p;
        char *tab = strchr(p, '\t');
        if (!tab) break;
        *tab = 0;
        p = tab + 1;
    }
    return n;
}

static void load_metadata_locked(void) {
    if (g_meta) { free(g_meta); g_meta = NULL; }
    g_meta_count = 0;
    char *txt = NULL;
    size_t len = 0;
    if (!read_file_utf8(g_meta_path, &txt, &len)) return;
    int cap = 0;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    while (line) {
        if (line[0]) {
            char *f[15] = {0};
            int nf = split_tabs(line, f, 15);
            if (nf >= 2 && strlen(f[0]) == 32) {
                if (g_meta_count >= cap) {
                    int nc = cap ? cap * 2 : 64;
                    MetaEntry *nm = (MetaEntry *)realloc(g_meta, (size_t)nc * sizeof(MetaEntry));
                    if (!nm) break;
                    g_meta = nm; cap = nc;
                }
                MetaEntry *m = &g_meta[g_meta_count++];
                memset(m, 0, sizeof(*m));
                copy_str(m->id, sizeof(m->id), f[0]);
                if (nf > 1) copy_str(m->title, sizeof(m->title), f[1]);
                if (nf > 2) copy_str(m->overview, sizeof(m->overview), f[2]);
                if (nf > 3) m->year = atoi(f[3]);
                if (nf > 4) m->runtime_ticks = (int64_t)strtoll(f[4], NULL, 10);
                if (nf > 5) m->rating = atof(f[5]);
                if (nf > 6) copy_str(m->genres, sizeof(m->genres), f[6]);
                if (nf > 7) copy_str(m->poster, sizeof(m->poster), f[7]);
                if (nf > 8) copy_str(m->backdrop, sizeof(m->backdrop), f[8]);
                if (nf > 9) copy_str(m->media_type, sizeof(m->media_type), f[9]);
                if (nf > 10) copy_str(m->tmdb_id, sizeof(m->tmdb_id), f[10]);
                if (nf > 11) copy_str(m->people, sizeof(m->people), f[11]);
                if (nf > 12) copy_str(m->studios, sizeof(m->studios), f[12]);
                if (nf > 13) copy_str(m->tagline, sizeof(m->tagline), f[13]);
            }
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
    (void)len;
}

static void history_clean_copy(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t o = 0;
    if (src) {
        for (const char *p = src; *p && o + 1 < cap; p++) {
            char c = *p;
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
            dst[o++] = c;
        }
    }
    dst[o] = 0;
}

static void history_append_raw(const char *line) {
    if (!g_history_path[0]) return;
    HANDLE h = CreateFileA(g_history_path, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    SetFilePointer(h, 0, NULL, FILE_END);
    DWORD wr = 0;
    WriteFile(h, line, (DWORD)strlen(line), &wr, NULL);
    CloseHandle(h);
}

static void history_append_item(const Item *it, const char *event, const Session *sess,
                                int64_t watched_secs, int64_t pos_ticks, int completion) {
    if (!it) return;
    const char *user = (sess && sess->username[0]) ? sess->username : g_cfg.username;
    const char *client = sess ? sess->client : "Torlink";
    const char *device = (sess && sess->device_name[0]) ? sess->device_name : ((sess && sess->device_id[0]) ? sess->device_id : "API");
    char title[300], series[300], genres[300], u[80], cl[80], dev[160];
    const char *raw_title = it->meta_title[0] ? it->meta_title : it->name;
    history_clean_copy(title, sizeof(title), raw_title);
    history_clean_copy(series, sizeof(series), it->series_name);
    history_clean_copy(genres, sizeof(genres), it->meta_genres);
    history_clean_copy(u, sizeof(u), user);
    history_clean_copy(cl, sizeof(cl), client);
    history_clean_copy(dev, sizeof(dev), device);
    const char *mt = it->type == 0 ? "movie" : (it->type == 3 ? "episode" : (it->type == 1 ? "series" : "season"));
    int64_t dur_secs = it->meta_runtime_ticks > 0 ? it->meta_runtime_ticks / 10000000LL : 0;
    char line[2200];
    int n = snprintf(line, sizeof(line), "%lld\t%s\t%s\t%s\t%s\t%s\t%s\t%d\t%d\t%s\t%s\t%s\t%lld\t%lld\t%d\t%lld\t%s\n",
                     (long long)time(NULL), event ? event : "event", it->id, it->meta_tmdb_id, mt,
                     title, series, it->type == 3 ? it->season_num : 0, it->type == 3 ? it->ep_num : 0,
                     u, cl, dev, (long long)watched_secs, (long long)dur_secs, completion,
                     (long long)pos_ticks, genres);
    if (n > 0) history_append_raw(line);
}

static Collection *collections_add_locked(int *cap) {
    if (g_collection_count >= *cap) {
        int nc = *cap ? *cap * 2 : 16;
        Collection *ncol = (Collection *)realloc(g_collections, (size_t)nc * sizeof(Collection));
        if (!ncol) return NULL;
        g_collections = ncol;
        *cap = nc;
    }
    Collection *c = &g_collections[g_collection_count++];
    memset(c, 0, sizeof(*c));
    return c;
}

static void load_collections_locked(void) {
    if (g_collections) { free(g_collections); g_collections = NULL; }
    g_collection_count = 0;
    char fav_id[33];
    hash32("collection:my-favorites", fav_id);
    int cap = 0;
    char *txt = NULL;
    if (read_file_utf8(g_collections_path, &txt, NULL)) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line) {
            if (line[0]) {
                char *f[4] = {0};
                int nf = split_tabs(line, f, 4);
                if (nf >= 4 && strlen(f[0]) == 32 && f[1][0]) {
                    if (!streqi(f[0], fav_id) && !streqi(f[1], "My Favorites")) {
                        Collection *c = collections_add_locked(&cap);
                        if (!c) break;
                        copy_str(c->id, sizeof(c->id), f[0]);
                        copy_str(c->name, sizeof(c->name), f[1]);
                        copy_str(c->overview, sizeof(c->overview), f[2]);
                        copy_str(c->items, sizeof(c->items), f[3]);
                        int cnt = 0;
                        const char *q = c->items;
                        while (q && *q) {
                            const char *bar = strchr(q, '|');
                            size_t ln = bar ? (size_t)(bar - q) : strlen(q);
                            if (ln == 32) cnt++;
                            if (!bar) break;
                            q = bar + 1;
                        }
                        c->item_count = cnt;
                    }
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
    /* Live "My Favorites" collection: synthesized from the shared Jellyfin
       user-state favorite flags so it stays current even while the UI is closed
       and Streamyfin / Android TV toggles favorites directly. */
    char fav_ids[4096];
    fav_ids[0] = 0;
    size_t fpos = 0;
    int fcount = 0;
    for (int s = 0; s < g_state_count && fcount < 80; s++) {
        if (!g_states[s].favorite || strlen(g_states[s].item_id) != 32) continue;
        int exists = 0;
        for (int i = 0; i < g_item_count; i++) {
            if (streqi(g_items[i].id, g_states[s].item_id)) { exists = 1; break; }
        }
        if (!exists) continue;
        if (fpos + 34u >= sizeof(fav_ids)) break;
        if (fcount) fav_ids[fpos++] = '|';
        memcpy(fav_ids + fpos, g_states[s].item_id, 32u);
        fpos += 32u;
        fav_ids[fpos] = 0;
        fcount++;
    }
    if (fcount > 0) {
        Collection *c = collections_add_locked(&cap);
        if (c) {
            copy_str(c->id, sizeof(c->id), fav_id);
            copy_str(c->name, sizeof(c->name), "My Favorites");
            copy_str(c->overview, sizeof(c->overview), "Favorites from your Local Library");
            copy_str(c->items, sizeof(c->items), fav_ids);
            c->item_count = fcount;
        }
    }
}

static Collection *collection_find_locked(const char *id) {
    if (!id || !id[0]) return NULL;
    for (int i = 0; i < g_collection_count; i++) {
        if (streqi(g_collections[i].id, id)) return &g_collections[i];
    }
    return NULL;
}

static int collection_list_has_locked(const Collection *c, const char *id) {
    if (!c || !id || !id[0]) return 0;
    const char *q = c->items;
    while (q && *q) {
        const char *bar = strchr(q, '|');
        size_t ln = bar ? (size_t)(bar - q) : strlen(q);
        if (ln == strlen(id) && _strnicmp(q, id, ln) == 0) return 1;
        if (!bar) break;
        q = bar + 1;
    }
    return 0;
}

#define TSERVER_MAX_WATCHLISTS 256
#define TSERVER_MAX_WATCHLIST_ITEMS 4096
#define TSERVER_MAX_WL_IDS 64

typedef struct {
    int id;
    char name[128];
    char description[256];
    int is_public;
    char allowed_item_type[16];
    char default_sort_order[24];
    int64_t created_at;
    int64_t updated_at;
    char user_id[33];
} UserWatchlist;

typedef struct {
    int watchlist_id;
    char item_id[33];
    int position;
    int64_t added_at;
} WatchlistItemEntry;

static UserWatchlist g_watchlists[TSERVER_MAX_WATCHLISTS];
static int g_watchlist_count = 0;
static WatchlistItemEntry g_watchlist_items[TSERVER_MAX_WATCHLIST_ITEMS];
static int g_watchlist_item_count = 0;

typedef struct {
    int id;
    char name[128];
    char description[256];
    int is_public;
    int is_promoted;
    char allowed_item_type[16];
    char default_sort_order[24];
    int64_t created_at;
    int64_t updated_at;
    char user_id[33];
    char ids[TSERVER_MAX_WL_IDS][40];
    int id_count;
} WatchlistView;

static void load_watchlists_locked(void) {
    g_watchlist_count = 0;
    g_watchlist_item_count = 0;
    char *txt = NULL;
    if (read_file_utf8(g_watchlists_path, &txt, NULL)) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line && g_watchlist_count < TSERVER_MAX_WATCHLISTS) {
            if (line[0]) {
                char *f[9] = {0};
                int nf = split_tabs(line, f, 9);
                if (nf >= 2 && f[0][0] && f[1][0]) {
                    UserWatchlist *w = &g_watchlists[g_watchlist_count++];
                    memset(w, 0, sizeof(*w));
                    w->id = atoi(f[0]);
                    copy_str(w->name, sizeof(w->name), f[1]);
                    if (nf > 2) copy_str(w->description, sizeof(w->description), f[2]);
                    if (nf > 3) w->is_public = atoi(f[3]);
                    if (nf > 4) copy_str(w->allowed_item_type, sizeof(w->allowed_item_type), f[4]);
                    if (nf > 5 && f[5][0]) copy_str(w->default_sort_order, sizeof(w->default_sort_order), f[5]);
                    else copy_str(w->default_sort_order, sizeof(w->default_sort_order), "custom");
                    if (nf > 6) w->created_at = (int64_t)strtoll(f[6], NULL, 10);
                    if (nf > 7) w->updated_at = (int64_t)strtoll(f[7], NULL, 10);
                    if (nf > 8) copy_str(w->user_id, sizeof(w->user_id), f[8]);
                    if (w->created_at <= 0) w->created_at = (int64_t)time(NULL);
                    if (w->updated_at <= 0) w->updated_at = w->created_at;
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
    txt = NULL;
    if (read_file_utf8(g_watchlist_items_path, &txt, NULL)) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line && g_watchlist_item_count < TSERVER_MAX_WATCHLIST_ITEMS) {
            if (line[0]) {
                char *f[4] = {0};
                int nf = split_tabs(line, f, 4);
                if (nf >= 2 && f[0][0] && strlen(f[1]) == 32) {
                    WatchlistItemEntry *e = &g_watchlist_items[g_watchlist_item_count++];
                    memset(e, 0, sizeof(*e));
                    e->watchlist_id = atoi(f[0]);
                    copy_str(e->item_id, sizeof(e->item_id), f[1]);
                    if (nf > 2) e->position = atoi(f[2]);
                    if (nf > 3) e->added_at = (int64_t)strtoll(f[3], NULL, 10);
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
}

static void save_watchlists_locked(void) {
    SB b;
    sb_init(&b);
    SB items;
    sb_init(&items);
    for (int i = 0; i < g_watchlist_count; i++) {
        UserWatchlist *w = &g_watchlists[i];
        char name[160], desc[300], allowed[24], order[32], uid[48];
        sanitize_field(name, sizeof(name), w->name);
        sanitize_field(desc, sizeof(desc), w->description);
        sanitize_field(allowed, sizeof(allowed), w->allowed_item_type);
        sanitize_field(order, sizeof(order), w->default_sort_order[0] ? w->default_sort_order : "custom");
        sanitize_field(uid, sizeof(uid), w->user_id);
        char line[1024];
        snprintf(line, sizeof(line), "%d\t%s\t%s\t%d\t%s\t%s\t%lld\t%lld\t%s\n",
                 w->id, name, desc, w->is_public, allowed, order,
                 (long long)w->created_at, (long long)w->updated_at, uid);
        sb_add(&b, line);
    }
    for (int i = 0; i < g_watchlist_item_count; i++) {
        WatchlistItemEntry *e = &g_watchlist_items[i];
        char line[160];
        snprintf(line, sizeof(line), "%d\t%s\t%d\t%lld\n",
                 e->watchlist_id, e->item_id, e->position, (long long)e->added_at);
        sb_add(&items, line);
    }
    write_file_atomic_utf8(g_watchlists_path, b.p ? b.p : "", b.n);
    write_file_atomic_utf8(g_watchlist_items_path, items.p ? items.p : "", items.n);
    sb_free(&b);
    sb_free(&items);
    peer_wake_event();
}

static int collection_numeric_id(const char *hex32) {
    if (!hex32 || strlen(hex32) < 8) return 100001;
    char buf[9];
    memcpy(buf, hex32, 8);
    buf[8] = 0;
    unsigned long v = strtoul(buf, NULL, 16);
    int id = 100000 + (int)(v % 900000000UL);
    if (id <= 0) id = 100001;
    return id;
}

static int watchlist_user_find_locked(int id) {
    for (int i = 0; i < g_watchlist_count; i++) {
        if (g_watchlists[i].id == id) return i;
    }
    return -1;
}

static int watchlist_user_find_name_locked(const char *user_id, const char *name) {
    for (int i = 0; i < g_watchlist_count; i++) {
        if (streqi(g_watchlists[i].user_id, user_id ? user_id : "") && streqi(g_watchlists[i].name, name)) return i;
    }
    return -1;
}

static Collection *collection_find_numeric_locked(int id, int *index_out) {
    for (int i = 0; i < g_collection_count; i++) {
        if (collection_numeric_id(g_collections[i].id) == id) {
            if (index_out) *index_out = i;
            return &g_collections[i];
        }
    }
    return NULL;
}

static void watchlist_view_from_collection_locked(const Collection *c, WatchlistView *v) {
    memset(v, 0, sizeof(*v));
    v->id = collection_numeric_id(c->id);
    copy_str(v->name, sizeof(v->name), c->name);
    copy_str(v->description, sizeof(v->description), c->overview);
    v->is_public = 1;
    v->is_promoted = 1;
    copy_str(v->default_sort_order, sizeof(v->default_sort_order), "custom");
    v->created_at = g_started_at > 0 ? g_started_at : (int64_t)time(NULL);
    v->updated_at = v->created_at;
    copy_str(v->user_id, sizeof(v->user_id), "torlink");
    char copy[4096];
    copy_str(copy, sizeof(copy), c->items);
    char *save = NULL;
    for (char *tok = strtok_s(copy, "|", &save); tok; tok = strtok_s(NULL, "|", &save)) {
        if (strlen(tok) == 32 && v->id_count < TSERVER_MAX_WL_IDS) {
            copy_str(v->ids[v->id_count++], 40, tok);
        }
    }
}

static void watchlist_view_from_user_locked(const UserWatchlist *w, WatchlistView *v) {
    memset(v, 0, sizeof(*v));
    v->id = w->id;
    copy_str(v->name, sizeof(v->name), w->name);
    copy_str(v->description, sizeof(v->description), w->description);
    v->is_public = w->is_public;
    v->is_promoted = 0;
    copy_str(v->allowed_item_type, sizeof(v->allowed_item_type), w->allowed_item_type);
    copy_str(v->default_sort_order, sizeof(v->default_sort_order), w->default_sort_order[0] ? w->default_sort_order : "custom");
    v->created_at = w->created_at;
    v->updated_at = w->updated_at;
    copy_str(v->user_id, sizeof(v->user_id), w->user_id);
    int order[TSERVER_MAX_WL_IDS];
    int n = 0;
    for (int i = 0; i < g_watchlist_item_count && n < TSERVER_MAX_WL_IDS; i++) {
        if (g_watchlist_items[i].watchlist_id != w->id) continue;
        order[n++] = i;
    }
    for (int a = 1; a < n; a++) {
        int key = order[a];
        int b = a - 1;
        while (b >= 0 && (g_watchlist_items[order[b]].position > g_watchlist_items[key].position ||
               (g_watchlist_items[order[b]].position == g_watchlist_items[key].position && order[b] > key))) {
            order[b + 1] = order[b];
            b--;
        }
        order[b + 1] = key;
    }
    for (int i = 0; i < n; i++) {
        copy_str(v->ids[v->id_count++], 40, g_watchlist_items[order[i]].item_id);
    }
}

static void wl_genres_array(SB *b, const char *genres) {
    sb_ch(b, '[');
    if (genres && genres[0]) {
        const char *p = genres;
        int first = 1;
        while (*p) {
            const char *bar = strchr(p, '|');
            size_t n = bar ? (size_t)(bar - p) : strlen(p);
            if (n > 0) {
                if (!first) sb_ch(b, ',');
                first = 0;
                char g[128];
                if (n >= sizeof(g)) n = sizeof(g) - 1;
                memcpy(g, p, n);
                g[n] = 0;
                json_escape(b, g);
            }
            if (!bar) break;
            p = bar + 1;
        }
    }
    sb_ch(b, ']');
}

static const char *wl_item_type_name(const Item *it) {
    if (it->type == 0) return "Movie";
    if (it->type == 1) return "Series";
    if (it->type == 3) return "Episode";
    if (it->type == 2) return "Season";
    return "Movie";
}

static const char *wl_item_disp_name(const Item *it, char *buf, size_t cap) {
    copy_str(buf, cap, it->meta_title[0] ? it->meta_title : it->name);
    return buf;
}

static void wl_preview_item_json(SB *b, const Item *it) {
    char nm[256];
    wl_item_disp_name(it, nm, sizeof(nm));
    sb_ch(b, '{');
    sb_kv_str(b, "id", it->id, 0);
    sb_kv_str(b, "name", nm, 1);
    sb_kv_str(b, "type", wl_item_type_name(it), 1);
    sb_add(b, ",\"primaryImageTag\":\"tl1\"}");
}

static void wl_full_item_json(SB *b, const Item *it) {
    char nm[256];
    wl_item_disp_name(it, nm, sizeof(nm));
    int year = it->meta_year > 0 ? it->meta_year : it->year;
    sb_ch(b, '{');
    sb_kv_str(b, "id", it->id, 0);
    sb_kv_str(b, "name", nm, 1);
    sb_kv_str(b, "type", wl_item_type_name(it), 1);
    if (year > 0) sb_kv_ll(b, "productionYear", year, 1);
    sb_kv_ll(b, "runtimeTicks", (long long)it->meta_runtime_ticks, 1);
    sb_add(b, ",\"genres\":");
    wl_genres_array(b, it->meta_genres);
    sb_add(b, ",\"primaryImageTag\":\"tl1\"");
    if (it->series_id[0]) sb_kv_str(b, "seriesId", it->series_id, 1);
    if (it->series_name[0]) sb_kv_str(b, "seriesName", it->series_name, 1);
    if (it->meta_rating > 0.0) {
        char rb[32];
        snprintf(rb, sizeof(rb), "%.1f", it->meta_rating);
        sb_kv_raw(b, "communityRating", rb, 1);
    }
    sb_ch(b, '}');
}

static void wl_server_json(SB *b) {
    char sname[128];
    sanitize_field(sname, sizeof(sname), g_cfg.server_name[0] ? g_cfg.server_name : "Torlink");
    sb_add(b, "{\"id\":1,\"name\":");
    json_escape(b, sname);
    sb_ch(b, '}');
}

static void wl_dto_json(SB *b, const WatchlistView *v, int include_items, int include_preview) {
    char name[160], desc[300];
    sanitize_field(name, sizeof(name), v->name);
    sanitize_field(desc, sizeof(desc), v->description);
    char cre[40], upd[40];
    iso_time((time_t)(v->created_at > 0 ? v->created_at : time(NULL)), cre, sizeof(cre));
    iso_time((time_t)(v->updated_at > 0 ? v->updated_at : time(NULL)), upd, sizeof(upd));
    sb_ch(b, '{');
    sb_kv_ll(b, "id", v->id, 0);
    sb_kv_ll(b, "serverId", 1, 1);
    sb_kv_str(b, "userId", v->user_id[0] ? v->user_id : "torlink", 1);
    sb_kv_str(b, "name", name, 1);
    if (desc[0]) sb_kv_str(b, "description", desc, 1);
    else sb_add(b, ",\"description\":null");
    sb_kv_bool(b, "isPublic", v->is_public, 1);
    sb_kv_bool(b, "isPromoted", v->is_promoted, 1);
    if (v->allowed_item_type[0]) sb_kv_str(b, "allowedItemType", v->allowed_item_type, 1);
    else sb_add(b, ",\"allowedItemType\":null");
    sb_kv_str(b, "defaultSortOrder", v->default_sort_order[0] ? v->default_sort_order : "custom", 1);
    sb_kv_str(b, "createdAt", cre, 1);
    sb_kv_str(b, "updatedAt", upd, 1);
    sb_kv_ll(b, "itemCount", v->id_count, 1);
    if (include_preview) {
        sb_add(b, ",\"previewItems\":[");
        int shown = 0;
        for (int i = 0; i < v->id_count && shown < 5; i++) {
            Item it;
            if (!copy_item_locked(v->ids[i], &it)) continue;
            if (shown) sb_ch(b, ',');
            wl_preview_item_json(b, &it);
            shown++;
        }
        sb_ch(b, ']');
    }
    if (include_items) {
        sb_add(b, ",\"items\":[");
        int shown = 0;
        for (int i = 0; i < v->id_count; i++) {
            Item it;
            if (!copy_item_locked(v->ids[i], &it)) continue;
            if (shown) sb_ch(b, ',');
            char added[40];
            int64_t ts = g_started_at > 0 ? g_started_at : (int64_t)time(NULL);
            for (int k = 0; k < g_watchlist_item_count; k++) {
                if (g_watchlist_items[k].watchlist_id == v->id && streqi(g_watchlist_items[k].item_id, v->ids[i])) {
                    ts = g_watchlist_items[k].added_at > 0 ? g_watchlist_items[k].added_at : ts;
                    break;
                }
            }
            iso_time((time_t)ts, added, sizeof(added));
            sb_ch(b, '{');
            sb_kv_ll(b, "id", (long long)(i + 1), 0);
            sb_kv_ll(b, "watchlistId", v->id, 1);
            sb_kv_str(b, "itemId", v->ids[i], 1);
            sb_kv_ll(b, "position", i, 1);
            sb_kv_str(b, "addedAt", added, 1);
            sb_add(b, ",\"item\":");
            wl_full_item_json(b, &it);
            sb_ch(b, '}');
            shown++;
        }
        sb_ch(b, ']');
    }
    sb_ch(b, '}');
}

static MetaEntry *meta_find_locked(const char *id) {
    for (int i = 0; i < g_meta_count; i++) {
        if (strcmp(g_meta[i].id, id) == 0) return &g_meta[i];
    }
    return NULL;
}

static void apply_meta_to_item(Item *it, const MetaEntry *m) {
    if (m->title[0]) copy_str(it->meta_title, sizeof(it->meta_title), m->title);
    if (m->overview[0]) copy_str(it->meta_overview, sizeof(it->meta_overview), m->overview);
    if (m->year > 0) it->meta_year = m->year;
    it->meta_runtime_ticks = m->runtime_ticks;
    it->meta_rating = m->rating;
    if (m->genres[0]) copy_str(it->meta_genres, sizeof(it->meta_genres), m->genres);
    if (m->poster[0]) copy_str(it->meta_poster, sizeof(it->meta_poster), m->poster);
    if (m->backdrop[0]) copy_str(it->meta_backdrop, sizeof(it->meta_backdrop), m->backdrop);
    if (m->media_type[0]) copy_str(it->meta_media_type, sizeof(it->meta_media_type), m->media_type);
    if (m->tmdb_id[0]) copy_str(it->meta_tmdb_id, sizeof(it->meta_tmdb_id), m->tmdb_id);
    if (m->people[0]) copy_str(it->meta_people, sizeof(it->meta_people), m->people);
    if (m->studios[0]) copy_str(it->meta_studios, sizeof(it->meta_studios), m->studios);
    if (m->tagline[0]) copy_str(it->meta_tagline, sizeof(it->meta_tagline), m->tagline);
}

static void apply_metadata_locked(void) {
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        it->meta_title[0] = 0;
        it->meta_overview[0] = 0;
        it->meta_year = 0;
        it->meta_runtime_ticks = 0;
        it->meta_rating = 0.0;
        it->meta_genres[0] = 0;
        it->meta_poster[0] = 0;
        it->meta_backdrop[0] = 0;
        it->meta_media_type[0] = 0;
        it->meta_tmdb_id[0] = 0;
        it->meta_people[0] = 0;
        it->meta_studios[0] = 0;
        it->meta_tagline[0] = 0;
    }
    for (int i = 0; i < g_meta_count; i++) {
        Item *it = items_find(g_items, g_item_count, g_meta[i].id);
        if (it && (it->type == 0 || it->type == 1)) apply_meta_to_item(it, &g_meta[i]);
    }
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        if (it->type != 2 && it->type != 3) continue;
        Item *series = items_find(g_items, g_item_count, it->series_id);
        if (!series) continue;
        if (series->meta_title[0]) copy_str(it->series_name, sizeof(it->series_name), series->meta_title);
        else copy_str(it->series_name, sizeof(it->series_name), series->name);
        if (series->meta_overview[0]) copy_str(it->meta_overview, sizeof(it->meta_overview), series->meta_overview);
        if (series->meta_year > 0) it->meta_year = series->meta_year;
        it->meta_rating = series->meta_rating;
        if (series->meta_genres[0]) copy_str(it->meta_genres, sizeof(it->meta_genres), series->meta_genres);
        if (series->meta_poster[0]) copy_str(it->meta_poster, sizeof(it->meta_poster), series->meta_poster);
        if (series->meta_backdrop[0]) copy_str(it->meta_backdrop, sizeof(it->meta_backdrop), series->meta_backdrop);
        copy_str(it->meta_media_type, sizeof(it->meta_media_type), series->meta_media_type);
        copy_str(it->meta_tmdb_id, sizeof(it->meta_tmdb_id), series->meta_tmdb_id);
        if (it->meta_runtime_ticks <= 0 && series->meta_runtime_ticks > 0) it->meta_runtime_ticks = series->meta_runtime_ticks;
        if (series->meta_people[0]) copy_str(it->meta_people, sizeof(it->meta_people), series->meta_people);
        if (series->meta_studios[0]) copy_str(it->meta_studios, sizeof(it->meta_studios), series->meta_studios);
        if (series->meta_tagline[0]) copy_str(it->meta_tagline, sizeof(it->meta_tagline), series->meta_tagline);
    }
}

static void write_catalog_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        const char *kind = NULL;
        if (it->type == 0) kind = "movie";
        else if (it->type == 1) kind = "series";
        else continue;
        char name[256];
        sanitize_field(name, sizeof(name), it->name);
        char line[512];
        snprintf(line, sizeof(line), "%s\t%s\t%s\t%d\n", kind, it->id, name, it->year);
        sb_add(&b, line);
    }
    write_file_atomic_utf8(g_catalog_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void write_library_files_locked(void) {
    SB b;
    sb_init(&b);
    SB subs;
    sb_init(&subs);
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        if (it->type != 0 && it->type != 3) continue;
        char name[256], series_name[256], path[2048];
        sanitize_field(name, sizeof(name), it->name);
        sanitize_field(series_name, sizeof(series_name), it->series_name);
        sanitize_field(path, sizeof(path), it->path_utf8);
        const char *kind = it->type == 0 ? "movie" : "episode";
        char line[3600];
        snprintf(line, sizeof(line), "%s\t%s\t%s\t%d\t%s\t%s\t%d\t%d\t%s\t%s\t%lld\t%d\n",
                 kind, it->id, name, it->year, it->series_id, series_name,
                 it->season_num, it->ep_num, path, it->container, (long long)it->file_size,
                 it->enhanced_audio);
        sb_add(&b, line);
    }
    for (int i = 0; i < g_sub_count; i++) {
        SubEntry *se = &g_subs[i];
        char path[2048];
        sanitize_field(path, sizeof(path), se->path);
        char line[2600];
        snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\t%s\n", se->item_id, se->lang, se->codec, se->title, path);
        sb_add(&subs, line);
    }
    write_file_atomic_utf8(g_library_tsv_path, b.p ? b.p : "", b.n);
    write_file_atomic_utf8(g_library_subs_path, subs.p ? subs.p : "", subs.n);
    sb_free(&b);
    sb_free(&subs);
}

static int wcs_prefix_i(const wchar_t *s, const wchar_t *prefix) {
    while (*prefix) {
        wchar_t a = *s, b = *prefix;
        if (a >= L'A' && a <= L'Z') a = a - L'A' + L'a';
        if (b >= L'A' && b <= L'Z') b = b - L'A' + L'a';
        if (a != b) return 0;
        s++; prefix++;
    }
    return 1;
}

static int name_has_token(const char *s, const char *tok);

static int is_sub_ext(const char *ext) {
    return streqi(ext, "srt") || streqi(ext, "vtt") || streqi(ext, "ass") || streqi(ext, "ssa");
}

/* Normalize common 2-letter sidecar language suffixes to Jellyfin's 3-letter
   ISO 639-2/T form so Streamyfin's preferred-language matcher and Jellyfin
   clients recognize tracks such as movie.en.srt as "eng". */
static void sub_lang_normalize(char *lang, size_t cap) {
    static const char *map[][2] = {
        {"en","eng"},{"fr","fra"},{"de","deu"},{"es","spa"},{"it","ita"},
        {"pt","por"},{"ru","rus"},{"ja","jpn"},{"ko","kor"},{"zh","zho"},
        {"ar","ara"},{"hi","hin"},{"pl","pol"},{"tr","tur"},{"nl","nld"},
        {"sv","swe"},{"no","nor"},{"nb","nor"},{"nn","nor"},{"da","dan"},
        {"fi","fin"},{"cs","ces"},{"el","ell"},{"he","heb"},{"iw","heb"},
        {"th","tha"},{"vi","vie"},{"uk","ukr"},{"ro","ron"},{"hu","hun"},
        {"bg","bul"},{"hr","hrv"},{"sr","srp"},{"sl","slv"},{"sk","slk"},
        {"lt","lit"},{"lv","lav"},{"et","est"},{"fa","fas"},{"id","ind"},
        {"ms","msa"},{"bn","ben"},{"ta","tam"},{"te","tel"},{"ur","urd"},
        {"ml","mal"},{"kn","kan"},{"mr","mar"},{"gu","guj"},{"pa","pan"},
        {"sq","sqi"},{"hy","hye"},{"az","aze"},{"eu","eus"},{"be","bel"},
        {"bs","bos"},{"my","mya"},{"ca","cat"},{"tl","tgl"},{"ka","kat"},
        {"is","isl"},{"kk","kaz"},{"km","khm"},{"lo","lao"},{"la","lat"},
        {"mk","mkd"},{"mt","mlt"},{"mn","mon"},{"ne","nep"},{"si","sin"},
        {"sw","swa"},{"uz","uzb"},{"cy","cym"},{"yi","yid"},{"zu","zul"},
    };
    if (lang == NULL || cap == 0) return;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (streqi(lang, map[i][0])) {
            copy_str(lang, cap, map[i][1]);
            return;
        }
    }
}

static void file_hash_hex(const char *path, char out[17]) {
    out[0] = 0;
    wchar_t *wpath = NULL;
    if (!utf8_to_wide_alloc(path, &wpath)) return;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return;
    uint64_t hsh = 0xcbf29ce484222325ULL;
    unsigned char buf[65536];
    DWORD n = 0;
    while (ReadFile(h, buf, (DWORD)sizeof(buf), &n, NULL) && n > 0) {
        for (DWORD i = 0; i < n; i++) {
            hsh ^= (uint64_t)buf[i];
            hsh *= 0x100000001b3ULL;
        }
    }
    CloseHandle(h);
    snprintf(out, 17, "%016llx", (unsigned long long)hsh);
}

static void subs_add_locked(const char *item_id, const char *path, const char *lang, const char *codec, const char *title,
                            const char *suffix, uint64_t size, uint64_t mtime, const char *hash) {
    if (g_sub_count >= 2048) return;
    if (g_sub_count >= g_sub_cap) {
        int nc = g_sub_cap ? g_sub_cap * 2 : 64;
        SubEntry *ns = (SubEntry *)realloc(g_subs, (size_t)nc * sizeof(SubEntry));
        if (!ns) return;
        g_subs = ns; g_sub_cap = nc;
    }
    SubEntry *e = &g_subs[g_sub_count++];
    memset(e, 0, sizeof(*e));
    copy_str(e->item_id, sizeof(e->item_id), item_id);
    copy_str(e->path, sizeof(e->path), path);
    copy_str(e->lang, sizeof(e->lang), lang);
    copy_str(e->codec, sizeof(e->codec), codec);
    copy_str(e->title, sizeof(e->title), title);
    copy_str(e->suffix, sizeof(e->suffix), suffix ? suffix : "");
    copy_str(e->hash, sizeof(e->hash), hash ? hash : "");
    e->size = size;
    e->mtime = mtime;
}

static void collect_sidecars_locked(const char *video_path, const char *item_id) {
    char dir[1024] = "";
    const char *base = base_name_of(video_path);
    size_t dlen = (size_t)(base - video_path);
    if (dlen >= sizeof(dir)) dlen = sizeof(dir) - 1;
    memcpy(dir, video_path, dlen);
    dir[dlen] = 0;
    while (dlen > 0 && (dir[dlen - 1] == '\\' || dir[dlen - 1] == '/')) dir[--dlen] = 0;
    char stem[512];
    copy_str(stem, sizeof(stem), base);
    char *dot = strrchr(stem, '.');
    if (dot) *dot = 0;
    wchar_t *wdir = NULL;
    if (!utf8_to_wide_alloc(dir, &wdir)) return;
    wchar_t pat[2048];
    if (swprintf(pat, 2048, L"%ls\\*", wdir) <= 0) { free(wdir); return; }
    free(wdir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    int added = 0;
    do {
        if (added >= 8 || g_sub_count >= 2048) break;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const wchar_t *edot = wcsrchr(fd.cFileName, L'.');
        if (!edot || !edot[1]) continue;
        char ext[16];
        wide_to_utf8(edot + 1, ext, sizeof(ext));
        if (!is_sub_ext(ext)) continue;
        wchar_t wstem[512];
        MultiByteToWideChar(CP_UTF8, 0, stem, -1, wstem, 512);
        if (!wcs_prefix_i(fd.cFileName, wstem)) continue;
        const wchar_t *rest = fd.cFileName + wcslen(wstem);
        if (*rest != L'.') continue;
        char filename[512];
        wide_to_utf8(fd.cFileName, filename, sizeof(filename));
        char lang[8] = "und";
        /* filename = <video stem><suffix>.<ext>; suffix is ".srt", ".en.srt",
           ".en.forced.srt" etc. Only the leading suffix token can be a
           language code; a bare ".srt" sidecar stays "und" (not "srt"). */
        const char *rest2 = filename + strlen(stem);
        if (*rest2 == '.') rest2++;
        const char *lastdot = strrchr(rest2, '.');
        size_t mid_len = lastdot ? (size_t)(lastdot - rest2) : 0;
        const char *r = rest2;
        const char *rdot = mid_len > 0 ? (const char *)memchr(rest2, '.', mid_len) : NULL;
        size_t rl = rdot ? (size_t)(rdot - rest2) : mid_len;
        if (rl >= 2 && rl <= 3) {
            int ok = 1;
            for (size_t i = 0; i < rl; i++) if (!isalpha((unsigned char)r[i])) ok = 0;
            if (ok) {
                for (size_t i = 0; i < rl; i++) lang[i] = (char)tolower((unsigned char)r[i]);
                lang[rl] = 0;
                if (streqi(lang, "sdh") || streqi(lang, "hi")) copy_str(lang, sizeof(lang), "und");
                else sub_lang_normalize(lang, sizeof(lang));
            }
        }
        char full[2048];
        snprintf(full, sizeof(full), "%s\\%s", dir, filename);
        char suffix[256] = "";
        wide_to_utf8(rest, suffix, sizeof(suffix));
        char codec[8];
        for (int i = 0; i < 8 && ext[i]; i++) codec[i] = (char)tolower((unsigned char)ext[i]);
        codec[3 < sizeof(codec) ? 3 : 7] = 0;
        if (streqi(ext, "vtt")) copy_str(codec, sizeof(codec), "vtt");
        else if (streqi(ext, "ass")) copy_str(codec, sizeof(codec), "ass");
        else if (streqi(ext, "ssa")) copy_str(codec, sizeof(codec), "ssa");
        else copy_str(codec, sizeof(codec), "srt");
        char title[80];
        if (streqi(lang, "und")) copy_str(title, sizeof(title), "Subtitles");
        else snprintf(title, sizeof(title), "%s subtitle", lang);
        int forced = name_has_token(filename, "forced") || name_has_token(filename, "foreign");
        int sdh = name_has_token(filename, "sdh");
        int hi = name_has_token(filename, "hi");
        if (streqi(lang, "und")) {
            if (forced) copy_str(title, sizeof(title), "Forced subtitles");
            else if (sdh) copy_str(title, sizeof(title), "SDH subtitles");
            else if (hi) copy_str(title, sizeof(title), "HI subtitles");
        } else {
            if (forced) snprintf(title, sizeof(title), "%s (Forced)", lang);
            else if (sdh) snprintf(title, sizeof(title), "%s (SDH)", lang);
            else if (hi) snprintf(title, sizeof(title), "%s (HI)", lang);
        }
        uint64_t fsize = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
        ULARGE_INTEGER ft;
        ft.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        ft.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        uint64_t fmtime = ft.QuadPart >= 116444736000000000ULL
            ? (uint64_t)((ft.QuadPart - 116444736000000000ULL) / 10000000ULL) : 0ULL;
        char fhash[17] = "";
        file_hash_hex(full, fhash);
        subs_add_locked(item_id, full, lang, codec, title, suffix, fsize, fmtime, fhash);
        added++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void collect_all_sidecars_locked(void) {
    g_sub_count = 0;
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        if ((it->type == 0 || it->type == 3) && it->path_utf8[0]) {
            collect_sidecars_locked(it->path_utf8, it->id);
        }
    }
}

static void create_dirs_for_w(const wchar_t *path) {
    wchar_t buf[2048];
    wcsncpy(buf, path, 2047);
    buf[2047] = 0;
    wchar_t *last = wcsrchr(buf, L'\\');
    if (last == NULL) { last = wcsrchr(buf, L'/'); }
    if (last == NULL) return;
    *last = 0;
    for (wchar_t *p = buf + 3; *p; p++) {
        if (*p == L'\\' || *p == L'/') {
            wchar_t save = *p;
            *p = 0;
            CreateDirectoryW(buf, NULL);
            *p = save;
        }
    }
    CreateDirectoryW(buf, NULL);
}

static void sanitize_filename(char *s) {
    size_t o = 0;
    int last_space = 0;
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32 || strchr("<>:\"/\\|?*", c) != NULL) c = ' ';
        if (c == ' ') {
            if (last_space) continue;
            last_space = 1;
        } else last_space = 0;
        s[o++] = (char)c;
    }
    while (o > 0 && (s[o - 1] == ' ' || s[o - 1] == '.')) o--;
    s[o] = 0;
}

static int name_has_token(const char *s, const char *tok) {
    size_t tl = strlen(tok);
    for (const char *p = s; *p; p++) {
        int ok = 1;
        for (size_t i = 0; i < tl; i++) {
            if (tolower((unsigned char)p[i]) != tolower((unsigned char)tok[i])) { ok = 0; break; }
        }
        if (!ok) continue;
        int before = (p == s) || !isalnum((unsigned char)p[-1]);
        int after = (p[tl] == 0) || !isalnum((unsigned char)p[tl]);
        if (before && after) return 1;
    }
    return 0;
}

static int path_is_under(const char *path, const char *dir) {
    size_t n = strlen(dir);
    if (n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char a = (unsigned char)path[i];
        unsigned char b = (unsigned char)dir[i];
        if (a == 0) return 0;
        int sa = a == '\\' || a == '/';
        int sb = b == '\\' || b == '/';
        if (sa || sb) {
            if (!(sa && sb)) return 0;
            continue;
        }
        if (tolower(a) != tolower(b)) return 0;
    }
    return path[n] == 0 || path[n] == '\\' || path[n] == '/';
}

__declspec(dllexport) int32_t torlink_local_library_scan(const uint8_t *media, size_t media_len,
                                                          const uint8_t *lib, size_t lib_len) {
    init_paths();
    ensure_dir_for_data();
    if (!g_lock_init) {
        InitializeCriticalSection(&g_lock);
        g_lock_init = 1;
    }
    char m[1024] = "", l[1024] = "";
    if (media && media_len > 0) {
        size_t n = media_len < sizeof(m) - 1 ? media_len : sizeof(m) - 1;
        memcpy(m, media, n);
        m[n] = 0;
    }
    if (lib && lib_len > 0) {
        size_t n = lib_len < sizeof(l) - 1 ? lib_len : sizeof(l) - 1;
        memcpy(l, lib, n);
        l[n] = 0;
    }
    EnterCriticalSection(&g_lock);
    copy_str(g_cfg.media_dir, sizeof(g_cfg.media_dir), m);
    copy_str(g_cfg.library_dir, sizeof(g_cfg.library_dir), l);
    load_metadata_locked();
    int n = scan_library_locked(g_cfg.media_dir);
    LeaveCriticalSection(&g_lock);
    return n;
}

__declspec(dllexport) int32_t torlink_organize_library(const uint8_t *media, size_t media_len,
                                                        const uint8_t *lib, size_t lib_len) {
    if (!media || media_len == 0) return 0;
    (void)lib; (void)lib_len;
    init_paths();
    ensure_dir_for_data();
    char media_dir[1024] = "", lib_dir[1024] = "";
    size_t mn = media_len < sizeof(media_dir) - 1 ? media_len : sizeof(media_dir) - 1;
    memcpy(media_dir, media, mn); media_dir[mn] = 0;
    size_t ml = strlen(media_dir);
    while (ml > 0 && (media_dir[ml - 1] == '\\' || media_dir[ml - 1] == '/')) media_dir[--ml] = 0;
    if (media_dir[0] == 0) return 0;
    app_library_dir(lib_dir, sizeof(lib_dir));
    PathList *pl = (PathList *)calloc(1, sizeof(PathList));
    if (!pl) return 0;
    /* Privacy: only organize files actually downloaded by Torlink (recorded from aria2's
       completed file list). Never auto-discover other media in the download folder or PC. */
    char *txt = NULL;
    if (read_file_utf8(g_managed_media_path, &txt, NULL) && txt) {
        char *save = NULL;
        for (char *line = strtok_s(txt, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            while (*line == ' ' || *line == '\t') line++;
            size_t ll = strlen(line);
            while (ll > 0 && (line[ll - 1] == ' ' || line[ll - 1] == '\t')) line[--ll] = 0;
            if (ll == 0 || pl->count >= TSERVER_MAX_FILES) continue;
            if (!path_is_under(line, media_dir)) continue;
            if (path_is_under(line, lib_dir)) continue;
            const char *dot = strrchr(line, '.');
            if (!dot || !is_video_ext(dot + 1)) continue;
            int dup = 0;
            for (int j = 0; j < pl->count; j++) {
                if (_stricmp(pl->items[j].path, line) == 0) { dup = 1; break; }
            }
            if (dup) continue;
            wchar_t *ws = NULL;
            if (!utf8_to_wide_alloc(line, &ws)) continue;
            DWORD attrs = GetFileAttributesW(ws);
            free(ws);
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) ||
                (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            char *u = (char *)malloc(ll + 1);
            if (!u) continue;
            memcpy(u, line, ll + 1);
            PathItem *pi = &pl->items[pl->count++];
            memset(pi, 0, sizeof(*pi));
            pi->path = u;
            pi->prio = 1;
        }
        free(txt);
    }
    int linked = 0;
    for (int i = 0; i < pl->count; i++) {
        const char *path = pl->items[i].path;
        if (!path_is_under(path, lib_dir)) {
            int is_sample = name_has_token(path, "sample") || name_has_token(path, "trailer") || name_has_token(path, "extras") || name_has_token(path, "featurette") || name_has_token(path, "featurettes") || name_has_token(path, "bonus");
            if (!is_sample) {
                const char *base = base_name_of(path);
                char stem[512];
                copy_str(stem, sizeof(stem), base);
                char *dot = strrchr(stem, '.');
                char ext[32] = "";
                if (dot) { copy_str(ext, sizeof(ext), dot + 1); *dot = 0; }
                if (!dot) { free(pl->items[i].path); continue; }
                char parent[256];
                parent_dir_name(path, parent, sizeof(parent));
                size_t se_pos = 0, se_len = 0;
                int season = 0, ep = 0;
                int is_ep = find_se_pattern(stem, &se_pos, &se_len, &season, &ep);
                char dest_rel[1600] = "";
                char dest_stem[1600] = "";
                if (is_ep) {
                    char show[256];
                    size_t sl = se_pos;
                    while (sl > 0 && (stem[sl - 1] == '.' || stem[sl - 1] == ' ' || stem[sl - 1] == '-' || stem[sl - 1] == '_')) sl--;
                    if (sl == 0) copy_str(show, sizeof(show), parent);
                    else {
                        size_t cpy = sl < sizeof(show) - 1 ? sl : sizeof(show) - 1;
                        memcpy(show, stem, cpy); show[cpy] = 0;
                    }
                    clean_title(show);
                    if (show[0] == 0) copy_str(show, sizeof(show), "Unknown Series");
                    size_t yp = 0; int year = 0;
                    if (parse_year_token(show, &yp, &year)) {
                        // keep year in folder separately, strip from show name if trailing "(YYYY)"
                        if (yp > 0 && (show[yp - 1] == ' ' || show[yp - 1] == '(')) show[yp - 1] = 0;
                        else show[yp] = 0;
                        clean_title(show);
                    } else {
                        year = 0;
                        parse_year_token(parent, &yp, &year);
                    }
                    if (show[0] == 0) copy_str(show, sizeof(show), "Unknown Series");
                    char ename[256];
                    size_t es = se_pos + se_len;
                    while (stem[es] == '.' || stem[es] == ' ' || stem[es] == '-' || stem[es] == '_') es++;
                    copy_str(ename, sizeof(ename), stem + es);
                    clean_title(ename);
                    cut_quality_tokens(ename);
                    if (ename[0] == 0) snprintf(ename, sizeof(ename), "Episode %d", ep);
                    sanitize_filename(show);
                    sanitize_filename(ename);
                    char show_year[320];
                    if (year > 0) snprintf(show_year, sizeof(show_year), "%s (%d)", show, year);
                    else copy_str(show_year, sizeof(show_year), show);
                    char season_dir[64];
                    if (season == 0) copy_str(season_dir, sizeof(season_dir), "Specials");
                    else snprintf(season_dir, sizeof(season_dir), "Season %02d", season);
                    snprintf(dest_rel, sizeof(dest_rel), "%s\\TV Shows\\%s\\%s\\%s - S%02dE%02d - %s.%s",
                             lib_dir, show_year, season_dir, show, season, ep, ename, ext);
                    snprintf(dest_stem, sizeof(dest_stem), "%s\\TV Shows\\%s\\%s\\%s - S%02dE%02d - %s",
                             lib_dir, show_year, season_dir, show, season, ep, ename);
                } else {
                    char title[512];
                    copy_str(title, sizeof(title), stem);
                    size_t yp = 0; int year = 0;
                    int has_year = parse_year_token(title, &yp, &year);
                    if (has_year) title[yp] = 0;
                    else {
                        size_t pp = 0; int py = 0;
                        if (parse_year_token(parent, &pp, &py)) {
                            copy_str(title, sizeof(title), parent);
                            title[pp] = 0;
                            year = py; has_year = 1;
                        }
                    }
                    clean_title(title);
                    if (!has_year) cut_quality_tokens(title);
                    if (title[0] == 0) copy_str(title, sizeof(title), "Untitled");
                    sanitize_filename(title);
                    if (title[0] == 0) copy_str(title, sizeof(title), "Untitled");
                    char dir_name[600];
                    if (has_year) snprintf(dir_name, sizeof(dir_name), "%s (%d)", title, year);
                    else copy_str(dir_name, sizeof(dir_name), title);
                    snprintf(dest_rel, sizeof(dest_rel), "%s\\Movies\\%s\\%s.%s", lib_dir, dir_name, dir_name, ext);
                    snprintf(dest_stem, sizeof(dest_stem), "%s\\Movies\\%s\\%s", lib_dir, dir_name, dir_name);
                }
                wchar_t *wsrc = NULL, *wdst = NULL;
                if (utf8_to_wide_alloc(path, &wsrc)) {
                    if (utf8_to_wide_alloc(dest_rel, &wdst)) {
                        if (GetFileAttributesW(wdst) == INVALID_FILE_ATTRIBUTES) {
                            create_dirs_for_w(wdst);
                            if (CreateHardLinkW(wdst, wsrc, NULL)) linked++;
                        }
                        free(wdst);
                    }
                    free(wsrc);
                }
                /* sidecar subtitles: hardlink matching <stem>.<suffix> files */
                char dir_utf8[1024] = "";
                const char *basep = base_name_of(path);
                size_t dl = (size_t)(basep - path);
                if (dl < sizeof(dir_utf8)) {
                    memcpy(dir_utf8, path, dl);
                    dir_utf8[dl] = 0;
                    while (dl > 0 && (dir_utf8[dl - 1] == '\\' || dir_utf8[dl - 1] == '/')) dir_utf8[--dl] = 0;
                    wchar_t *wdir = NULL;
                    if (utf8_to_wide_alloc(dir_utf8, &wdir)) {
                        wchar_t pat[2048];
                        if (swprintf(pat, 2048, L"%ls\\*", wdir) > 0) {
                            WIN32_FIND_DATAW sfd;
                            HANDLE sh = FindFirstFileW(pat, &sfd);
                            if (sh != INVALID_HANDLE_VALUE) {
                                do {
                                    if (sfd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                                    char fname[512];
                                    wide_to_utf8(sfd.cFileName, fname, sizeof(fname));
                                    if (_strnicmp(fname, stem, strlen(stem)) != 0) continue;
                                    const char *rest = fname + strlen(stem);
                                    if (*rest != '.') continue;
                                    const char *sdot = strrchr(rest, '.');
                                    if (!sdot) continue;
                                    char sext[16];
                                    copy_str(sext, sizeof(sext), sdot + 1);
                                    if (!is_sub_ext(sext)) continue;
                                    char sdest[1800];
                                    snprintf(sdest, sizeof(sdest), "%s%s", dest_stem, rest);
                                    char ssrc[2048];
                                    snprintf(ssrc, sizeof(ssrc), "%s\\%s", dir_utf8, fname);
                                    wchar_t *ws = NULL, *wd = NULL;
                                    if (utf8_to_wide_alloc(ssrc, &ws) && utf8_to_wide_alloc(sdest, &wd)) {
                                        if (GetFileAttributesW(wd) == INVALID_FILE_ATTRIBUTES) {
                                            create_dirs_for_w(wd);
                                            if (!CreateHardLinkW(wd, ws, NULL)) {
                                                CopyFileW(ws, wd, TRUE);
                                            }
                                        }
                                        free(wd);
                                    }
                                    if (ws) free(ws);
                                } while (FindNextFileW(sh, &sfd));
                                FindClose(sh);
                            }
                        }
                        free(wdir);
                    }
                }
            }
        }
        free(pl->items[i].path);
    }
    free(pl);
    return linked;
}

__declspec(dllexport) int32_t torlink_link_file(const uint8_t *src, size_t src_len,
                                                  const uint8_t *dst, size_t dst_len) {
    if (!src || src_len == 0 || !dst || dst_len == 0) return 0;
    char s[1024] = "", d[1024] = "";
    size_t sn = src_len < sizeof(s) - 1 ? src_len : sizeof(s) - 1;
    size_t dn = dst_len < sizeof(d) - 1 ? dst_len : sizeof(d) - 1;
    memcpy(s, src, sn); s[sn] = 0;
    memcpy(d, dst, dn); d[dn] = 0;
    wchar_t *ws = NULL, *wd = NULL;
    int32_t result = 0;
    if (utf8_to_wide_alloc(s, &ws) && utf8_to_wide_alloc(d, &wd)) {
        if (GetFileAttributesW(wd) != INVALID_FILE_ATTRIBUTES) {
            result = 3;
        } else {
            create_dirs_for_w(wd);
            if (CreateHardLinkW(wd, ws, NULL)) result = 1;
            else if (CopyFileW(ws, wd, TRUE)) result = 2;
            else result = 0;
        }
    }
    if (ws) free(ws);
    if (wd) free(wd);
    return result;
}

/* ---------------- status file ---------------- */

static void write_status_file(char *err) {
    if (err && err[0]) copy_str(g_status_error, sizeof(g_status_error), err);
    else if (!err) g_status_error[0] = 0;
    SB b;
    sb_init(&b);
    int64_t now = (int64_t)time(NULL);
    int active = 0, known = 0;
    char seen_dev[TSERVER_MAX_SESSIONS][128];
    int seen_n = 0;
    int movies = 0, series = 0, episodes = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count; i++) {
        if (g_items[i].type == 0) movies++;
        else if (g_items[i].type == 1) series++;
        else if (g_items[i].type == 3) episodes++;
    }
    for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
        Session *s = &g_sessions[i];
        if (!s->used) continue;
        known++;
        if (session_active(s, now)) {
            const char *dev = s->device_id[0] ? s->device_id : s->token;
            int dup = 0;
            for (int k = 0; k < seen_n; k++) if (strcmp(seen_dev[k], dev) == 0) { dup = 1; break; }
            if (!dup && seen_n < TSERVER_MAX_SESSIONS) {
                copy_str(seen_dev[seen_n], sizeof(seen_dev[seen_n]), dev);
                seen_n++;
                active++;
            }
        }
    }
    sb_add(&b, "{\"running\":true");
    sb_kv_ll(&b, "pid", (long long)GetCurrentProcessId(), 1);
    sb_kv_ll(&b, "api", TSERVER_API_VERSION, 1);
    sb_kv_ll(&b, "port", g_cfg.port, 1);
    sb_kv_ll(&b, "started_at", (long long)g_started_at, 1);
    sb_kv_ll(&b, "active_clients", active, 1);
    sb_kv_ll(&b, "known_clients", known, 1);
    int peer_total = 0, peer_online = 0;
    peer_status_counts(&peer_total, &peer_online);
    sb_kv_ll(&b, "peer_paired", peer_total, 1);
    sb_kv_ll(&b, "peers_online", peer_online, 1);
    sb_kv_ll(&b, "library_items", movies + episodes, 1);
    sb_kv_ll(&b, "movies", movies, 1);
    sb_kv_ll(&b, "series", series, 1);
    sb_kv_ll(&b, "episodes", episodes, 1);
    sb_kv_bool(&b, "scan_ok", g_scan_ok, 1);
    sb_kv_ll(&b, "last_scan", (long long)g_last_scan, 1);
    sb_kv_str(&b, "error", g_status_error, 1);
    sb_add(&b, ",\"clients\":[");
    int first = 1;
    for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
        Session *s = &g_sessions[i];
        if (!s->used) continue;
        int is_active = session_active(s, now);
        if (!first) sb_ch(&b, ',');
        first = 0;
        sb_ch(&b, '{');
        sb_kv_str(&b, "client", s->client, 0);
        sb_kv_str(&b, "device", s->device_name, 1);
        sb_kv_str(&b, "device_id", s->device_id, 1);
        sb_kv_str(&b, "user", s->username, 1);
        sb_kv_str(&b, "ip", s->ip, 1);
        sb_kv_bool(&b, "active", is_active, 1);
        sb_kv_bool(&b, "ws", s->ws_active, 1);
        sb_kv_ll(&b, "last_seen", (long long)s->last_seen, 1);
        sb_kv_bool(&b, "playing", s->playing, 1);
        sb_kv_str(&b, "item", s->item_name, 1);
        sb_kv_ll(&b, "position_ticks", (long long)s->position_ticks, 1);
        sb_kv_bool(&b, "paused", s->paused, 1);
        sb_ch(&b, '}');
    }
    sb_add(&b, "]}");
    LeaveCriticalSection(&g_lock);
    write_file_atomic_utf8(g_status_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void write_stopped_status(const char *err) {
    if (err && err[0]) copy_str(g_status_error, sizeof(g_status_error), err);
    else g_status_error[0] = 0;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"running\":false,\"api\":");
    sb_ll(&b, TSERVER_API_VERSION);
    sb_add(&b, ",\"pid\":");
    sb_ll(&b, (long long)GetCurrentProcessId());
    sb_add(&b, ",\"port\":");
    EnterCriticalSection(&g_lock);
    sb_ll(&b, g_cfg.port);
    LeaveCriticalSection(&g_lock);
    sb_add(&b, ",\"started_at\":0,\"active_clients\":0,\"known_clients\":0,\"library_items\":0,\"movies\":0,\"series\":0,\"episodes\":0,\"scan_ok\":true,\"last_scan\":0,\"error\":");
    sb_jstr(&b, g_status_error);
    sb_add(&b, ",\"clients\":[]}");
    write_file_atomic_utf8(g_status_path, b.p ? b.p : "{}", b.n);
    sb_free(&b);
}

/* ---------------- HTTP helpers ---------------- */

typedef struct {
    SOCKET s;
    char buf[8192];
    size_t pos;
    size_t len;
} Rx;

static int rx_fill(Rx *rx) {
    if (rx->pos < rx->len) return 1;
    rx->pos = 0;
    rx->len = 0;
    int n = recv(rx->s, rx->buf, (int)sizeof(rx->buf), 0);
    if (n <= 0) return 0;
    rx->len = (size_t)n;
    return 1;
}

static int rx_read_byte(Rx *rx, char *c) {
    if (!rx_fill(rx)) return 0;
    *c = rx->buf[rx->pos++];
    return 1;
}

static int rx_read_line(Rx *rx, char *out, size_t cap) {
    size_t o = 0;
    for (;;) {
        char c;
        if (!rx_read_byte(rx, &c)) {
            if (cap) out[o < cap ? o : cap - 1] = 0;
            return 0;
        }
        if (c == '\n') break;
        if (c != '\r' && o + 1 < cap) out[o++] = c;
    }
    if (cap) out[o] = 0;
    return 1;
}

static int rx_read_exact(Rx *rx, char *out, size_t n) {
    size_t got = 0;
    while (got < n) {
        if (rx->pos >= rx->len && !rx_fill(rx)) return 0;
        size_t avail = rx->len - rx->pos;
        size_t take = n - got;
        if (take > avail) take = avail;
        memcpy(out + got, rx->buf + rx->pos, take);
        rx->pos += take;
        got += take;
    }
    return 1;
}

static int send_all(SOCKET s, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = send(s, data + sent, (int)(len - sent), 0);
        if (n <= 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

static int uuid_hex_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* Jellyfin SDK/JVM URL builders serialize UUIDs with hyphens (xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx),
   while Torlink stores 32-hex IDs. Normalize UUID-shaped tokens in paths/queries in place. */
static void normalize_uuids_in_place(char *s) {
    if (!s || !s[0]) return;
    size_t len = strlen(s);
    size_t i = 0;
    while (i + 36u <= len) {
        int ok = 1;
        for (size_t j = 0; j < 36u; j++) {
            char c = s[i + j];
            if (j == 8u || j == 13u || j == 18u || j == 23u) {
                if (c != '-') { ok = 0; break; }
            } else if (!uuid_hex_char(c)) {
                ok = 0; break;
            }
        }
        if (ok) {
            int before_ok = (i == 0u) || !isalnum((unsigned char)s[i - 1u]);
            int after_ok = (i + 36u == len) || !isalnum((unsigned char)s[i + 36u]);
            if (before_ok && after_ok) {
                size_t w = i;
                for (size_t j = 0; j < 36u; j++) {
                    char c = s[i + j];
                    if (j == 8u || j == 13u || j == 18u || j == 23u) continue;
                    if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
                    s[w++] = c;
                }
                memmove(s + w, s + i + 36u, len - (i + 36u) + 1u);
                len -= 4u;
                i = w;
                continue;
            }
        }
        i++;
    }
}

static const char *status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 416: return "Range Not Satisfiable";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

static void send_response_raw(SOCKET s, int code, const char *content_type,
                              const char *extra_headers, const char *body, size_t body_len,
                              int head_only, int no_length) {
    char head[4096];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Connection: close\r\n"
                     "Cache-Control: no-store\r\n"
                     "Access-Control-Allow-Origin: *\r\n"
                     "Access-Control-Allow-Headers: *\r\n"
                     "Access-Control-Allow-Methods: GET, POST, DELETE, OPTIONS, HEAD\r\n",
                     code, status_text(code), content_type ? content_type : "application/octet-stream");
    if (n < 0) n = 0;
    if (extra_headers && extra_headers[0]) {
        int m = snprintf(head + n, sizeof(head) - (size_t)n, "%s\r\n", extra_headers);
        if (m > 0) n += m;
    }
    if (!no_length) {
        int m = snprintf(head + n, sizeof(head) - (size_t)n, "Content-Length: %zu\r\n", body_len);
        if (m > 0) n += m;
    }
    int m = snprintf(head + n, sizeof(head) - (size_t)n, "\r\n");
    if (m > 0) n += m;
    if (!send_all(s, head, (size_t)n)) return;
    if (!head_only && body && body_len > 0) send_all(s, body, body_len);
}

static void respond_json(SOCKET s, int code, SB *b) {
    send_response_raw(s, code, "application/json; charset=utf-8", NULL,
                      b && b->p ? b->p : "{}", b && b->p ? b->n : 2, 0, 0);
}
static void respond_json_err(SOCKET s, int code, const char *msg) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"error\":");
    sb_jstr(&b, msg ? msg : status_text(code));
    sb_ch(&b, '}');
    respond_json(s, code, &b);
    sb_free(&b);
}
static void respond_empty(SOCKET s, int code) {
    send_response_raw(s, code, "text/plain", NULL, "", 0, 0, 0);
}

static int req_header(const Req *r, const char *name, char *out, size_t cap) {
    if (cap) out[0] = 0;
    for (int i = 0; i < r->header_count; i++) {
        if (streqi(r->header_name[i], name)) {
            copy_str(out, cap, r->header_val[i]);
            return 1;
        }
    }
    return 0;
}

static int req_query(const Req *r, const char *key, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!r->query[0]) return 0;
    const char *p = r->query;
    size_t klen = strlen(key);
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const char *kend = eq ? eq : end;
        char kbuf[128];
        url_decode_n(p, (size_t)(kend - p), kbuf, sizeof(kbuf));
        if (streqi(kbuf, key)) {
            if (eq) {
                url_decode_n(eq + 1, (size_t)(end - (eq + 1)), out, cap);
                normalize_uuids_in_place(out);
            } else if (cap) out[0] = 0;
            return 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    (void)klen;
    return 0;
}

static int query_has(const Req *r, const char *key, const char *val) {
    char buf[128];
    if (!req_query(r, key, buf, sizeof(buf))) return 0;
    return streqi(buf, val);
}

static void split_path(const char *path, char segs[TSERVER_MAX_SEGS][256], int *count) {
    int n = 0;
    const char *p = path;
    while (*p == '/') p++;
    while (*p && n < TSERVER_MAX_SEGS) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len > 0) {
            if (len >= 256) len = 255;
            memcpy(segs[n], p, len);
            segs[n][len] = 0;
            n++;
        }
        if (!slash) break;
        p = slash + 1;
        while (*p == '/') p++;
    }
    *count = n;
}

static void extract_device_from_auth_header(const char *hdr, char *client, size_t ccap,
                                            char *device, size_t dcap, char *device_id, size_t idcap,
                                            char *version, size_t vcap) {
    if (!hdr) return;
    struct { const char *key; char *out; size_t cap; } fields[] = {
        {"Client", client, ccap}, {"Device", device, dcap},
        {"DeviceId", device_id, idcap}, {"Version", version, vcap}
    };
    for (int f = 0; f < 4; f++) {
        const char *p = hdr;
        size_t kl = strlen(fields[f].key);
        while ((p = strstr(p, fields[f].key)) != NULL) {
            p += kl;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '=') continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '"') p++;
            const char *end = p;
            while (*end && *end != '"' && *end != ',' && *end != ';') end++;
            size_t n = (size_t)(end - p);
            if (n >= fields[f].cap) n = fields[f].cap - 1;
            memcpy(fields[f].out, p, n);
            fields[f].out[n] = 0;
            if (fields[f].out[0]) {
                char decoded[2048];
                url_decode_n(fields[f].out, strlen(fields[f].out), decoded, sizeof(decoded));
                copy_str(fields[f].out, fields[f].cap, decoded);
                break;
            }
            p = end;
        }
    }
}

static void extract_token_header(const char *hdr, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!hdr) return;
    const char *p = hdr;
    while ((p = strstr(p, "Token")) != NULL) {
        p += 5;
        if (*p != '=' && *p != ' ') { continue; }
        while (*p == ' ' || *p == '=') p++;
        if (*p == '"') p++;
        const char *end = p;
        while (*end && *end != '"' && *end != ',' && *end != ';' && *end != ' ') end++;
        size_t n = (size_t)(end - p);
        if (n > 0 && n < cap) {
            memcpy(out, p, n);
            out[n] = 0;
            return;
        }
        p += 1;
    }
}

static int extract_token(const Req *r, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (req_query(r, "api_key", out, cap) && out[0]) return 1;
    if (req_query(r, "ApiKey", out, cap) && out[0]) return 1;
    if (req_query(r, "Token", out, cap) && out[0]) return 1;
    char h[2048];
    if (req_header(r, "X-Emby-Token", h, sizeof(h)) && h[0]) { copy_str(out, cap, h); return 1; }
    if (req_header(r, "X-MediaBrowser-Token", h, sizeof(h)) && h[0]) { copy_str(out, cap, h); return 1; }
    if (req_header(r, "Authorization", h, sizeof(h)) && h[0]) {
        extract_token_header(h, out, cap);
        if (out[0]) return 1;
    }
    if (req_header(r, "X-Emby-Authorization", h, sizeof(h)) && h[0]) {
        extract_token_header(h, out, cap);
        if (out[0]) return 1;
    }
    return 0;
}

static void compute_user_id(const char *username, char out[33]) {
    char key[128];
    snprintf(key, sizeof(key), "user:%s", username ? username : "");
    hash32(key, out);
}

static int hex_nib(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void pbkdf2_hash_hex(const char *pw, const char *salt_hex, char out[65]) {
    out[0] = 0;
    uint8_t salt[64];
    size_t sn = 0;
    size_t sl = strlen(salt_hex);
    if (sl % 2 != 0 || sl > 128) return;
    for (size_t i = 0; i + 1 < sl; i += 2) {
        int hi = hex_nib((unsigned char)salt_hex[i]);
        int lo = hex_nib((unsigned char)salt_hex[i + 1]);
        if (hi < 0 || lo < 0) return;
        salt[sn++] = (uint8_t)((hi << 4) | lo);
    }
    if (sn == 0) return;
    BCRYPT_ALG_HANDLE alg = NULL;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return;
    uint8_t dk[32];
    NTSTATUS st = BCryptDeriveKeyPBKDF2(alg, (PUCHAR)pw, (ULONG)strlen(pw), salt, (ULONG)sn,
                                        TSERVER_PBKDF2_ITERS, dk, 32, 0);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st != 0) return;
    static const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[(dk[i] >> 4) & 0xf];
        out[i * 2 + 1] = hex[dk[i] & 0xf];
    }
    out[64] = 0;
}

static int password_matches(const ServeCfg *cfg, const char *pw) {
    if (cfg->password_hash[0] && cfg->password_salt[0]) {
        char got[65];
        pbkdf2_hash_hex(pw, cfg->password_salt, got);
        if (strlen(got) != 64) return 0;
        unsigned char diff = 0;
        for (int i = 0; i < 64; i++) diff |= (unsigned char)(got[i] ^ cfg->password_hash[i]);
        return diff == 0;
    }
    if (cfg->password[0]) return strcmp(pw, cfg->password) == 0;
    return 0;
}

typedef struct {
    char ip[64];
    int failures;
    int64_t first_fail;
    int64_t locked_until;
} LoginFail;
static LoginFail g_login_fails[32];

static int login_locked_for(const char *ip, int64_t now) {
    for (int i = 0; i < 32; i++) {
        if (g_login_fails[i].ip[0] && strcmp(g_login_fails[i].ip, ip) == 0) {
            if (g_login_fails[i].locked_until > now) return (int)(g_login_fails[i].locked_until - now);
        }
    }
    return 0;
}

static void login_record_failure(const char *ip, int64_t now) {
    int slot = -1;
    for (int i = 0; i < 32; i++) {
        if (g_login_fails[i].ip[0] && strcmp(g_login_fails[i].ip, ip) == 0) { slot = i; break; }
    }
    if (slot < 0) {
        for (int i = 0; i < 32; i++) {
            if (!g_login_fails[i].ip[0]) { slot = i; break; }
        }
    }
    if (slot < 0) {
        int oldest = 0;
        for (int i = 1; i < 32; i++) {
            if (g_login_fails[i].first_fail < g_login_fails[oldest].first_fail) oldest = i;
        }
        slot = oldest;
    }
    LoginFail *f = &g_login_fails[slot];
    if (f->ip[0] == 0 || now - f->first_fail > 300 || (f->locked_until > 0 && f->locked_until <= now)) {
        copy_str(f->ip, sizeof(f->ip), ip);
        f->failures = 0;
        f->first_fail = now;
        f->locked_until = 0;
    }
    f->failures++;
    if (f->failures >= 8) {
        int lock_secs = 60;
        if (f->failures >= 16) lock_secs = 600;
        else if (f->failures >= 12) lock_secs = 300;
        f->locked_until = now + lock_secs;
    }
}

static void login_clear_failures(const char *ip) {
    for (int i = 0; i < 32; i++) {
        if (g_login_fails[i].ip[0] && strcmp(g_login_fails[i].ip, ip) == 0) {
            g_login_fails[i].ip[0] = 0;
            g_login_fails[i].failures = 0;
            g_login_fails[i].locked_until = 0;
        }
    }
}

static int remote_is_allowed(const char *ip) {
    if (!ip || !ip[0]) return 0;
    if (strncmp(ip, "127.", 4) == 0) return 1;
    if (strcmp(ip, "::1") == 0) return 1;
    int a = 0, b = 0, c = 0, d = 0;
    if (sscanf(ip, "%d.%d.%d.%d", &a, &b, &c, &d) == 4) {
        if (a == 100 && b >= 64 && b <= 127) return 1;
    }
    return 0;
}

static int auth_session(Req *r, Session *copy) {
    char token[128];
    if (!extract_token(r, token, sizeof(token)) || !token[0]) {
        respond_json_err(r->sock, 401, "Missing authentication token");
        return 0;
    }
    int64_t now = (int64_t)time(NULL);
    EnterCriticalSection(&g_lock);
    int idx = session_find_token_locked(token);
    if (idx < 0) {
        LeaveCriticalSection(&g_lock);
        respond_json_err(r->sock, 401, "Invalid or expired access token");
        return 0;
    }
    Session *s = &g_sessions[idx];
    if (s->created > 0 && now - s->created > TSERVER_TOKEN_TTL_SECS) {
        s->used = 0;
        save_tokens_locked();
        LeaveCriticalSection(&g_lock);
        respond_json_err(r->sock, 401, "Access token expired - sign in again");
        return 0;
    }
    s->last_seen = now;
    if (r->remote_ip[0]) copy_str(s->ip, sizeof(s->ip), r->remote_ip);
    char client[64] = "", device[128] = "", device_id[128] = "", version[32] = "";
    char h[2048];
    if (req_header(r, "X-Emby-Authorization", h, sizeof(h)) ||
        req_header(r, "Authorization", h, sizeof(h))) {
        extract_device_from_auth_header(h, client, sizeof(client), device, sizeof(device),
                                        device_id, sizeof(device_id), version, sizeof(version));
    }
    if (!device_id[0] && req_header(r, "X-Emby-Device-Id", h, sizeof(h))) copy_str(device_id, sizeof(device_id), h);
    if (!device[0] && req_header(r, "X-Emby-Device-Name", h, sizeof(h))) copy_str(device, sizeof(device), h);
    if (!client[0] && req_header(r, "X-Emby-Client", h, sizeof(h))) copy_str(client, sizeof(client), h);
    if (client[0]) copy_str(s->client, sizeof(s->client), client);
    if (device[0]) copy_str(s->device_name, sizeof(s->device_name), device);
    if (device_id[0]) copy_str(s->device_id, sizeof(s->device_id), device_id);
    if (version[0]) copy_str(s->version, sizeof(s->version), version);
    if (copy) *copy = *s;
    LeaveCriticalSection(&g_lock);
    return 1;
}

/* ---------------- JSON DTO helpers ---------------- */

static void user_dto_json(SB *b, const char *username) {
    char uid[33];
    compute_user_id(username, uid);
    char nowiso[40];
    iso_time(time(NULL), nowiso, sizeof(nowiso));
    sb_add(b, "{");
    sb_kv_str(b, "Name", username, 0);
    sb_kv_str(b, "ServerId", g_cfg.server_id, 1);
    sb_kv_str(b, "Id", uid, 1);
    sb_kv_bool(b, "HasPassword", 1, 1);
    sb_kv_bool(b, "HasConfiguredPassword", (g_cfg.password[0] || g_cfg.password_hash[0]) ? 1 : 0, 1);
    sb_kv_bool(b, "HasConfiguredEasyPassword", 0, 1);
    sb_kv_ll(b, "PrimaryImageAspectRatio", 0, 1);
    sb_kv_bool(b, "EnableAutoLogin", 0, 1);
    sb_kv_str(b, "LastLoginDate", nowiso, 1);
    sb_kv_str(b, "LastActivityDate", nowiso, 1);
    sb_add(b, ",\"Policy\":{\"IsAdministrator\":true,\"IsHidden\":false,\"IsDisabled\":false,"
              "\"EnableUserPreferenceAccess\":true,\"EnableAllFolders\":true,\"EnabledFolders\":[],"
              "\"EnableContentDownloading\":true,\"EnableContentDeletion\":false,\"EnableMediaPlayback\":true,"
              "\"EnableAudioPlaybackTranscoding\":false,\"EnableVideoPlaybackTranscoding\":false,"
              "\"EnablePlaybackRemuxing\":false,\"ForceRemoteSourceTranscoding\":false,"
              "\"EnableRemoteControlOfOtherUsers\":false,\"EnableSharedDeviceControl\":false,"
              "\"EnableRemoteAccess\":true,\"EnableLiveTvAccess\":false,\"EnableLiveTvManagement\":false,"
              "\"EnableSyncTranscoding\":false,\"EnableMediaConversion\":false,"
              "\"EnableCollectionManagement\":false,\"EnableSubtitleManagement\":false,"
              "\"EnableSubtitleDownloading\":false,\"EnableAllDevices\":true,\"EnableAllChannels\":true,"
              "\"InvalidLoginAttemptCount\":0,\"LoginAttemptsBeforeLockout\":-1,\"MaxActiveSessions\":0,"
              "\"EnablePublicSharing\":true,\"RemoteClientBitrateLimit\":0,"
              "\"AuthenticationProviderId\":\"Jellyfin.Server.Implementations.Users.DefaultAuthenticationProvider\","
              "\"PasswordResetProviderId\":\"Jellyfin.Server.Implementations.Users.DefaultPasswordResetProvider\","
              "\"SyncPlayAccess\":\"CreateAndJoinGroups\"}");
    sb_add(b, ",\"Configuration\":{\"AudioLanguagePreference\":\"\",\"PlayDefaultAudioTrack\":true,"
              "\"SubtitleLanguagePreference\":\"\",\"DisplayMissingEpisodes\":false,\"GroupedFolders\":[],"
              "\"SubtitleMode\":\"Default\",\"DisplayCollectionsView\":false,\"EnableLocalPassword\":false,"
              "\"OrderedViews\":[],\"LatestItemsExcludes\":[],\"MyMediaExcludes\":[],\"HidePlayedInLatest\":false,"
              "\"RememberAudioSelections\":true,\"RememberSubtitleSelections\":true,\"EnableNextEpisodeAutoPlay\":true}");
    sb_ch(b, '}');
}

static void session_dto_json(SB *b, const Session *s, int include_token) {
    (void)include_token;
    char nowiso[40], lastiso[40], playiso[40];
    int64_t now = (int64_t)time(NULL);
    iso_time(now, nowiso, sizeof(nowiso));
    iso_time(s->last_seen > 0 ? s->last_seen : now, lastiso, sizeof(lastiso));
    iso_time(s->playing && s->playback_start > 0 ? s->playback_start : now, playiso, sizeof(playiso));
    int active = session_active(s, now);
    sb_ch(b, '{');
    sb_kv_str(b, "Id", s->token, 0);
    sb_kv_str(b, "UserId", s->user_id, 1);
    sb_kv_str(b, "UserName", s->username, 1);
    sb_kv_str(b, "Client", s->client, 1);
    sb_kv_str(b, "DeviceName", s->device_name, 1);
    sb_kv_str(b, "DeviceId", s->device_id, 1);
    sb_kv_str(b, "ApplicationVersion", s->version, 1);
    sb_kv_str(b, "LastActivityDate", lastiso, 1);
    sb_kv_str(b, "LastPlaybackCheckIn", playiso, 1);
    sb_kv_bool(b, "IsActive", active, 1);
    sb_kv_bool(b, "SupportsRemoteControl", 1, 1);
    sb_kv_bool(b, "SupportsMediaControl", 1, 1);
    sb_kv_bool(b, "HasCustomDeviceName", 0, 1);
    sb_kv_str(b, "RemoteEndPoint", s->ip, 1);
    sb_kv_str(b, "Protocol", "Http", 1);
    sb_add(b, ",\"PlayableMediaTypes\":[\"Video\"],\"SupportedCommands\":[\"Play\",\"PlayState\",\"DisplayContent\",\"DisplayMessage\",\"SetSubtitleStreamIndex\",\"SetAudioStreamIndex\",\"VolumeUp\",\"VolumeDown\",\"Mute\",\"Unmute\",\"SetVolume\",\"SetRepeatMode\",\"SetShuffleQueue\",\"SetPlaybackOrder\",\"PlayNext\"]");
    sb_add(b, ",\"Capabilities\":{\"PlayableMediaTypes\":[\"Video\"],\"SupportsMediaControl\":true,\"SupportsPersistentIdentifier\":true,\"SupportedCommands\":[\"Play\",\"PlayState\",\"DisplayContent\",\"DisplayMessage\",\"SetSubtitleStreamIndex\",\"SetAudioStreamIndex\",\"VolumeUp\",\"VolumeDown\",\"Mute\",\"Unmute\",\"SetVolume\",\"SetRepeatMode\",\"SetShuffleQueue\",\"SetPlaybackOrder\",\"PlayNext\"]}");
    if (s->playing && s->item_id[0]) {
        Item it;
        int has = 0;
        EnterCriticalSection(&g_lock);
        has = copy_item_locked(s->item_id, &it);
        LeaveCriticalSection(&g_lock);
        if (has) {
            sb_add(b, ",\"NowPlayingItem\":");
            UserState tmp;
            memset(&tmp, 0, sizeof(tmp));
            int64_t pos = s->position_ticks, played = 0, fav = 0, lastp = 0;
            EnterCriticalSection(&g_lock);
            UserState *st = NULL;
            for (int i = 0; i < g_state_count; i++) if (strcmp(g_states[i].item_id, it.id) == 0) { st = &g_states[i]; break; }
            if (st) { pos = st->position_ticks; played = st->played; fav = st->favorite; lastp = st->last_played; }
            LeaveCriticalSection(&g_lock);
            /* build a compact item DTO */
            {
                char dateiso[40];
                iso_time((time_t)(it.mtime > 0 ? it.mtime : (g_started_at > 0 ? g_started_at : time(NULL))), dateiso, sizeof(dateiso));
                sb_ch(b, '{');
                sb_kv_str(b, "Name", it.name, 0);
                sb_kv_str(b, "Id", it.id, 1);
                const char *type = it.type == 0 ? "Movie" : (it.type == 3 ? "Episode" : (it.type == 1 ? "Series" : "Season"));
                sb_kv_str(b, "Type", type, 1);
                sb_kv_bool(b, "IsFolder", it.type == 0 || it.type == 3 ? 0 : 1, 1);
                if (it.type == 0 || it.type == 3) sb_kv_str(b, "MediaType", "Video", 1);
                sb_kv_str(b, "LocationType", it.type == 0 || it.type == 3 ? "FileSystem" : "Virtual", 1);
                if (it.year > 0) sb_kv_ll(b, "ProductionYear", it.year, 1);
                if (it.series_id[0]) sb_kv_str(b, "SeriesId", it.series_id, 1);
                if (it.series_name[0]) sb_kv_str(b, "SeriesName", it.series_name, 1);
                if (it.season_id[0]) sb_kv_str(b, "SeasonId", it.season_id, 1);
                if (it.type == 3) {
                    sb_kv_ll(b, "IndexNumber", it.ep_num, 1);
                    sb_kv_ll(b, "ParentIndexNumber", it.season_num, 1);
                }
                sb_kv_ll(b, "RunTimeTicks", 0, 1);
                sb_kv_str(b, "DateCreated", dateiso, 1);
                sb_add(b, ",\"ImageTags\":{\"Primary\":\"tl1\"},\"PrimaryImageTag\":\"tl1\",\"BackdropImageTags\":[]");
                sb_add(b, ",\"UserData\":{");
                sb_kv_ll(b, "PlaybackPositionTicks", (long long)pos, 0);
                sb_kv_ll(b, "PlayCount", played ? 1 : 0, 1);
                sb_kv_bool(b, "IsPlayed", played, 1);
                sb_kv_bool(b, "Played", played, 1);
                sb_kv_bool(b, "IsFavorite", fav, 1);
                sb_kv_str(b, "Key", it.id, 1);
                sb_kv_str(b, "ItemId", it.id, 1);
                if (lastp > 0) {
                    char piso[40];
                    iso_time((time_t)lastp, piso, sizeof(piso));
                    sb_kv_str(b, "LastPlayedDate", piso, 1);
                }
                sb_ch(b, '}');
                sb_ch(b, '}');
            }
            sb_add(b, ",\"PlayState\":{");
            sb_kv_ll(b, "PositionTicks", (long long)s->position_ticks, 0);
            sb_kv_bool(b, "CanSeek", 1, 1);
            sb_kv_bool(b, "IsPaused", s->paused, 1);
            sb_kv_bool(b, "IsMuted", 0, 1);
            sb_kv_str(b, "PlayMethod", "DirectPlay", 1);
            sb_kv_str(b, "RepeatMode", "RepeatNone", 1);
            sb_kv_str(b, "PlaybackOrder", "Default", 1);
            sb_kv_ll(b, "VolumeLevel", 100, 1);
            sb_kv_ll(b, "AudioStreamIndex", 1, 1);
            sb_kv_ll(b, "SubtitleStreamIndex", -1, 1);
            sb_ch(b, '}');
        }
    }
    sb_ch(b, '}');
}

static void sb_genres(SB *b, const char *genres) {
    sb_add(b, ",\"Genres\":[");
    if (genres && genres[0]) {
        const char *p = genres;
        int first = 1;
        while (*p) {
            const char *bar = strchr(p, '|');
            size_t n = bar ? (size_t)(bar - p) : strlen(p);
            if (n > 0) {
                if (!first) sb_ch(b, ',');
                first = 0;
                char g[128];
                if (n >= sizeof(g)) n = sizeof(g) - 1;
                memcpy(g, p, n);
                g[n] = 0;
                json_escape(b, g);
            }
            if (!bar) break;
            p = bar + 1;
        }
    }
    sb_ch(b, ']');
}

static int sub_entry_forced(const char *path) {
    const char *base = base_name_of(path);
    return name_has_token(base, "forced") || name_has_token(base, "foreign");
}

static int sub_entry_hi(const char *path) {
    const char *base = base_name_of(path);
    return name_has_token(base, "sdh") || name_has_token(base, "hi");
}

static int append_subtitle_streams(SB *b, const char *item_id) {
    EnterCriticalSection(&g_lock);
    int count = 0, first_any = -1, first_nonforced = -1, eng_any = -1, eng_nonforced = -1;
    for (int i = 0; i < g_sub_count; i++) {
        if (strcmp(g_subs[i].item_id, item_id) != 0) continue;
        int forced = sub_entry_forced(g_subs[i].path);
        int is_en = streqi(g_subs[i].lang, "eng") || streqi(g_subs[i].lang, "en");
        if (first_any < 0) first_any = count;
        if (!forced && first_nonforced < 0) first_nonforced = count;
        if (is_en) {
            if (eng_any < 0) eng_any = count;
            if (!forced && eng_nonforced < 0) eng_nonforced = count;
        }
        count++;
    }
    int default_local = -1;
    if (eng_nonforced >= 0) default_local = eng_nonforced;
    else if (first_nonforced >= 0) default_local = first_nonforced;
    else if (eng_any >= 0) default_local = eng_any;
    else default_local = first_any;
    int local = 0;
    for (int i = 0; i < g_sub_count; i++) {
        if (strcmp(g_subs[i].item_id, item_id) != 0) continue;
        int index = 2 + local;
        char url[256];
        snprintf(url, sizeof(url), "/Videos/%s/%s/Subtitles/%d/0/Stream.%s",
                 item_id, item_id, index, g_subs[i].codec);
        int is_default = (local == default_local);
        int forced = sub_entry_forced(g_subs[i].path);
        int hi = sub_entry_hi(g_subs[i].path);
        sb_ch(b, ',');
        sb_ch(b, '{');
        sb_kv_ll(b, "Index", index, 0);
        sb_kv_str(b, "Type", "Subtitle", 1);
        sb_kv_str(b, "Codec", g_subs[i].codec, 1);
        sb_kv_str(b, "Language", g_subs[i].lang, 1);
        sb_kv_str(b, "Title", g_subs[i].title, 1);
        sb_kv_str(b, "DisplayTitle", g_subs[i].title, 1);
        sb_kv_bool(b, "IsInterlaced", 0, 1);
        sb_kv_bool(b, "IsDefault", is_default ? 1 : 0, 1);
        sb_kv_bool(b, "IsForced", forced ? 1 : 0, 1);
        sb_kv_bool(b, "IsHearingImpaired", hi ? 1 : 0, 1);
        sb_kv_bool(b, "IsExternal", 1, 1);
        sb_kv_str(b, "DeliveryMethod", "External", 1);
        sb_kv_str(b, "DeliveryUrl", url, 1);
        sb_kv_bool(b, "IsTextSubtitleStream", 1, 1);
        sb_kv_bool(b, "SupportsExternalStream", 1, 1);
        sb_kv_bool(b, "IsExternalUrl", 0, 1);
        sb_ch(b, '}');
        local++;
    }
    LeaveCriticalSection(&g_lock);
    return default_local >= 0 ? 2 + default_local : -1;
}

static int person_list_has(const char *people, const char *pid) {
    if (!people || !people[0] || !pid || !pid[0]) return 0;
    size_t plen = strlen(pid);
    const char *p = people;
    while (p && *p) {
        const char *end = strchr(p, '^');
        size_t elen = end ? (size_t)(end - p) : strlen(p);
        const char *bar = memchr(p, '|', elen);
        size_t idlen = bar ? (size_t)(bar - p) : elen;
        if (idlen == plen && _strnicmp(p, pid, plen) == 0) return 1;
        if (!end) break;
        p = end + 1;
    }
    return 0;
}

static int parse_person_entry(char *entry, char *fields[5]) {
    int nf = 0;
    char *q = entry;
    fields[nf++] = q;
    for (char *c = q; *c && nf < 5; c++) {
        if (*c == '|') {
            *c = 0;
            fields[nf++] = c + 1;
        }
    }
    return nf;
}

static int meta_person_find_locked(const char *pid, char *name, size_t name_cap,
                                   char *role, size_t role_cap, char *ptype, size_t ptype_cap,
                                   char *imgflag, size_t img_cap) {
    if (!pid || strlen(pid) != 32) return 0;
    if (name && name_cap) name[0] = 0;
    if (role && role_cap) role[0] = 0;
    if (ptype && ptype_cap) ptype[0] = 0;
    if (imgflag && img_cap) imgflag[0] = 0;
    for (int i = 0; i < g_meta_count; i++) {
        const char *p = g_meta[i].people;
        while (p && *p) {
            const char *end = strchr(p, '^');
            size_t elen = end ? (size_t)(end - p) : strlen(p);
            char entry[1024];
            if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
            memcpy(entry, p, elen);
            entry[elen] = 0;
            char *fields[5] = {0};
            int nf = parse_person_entry(entry, fields);
            if (nf >= 4 && streqi(fields[0], pid)) {
                if (name && name_cap) copy_str(name, name_cap, fields[1]);
                if (role && role_cap) copy_str(role, role_cap, fields[2]);
                if (ptype && ptype_cap) copy_str(ptype, ptype_cap, fields[3]);
                if (imgflag && img_cap) copy_str(imgflag, img_cap, nf >= 5 ? fields[4] : "");
                return 1;
            }
            if (!end) break;
            p = end + 1;
        }
    }
    return 0;
}

static void append_people_json(SB *b, const char *people) {
    if (!people || !people[0]) return;
    sb_add(b, ",\"People\":[");
    int first = 1;
    const char *p = people;
    while (p && *p) {
        const char *end = strchr(p, '^');
        size_t elen = end ? (size_t)(end - p) : strlen(p);
        char entry[1024];
        if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
        memcpy(entry, p, elen);
        entry[elen] = 0;
        char *fields[5] = {0};
        int nf = parse_person_entry(entry, fields);
        if (nf >= 4 && fields[0][0] && fields[1][0]) {
            if (!first) sb_ch(b, ',');
            first = 0;
            sb_ch(b, '{');
            sb_kv_str(b, "Name", fields[1], 0);
            sb_kv_str(b, "Id", fields[0], 1);
            if (fields[2][0]) sb_kv_str(b, "Role", fields[2], 1);
            if (fields[3][0]) sb_kv_str(b, "Type", fields[3], 1);
            if (nf >= 5 && streqi(fields[4], "1")) {
                char tag[32];
                snprintf(tag, sizeof(tag), "p%.16s", fields[0]);
                sb_kv_str(b, "PrimaryImageTag", tag, 1);
            }
            sb_ch(b, '}');
        }
        if (!end) break;
        p = end + 1;
    }
    sb_ch(b, ']');
}

static void sb_studios_json(SB *b, const char *items) {
    if (!items || !items[0]) return;
    sb_add(b, ",\"Studios\":[");
    const char *p = items;
    int first = 1;
    while (*p) {
        const char *bar = strchr(p, '|');
        size_t n = bar ? (size_t)(bar - p) : strlen(p);
        if (n > 0) {
            if (!first) sb_ch(b, ',');
            first = 0;
            char studio[160];
            if (n >= sizeof(studio)) n = sizeof(studio) - 1;
            memcpy(studio, p, n);
            studio[n] = 0;
            while (n > 0 && studio[n - 1] == ' ') studio[--n] = 0;
            char skey[200];
            snprintf(skey, sizeof(skey), "studio:%s", studio);
            char sid[33];
            hash32(skey, sid);
            sb_ch(b, '{');
            sb_kv_str(b, "Name", studio, 0);
            sb_kv_str(b, "Id", sid, 1);
            sb_ch(b, '}');
        }
        if (!bar) break;
        p = bar + 1;
    }
    sb_ch(b, ']');
}

static void append_media_source_info(SB *b, const Item *it, const char *disp_name, int64_t disp_runtime) {
    sb_ch(b, '{');
    sb_kv_str(b, "Id", it->id, 0);
    sb_kv_str(b, "Name", disp_name, 1);
    sb_kv_str(b, "Protocol", "File", 1);
    sb_kv_str(b, "Container", it->container, 1);
    sb_kv_str(b, "Type", "Default", 1);
    sb_kv_bool(b, "IsRemote", 0, 1);
    sb_kv_bool(b, "ReadAtNativeFramerate", 0, 1);
    sb_kv_bool(b, "IgnoreDts", 0, 1);
    sb_kv_bool(b, "IgnoreIndex", 0, 1);
    sb_kv_bool(b, "GenPtsInput", 0, 1);
    sb_kv_bool(b, "SupportsTranscoding", 0, 1);
    sb_kv_bool(b, "SupportsDirectStream", 1, 1);
    sb_kv_bool(b, "SupportsDirectPlay", 1, 1);
    sb_kv_bool(b, "IsInfiniteStream", 0, 1);
    sb_kv_bool(b, "RequiresOpening", 0, 1);
    sb_kv_bool(b, "RequiresClosing", 0, 1);
    sb_kv_bool(b, "RequiresLooping", 0, 1);
    sb_kv_bool(b, "SupportsProbing", 0, 1);
    sb_kv_str(b, "TranscodingSubProtocol", "http", 1);
    sb_kv_bool(b, "HasSegments", 0, 1);
    sb_kv_ll(b, "RunTimeTicks", (long long)disp_runtime, 1);
    sb_kv_ll(b, "Size", (long long)it->file_size, 1);
    sb_kv_ll(b, "Bitrate", 0, 1);
    sb_add(b, ",\"MediaStreams\":[");
    sb_add(b, "{\"Index\":0,\"Type\":\"Video\",\"Codec\":\"h264\",\"VideoRange\":\"SDR\",\"DisplayTitle\":\"Video\",\"IsInterlaced\":false,\"IsDefault\":true,\"IsForced\":false,\"IsHearingImpaired\":false,\"IsExternal\":false,\"DeliveryMethod\":\"Embed\",\"IsTextSubtitleStream\":false,\"SupportsExternalStream\":false},");
    sb_add(b, "{\"Index\":1,\"Type\":\"Audio\",\"Codec\":\"aac\",\"Channels\":2,\"DisplayTitle\":\"Audio\",\"IsInterlaced\":false,\"IsDefault\":true,\"IsForced\":false,\"IsHearingImpaired\":false,\"IsExternal\":false,\"DeliveryMethod\":\"Embed\",\"IsTextSubtitleStream\":false,\"SupportsExternalStream\":false}");
    int default_sub_index = append_subtitle_streams(b, it->id);
    sb_add(b, "],");
    sb_kv_ll(b, "DefaultAudioStreamIndex", 1, 0);
    sb_kv_ll(b, "DefaultSubtitleStreamIndex", default_sub_index, 1);
    sb_kv_str(b, "ETag", it->id, 1);
    sb_ch(b, '}');
}

static void sb_pipe_list(SB *b, const char *key, const char *items) {
    sb_ch(b, ',');
    json_escape(b, key);
    sb_add(b, ":[");
    if (items && items[0]) {
        const char *p = items;
        int first = 1;
        while (*p) {
            const char *bar = strchr(p, '|');
            size_t n = bar ? (size_t)(bar - p) : strlen(p);
            if (n > 0) {
                if (!first) sb_ch(b, ',');
                first = 0;
                char g[160];
                if (n >= sizeof(g)) n = sizeof(g) - 1;
                memcpy(g, p, n);
                g[n] = 0;
                json_escape(b, g);
            }
            if (!bar) break;
            p = bar + 1;
        }
    }
    sb_ch(b, ']');
}

static void item_dto_json(SB *b, const Item *it, int include_media) {
    char dateiso[40];
    iso_time((time_t)(it->mtime > 0 ? it->mtime : (g_started_at > 0 ? g_started_at : time(NULL))), dateiso, sizeof(dateiso));
    int64_t pos = 0, played = 0, fav = 0, lastp = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, it->id) == 0) {
            pos = g_states[i].position_ticks;
            played = g_states[i].played;
            fav = g_states[i].favorite;
            lastp = g_states[i].last_played;
            break;
        }
    }
    LeaveCriticalSection(&g_lock);
    const char *disp_name = it->meta_title[0] ? it->meta_title : it->name;
    const char *disp_overview = it->meta_overview[0] ? it->meta_overview : it->overview;
    int disp_year = it->meta_year > 0 ? it->meta_year : it->year;
    int64_t disp_runtime = it->meta_runtime_ticks;
    sb_ch(b, '{');
    sb_kv_str(b, "Name", disp_name, 0);
    sb_kv_str(b, "Id", it->id, 1);
    const char *type = it->type == 0 ? "Movie" : (it->type == 3 ? "Episode" : (it->type == 1 ? "Series" : "Season"));
    sb_kv_str(b, "Type", type, 1);
    sb_kv_bool(b, "IsFolder", it->type == 0 || it->type == 3 ? 0 : 1, 1);
    if (it->type == 0 || it->type == 3) {
        sb_kv_str(b, "MediaType", "Video", 1);
        sb_kv_str(b, "LocationType", "FileSystem", 1);
        sb_kv_str(b, "Container", it->container, 1);
        sb_kv_ll(b, "Size", (long long)it->file_size, 1);
    } else {
        sb_kv_str(b, "LocationType", "Virtual", 1);
    }
    if (disp_year > 0) sb_kv_ll(b, "ProductionYear", disp_year, 1);
    sb_kv_str(b, "SortName", it->sort_name, 1);
    if (disp_overview[0]) sb_kv_str(b, "Overview", disp_overview, 1);
    if (it->meta_rating > 0.0) {
        char rb[32];
        snprintf(rb, sizeof(rb), "%.1f", it->meta_rating);
        sb_kv_raw(b, "CommunityRating", rb, 1);
    }
    sb_genres(b, it->meta_genres);
    sb_studios_json(b, it->meta_studios);
    if (it->meta_tagline[0]) {
        sb_add(b, ",\"Taglines\":[");
        json_escape(b, it->meta_tagline);
        sb_ch(b, ']');
    }
    if (it->meta_tmdb_id[0]) {
        sb_add(b, ",\"ProviderIds\":{\"Tmdb\":");
        json_escape(b, it->meta_tmdb_id);
        sb_ch(b, '}');
    }
    append_people_json(b, it->meta_people);
    sb_kv_str(b, "DateCreated", dateiso, 1);
    sb_kv_ll(b, "RunTimeTicks", (long long)disp_runtime, 1);
    if (it->type == 1) {
        sb_kv_ll(b, "ChildCount", it->child_count, 1);
        sb_kv_ll(b, "RecursiveItemCount", it->recursive_count, 1);
    } else if (it->type == 2) {
        sb_kv_ll(b, "IndexNumber", it->season_num, 1);
        sb_kv_ll(b, "ChildCount", it->child_count, 1);
        sb_kv_str(b, "SeriesId", it->series_id, 1);
        sb_kv_str(b, "SeriesName", it->series_name, 1);
        sb_kv_str(b, "ParentId", it->series_id, 1);
    } else if (it->type == 3) {
        sb_kv_ll(b, "IndexNumber", it->ep_num, 1);
        sb_kv_ll(b, "ParentIndexNumber", it->season_num, 1);
        sb_kv_str(b, "SeriesId", it->series_id, 1);
        sb_kv_str(b, "SeriesName", it->series_name, 1);
        sb_kv_str(b, "SeasonId", it->season_id, 1);
        sb_kv_str(b, "ParentId", it->season_id, 1);
    }
    if (it->meta_backdrop[0]) {
        sb_add(b, ",\"ImageTags\":{\"Primary\":\"tl1\"},\"PrimaryImageTag\":\"tl1\",\"BackdropImageTags\":[\"tl1\"],\"ParentBackdropImageTags\":[]");
    } else {
        sb_add(b, ",\"ImageTags\":{\"Primary\":\"tl1\"},\"PrimaryImageTag\":\"tl1\",\"BackdropImageTags\":[],\"ParentBackdropImageTags\":[]");
    }
    sb_add(b, ",\"MediaSources\":");
    if (include_media && (it->type == 0 || it->type == 3)) {
        sb_ch(b, '[');
        append_media_source_info(b, it, disp_name, disp_runtime);
        sb_ch(b, ']');
    } else sb_add(b, "[]");
    sb_add(b, ",\"UserData\":{");
    sb_kv_ll(b, "PlaybackPositionTicks", (long long)pos, 0);
    sb_kv_ll(b, "PlayCount", played ? 1 : 0, 1);
    sb_kv_bool(b, "IsPlayed", played, 1);
    sb_kv_bool(b, "Played", played, 1);
    sb_kv_bool(b, "IsFavorite", fav, 1);
    sb_kv_str(b, "Key", it->id, 1);
    sb_kv_str(b, "ItemId", it->id, 1);
    if (lastp > 0) {
        char piso[40];
        iso_time((time_t)lastp, piso, sizeof(piso));
        sb_kv_str(b, "LastPlayedDate", piso, 1);
    }
    sb_ch(b, '}');
    sb_ch(b, '}');
}

static void collection_dto_json(SB *b, const Collection *c) {
    sb_ch(b, '{');
    sb_kv_str(b, "Name", c->name, 0);
    sb_kv_str(b, "Id", c->id, 1);
    sb_kv_str(b, "Type", "BoxSet", 1);
    sb_kv_str(b, "CollectionType", "boxsets", 1);
    sb_kv_bool(b, "IsFolder", 1, 1);
    sb_kv_str(b, "LocationType", "Virtual", 1);
    if (c->overview[0]) sb_kv_str(b, "Overview", c->overview, 1);
    sb_kv_ll(b, "ChildCount", c->item_count, 1);
    sb_kv_ll(b, "RecursiveItemCount", c->item_count, 1);
    sb_add(b, ",\"ImageTags\":{\"Primary\":\"tl1\"},\"PrimaryImageTag\":\"tl1\",\"BackdropImageTags\":[]");
    int fav = 0;
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, c->id) == 0) { fav = g_states[i].favorite ? 1 : 0; break; }
    }
    sb_add(b, ",\"UserData\":{\"PlaybackPositionTicks\":0,\"PlayCount\":0,\"IsPlayed\":false,\"Played\":false,\"IsFavorite\":");
    sb_add(b, fav ? "true" : "false");
    sb_add(b, ",\"Key\":");
    json_escape(b, c->id);
    sb_add(b, ",\"ItemId\":");
    json_escape(b, c->id);
    sb_add(b, "}");
    sb_ch(b, '}');
}

static void library_dto_json(SB *b, const char *id, const char *name, const char *ctype, int child_count) {
    sb_ch(b, '{');
    sb_kv_str(b, "Name", name, 0);
    sb_kv_str(b, "Id", id, 1);
    sb_kv_str(b, "Type", "CollectionFolder", 1);
    sb_kv_str(b, "CollectionType", ctype, 1);
    sb_kv_str(b, "DisplayPreferencesId", id, 1);
    sb_kv_bool(b, "IsFolder", 1, 1);
    sb_kv_ll(b, "ChildCount", child_count, 1);
    sb_add(b, ",\"ImageTags\":{\"Primary\":\"tl1\"},\"PrimaryImageTag\":\"tl1\",\"BackdropImageTags\":[]");
    sb_ch(b, '}');
}

/* ---------------- query / items handlers ---------------- */

typedef struct {
    char parent[64];
    char include_types[512];
    char exclude_types[512];
    char filters[512];
    char genres[512];
    char media_types[128];
    char years[256];
    char name_starts[128];
    char name_less[128];
    char search[256];
    char ids[2048];
    char person_ids[1024];
    char exclude_ids[2048];
    char sort_by[128];
    char sort_order[64];
    int start;
    int limit;
    int recursive;
    int has_search;
    int has_limit;
    int has_parent;
    int has_is_played;
    int is_played;
    int has_is_favorite;
    int is_favorite;
} ItemQuery;

static int req_query_join(const Req *r, const char *key, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!r->query[0]) return 0;
    const char *p = r->query;
    size_t o = 0;
    int found = 0;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const char *kend = eq ? eq : end;
        char kbuf[128];
        url_decode_n(p, (size_t)(kend - p), kbuf, sizeof(kbuf));
        if (streqi(kbuf, key)) {
            found = 1;
            if (eq) {
                char val[512];
                url_decode_n(eq + 1, (size_t)(end - (eq + 1)), val, sizeof(val));
                normalize_uuids_in_place(val);
                char *v = val;
                while (*v == ' ') v++;
                size_t vl = strlen(v);
                while (vl > 0 && v[vl - 1] == ' ') v[--vl] = 0;
                if (vl > 0) {
                    int dup = 0;
                    char current[512];
                    copy_str(current, sizeof(current), out);
                    char *save = NULL;
                    for (char *tok = strtok_s(current, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                        if (streqi(tok, v)) { dup = 1; break; }
                    }
                    if (!dup) {
                        if (o > 0 && o + 1 < cap) out[o++] = ',';
                        if (o + vl >= cap) vl = cap - 1 - o;
                        memcpy(out + o, v, vl);
                        o += vl;
                        out[o] = 0;
                    }
                }
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
    return found;
}

static void parse_item_query(const Req *r, ItemQuery *q) {
    memset(q, 0, sizeof(*q));
    char buf[256];
    if (req_query(r, "parentId", buf, sizeof(buf))) { copy_str(q->parent, sizeof(q->parent), buf); q->has_parent = 1; }
    req_query_join(r, "includeItemTypes", q->include_types, sizeof(q->include_types));
    req_query_join(r, "excludeItemTypes", q->exclude_types, sizeof(q->exclude_types));
    req_query_join(r, "filters", q->filters, sizeof(q->filters));
    req_query_join(r, "genres", q->genres, sizeof(q->genres));
    req_query_join(r, "mediaTypes", q->media_types, sizeof(q->media_types));
    req_query_join(r, "years", q->years, sizeof(q->years));
    if (req_query(r, "nameStartsWith", buf, sizeof(buf))) copy_str(q->name_starts, sizeof(q->name_starts), buf);
    if (req_query(r, "nameLessThan", buf, sizeof(buf))) copy_str(q->name_less, sizeof(q->name_less), buf);
    if (req_query(r, "searchTerm", buf, sizeof(buf))) { url_decode_n(buf, strlen(buf), q->search, sizeof(q->search)); q->has_search = 1; }
    req_query_join(r, "ids", q->ids, sizeof(q->ids));
    req_query_join(r, "personIds", q->person_ids, sizeof(q->person_ids));
    req_query_join(r, "excludeItemIds", q->exclude_ids, sizeof(q->exclude_ids));
    req_query_join(r, "sortBy", q->sort_by, sizeof(q->sort_by));
    req_query_join(r, "sortOrder", q->sort_order, sizeof(q->sort_order));
    if (req_query(r, "startIndex", buf, sizeof(buf))) { int v = atoi(buf); if (v > 0) q->start = v; }
    if (req_query(r, "limit", buf, sizeof(buf))) { int v = atoi(buf); q->limit = v; q->has_limit = 1; }
    if (req_query(r, "recursive", buf, sizeof(buf))) q->recursive = streqi(buf, "true");
    if (req_query(r, "isPlayed", buf, sizeof(buf))) { q->has_is_played = 1; q->is_played = streqi(buf, "true"); }
    if (req_query(r, "isFavorite", buf, sizeof(buf))) { q->has_is_favorite = 1; q->is_favorite = streqi(buf, "true"); }
}

static int type_token_matches(const char *tok, int type) {
    const char *name = type == 0 ? "Movie" : (type == 1 ? "Series" : (type == 2 ? "Season" : "Episode"));
    if (streqi(tok, name)) return 1;
    if (streqi(tok, "Video") && (type == 0 || type == 3)) return 1;
    if (streqi(tok, "Folder") && (type == 1 || type == 2)) return 1;
    return 0;
}

static int type_allowed(const ItemQuery *q, int type) {
    if (q->include_types[0]) {
        int found = 0;
        char copy[256];
        copy_str(copy, sizeof(copy), q->include_types);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (type_token_matches(tok, type)) { found = 1; break; }
        }
        if (!found) return 0;
    }
    if (q->exclude_types[0]) {
        char copy[256];
        copy_str(copy, sizeof(copy), q->exclude_types);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (type_token_matches(tok, type)) return 0;
        }
    }
    return 1;
}

static int contains_i(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1;
    size_t nl = strlen(needle);
    if (nl > strlen(hay)) return 0;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

typedef struct {
    const Item *it;
    int64_t key_i;
    const char *key_s;
} SortWrap;

static int sort_desc = 0;
static int sort_mode = 0;
static int wrap_cmp(const void *a, const void *b) {
    const SortWrap *x = (const SortWrap *)a;
    const SortWrap *y = (const SortWrap *)b;
    int r = 0;
    if (sort_mode == 1) { /* date */
        r = (x->it->mtime < y->it->mtime) ? -1 : (x->it->mtime > y->it->mtime ? 1 : 0);
    } else if (sort_mode == 2) { /* year */
        r = (x->it->year < y->it->year) ? -1 : (x->it->year > y->it->year ? 1 : 0);
    } else if (sort_mode == 3) { /* random-ish */
        uint64_t ha = fnv1a(x->it->id, 0x1234567ULL);
        uint64_t hb = fnv1a(y->it->id, 0x1234567ULL);
        r = (ha < hb) ? -1 : (ha > hb ? 1 : 0);
    } else if (sort_mode == 4) { /* last played */
        r = (x->key_i < y->key_i) ? -1 : (x->key_i > y->key_i ? 1 : 0);
    } else {
        r = _stricmp(x->it->sort_name, y->it->sort_name);
    }
    if (r == 0) r = _stricmp(x->it->name, y->it->name);
    return sort_desc ? -r : r;
}

static int item_matches_parent(const Item *it, const ItemQuery *q) {
    if (!q->has_parent || !q->parent[0]) return 1;
    if (streqi(q->parent, LIB_MOVIES_ID)) return it->type == 0;
    if (streqi(q->parent, LIB_TV_ID)) {
        if (it->type == 0) return 0;
        if (q->include_types[0]) {
            if (!q->recursive && it->type != 1 && strcmp(it->series_id, q->parent) != 0) return 0;
            return 1;
        }
        return it->type == 1;
    }
    if (it->type == 2) return strcmp(it->series_id, q->parent) == 0;
    if (it->type == 3) {
        if (strcmp(it->season_id, q->parent) == 0) return 1;
        if (strcmp(it->series_id, q->parent) == 0) return 1;
    }
    return 0;
}

static int item_query_has_type(const ItemQuery *q, const char *type_name);
static int item_query_excludes_type(const ItemQuery *q, const char *type_name);
static int item_passes_filters_locked(const Item *it, const ItemQuery *q);

static int collection_passes_filters_locked(const Collection *c, const ItemQuery *q) {
    if (!c) return 0;
    int fav = state_favorite_locked(c->id);
    if (q->has_is_favorite && (fav ? 1 : 0) != (q->is_favorite ? 1 : 0)) return 0;
    if (q->filters[0]) {
        char copy[512];
        copy_str(copy, sizeof(copy), q->filters);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if ((streqi(tok, "IsFavorite") || streqi(tok, "IsFavoriteOrLikes")) && !fav) return 0;
            if (streqi(tok, "IsPlayed") || streqi(tok, "IsUnplayed") || streqi(tok, "IsResumable")) return 0;
            if (streqi(tok, "IsNotFolder")) return 0;
        }
    }
    if (q->ids[0]) {
        int idok = 0;
        char copy[2048];
        copy_str(copy, sizeof(copy), q->ids);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (streqi(tok, c->id)) { idok = 1; break; }
        }
        if (!idok) return 0;
    }
    if (q->exclude_ids[0]) {
        char copy[2048];
        copy_str(copy, sizeof(copy), q->exclude_ids);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (streqi(tok, c->id)) return 0;
        }
    }
    if (q->has_search && q->search[0]) {
        if (!contains_i(c->name, q->search) && !contains_i(c->overview, q->search)) return 0;
    }
    return 1;
}

static void respond_items_by_ids(Req *r, const ItemQuery *q) {
    int person_allowed = 1;
    int boxset_allowed = 1;
    if (q->include_types[0]) {
        person_allowed = item_query_has_type(q, "Person");
        boxset_allowed = item_query_has_type(q, "BoxSet");
    }
    if (item_query_excludes_type(q, "Person")) person_allowed = 0;
    if (item_query_excludes_type(q, "BoxSet")) boxset_allowed = 0;
    int limit = q->has_limit && q->limit > 0 ? q->limit : 500;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    int emitted = 0;
    EnterCriticalSection(&g_lock);
    char copy[2048];
    copy_str(copy, sizeof(copy), q->ids);
    char *save = NULL;
    for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
        if (emitted >= limit) break;
        while (*tok == ' ') tok++;
        if (!tok[0] || strlen(tok) != 32) continue;
        Item it;
        int added = 0;
        if (copy_item_locked(tok, &it)) {
            if (type_allowed(q, it.type) && item_passes_filters_locked(&it, q)) {
                if (emitted) sb_ch(&b, ',');
                item_dto_json(&b, &it, 0);
                added = 1;
            }
        } else if (boxset_allowed) {
            Collection *c = collection_find_locked(tok);
            if (c && collection_passes_filters_locked(c, q)) {
                if (emitted) sb_ch(&b, ',');
                collection_dto_json(&b, c);
                added = 1;
            }
        }
        if (!added && person_allowed) {
            char pname[128] = "", prole[128] = "", ptype[32] = "", pimg[8] = "";
            if (meta_person_find_locked(tok, pname, sizeof(pname), prole, sizeof(prole), ptype, sizeof(ptype), pimg, sizeof(pimg))) {
                if (emitted) sb_ch(&b, ',');
                sb_ch(&b, '{');
                sb_kv_str(&b, "Name", pname, 0);
                sb_kv_str(&b, "Id", tok, 1);
                sb_kv_str(&b, "Type", "Person", 1);
                sb_kv_bool(&b, "IsFolder", 0, 1);
                if (prole[0]) sb_kv_str(&b, "Overview", prole, 1);
                else if (ptype[0]) sb_kv_str(&b, "Overview", ptype, 1);
                if (streqi(pimg, "1")) {
                    char tag[32];
                    snprintf(tag, sizeof(tag), "p%.16s", tok);
                    sb_add(&b, ",\"ImageTags\":{\"Primary\":");
                    sb_jstr(&b, tag);
                    sb_ch(&b, '}');
                    sb_kv_str(&b, "PrimaryImageTag", tag, 1);
                }
                sb_add(&b, ",\"BackdropImageTags\":[]}");
                added = 1;
            }
        }
        if (added) emitted++;
    }
    LeaveCriticalSection(&g_lock);
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", emitted, 0);
    sb_add(&b, ",\"StartIndex\":0}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static int item_query_type_token_matches(const char *tok, const char *type_name) {
    if (streqi(tok, type_name)) return 1;
    if (streqi(tok, "Video") && (streqi(type_name, "Movie") || streqi(type_name, "Episode"))) return 1;
    if (streqi(tok, "Folder") && (streqi(type_name, "Series") || streqi(type_name, "Season"))) return 1;
    return 0;
}

static int item_query_has_type(const ItemQuery *q, const char *type_name) {
    if (!q->include_types[0]) return 0;
    char copy[256];
    copy_str(copy, sizeof(copy), q->include_types);
    char *save = NULL;
    for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
        while (*tok == ' ') tok++;
        if (item_query_type_token_matches(tok, type_name)) return 1;
    }
    return 0;
}

static int item_query_excludes_type(const ItemQuery *q, const char *type_name) {
    if (!q->exclude_types[0]) return 0;
    char copy[256];
    copy_str(copy, sizeof(copy), q->exclude_types);
    char *save = NULL;
    for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
        while (*tok == ' ') tok++;
        if (item_query_type_token_matches(tok, type_name)) return 1;
    }
    return 0;
}

static void respond_collections_query(Req *r, const ItemQuery *q) {
    SB b;
    sb_init(&b);
    if (item_query_excludes_type(q, "BoxSet")) {
        sb_add(&b, "{\"Items\":[],\"TotalRecordCount\":0,\"StartIndex\":0}");
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    int start = q->start > 0 ? q->start : 0;
    int lim = q->has_limit && q->limit > 0 ? q->limit : 0;
    int matched[256];
    int mcount = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_collection_count && mcount < 256; i++) {
        Collection *c = &g_collections[i];
        if (!collection_passes_filters_locked(c, q)) continue;
        matched[mcount++] = i;
    }
    int total = mcount;
    if (start > mcount) start = mcount;
    int take = mcount - start;
    if (lim > 0 && take > lim) take = lim;
    sb_add(&b, "{\"Items\":[");
    for (int k = 0; k < take; k++) {
        if (k) sb_ch(&b, ',');
        collection_dto_json(&b, &g_collections[matched[start + k]]);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", total, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_collection_children(Req *r, const ItemQuery *q, const char *coll_id) {
    int start = q->start > 0 ? q->start : 0;
    int lim = q->has_limit && q->limit > 0 ? q->limit : 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    Collection *c = collection_find_locked(coll_id);
    if (!c) {
        LeaveCriticalSection(&g_lock);
        sb_free(&b);
        respond_json_err(r->sock, 404, "Collection not found");
        return;
    }
    const Item **list = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 16));
    int n = 0;
    if (list) {
        char copy[4096];
        copy_str(copy, sizeof(copy), c->items);
        char *save = NULL;
        for (char *tok = strtok_s(copy, "|", &save); tok; tok = strtok_s(NULL, "|", &save)) {
            if (strlen(tok) != 32) continue;
            if (q->ids[0]) {
                int idok = 0;
                char idcopy[2048];
                copy_str(idcopy, sizeof(idcopy), q->ids);
                char *isave = NULL;
                for (char *itok = strtok_s(idcopy, ",", &isave); itok; itok = strtok_s(NULL, ",", &isave)) {
                    while (*itok == ' ') itok++;
                    if (streqi(itok, tok)) { idok = 1; break; }
                }
                if (!idok) continue;
            }
            for (int i = 0; i < g_item_count; i++) {
                if (streqi(g_items[i].id, tok)) {
                    if (!type_allowed(q, g_items[i].type)) break;
                    if (!item_passes_filters_locked(&g_items[i], q)) break;
                    if (q->has_search && q->search[0]
                        && !contains_i(g_items[i].name, q->search)
                        && !contains_i(g_items[i].meta_title, q->search)
                        && !contains_i(g_items[i].series_name, q->search)
                        && !contains_i(g_items[i].overview, q->search)
                        && !contains_i(g_items[i].meta_overview, q->search)) break;
                    int dup = 0;
                    for (int k = 0; k < n; k++) if (list[k] == &g_items[i]) { dup = 1; break; }
                    if (!dup) list[n++] = &g_items[i];
                    break;
                }
            }
        }
    }
    int total = n;
    if (start > n) start = n;
    int take = n - start;
    if (lim > 0 && take > lim) take = lim;
    sb_add(&b, "{\"Items\":[");
    if (list) {
        for (int i = 0; i < take; i++) {
            if (i) sb_ch(&b, ',');
            item_dto_json(&b, list[start + i], 0);
        }
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", total, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    if (list) free(list);
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void item_state_locked(const char *id, int64_t *pos_out, int *played_out, int *fav_out) {
    int64_t pos = 0;
    int played = 0, fav = 0;
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, id) == 0) {
            pos = g_states[i].position_ticks;
            played = g_states[i].played;
            fav = g_states[i].favorite;
            break;
        }
    }
    if (pos_out) *pos_out = pos;
    if (played_out) *played_out = played;
    if (fav_out) *fav_out = fav;
}

static int item_genre_matches(const Item *it, const char *want) {
    if (!want || !want[0]) return 1;
    const char *p = it->meta_genres;
    while (p && *p) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        char g[160];
        if (len >= sizeof(g)) len = sizeof(g) - 1;
        memcpy(g, p, len);
        g[len] = 0;
        char *e = g;
        while (*e == ' ') e++;
        char *end = g + strlen(g);
        while (end > e && end[-1] == ' ') end--;
        *end = 0;
        if (streqi(e, want)) return 1;
        if (!bar) break;
        p = bar + 1;
    }
    return 0;
}

static int item_passes_filters_locked(const Item *it, const ItemQuery *q) {
    int64_t pos = 0;
    int played = 0, fav = 0;
    item_state_locked(it->id, &pos, &played, &fav);
    if (q->has_is_played && (played ? 1 : 0) != (q->is_played ? 1 : 0)) return 0;
    if (q->has_is_favorite && (fav ? 1 : 0) != (q->is_favorite ? 1 : 0)) return 0;
    if (q->filters[0]) {
        char copy[512];
        copy_str(copy, sizeof(copy), q->filters);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (streqi(tok, "IsUnplayed") && played) return 0;
            if (streqi(tok, "IsPlayed") && !played) return 0;
            if (streqi(tok, "IsFavorite") && !fav) return 0;
            if (streqi(tok, "IsFavoriteOrLikes") && !fav) return 0;
            if (streqi(tok, "IsResumable") && !(pos > 0 && !played)) return 0;
            if (streqi(tok, "IsFolder") && !(it->type == 1 || it->type == 2)) return 0;
            if (streqi(tok, "IsNotFolder") && (it->type == 1 || it->type == 2)) return 0;
        }
    }
    if (q->genres[0]) {
        char copy[512];
        copy_str(copy, sizeof(copy), q->genres);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            while (*tok == ' ') tok++;
            if (!tok[0]) continue;
            if (!item_genre_matches(it, tok)) return 0;
        }
    }
    if (q->media_types[0]) {
        if (!contains_i(q->media_types, "Video")) return 0;
        if (!(it->type == 0 || it->type == 3)) return 0;
    }
    if (q->years[0]) {
        int disp_year = it->meta_year > 0 ? it->meta_year : it->year;
        int ok = 0;
        char copy[256];
        copy_str(copy, sizeof(copy), q->years);
        char *save = NULL;
        for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
            if (atoi(tok) == disp_year) { ok = 1; break; }
        }
        if (!ok) return 0;
    }
    if (q->name_starts[0]) {
        size_t n = strlen(q->name_starts);
        if (strlen(it->sort_name) < n || _strnicmp(it->sort_name, q->name_starts, n) != 0) return 0;
    }
    if (q->name_less[0]) {
        if (_stricmp(it->sort_name, q->name_less) >= 0) return 0;
    }
    return 1;
}

static int collect_items_locked(const ItemQuery *q, const Item **sorted, int *count_out) {
    const Item **list = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 1));
    if (!list) { *count_out = 0; return 0; }
    int n = 0;
    for (int i = 0; i < g_item_count; i++) {
        const Item *it = &g_items[i];
        if (!type_allowed(q, it->type)) continue;
        if (!item_matches_parent(it, q)) continue;
        if (q->ids[0]) {
            int match = 0;
            char copy[2048];
            copy_str(copy, sizeof(copy), q->ids);
            char *save = NULL;
            for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                if (streqi(tok, it->id)) { match = 1; break; }
            }
            if (!match) continue;
        }
        if (q->exclude_ids[0]) {
            int excluded = 0;
            char copy[2048];
            copy_str(copy, sizeof(copy), q->exclude_ids);
            char *save = NULL;
            for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                if (streqi(tok, it->id)) { excluded = 1; break; }
            }
            if (excluded) continue;
        }
        if (q->person_ids[0]) {
            int match = 0;
            char copy[1024];
            copy_str(copy, sizeof(copy), q->person_ids);
            char *save = NULL;
            for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                if (person_list_has(it->meta_people, tok)) { match = 1; break; }
            }
            if (!match) continue;
        }
        if (q->has_search && q->search[0]) {
            if (!contains_i(it->name, q->search) &&
                !contains_i(it->meta_title, q->search) &&
                !contains_i(it->series_name, q->search) &&
                !contains_i(it->overview, q->search) &&
                !contains_i(it->meta_overview, q->search) &&
                !contains_i(it->meta_genres, q->search) &&
                !person_list_has(it->meta_people, q->search)) {
                int person_match = 0;
                const char *pp = it->meta_people;
                while (pp && *pp && !person_match) {
                    const char *end = strchr(pp, '^');
                    size_t elen = end ? (size_t)(end - pp) : strlen(pp);
                    char entry[1024];
                    if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
                    memcpy(entry, pp, elen);
                    entry[elen] = 0;
                    char *f[5] = {0};
                    int nf = parse_person_entry(entry, f);
                    if (nf >= 4 && (contains_i(f[1], q->search) || contains_i(f[2], q->search))) {
                        person_match = 1;
                    }
                    if (!end) break;
                    pp = end + 1;
                }
                if (!person_match) continue;
            }
        }
        if (!item_passes_filters_locked(it, q)) continue;
        list[n++] = it;
    }
    SortWrap *wraps = (SortWrap *)malloc(sizeof(SortWrap) * (size_t)(n + 1));
    if (!wraps) { free(list); *count_out = 0; return 0; }
    sort_desc = starts_withi(q->sort_order, "desc") || contains_i(q->sort_order, "desc");
    sort_mode = 0;
    if (q->sort_by[0]) {
        if (contains_i(q->sort_by, "DateCreated") || contains_i(q->sort_by, "DatePlayed")) sort_mode = 1;
        else if (contains_i(q->sort_by, "ProductionYear")) sort_mode = 2;
        else if (contains_i(q->sort_by, "Random")) sort_mode = 3;
    } else sort_mode = 0;
    for (int i = 0; i < n; i++) { wraps[i].it = list[i]; wraps[i].key_i = 0; wraps[i].key_s = list[i]->sort_name; }
    qsort(wraps, (size_t)n, sizeof(SortWrap), wrap_cmp);
    for (int i = 0; i < n; i++) list[i] = wraps[i].it;
    free(wraps);
    int start = q->start > 0 ? q->start : 0;
    int limit = n;
    if (q->has_limit && q->limit > 0) limit = q->limit;
    if (start > n) start = n;
    int avail = n - start;
    int take = avail;
    if (q->has_limit && q->limit > 0 && limit < take) take = limit;
    for (int i = 0; i < take; i++) sorted[i] = list[start + i];
    *count_out = take;
    int total = n;
    free(list);
    return total;
}

static void respond_items_query(Req *r, const ItemQuery *q, int latest_mode, int resume_mode) {
    if (item_query_has_type(q, "BoxSet") || (q->has_parent && streqi(q->parent, LIB_COLLECTIONS_ID))) {
        respond_collections_query(r, q);
        return;
    }
    if (q->has_parent && q->parent[0] && !streqi(q->parent, LIB_MOVIES_ID) && !streqi(q->parent, LIB_TV_ID)) {
        int is_coll = 0;
        EnterCriticalSection(&g_lock);
        is_coll = collection_find_locked(q->parent) != NULL;
        LeaveCriticalSection(&g_lock);
        if (is_coll) {
            respond_collection_children(r, q, q->parent);
            return;
        }
    }
    if (!latest_mode && !resume_mode && q->ids[0] && !q->has_search && !q->has_parent && !q->person_ids[0]) {
        respond_items_by_ids(r, q);
        return;
    }
    /* gather under lock into a response buffer */
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    const Item **sorted = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 64));
    int count = 0;
    int total = 0;
    if (!sorted) { LeaveCriticalSection(&g_lock); respond_json_err(r->sock, 500, "out of memory"); sb_free(&b); return; }
    if (resume_mode) {
        const Item **all = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 1));
        int n = 0;
        if (all) {
            for (int i = 0; i < g_item_count; i++) {
                const Item *it = &g_items[i];
                if (it->type != 0 && it->type != 3) continue;
                if (!type_allowed(q, it->type)) continue;
                if (!item_passes_filters_locked(it, q)) continue;
                int64_t pos = 0, played = 0, lastp = 0;
                for (int k = 0; k < g_state_count; k++) {
                    if (strcmp(g_states[k].item_id, it->id) == 0) {
                        pos = g_states[k].position_ticks; played = g_states[k].played;
                        lastp = g_states[k].last_played; break;
                    }
                }
                if (pos > 0 && !played) all[n++] = it;
                (void)lastp;
            }
            SortWrap *wraps = (SortWrap *)malloc(sizeof(SortWrap) * (size_t)(n + 1));
            if (wraps) {
                sort_desc = 1; sort_mode = 4;
                for (int i = 0; i < n; i++) {
                    wraps[i].it = all[i];
                    wraps[i].key_i = 0;
                    wraps[i].key_s = all[i]->sort_name;
                    for (int k = 0; k < g_state_count; k++) {
                        if (strcmp(g_states[k].item_id, all[i]->id) == 0) { wraps[i].key_i = g_states[k].last_played; break; }
                    }
                }
                qsort(wraps, (size_t)n, sizeof(SortWrap), wrap_cmp);
                for (int i = 0; i < n; i++) all[i] = wraps[i].it;
                free(wraps);
            }
            int start = q->start > 0 ? q->start : 0;
            if (start > n) start = n;
            int take = n - start;
            if (q->has_limit && q->limit > 0 && take > q->limit) take = q->limit;
            for (int i = 0; i < take; i++) sorted[i] = all[start + i];
            total = n;
            count = take;
            free(all);
        }
    } else if (latest_mode) {
        const Item **all = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 1));
        int n = 0;
        if (all) {
            for (int i = 0; i < g_item_count; i++) {
                const Item *it = &g_items[i];
                if (!type_allowed(q, it->type)) continue;
                if (!item_matches_parent(it, q)) continue;
                if (it->type != 0 && it->type != 1 && it->type != 3) continue;
                if (!item_passes_filters_locked(it, q)) continue;
                all[n++] = it;
            }
            SortWrap *wraps = (SortWrap *)malloc(sizeof(SortWrap) * (size_t)(n + 1));
            if (wraps) {
                sort_desc = 1; sort_mode = 1;
                for (int i = 0; i < n; i++) { wraps[i].it = all[i]; wraps[i].key_i = 0; wraps[i].key_s = all[i]->sort_name; }
                qsort(wraps, (size_t)n, sizeof(SortWrap), wrap_cmp);
                for (int i = 0; i < n; i++) all[i] = wraps[i].it;
                free(wraps);
            }
            int lim = q->has_limit && q->limit > 0 ? q->limit : 24;
            for (int i = 0; i < n && i < lim; i++) sorted[i] = all[i];
            count = n < lim ? n : lim;
            total = count;
            free(all);
        }
    } else {
        total = collect_items_locked(q, sorted, &count);
    }
    if (latest_mode) {
        sb_ch(&b, '[');
        for (int i = 0; i < count; i++) {
            if (i) sb_ch(&b, ',');
            item_dto_json(&b, sorted[i], 0);
        }
        sb_ch(&b, ']');
    } else {
        sb_add(&b, "{\"Items\":[");
        for (int i = 0; i < count; i++) {
            if (i) sb_ch(&b, ',');
            item_dto_json(&b, sorted[i], 0);
        }
        sb_add(&b, "],");
        sb_kv_ll(&b, "TotalRecordCount", total, 0);
        sb_ch(&b, ',');
        sb_kv_ll(&b, "StartIndex", q->start, 0);
        sb_ch(&b, '}');
    }
    free(sorted);
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

/* ---------------- Tailscale helper / exported process helpers ---------------- */

static int tailscale_exe_path(wchar_t *out, size_t cap) {
    const wchar_t *candidates[] = {
        L"C:\\Program Files\\Tailscale\\tailscale.exe",
        L"C:\\Program Files (x86)\\Tailscale\\tailscale.exe",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        if (GetFileAttributesW(candidates[i]) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy(out, candidates[i], cap - 1);
            out[cap - 1] = 0;
            return 1;
        }
    }
    wchar_t found[MAX_PATH];
    if (SearchPathW(NULL, L"tailscale.exe", NULL, MAX_PATH, found, NULL) > 0) {
        wcsncpy(out, found, cap - 1);
        out[cap - 1] = 0;
        return 1;
    }
    return 0;
}

__declspec(dllexport) int32_t torlink_tailscale_refresh(void) {
    char local[1024];
    get_local_app_data(local, sizeof(local));
    char data_dir[1200];
    snprintf(data_dir, sizeof(data_dir), "%s\\torlink\\data", local);
    wchar_t *wdir = NULL;
    if (utf8_to_wide_alloc(data_dir, &wdir)) {
        CreateDirectoryW(wdir, NULL);
        free(wdir);
    }
    char out_path[1400];
    snprintf(out_path, sizeof(out_path), "%s\\tailscale-status.json", data_dir);
    wchar_t exe[1024];
    if (!tailscale_exe_path(exe, 1024)) {
        const char *none = "{\"BackendState\":\"NotInstalled\"}";
        write_file_atomic_utf8(out_path, none, strlen(none));
        return 1;
    }
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    wchar_t cmdline[1400];
    swprintf(cmdline, 1400, L"\"%ls\" status --json", exe);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = NULL;
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        const char *none = "{\"BackendState\":\"NotInstalled\"}";
        write_file_atomic_utf8(out_path, none, strlen(none));
        return 1;
    }
    CloseHandle(wr);
    char buf[65536];
    size_t len = 0;
    DWORD start = GetTickCount();
    int timed_out = 0;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD n = 0;
            if (avail > sizeof(buf) - 1 - len) avail = (DWORD)(sizeof(buf) - 1 - len);
            if (avail > 0 && ReadFile(rd, buf + len, avail, &n, NULL) && n > 0) len += n;
            if (len >= sizeof(buf) - 1) break;
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 20);
            if (wait == WAIT_OBJECT_0) {
                while (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                    DWORD n = 0;
                    if (avail > sizeof(buf) - 1 - len) avail = (DWORD)(sizeof(buf) - 1 - len);
                    if (avail == 0 || !ReadFile(rd, buf + len, avail, &n, NULL) || n == 0) break;
                    len += n;
                }
                break;
            }
        }
        if (GetTickCount() - start > 1500) { timed_out = 1; break; }
    }
    if (timed_out) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 200);
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
    buf[len] = 0;
    if (len == 0) {
        const char *err = timed_out ? "{\"BackendState\":\"Timeout\"}" : "{\"BackendState\":\"NotRunning\"}";
        write_file_atomic_utf8(out_path, err, strlen(err));
    } else {
        write_file_atomic_utf8(out_path, buf, len);
    }
    return 1;
}

__declspec(dllexport) int32_t torlink_serve_autostart_enabled(void) {
    wchar_t cmd[4096];
    DWORD size = (DWORD)sizeof(cmd);
    DWORD type = 0;
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                           L"Torlink Stream Server", RRF_RT_REG_SZ, &type, cmd, &size);
    return (rc == ERROR_SUCCESS && cmd[0] != L'\0') ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_set_serve_autostart(int32_t on) {
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) return 0;
    LONG rc = ERROR_SUCCESS;
    if (on != 0) {
        wchar_t exe[4096];
        DWORD n = GetModuleFileNameW(NULL, exe, 4096);
        if (n == 0 || n >= 4096) { RegCloseKey(key); return 0; }
        wchar_t cmd[4200];
        int m = swprintf(cmd, 4200, L"\"%ls\" --serve", exe);
        if (m <= 0 || m >= 4200) { RegCloseKey(key); return 0; }
        rc = RegSetValueExW(key, L"Torlink Stream Server", 0, REG_SZ, (const BYTE *)cmd,
                            (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(key, L"Torlink Stream Server");
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_serve_stop_pid(uint64_t pid) {
    if (pid == 0 || pid > 0xFFFFFFFFULL) return 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return 0;
    wchar_t path[4096];
    DWORD sz = 4096;
    if (!QueryFullProcessImageNameW(h, 0, path, &sz)) { CloseHandle(h); return 0; }
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (_wcsnicmp(base, L"torlink.exe", 11) != 0) { CloseHandle(h); return 0; }
    BOOL ok = TerminateProcess(h, 0);
    if (ok) WaitForSingleObject(h, 2000);
    CloseHandle(h);
    return ok ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_watch_history_append(const uint8_t *data, size_t len) {
    if (!data || len == 0) return 1;
    if (!g_history_path[0]) {
        init_paths();
        ensure_dir_for_data();
    }
    HANDLE h = CreateFileA(g_history_path, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    SetFilePointer(h, 0, NULL, FILE_END);
    DWORD wr = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wr, NULL);
    CloseHandle(h);
    if (ok && wr == (DWORD)len) {
        peer_wake_event();
        return 1;
    }
    return 0;
}

__declspec(dllexport) int32_t torlink_search_history_append(const uint8_t *data, size_t len) {
    if (!data || len == 0) return 1;
    if (!g_search_history_path[0]) {
        init_paths();
        ensure_dir_for_data();
    }
    HANDLE h = CreateFileA(g_search_history_path, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    SetFilePointer(h, 0, NULL, FILE_END);
    DWORD wr = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wr, NULL);
    CloseHandle(h);
    if (ok && wr == (DWORD)len) {
        peer_wake_event();
        return 1;
    }
    return 0;
}

__declspec(dllexport) int32_t torlink_launch_serve(void) {
    wchar_t exe[4096];
    DWORD n = GetModuleFileNameW(NULL, exe, 4096);
    if (n == 0 || n >= 4096) return 0;
    wchar_t cmd[4200];
    int m = swprintf(cmd, 4200, L"\"%ls\" --serve", exe);
    if (m <= 0 || m >= 4200) return 0;
    wchar_t cwd[4096];
    wcscpy(cwd, exe);
    wchar_t *slash = wcsrchr(cwd, L'\\');
    if (slash) *slash = 0; else cwd[0] = 0;
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL,
                        cwd[0] ? cwd : NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

__declspec(dllexport) uint64_t torlink_random_u64(void) {
    uint64_t v = 0;
    if (!random_bytes((unsigned char *)&v, (int)sizeof(v))) {
        v = (uint64_t)GetTickCount64() ^ ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)(uintptr_t)&v;
    }
    return v;
}

/* ---------------- generated poster artwork (PNG via GDI + stored deflate) ---------------- */

static unsigned long g_crc_table[256];
static int g_crc_ready = 0;
static void crc_init(void) {
    if (g_crc_ready) return;
    for (unsigned long i = 0; i < 256; i++) {
        unsigned long c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        g_crc_table[i] = c;
    }
    g_crc_ready = 1;
}
static unsigned long crc32_update(unsigned long crc, const unsigned char *data, size_t len) {
    crc_init();
    for (size_t i = 0; i < len; i++) crc = g_crc_table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}
static unsigned long adler32_calc(const unsigned char *data, size_t len) {
    unsigned long a = 1, b = 0;
    for (size_t i = 0; i < len; i++) {
        a = (a + data[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}
static void png_be32(unsigned char *p, unsigned long v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}
static void png_chunk(SB *out, const char *type, const unsigned char *data, size_t len) {
    unsigned char lenb[4];
    png_be32(lenb, (unsigned long)len);
    sb_addn(out, (const char *)lenb, 4);
    size_t type_at = out->n;
    sb_addn(out, type, 4);
    if (len && data) sb_addn(out, (const char *)data, len);
    unsigned long crc = crc32_update(0xFFFFFFFFUL, (const unsigned char *)out->p + type_at, 4 + len) ^ 0xFFFFFFFFUL;
    unsigned char crcb[4];
    png_be32(crcb, crc);
    sb_addn(out, (const char *)crcb, 4);
}

static int encode_png_rgb(SB *out, int w, int h, const unsigned char *rgb) {
    if (w <= 0 || h <= 0) return 0;
    size_t stride = (size_t)w * 3;
    size_t raw_len = (size_t)h * (1 + stride);
    unsigned char *raw = (unsigned char *)malloc(raw_len);
    if (!raw) return 0;
    for (int y = 0; y < h; y++) {
        unsigned char *row = raw + (size_t)y * (1 + stride);
        row[0] = 0;
        memcpy(row + 1, rgb + (size_t)y * stride, stride);
    }
    SB z;
    sb_init(&z);
    sb_ch(&z, 0x78);
    sb_ch(&z, 0x01);
    size_t off = 0;
    while (off < raw_len) {
        size_t take = raw_len - off;
        if (take > 65535) take = 65535;
        int final = (off + take >= raw_len) ? 1 : 0;
        sb_ch(&z, (char)(final ? 1 : 0));
        unsigned short len = (unsigned short)take;
        unsigned short nlen = (unsigned short)~len;
        char hdr[4];
        hdr[0] = (char)(len & 0xff);
        hdr[1] = (char)((len >> 8) & 0xff);
        hdr[2] = (char)(nlen & 0xff);
        hdr[3] = (char)((nlen >> 8) & 0xff);
        sb_addn(&z, hdr, 4);
        sb_addn(&z, (const char *)raw + off, take);
        off += take;
    }
    unsigned long adl = adler32_calc(raw, raw_len);
    free(raw);
    unsigned char adlb[4];
    png_be32(adlb, adl);
    sb_addn(&z, (const char *)adlb, 4);

    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    sb_addn(out, (const char *)sig, 8);
    unsigned char ihdr[13];
    png_be32(ihdr, (unsigned long)w);
    png_be32(ihdr + 4, (unsigned long)h);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    png_chunk(out, "IHDR", ihdr, 13);
    png_chunk(out, "IDAT", (const unsigned char *)z.p, z.n);
    png_chunk(out, "IEND", NULL, 0);
    sb_free(&z);
    return 1;
}

__declspec(dllexport) int32_t torlink_qr_png(const uint8_t *text, size_t text_len,
                                               const uint8_t *path, size_t path_len) {
    if (!text || text_len == 0 || text_len > 2000 || !path || path_len == 0) return 0;
    char *txt = (char *)malloc(text_len + 1);
    if (!txt) return 0;
    memcpy(txt, text, text_len);
    txt[text_len] = 0;
    size_t qcap = (size_t)qrcodegen_BUFFER_LEN_MAX;
    uint8_t *temp = (uint8_t *)malloc(qcap);
    uint8_t *qr = (uint8_t *)malloc(qcap);
    int ok = 0;
    if (temp && qr) {
        ok = qrcodegen_encodeText(txt, temp, qr, qrcodegen_Ecc_MEDIUM,
                                  qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                                  qrcodegen_Mask_AUTO, true) ? 1 : 0;
        if (ok) {
            int n = qrcodegen_getSize(qr);
            int border = 4;
            int scale = 5;
            int img_n = (n + border * 2) * scale;
            unsigned char *rgb = (unsigned char *)malloc((size_t)img_n * img_n * 3);
            if (rgb) {
                for (int y = 0; y < img_n; y++) {
                    for (int x = 0; x < img_n; x++) {
                        int mx = x / scale - border;
                        int my = y / scale - border;
                        int black = 0;
                        if (mx >= 0 && my >= 0 && mx < n && my < n && qrcodegen_getModule(qr, mx, my)) black = 1;
                        unsigned char v = black ? 0 : 255;
                        unsigned char *o = rgb + ((size_t)y * img_n + x) * 3;
                        o[0] = v; o[1] = v; o[2] = v;
                    }
                }
                SB png;
                sb_init(&png);
                if (encode_png_rgb(&png, img_n, img_n, rgb)) {
                    wchar_t wbuf[1400];
                    int wn = MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)path_len, wbuf, 1399);
                    if (wn > 0) {
                        wbuf[wn] = 0;
                        HANDLE h = CreateFileW(wbuf, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                               FILE_ATTRIBUTE_NORMAL, NULL);
                        if (h != INVALID_HANDLE_VALUE) {
                            DWORD written = 0;
                            if (WriteFile(h, png.p, (DWORD)png.n, &written, NULL) && written == png.n) ok = 2;
                            CloseHandle(h);
                        }
                    }
                }
                sb_free(&png);
                free(rgb);
            }
            if (ok == 1) ok = 0;
        }
    }
    free(temp);
    free(qr);
    free(txt);
    return ok == 2 ? 1 : 0;
}

static int render_poster_png(const char *title, const char *subtitle, const char *tag, SB *out) {
    (void)tag;
    int w = 300, h = 450;
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(NULL, screen);
        return 0;
    }
    HGDIOBJ oldbmp = SelectObject(mem, bmp);
    uint64_t hsh = fnv1a(title ? title : "", 1469598103934665603ULL);
    int tr = 45 + (int)((hsh >> 0) & 0x5f);
    int tg = 24 + (int)((hsh >> 9) & 0x37);
    int tb = 72 + (int)((hsh >> 17) & 0x63);
    unsigned char *px = (unsigned char *)bits;
    for (int y = 0; y < h; y++) {
        float t = (float)y / (float)(h - 1);
        int r = (int)(tr * (1.0f - t) + 11 * t);
        int g = (int)(tg * (1.0f - t) + 9 * t);
        int b = (int)(tb * (1.0f - t) + 20 * t);
        if (r > 255) r = 255;
        if (g > 255) g = 255;
        if (b > 255) b = 255;
        for (int x = 0; x < w; x++) {
            unsigned char *p = px + ((size_t)y * w + x) * 4;
            p[0] = (unsigned char)b;
            p[1] = (unsigned char)g;
            p[2] = (unsigned char)r;
            p[3] = 255;
        }
    }
    SetBkMode(mem, TRANSPARENT);
    wchar_t wtitle[512], wsub[512];
    MultiByteToWideChar(CP_UTF8, 0, title ? title : "Untitled", -1, wtitle, 512);
    MultiByteToWideChar(CP_UTF8, 0, subtitle ? subtitle : "", -1, wsub, 512);

    HFONT smallf = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldfont = SelectObject(mem, smallf);
    SetTextColor(mem, RGB(205, 193, 245));
    RECT rcTop = {22, 22, w - 22, 48};
    DrawTextW(mem, L"TORLINK", -1, &rcTop, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

    int tlen = (int)wcslen(wtitle);
    int fsize = tlen <= 14 ? 34 : (tlen <= 26 ? 28 : 22);
    HFONT titlef = CreateFontW(-fsize, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    SelectObject(mem, titlef);
    SetTextColor(mem, RGB(244, 241, 255));
    RECT calc = {0, 0, w - 44, 0};
    DrawTextW(mem, wtitle, -1, &calc, DT_CALCRECT | DT_WORDBREAK | DT_CENTER | DT_NOPREFIX);
    int th = calc.bottom - calc.top;
    int ty = (h - th) / 2 - 18;
    if (ty < 70) ty = 70;
    if (ty + th > h - 80) ty = h - 80 - th;
    if (ty < 60) ty = 60;
    RECT rcTitle = {22, ty, w - 22, ty + th + 8};
    DrawTextW(mem, wtitle, -1, &rcTitle, DT_WORDBREAK | DT_CENTER | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem, smallf);
    SetTextColor(mem, RGB(186, 176, 212));
    RECT rcSub = {22, h - 64, w - 22, h - 28};
    DrawTextW(mem, wsub, -1, &rcSub, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_END_ELLIPSIS);

    SelectObject(mem, oldfont);
    DeleteObject(titlef);
    DeleteObject(smallf);
    GdiFlush();

    unsigned char *rgb = (unsigned char *)malloc((size_t)w * h * 3);
    int ok = 0;
    if (rgb) {
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                unsigned char *p = px + ((size_t)y * w + x) * 4;
                unsigned char *o = rgb + ((size_t)y * w + x) * 3;
                o[0] = p[2]; o[1] = p[1]; o[2] = p[0];
            }
        }
        ok = encode_png_rgb(out, w, h, rgb);
        free(rgb);
    }
    SelectObject(mem, oldbmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
    return ok;
}

static void respond_item_image(Req *r, const char *item_id, const char *image_type) {
    char title[256] = "", subtitle[256] = "", tag[32] = "";
    char pname[128] = "", prole[128] = "", ptype[32] = "", pimg[8] = "";
    Item it;
    int has;
    int want_backdrop = image_type && starts_withi(image_type, "Backdrop");
    int is_collection = 0;
    char coll_name[256] = "";
    EnterCriticalSection(&g_lock);
    has = copy_item_locked(item_id, &it);
    int is_person = 0;
    if (!has) {
        Collection *cc = collection_find_locked(item_id);
        if (cc) {
            copy_str(coll_name, sizeof(coll_name), cc->name);
            is_collection = 1;
            char ccopy[4096];
            copy_str(ccopy, sizeof(ccopy), cc->items);
            char *csave = NULL;
            for (char *tok = strtok_s(ccopy, "|", &csave); tok; tok = strtok_s(NULL, "|", &csave)) {
                if (strlen(tok) != 32) continue;
                for (int gi = 0; gi < g_item_count; gi++) {
                    if (streqi(g_items[gi].id, tok) && (g_items[gi].meta_poster[0] || g_items[gi].meta_backdrop[0])) {
                        it = g_items[gi];
                        has = 1;
                        break;
                    }
                }
                if (has) break;
            }
        }
    }
    if (!has && !is_collection) is_person = meta_person_find_locked(item_id, pname, sizeof(pname), prole, sizeof(prole), ptype, sizeof(ptype), pimg, sizeof(pimg));
    LeaveCriticalSection(&g_lock);
    if (!has && is_person) {
        if (streqi(pimg, "1")) {
            char imgpath[1200];
            snprintf(imgpath, sizeof(imgpath), "%s\\person_%s.jpg", g_art_dir, item_id);
            char *pb = NULL;
            size_t pblen = 0;
            if (read_file_utf8(imgpath, &pb, &pblen) && pb && pblen > 0) {
                int head_only = streqi(r->method, "HEAD");
                send_response_raw(r->sock, 200, "image/jpeg", NULL, pb, pblen, head_only, 0);
                free(pb);
                return;
            }
            if (pb) free(pb);
        }
        copy_str(title, sizeof(title), pname);
        copy_str(subtitle, sizeof(subtitle), prole[0] ? prole : (ptype[0] ? ptype : "Person"));
        copy_str(tag, sizeof(tag), "person");
        SB png;
        sb_init(&png);
        if (!render_poster_png(title, subtitle, tag, &png)) {
            sb_free(&png);
            send_response_raw(r->sock, 500, "text/plain", NULL, "image error", 11, 0, 0);
            return;
        }
        send_response_raw(r->sock, 200, "image/png", NULL, png.p ? png.p : "", png.n, 0, 0);
        sb_free(&png);
        return;
    }
    if (has) {
        const char *art = want_backdrop ? it.meta_backdrop : it.meta_poster;
        if (art[0]) {
            char *bytes = NULL;
            size_t blen = 0;
            if (read_file_utf8(art, &bytes, &blen) && bytes && blen > 0) {
                const char *ctype = "image/jpeg";
                const char *dot = strrchr(art, '.');
                if (dot && (streqi(dot, ".png"))) ctype = "image/png";
                int head_only = streqi(r->method, "HEAD");
                send_response_raw(r->sock, 200, ctype, NULL, bytes, blen, head_only, 0);
                free(bytes);
                return;
            }
            if (bytes) free(bytes);
        }
        if (want_backdrop) {
            /* fall through to generated poster only for libraries; items without backdrop return 404 */
            if (!streqi(item_id, LIB_MOVIES_ID) && !streqi(item_id, LIB_TV_ID)) {
                send_response_raw(r->sock, 404, "image/jpeg", NULL, "", 0, 0, 0);
                return;
            }
        }
        if (it.type == 0) {
            copy_str(title, sizeof(title), it.meta_title[0] ? it.meta_title : it.name);
            int yy = it.meta_year > 0 ? it.meta_year : it.year;
            if (yy > 0) snprintf(subtitle, sizeof(subtitle), "%d  ·  Movie", yy);
            else copy_str(subtitle, sizeof(subtitle), "Movie");
            copy_str(tag, sizeof(tag), "movie");
        } else if (it.type == 1) {
            copy_str(title, sizeof(title), it.meta_title[0] ? it.meta_title : it.name);
            snprintf(subtitle, sizeof(subtitle), "Series  ·  %d episodes", it.recursive_count);
            copy_str(tag, sizeof(tag), "series");
        } else if (it.type == 2) {
            copy_str(title, sizeof(title), it.series_name[0] ? it.series_name : it.name);
            copy_str(subtitle, sizeof(subtitle), it.name);
            copy_str(tag, sizeof(tag), "season");
        } else {
            copy_str(title, sizeof(title), it.series_name[0] ? it.series_name : it.name);
            snprintf(subtitle, sizeof(subtitle), "S%02dE%02d  ·  %s", it.season_num, it.ep_num, it.name);
            copy_str(tag, sizeof(tag), "episode");
        }
    } else if (streqi(item_id, LIB_MOVIES_ID)) {
        copy_str(title, sizeof(title), "Movies");
        copy_str(subtitle, sizeof(subtitle), "Torlink library");
        copy_str(tag, sizeof(tag), "library");
    } else if (streqi(item_id, LIB_TV_ID)) {
        copy_str(title, sizeof(title), "TV Shows");
        copy_str(subtitle, sizeof(subtitle), "Torlink library");
        copy_str(tag, sizeof(tag), "library");
    } else if (streqi(item_id, LIB_COLLECTIONS_ID)) {
        copy_str(title, sizeof(title), "Collections");
        copy_str(subtitle, sizeof(subtitle), "Curated by Torlink");
        copy_str(tag, sizeof(tag), "library");
    } else if (is_collection) {
        copy_str(title, sizeof(title), coll_name[0] ? coll_name : "Collection");
        copy_str(subtitle, sizeof(subtitle), "Collection");
        copy_str(tag, sizeof(tag), "collection");
    } else {
        send_response_raw(r->sock, 404, "image/jpeg", NULL, "", 0, 0, 0);
        return;
    }
    SB png;
    sb_init(&png);
    if (!render_poster_png(title, subtitle, tag, &png)) {
        sb_free(&png);
        send_response_raw(r->sock, 500, "text/plain", NULL, "image error", 11, 0, 0);
        return;
    }
    send_response_raw(r->sock, 200, "image/png", NULL, png.p ? png.p : "", png.n, 0, 0);
    sb_free(&png);
}

/* ---------------- vector / session routes (implemented below) ---------------- */
static void route_request(Req *r);
static void serve_file_response(Req *r, const Item *it);

static int item_is_playable(const Item *it) {
    return it && (it->type == 0 || it->type == 3);
}

static const char *content_type_for_container(const char *ext) {
    if (streqi(ext, "mp4") || streqi(ext, "m4v")) return "video/mp4";
    if (streqi(ext, "mkv")) return "video/x-matroska";
    if (streqi(ext, "webm")) return "video/webm";
    if (streqi(ext, "avi")) return "video/x-msvideo";
    if (streqi(ext, "mov")) return "video/quicktime";
    if (streqi(ext, "wmv")) return "video/x-ms-wmv";
    if (streqi(ext, "flv")) return "video/x-flv";
    if (streqi(ext, "ts") || streqi(ext, "m2ts") || streqi(ext, "mts")) return "video/mp2t";
    if (streqi(ext, "mpg") || streqi(ext, "mpeg")) return "video/mpeg";
    if (streqi(ext, "ogv")) return "video/ogg";
    if (streqi(ext, "3gp")) return "video/3gpp";
    return "application/octet-stream";
}

static void serve_file_response(Req *r, const Item *it) {
    if (!item_is_playable(it) || !it->path_utf8[0]) {
        respond_json_err(r->sock, 404, "No media file for this item");
        return;
    }
    char app_lib[1024];
    app_library_dir(app_lib, sizeof(app_lib));
    if (!path_is_under(it->path_utf8, app_lib)) {
        respond_json_err(r->sock, 403, "Media is outside the Torlink library");
        return;
    }
    wchar_t *wpath = NULL;
    if (!utf8_to_wide_alloc(it->path_utf8, &wpath)) {
        respond_json_err(r->sock, 404, "Media path unavailable");
        return;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        respond_json_err(r->sock, 404, "Media file not found");
        return;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
        CloseHandle(h);
        respond_json_err(r->sock, 500, "Could not stat media file");
        return;
    }
    int64_t size = (int64_t)sz.QuadPart;
    int64_t start = 0, end = size > 0 ? size - 1 : 0;
    int is_partial = 0;
    char range[256];
    if (req_header(r, "Range", range, sizeof(range)) && starts_withi(range, "bytes=")) {
        const char *p = range + 6;
        while (*p == ' ') p++;
        const char *dash = strchr(p, '-');
        if (dash) {
            int64_t a = 0, b = size - 1;
            int ok = 1;
            if (dash == p) {
                int64_t suffix = strtoll(dash + 1, NULL, 10);
                if (suffix <= 0) ok = 0;
                else {
                    a = size - suffix;
                    if (a < 0) a = 0;
                }
            } else {
                a = strtoll(p, NULL, 10);
                if (dash[1]) b = strtoll(dash + 1, NULL, 10);
                if (b >= size) b = size - 1;
                if (a < 0) a = 0;
                if (b < a || a >= size) ok = 0;
            }
            if (!ok) {
                char hdr[96];
                snprintf(hdr, sizeof(hdr), "Content-Range: bytes */%lld", (long long)size);
                send_response_raw(r->sock, 416, "text/plain", hdr, "", 0, 1, 0);
                CloseHandle(h);
                return;
            }
            start = a; end = b; is_partial = 1;
        }
    }
    int64_t len = end >= start ? (end - start + 1) : 0;
    int is_head = streqi(r->method, "HEAD");
    char headers[512];
    snprintf(headers, sizeof(headers), "Accept-Ranges: bytes\r\n");
    if (is_partial) {
        char h2[768];
        snprintf(h2, sizeof(h2), "%sContent-Range: bytes %lld-%lld/%lld\r\n", headers,
                 (long long)start, (long long)end, (long long)size);
        copy_str(headers, sizeof(headers), h2);
    }
    const char *ctype = content_type_for_container(it->container);
    int code = is_partial ? 206 : 200;
    char head[2048];
    int hn = snprintf(head, sizeof(head),
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lld\r\n"
                      "Connection: close\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n%s\r\n",
                      code, status_text(code), ctype, (long long)len, headers);
    if (!send_all(r->sock, head, (size_t)hn)) { CloseHandle(h); return; }
    if (is_head || len <= 0) { CloseHandle(h); return; }
    LARGE_INTEGER pos;
    pos.QuadPart = start;
    SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
    char *buf = (char *)malloc(65536);
    if (!buf) { CloseHandle(h); return; }
    int64_t remaining = len;
    while (remaining > 0) {
        DWORD want = (DWORD)(remaining > 65536 ? 65536 : remaining);
        DWORD got = 0;
        if (!ReadFile(h, buf, want, &got, NULL) || got == 0) break;
        if (!send_all(r->sock, buf, got)) break;
        remaining -= got;
    }
    free(buf);
    CloseHandle(h);
}

static void respond_user_item_data(Req *r, const char *item_id) {
    int64_t pos = 0, lastp = 0;
    int played = 0, fav = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_state_count; i++) {
        if (strcmp(g_states[i].item_id, item_id) == 0) {
            pos = g_states[i].position_ticks; played = g_states[i].played;
            fav = g_states[i].favorite; lastp = g_states[i].last_played;
            break;
        }
    }
    LeaveCriticalSection(&g_lock);
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"PlaybackPositionTicks\":");
    sb_ll(&b, (long long)pos);
    sb_add(&b, ",\"PlayCount\":");
    sb_ll(&b, played ? 1 : 0);
    sb_add(&b, ",\"IsPlayed\":");
    sb_add(&b, played ? "true" : "false");
    sb_add(&b, ",\"Played\":");
    sb_add(&b, played ? "true" : "false");
    sb_add(&b, ",\"IsFavorite\":");
    sb_add(&b, fav ? "true" : "false");
    sb_add(&b, ",\"Key\":");
    sb_jstr(&b, item_id);
    sb_add(&b, ",\"ItemId\":");
    sb_jstr(&b, item_id);
    if (lastp > 0) {
        char piso[40];
        iso_time((time_t)lastp, piso, sizeof(piso));
        sb_add(&b, ",\"LastPlayedDate\":");
        sb_jstr(&b, piso);
    }
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_item_detail(Req *r, const char *id) {
    Item it;
    EnterCriticalSection(&g_lock);
    int has = copy_item_locked(id, &it);
    LeaveCriticalSection(&g_lock);
    if (!has) {
        char pname[128] = "", prole[128] = "", ptype[32] = "", pimg[8] = "";
        int is_person;
        EnterCriticalSection(&g_lock);
        is_person = meta_person_find_locked(id, pname, sizeof(pname), prole, sizeof(prole), ptype, sizeof(ptype), pimg, sizeof(pimg));
        LeaveCriticalSection(&g_lock);
        if (!is_person) {
            int is_coll = 0;
            SB cb;
            sb_init(&cb);
            EnterCriticalSection(&g_lock);
            Collection *c = collection_find_locked(id);
            if (c) { collection_dto_json(&cb, c); is_coll = 1; }
            LeaveCriticalSection(&g_lock);
            if (is_coll) {
                respond_json(r->sock, 200, &cb);
                sb_free(&cb);
                return;
            }
            sb_free(&cb);
            respond_json_err(r->sock, 404, "Item not found");
            return;
        }
        SB b;
        sb_init(&b);
        sb_ch(&b, '{');
        sb_kv_str(&b, "Name", pname, 0);
        sb_kv_str(&b, "Id", id, 1);
        sb_kv_str(&b, "Type", "Person", 1);
        sb_kv_bool(&b, "IsFolder", 0, 1);
        if (prole[0]) sb_kv_str(&b, "Overview", prole, 1);
        else if (ptype[0]) sb_kv_str(&b, "Overview", ptype, 1);
        if (streqi(pimg, "1")) {
            char tag[32];
            snprintf(tag, sizeof(tag), "p%.16s", id);
            sb_add(&b, ",\"ImageTags\":{\"Primary\":");
            sb_jstr(&b, tag);
            sb_ch(&b, '}');
            sb_kv_str(&b, "PrimaryImageTag", tag, 1);
        }
        sb_add(&b, ",\"BackdropImageTags\":[]}");
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    SB b;
    sb_init(&b);
    item_dto_json(&b, &it, 1);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_playback_info(Req *r, const char *id) {
    Item it;
    EnterCriticalSection(&g_lock);
    int has = copy_item_locked(id, &it);
    LeaveCriticalSection(&g_lock);
    if (!has) {
        respond_json_err(r->sock, 404, "Item not found");
        return;
    }
    if (!item_is_playable(&it)) {
        SB b;
        sb_init(&b);
        sb_add(&b, "{\"MediaSources\":[],\"ErrorCode\":\"NoCompatibleStream\"}");
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    char play_session[33];
    char got_ps[64];
    if (req_query(r, "playSessionId", got_ps, sizeof(got_ps)) && strlen(got_ps) == 32) copy_str(play_session, sizeof(play_session), got_ps);
    else random_hex(play_session, 32);
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "PlaySessionId", play_session, 0);
    const char *p_name = it.meta_title[0] ? it.meta_title : it.name;
    int64_t p_runtime = it.meta_runtime_ticks;
    sb_add(&b, ",\"MediaSources\":[");
    append_media_source_info(&b, &it, p_name, p_runtime);
    sb_add(&b, "]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_views(Req *r) {
    int movies = 0, series = 0, collections = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count; i++) {
        if (g_items[i].type == 0) movies++;
        else if (g_items[i].type == 1) series++;
    }
    collections = g_collection_count;
    LeaveCriticalSection(&g_lock);
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    library_dto_json(&b, LIB_MOVIES_ID, "Movies", "movies", movies);
    sb_ch(&b, ',');
    library_dto_json(&b, LIB_TV_ID, "TV Shows", "tvshows", series);
    if (collections > 0) {
        sb_ch(&b, ',');
        library_dto_json(&b, LIB_COLLECTIONS_ID, "Collections", "boxsets", collections);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", collections > 0 ? 3 : 2, 0);
    sb_add(&b, ",\"StartIndex\":0}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_empty_query(Req *r) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[],\"TotalRecordCount\":0,\"StartIndex\":0}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_filters(Req *r) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Genres\":[],\"Tags\":[],\"OfficialRatings\":[],\"Years\":[],\"AudioLanguages\":[],\"SubtitleLanguages\":[]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_empty_array(Req *r) {
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, "[]", 2, 0, 0);
}

static void genre_dto_json(SB *b, const char *name) {
    char gkey[200];
    snprintf(gkey, sizeof(gkey), "genre:%s", name);
    char gid[33];
    hash32(gkey, gid);
    sb_ch(b, '{');
    sb_kv_str(b, "Name", name, 0);
    sb_kv_str(b, "Id", gid, 1);
    sb_kv_str(b, "Type", "Genre", 1);
    sb_kv_bool(b, "IsFolder", 0, 1);
    sb_add(b, ",\"ImageTags\":{},\"BackdropImageTags\":[]}");
}

static void respond_genres(Req *r) {
    ItemQuery q;
    parse_item_query(r, &q);
    char names[256][160];
    int n = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count; i++) {
        const Item *it = &g_items[i];
        if (it->type != 0 && it->type != 1) continue;
        if (!type_allowed(&q, it->type)) continue;
        if (!item_matches_parent(it, &q)) continue;
        const char *p = it->meta_genres;
        while (p && *p) {
            const char *bar = strchr(p, '|');
            size_t len = bar ? (size_t)(bar - p) : strlen(p);
            if (len > 0) {
                char g[160];
                if (len >= sizeof(g)) len = sizeof(g) - 1;
                memcpy(g, p, len);
                g[len] = 0;
                char *e = g;
                while (*e == ' ') e++;
                char *end = g + strlen(g);
                while (end > e && end[-1] == ' ') end--;
                *end = 0;
                if (*e) {
                    int seen = 0;
                    for (int k = 0; k < n; k++) if (streqi(names[k], e)) { seen = 1; break; }
                    if (!seen && n < 256) copy_str(names[n++], sizeof(names[0]), e);
                }
            }
            if (!bar) break;
            p = bar + 1;
        }
    }
    LeaveCriticalSection(&g_lock);
    for (int i = 1; i < n; i++) {
        char key[160];
        copy_str(key, sizeof(key), names[i]);
        int j = i - 1;
        while (j >= 0 && _stricmp(names[j], key) > 0) {
            copy_str(names[j + 1], sizeof(names[0]), names[j]);
            j--;
        }
        copy_str(names[j + 1], sizeof(names[0]), key);
    }
    int start = q.start > 0 ? q.start : 0;
    if (start > n) start = n;
    int take = n - start;
    if (q.has_limit && q.limit > 0 && take > q.limit) take = q.limit;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        genre_dto_json(&b, names[start + i]);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", n, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_genre_detail(Req *r, const char *raw_name) {
    char name[160];
    url_decode_n(raw_name, strlen(raw_name), name, sizeof(name));
    SB b;
    sb_init(&b);
    genre_dto_json(&b, name);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static int genre_overlap_count(const char *a, const char *b) {
    if (!a || !a[0] || !b || !b[0]) return 0;
    int count = 0;
    char copy[256];
    copy_str(copy, sizeof(copy), a);
    char *save = NULL;
    for (char *tok = strtok_s(copy, "|", &save); tok; tok = strtok_s(NULL, "|", &save)) {
        while (*tok == ' ') tok++;
        if (!tok[0]) continue;
        char bcopy[256];
        copy_str(bcopy, sizeof(bcopy), b);
        char *bsave = NULL;
        for (char *bt = strtok_s(bcopy, "|", &bsave); bt; bt = strtok_s(NULL, "|", &bsave)) {
            while (*bt == ' ') bt++;
            if (streqi(tok, bt)) { count++; break; }
        }
    }
    return count;
}

static int people_overlap_count(const char *a, const char *b) {
    if (!a || !a[0] || !b || !b[0]) return 0;
    int count = 0;
    const char *pa = a;
    while (pa && *pa) {
        const char *ea = strchr(pa, '^');
        size_t la = ea ? (size_t)(ea - pa) : strlen(pa);
        const char *bara = memchr(pa, '|', la);
        size_t ida_len = bara ? (size_t)(bara - pa) : la;
        if (ida_len == 32) {
            const char *pb = b;
            while (pb && *pb) {
                const char *eb = strchr(pb, '^');
                size_t lb = eb ? (size_t)(eb - pb) : strlen(pb);
                if (lb >= 32 && _strnicmp(pa, pb, 32) == 0) { count++; break; }
                if (!eb) break;
                pb = eb + 1;
            }
        }
        if (!ea) break;
        pa = ea + 1;
    }
    return count;
}

static void respond_similar(Req *r, const char *id) {
    Item base;
    int has;
    EnterCriticalSection(&g_lock);
    has = copy_item_locked(id, &base);
    LeaveCriticalSection(&g_lock);
    if (!has) { respond_json_err(r->sock, 404, "Item not found"); return; }
    int want_type = base.type == 0 ? 0 : (base.type == 1 ? 1 : 3);
    int limit = 12;
    char buf[64];
    if (req_query(r, "limit", buf, sizeof(buf))) {
        int v = atoi(buf);
        if (v > 0) limit = v;
    }
    typedef struct { const Item *it; int score; } SimCand;
    SimCand *cands = (SimCand *)malloc(sizeof(SimCand) * (size_t)(g_item_count + 1));
    int n = 0;
    EnterCriticalSection(&g_lock);
    if (cands) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            if (it->type != want_type) continue;
            if (strcmp(it->id, id) == 0) continue;
            int score = genre_overlap_count(base.meta_genres, it->meta_genres) * 12 +
                        people_overlap_count(base.meta_people, it->meta_people) * 20;
            cands[n].it = it;
            cands[n].score = score;
            n++;
        }
        for (int a = 1; a < n; a++) {
            SimCand key = cands[a];
            int b = a - 1;
            while (b >= 0 && (cands[b].score < key.score ||
                   (cands[b].score == key.score && _stricmp(cands[b].it->name, key.it->name) > 0))) {
                cands[b + 1] = cands[b];
                b--;
            }
            cands[b + 1] = key;
        }
    }
    int total = n;
    int take = n < limit ? n : limit;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        item_dto_json(&b, cands[i].it, 0);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", total, 0);
    sb_add(&b, ",\"StartIndex\":0}");
    LeaveCriticalSection(&g_lock);
    if (cands) free(cands);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

typedef struct {
    char name[80];
    uint64_t weight;
} SuggestWeight;

static void suggest_add_weight(SuggestWeight *list, int *count, const char *name, uint64_t weight) {
    if (!name || !name[0]) return;
    for (int i = 0; i < *count; i++) {
        if (streqi(list[i].name, name)) {
            list[i].weight += weight;
            return;
        }
    }
    if (*count >= 127) return;
    int i = (*count)++;
    copy_str(list[i].name, sizeof(list[i].name), name);
    list[i].weight = weight;
}

static uint64_t suggest_weight_of(const SuggestWeight *list, int count, const char *name) {
    if (!name || !name[0]) return 0;
    for (int i = 0; i < count; i++) {
        if (streqi(list[i].name, name)) return list[i].weight;
    }
    return 0;
}

static void suggest_add_genres(SuggestWeight *genres, int *gn, const char *gstr, uint64_t weight) {
    if (!gstr || !gstr[0]) return;
    char copy[256];
    copy_str(copy, sizeof(copy), gstr);
    char *save = NULL;
    for (char *tok = strtok_s(copy, "|", &save); tok; tok = strtok_s(NULL, "|", &save)) {
        while (*tok == ' ') tok++;
        if (*tok) suggest_add_weight(genres, gn, tok, weight);
    }
}

static void suggest_add_people(SuggestWeight *people, int *pn, const char *plist, uint64_t weight) {
    if (!plist || !plist[0]) return;
    const char *p = plist;
    while (p && *p) {
        const char *end = strchr(p, '^');
        size_t elen = end ? (size_t)(end - p) : strlen(p);
        if (elen >= 32) {
            char pid[40];
            size_t take = 32;
            memcpy(pid, p, take);
            pid[take] = 0;
            suggest_add_weight(people, pn, pid, weight);
        }
        if (!end) break;
        p = end + 1;
    }
}

static void respond_suggestions(Req *r) {
    ItemQuery q;
    parse_item_query(r, &q);
    int start = q.start > 0 ? q.start : 0;
    int lim = q.has_limit && q.limit > 0 ? q.limit : 20;
    int want_movies = 1, want_series = 1;
    if (q.include_types[0]) {
        want_movies = item_query_has_type(&q, "Movie");
        want_series = item_query_has_type(&q, "Series");
        if (!want_movies && !want_series) { want_movies = 1; want_series = 1; }
    }
    SuggestWeight *genres = (SuggestWeight *)calloc(128, sizeof(SuggestWeight));
    SuggestWeight *people = (SuggestWeight *)calloc(128, sizeof(SuggestWeight));
    char (*watched)[40] = (char (*)[40])calloc(1024, 40);
    int gn = 0, pn = 0, wn = 0;
    int state_played[4096];
    int64_t state_pos[4096];
    char *txt = NULL;
    if (!genres || !people || !watched) {
        free(genres); free(people); free(watched);
        respond_json_err(r->sock, 500, "out of memory");
        return;
    }
    read_file_utf8(g_history_path, &txt, NULL);
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count && i < 4096; i++) { state_played[i] = 0; state_pos[i] = 0; }
    for (int k = 0; k < g_state_count; k++) {
        for (int i = 0; i < g_item_count && i < 4096; i++) {
            if (streqi(g_items[i].id, g_states[k].item_id)) {
                state_played[i] = g_states[k].played;
                state_pos[i] = g_states[k].position_ticks;
                break;
            }
        }
    }
    if (txt) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line) {
            char *f[17] = {0};
            int nf = split_tabs(line, f, 17);
            if (nf >= 13) {
                const char *item_id = f[2];
                const char *tmdb = f[3];
                const char *event = f[1];
                uint64_t watched_secs = (uint64_t)strtoull(f[12], NULL, 10);
                Item *match = NULL;
                for (int i = 0; i < g_item_count; i++) {
                    if (streqi(g_items[i].id, item_id) ||
                        (tmdb[0] && g_items[i].meta_tmdb_id[0] && streqi(g_items[i].meta_tmdb_id, tmdb))) {
                        match = &g_items[i];
                        break;
                    }
                }
                if (match) {
                    int already = 0;
                    for (int w = 0; w < wn; w++) if (streqi(watched[w], match->id)) { already = 1; break; }
                    if (!already && wn < 1024) copy_str(watched[wn++], 40, match->id);
                }
                uint64_t wgt = 0;
                if (!streqi(event, "start")) wgt = watched_secs > 0 ? watched_secs : 60;
                if (wgt > 7200) wgt = 7200;
                if (wgt > 0) {
                    const char *gstr = (match && match->meta_genres[0]) ? match->meta_genres : (nf > 16 ? f[16] : "");
                    suggest_add_genres(genres, &gn, gstr, wgt);
                    if (match && match->meta_people[0]) suggest_add_people(people, &pn, match->meta_people, wgt * 2);
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
    for (int i = 0; i < g_item_count && i < 4096; i++) {
        if (state_played[i] || state_pos[i] > 0) {
            int already = 0;
            for (int w = 0; w < wn; w++) if (streqi(watched[w], g_items[i].id)) { already = 1; break; }
            if (!already && wn < 1024) copy_str(watched[wn++], 40, g_items[i].id);
            suggest_add_genres(genres, &gn, g_items[i].meta_genres, 30);
            suggest_add_people(people, &pn, g_items[i].meta_people, 60);
        }
    }
    typedef struct { const Item *it; uint64_t score; } SuggestCand;
    SuggestCand *cands = (SuggestCand *)malloc(sizeof(SuggestCand) * (size_t)(g_item_count + 1));
    int n = 0;
    if (cands) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            if (it->type == 0 && !want_movies) continue;
            if (it->type == 1 && !want_series) continue;
            if (it->type != 0 && it->type != 1) continue;
            int is_watched = 0;
            for (int w = 0; w < wn; w++) if (streqi(watched[w], it->id)) { is_watched = 1; break; }
            if (is_watched) continue;
            if (it->type == 0 && state_played[i]) continue;
            if (it->type == 0 && state_pos[i] > 0) continue;
            if (it->type == 1) {
                if (state_played[i] || state_pos[i] > 0) continue;
                int any_watched_ep = 0;
                for (int j = 0; j < g_item_count; j++) {
                    if (g_items[j].type == 3 && streqi(g_items[j].series_id, it->id) &&
                        (state_played[j] || state_pos[j] > 0)) { any_watched_ep = 1; break; }
                }
                if (any_watched_ep) continue;
            }
            uint64_t score = (uint64_t)(it->meta_rating * 10.0);
            if (it->meta_year > 0) score += (uint64_t)(it->meta_year / 100);
            char gcopy[256];
            copy_str(gcopy, sizeof(gcopy), it->meta_genres);
            char *gsave = NULL;
            for (char *tok = strtok_s(gcopy, "|", &gsave); tok; tok = strtok_s(NULL, "|", &gsave)) {
                while (*tok == ' ') tok++;
                uint64_t w = suggest_weight_of(genres, gn, tok);
                if (w > 0) {
                    if (w > 7200) w = 7200;
                    score += 25 + w / 60;
                }
            }
            const char *pp = it->meta_people;
            while (pp && *pp) {
                const char *end = strchr(pp, '^');
                size_t elen = end ? (size_t)(end - pp) : strlen(pp);
                if (elen >= 32) {
                    char pid[40];
                    memcpy(pid, pp, 32);
                    pid[32] = 0;
                    uint64_t w = suggest_weight_of(people, pn, pid);
                    if (w > 0) {
                        if (w > 14400) w = 14400;
                        score += 40 + w / 40;
                    }
                }
                if (!end) break;
                pp = end + 1;
            }
            score += fnv1a(it->id, 0x9e3779b97f4a7c15ULL) % 17;
            cands[n].it = it;
            cands[n].score = score;
            n++;
        }
        for (int a = 1; a < n; a++) {
            SuggestCand key = cands[a];
            int b = a - 1;
            while (b >= 0 && (cands[b].score < key.score ||
                   (cands[b].score == key.score && _stricmp(cands[b].it->name, key.it->name) > 0))) {
                cands[b + 1] = cands[b];
                b--;
            }
            cands[b + 1] = key;
        }
    }
    int total = n;
    if (start > n) start = n;
    int take = n - start;
    if (take > lim) take = lim;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        item_dto_json(&b, cands[start + i].it, 0);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", total, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    if (cands) free(cands);
    LeaveCriticalSection(&g_lock);
    free(genres);
    free(people);
    free(watched);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

typedef struct {
    char tok[64];
} StSearchToken;

static int st_search_tokenize(const char *q, StSearchToken *toks, int max) {
    int n = 0;
    const char *p = q ? q : "";
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        size_t l = (size_t)(p - st);
        if (l >= sizeof(toks[n].tok)) l = sizeof(toks[n].tok) - 1;
        memcpy(toks[n].tok, st, l);
        toks[n].tok[l] = 0;
        n++;
    }
    return n;
}

static int st_fields_match_all(const StSearchToken *toks, int nt,
                               const char *a, const char *b, const char *c, const char *d) {
    for (int i = 0; i < nt; i++) {
        int hit = contains_i(a, toks[i].tok) || contains_i(b, toks[i].tok) ||
                  contains_i(c, toks[i].tok) || contains_i(d, toks[i].tok);
        if (!hit) return 0;
    }
    return 1;
}

static int st_item_people_match(const Item *it, const StSearchToken *toks, int nt, int *any) {
    int matched_all = 0;
    if (!it->meta_people[0] || nt <= 0) return 0;
    const char *p = it->meta_people;
    while (p && *p) {
        const char *end = strchr(p, '^');
        size_t elen = end ? (size_t)(end - p) : strlen(p);
        char entry[1024];
        if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
        memcpy(entry, p, elen);
        entry[elen] = 0;
        char *f[5] = {0};
        int nf = parse_person_entry(entry, f);
        if (nf >= 4) {
            int all = 1;
            for (int i = 0; i < nt; i++) {
                if (!contains_i(f[1], toks[i].tok) && !contains_i(f[2], toks[i].tok)) { all = 0; break; }
            }
            if (all) { matched_all = 1; if (any) *any = 1; break; }
        }
        if (!end) break;
        p = end + 1;
    }
    return matched_all;
}

static int st_item_matches(const Item *it, const StSearchToken *toks, int nt, const char *q) {
    char nm[256];
    copy_str(nm, sizeof(nm), it->meta_title[0] ? it->meta_title : it->name);
    const char *series = it->series_name[0] ? it->series_name : "";
    const char *ov = it->meta_overview[0] ? it->meta_overview : it->overview;
    const char *genres = it->meta_genres;
    if (st_fields_match_all(toks, nt, nm, series, ov, genres)) return 1;
    // If the query names a person, allow items credited to that person.
    int any = 0;
    st_item_people_match(it, toks, nt, &any);
    (void)q;
    return any;
}

typedef struct { const Item *it; int score; } StSearchItemHit;
typedef struct { char id[33]; char name[128]; char role[128]; char ptype[32]; int score; } StPersonHit;

static void st_sort_item_hits(StSearchItemHit *hits, int n) {
    for (int a = 1; a < n; a++) {
        StSearchItemHit key = hits[a];
        int b = a - 1;
        while (b >= 0 && (hits[b].score < key.score ||
               (hits[b].score == key.score && _stricmp(hits[b].it->name, key.it->name) > 0))) {
            hits[b + 1] = hits[b];
            b--;
        }
        hits[b + 1] = key;
    }
}

static void st_sort_person_hits(StPersonHit *hits, int n) {
    for (int a = 1; a < n; a++) {
        StPersonHit key = hits[a];
        int b = a - 1;
        while (b >= 0 && (hits[b].score < key.score ||
               (hits[b].score == key.score && _stricmp(hits[b].name, key.name) > 0))) {
            hits[b + 1] = hits[b];
            b--;
        }
        hits[b + 1] = key;
    }
}

static void handle_streamystats_search(Req *r) {
    char qbuf[512] = "", fmt[32] = "full", typ[32] = "all", limbuf[32] = "";
    req_query(r, "q", qbuf, sizeof(qbuf));
    req_query(r, "format", fmt, sizeof(fmt));
    req_query(r, "type", typ, sizeof(typ));
    req_query(r, "limit", limbuf, sizeof(limbuf));
    int limit = limbuf[0] ? atoi(limbuf) : 20;
    if (limit <= 0) limit = 20;
    if (limit > 100) limit = 100;
    int want_ids = streqi(fmt, "ids");
    char qtrim[512];
    copy_str(qtrim, sizeof(qtrim), qbuf);
    char *qs = qtrim;
    while (*qs == ' ' || *qs == '\t') qs++;
    size_t ql = strlen(qs);
    while (ql > 0 && (qs[ql - 1] == ' ' || qs[ql - 1] == '\t')) qs[--ql] = 0;
    StSearchToken toks[8];
    int nt = st_search_tokenize(qs, toks, 8);
    int want_movies = 0, want_series = 0, want_episodes = 0, want_seasons = 0;
    int want_people = 0, want_actor_only = 0, want_director_only = 0, want_writer_only = 0;
    int want_watchlists = 0, want_full_items = 1;
    if (!typ[0] || streqi(typ, "all") || streqi(typ, "media")) {
        want_movies = 1; want_series = 1; want_episodes = 1; want_people = 1;
    } else if (streqi(typ, "movies")) want_movies = 1;
    else if (streqi(typ, "series")) want_series = 1;
    else if (streqi(typ, "episodes")) want_episodes = 1;
    else if (streqi(typ, "seasons")) want_seasons = 1;
    else if (streqi(typ, "actors") || streqi(typ, "people")) { want_people = 1; want_actor_only = 1; want_full_items = 0; }
    else if (streqi(typ, "directors")) { want_people = 1; want_director_only = 1; want_full_items = 0; }
    else if (streqi(typ, "writers")) { want_people = 1; want_writer_only = 1; want_full_items = 0; }
    else if (streqi(typ, "watchlists")) { want_watchlists = 1; want_full_items = 0; want_people = 0; }
    else if (streqi(typ, "audio") || streqi(typ, "users") || streqi(typ, "activities") || streqi(typ, "sessions")) {
        want_full_items = 0;
    }
    (void)want_full_items;

    SB b;
    sb_init(&b);
    if (nt == 0) {
        if (want_ids) {
            sb_add(&b, "{\"data\":{\"movies\":[],\"series\":[],\"episodes\":[],\"seasons\":[],\"audio\":[],\"actors\":[],\"directors\":[],\"writers\":[],\"total\":0}}");
        } else {
            sb_add(&b, "{\"data\":{\"items\":[],\"users\":[],\"watchlists\":[],\"activities\":[],\"sessions\":[],\"actors\":[],\"total\":0}}");
        }
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    StSearchItemHit *ihits = (StSearchItemHit *)calloc((size_t)(g_item_count + 4), sizeof(StSearchItemHit));
    StPersonHit *phits = (StPersonHit *)calloc(2048, sizeof(StPersonHit));
    int ihn = 0, phn = 0;
    EnterCriticalSection(&g_lock);
    if (ihits) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            int oktype = (it->type == 0 && want_movies) || (it->type == 1 && want_series) ||
                         (it->type == 3 && want_episodes) || (it->type == 2 && want_seasons);
            if (!oktype) continue;
            if (!st_item_matches(it, toks, nt, qs)) continue;
            char nm[256];
            copy_str(nm, sizeof(nm), it->meta_title[0] ? it->meta_title : it->name);
            int score = 10;
            if (streqi(nm, qs)) score += 120;
            else if (starts_withi(nm, qs)) score += 55;
            else if (contains_i(nm, qs)) score += 35;
            if (contains_i(it->series_name, qs)) score += 20;
            if (contains_i(it->meta_genres, qs)) score += 10;
            if (it->meta_year > 0 && contains_i(qs, "")) score += 0;
            ihits[ihn].it = it;
            ihits[ihn].score = score;
            ihn++;
        }
        st_sort_item_hits(ihits, ihn);
    }
    if (phits && want_people) {
        for (int i = 0; i < g_meta_count; i++) {
            const char *p = g_meta[i].people;
            while (p && *p) {
                const char *end = strchr(p, '^');
                size_t elen = end ? (size_t)(end - p) : strlen(p);
                char entry[1024];
                if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
                memcpy(entry, p, elen);
                entry[elen] = 0;
                char *f[5] = {0};
                int nf = parse_person_entry(entry, f);
                if (nf >= 4 && f[0][0] && f[1][0]) {
                    int is_actor = streqi(f[3], "Actor");
                    int is_director = streqi(f[3], "Director");
                    int is_writer = streqi(f[3], "Writer");
                    int allowed = 0;
                    if (want_actor_only) allowed = is_actor;
                    else if (want_director_only) allowed = is_director;
                    else if (want_writer_only) allowed = is_writer;
                    else allowed = is_actor || is_director || is_writer;
                    if (allowed) {
                        int all = 1;
                        for (int t = 0; t < nt; t++) {
                            if (!contains_i(f[1], toks[t].tok) && !contains_i(f[2], toks[t].tok)) { all = 0; break; }
                        }
                        if (all) {
                            int found = -1;
                            for (int k = 0; k < phn; k++) {
                                if (streqi(phits[k].id, f[0])) { found = k; break; }
                            }
                            int score = 20;
                            if (streqi(f[1], qs)) score += 120;
                            else if (starts_withi(f[1], qs)) score += 55;
                            else if (contains_i(f[1], qs)) score += 35;
                            if (f[2][0] && contains_i(f[2], qs)) score += 10;
                            if (found >= 0) {
                                if (score > phits[found].score) phits[found].score = score;
                            } else if (phn < 2048) {
                                StPersonHit *ph = &phits[phn++];
                                memset(ph, 0, sizeof(*ph));
                                copy_str(ph->id, sizeof(ph->id), f[0]);
                                copy_str(ph->name, sizeof(ph->name), f[1]);
                                copy_str(ph->role, sizeof(ph->role), f[2]);
                                copy_str(ph->ptype, sizeof(ph->ptype), f[3]);
                                ph->score = score;
                            }
                        }
                    }
                }
                if (!end) break;
                p = end + 1;
            }
        }
        st_sort_person_hits(phits, phn);
    }

    if (want_ids) {
        sb_add(&b, "{\"data\":{\"movies\":[");
        int em = 0;
        if (ihits) for (int i = 0; i < ihn && em < limit; i++) if (ihits[i].it->type == 0) {
            if (em) sb_ch(&b, ','); json_escape(&b, ihits[i].it->id); em++;
        }
        sb_add(&b, "],\"series\":[");
        int es = 0;
        if (ihits) for (int i = 0; i < ihn && es < limit; i++) if (ihits[i].it->type == 1) {
            if (es) sb_ch(&b, ','); json_escape(&b, ihits[i].it->id); es++;
        }
        sb_add(&b, "],\"episodes\":[");
        int ee = 0;
        if (ihits) for (int i = 0; i < ihn && ee < limit; i++) if (ihits[i].it->type == 3) {
            if (ee) sb_ch(&b, ','); json_escape(&b, ihits[i].it->id); ee++;
        }
        sb_add(&b, "],\"seasons\":[");
        int esn = 0;
        if (ihits) for (int i = 0; i < ihn && esn < limit; i++) if (ihits[i].it->type == 2) {
            if (esn) sb_ch(&b, ','); json_escape(&b, ihits[i].it->id); esn++;
        }
        sb_add(&b, "],\"audio\":[],\"actors\":[");
        int ea = 0;
        if (phits) for (int i = 0; i < phn && ea < limit; i++) if (streqi(phits[i].ptype, "Actor")) {
            if (ea) sb_ch(&b, ','); json_escape(&b, phits[i].id); ea++;
        }
        sb_add(&b, "],\"directors\":[");
        int ed = 0;
        if (phits) for (int i = 0; i < phn && ed < limit; i++) if (streqi(phits[i].ptype, "Director")) {
            if (ed) sb_ch(&b, ','); json_escape(&b, phits[i].id); ed++;
        }
        sb_add(&b, "],\"writers\":[");
        int ew = 0;
        if (phits) for (int i = 0; i < phn && ew < limit; i++) if (streqi(phits[i].ptype, "Writer")) {
            if (ew) sb_ch(&b, ','); json_escape(&b, phits[i].id); ew++;
        }
        sb_add(&b, "],\"total\":");
        sb_ll(&b, (long long)(em + es + ee + esn + ea + ed + ew));
        sb_add(&b, "}}");
    } else {
        sb_add(&b, "{\"data\":{\"items\":[");
        int ei = 0;
        if (ihits) for (int i = 0; i < ihn && ei < limit * 2; i++) {
            const Item *it = ihits[i].it;
            char nm[256];
            copy_str(nm, sizeof(nm), it->meta_title[0] ? it->meta_title : it->name);
            if (ei) sb_ch(&b, ',');
            sb_ch(&b, '{');
            sb_kv_str(&b, "id", it->id, 0);
            sb_kv_str(&b, "type", "item", 1);
            sb_kv_str(&b, "subtype", wl_item_type_name(it), 1);
            sb_kv_str(&b, "title", nm, 1);
            char sub[256];
            if (it->type == 3 && it->series_name[0]) snprintf(sub, sizeof(sub), "%s S%02dE%02d", it->series_name, it->season_num, it->ep_num);
            else if (it->meta_year > 0) snprintf(sub, sizeof(sub), "%d", it->meta_year);
            else sub[0] = 0;
            if (sub[0]) sb_kv_str(&b, "subtitle", sub, 1);
            sb_kv_str(&b, "imageId", it->id, 1);
            sb_kv_str(&b, "imageTag", "tl1", 1);
            sb_kv_ll(&b, "rank", ihits[i].score, 1);
            sb_ch(&b, '}');
            ei++;
        }
        sb_add(&b, "],\"users\":[],\"watchlists\":[");
        int ew = 0;
        for (int ci = 0; ci < g_collection_count && ew < limit; ci++) {
            if (!st_fields_match_all(toks, nt, g_collections[ci].name, g_collections[ci].overview, "", "")) continue;
            if (ew) sb_ch(&b, ',');
            int nid = collection_numeric_id(g_collections[ci].id);
            sb_ch(&b, '{');
            char wid[48];
            snprintf(wid, sizeof(wid), "watchlist_%d", nid);
            sb_kv_str(&b, "id", wid, 0);
            sb_kv_str(&b, "type", "watchlist", 1);
            sb_kv_str(&b, "subtype", "promoted", 1);
            sb_kv_str(&b, "title", g_collections[ci].name, 1);
            if (g_collections[ci].overview[0]) sb_kv_str(&b, "subtitle", g_collections[ci].overview, 1);
            char href[64];
            snprintf(href, sizeof(href), "/watchlists/%d", nid);
            sb_kv_str(&b, "href", href, 1);
            sb_ch(&b, '}');
            ew++;
        }
        sb_add(&b, "],\"activities\":[],\"sessions\":[],\"actors\":[");
        int ea = 0;
        if (phits) for (int i = 0; i < phn && ea < limit; i++) {
            if (ea) sb_ch(&b, ',');
            sb_ch(&b, '{');
            sb_kv_str(&b, "id", phits[i].id, 0);
            sb_kv_str(&b, "type", "actor", 1);
            sb_kv_str(&b, "subtype", phits[i].ptype, 1);
            sb_kv_str(&b, "title", phits[i].name, 1);
            if (phits[i].role[0]) sb_kv_str(&b, "subtitle", phits[i].role, 1);
            sb_kv_str(&b, "imageId", phits[i].id, 1);
            char tag[32];
            snprintf(tag, sizeof(tag), "p%.16s", phits[i].id);
            sb_kv_str(&b, "imageTag", tag, 1);
            sb_kv_ll(&b, "rank", phits[i].score, 1);
            sb_ch(&b, '}');
            ea++;
        }
        sb_add(&b, "],\"total\":");
        sb_ll(&b, (long long)(ei + ea + ew));
        sb_add(&b, "}}");
    }
    LeaveCriticalSection(&g_lock);
    free(ihits);
    free(phits);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

typedef struct {
    const Item *it;
    uint64_t score;
    char reason[160];
} StRecCand;

static void handle_streamystats_recommendations(Req *r, Session *sess) {
    char fmt[32] = "", typ[32] = "", jfid[128] = "", limbuf[32] = "", rangebuf[32] = "";
    req_query(r, "format", fmt, sizeof(fmt));
    req_query(r, "type", typ, sizeof(typ));
    req_query(r, "jellyfinServerId", jfid, sizeof(jfid));
    req_query(r, "limit", limbuf, sizeof(limbuf));
    req_query(r, "range", rangebuf, sizeof(rangebuf));
    int limit = limbuf[0] ? atoi(limbuf) : 20;
    if (limit <= 0) limit = 20;
    if (limit > 100) limit = 100;
    int want_ids = streqi(fmt, "ids");
    int want_movies = 1, want_series = 1;
    if (streqi(typ, "movie") || streqi(typ, "movies")) { want_movies = 1; want_series = 0; }
    else if (streqi(typ, "series")) { want_movies = 0; want_series = 1; }
    SuggestWeight *genres = (SuggestWeight *)calloc(128, sizeof(SuggestWeight));
    SuggestWeight *people = (SuggestWeight *)calloc(128, sizeof(SuggestWeight));
    char (*watched)[40] = (char (*)[40])calloc(1024, 40);
    int *state_played = (int *)calloc(4096, sizeof(int));
    int64_t *state_pos = (int64_t *)calloc(4096, sizeof(int64_t));
    if (!genres || !people || !watched || !state_played || !state_pos) {
        free(genres); free(people); free(watched); free(state_played); free(state_pos);
        respond_json_err(r->sock, 500, "out of memory");
        return;
    }
    int gn = 0, pn = 0, wn = 0;
    char *txt = NULL;
    read_file_utf8(g_history_path, &txt, NULL);
    EnterCriticalSection(&g_lock);
    for (int k = 0; k < g_state_count; k++) {
        for (int i = 0; i < g_item_count && i < 4096; i++) {
            if (streqi(g_items[i].id, g_states[k].item_id)) {
                state_played[i] = g_states[k].played;
                state_pos[i] = g_states[k].position_ticks;
                break;
            }
        }
    }
    if (txt) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line) {
            char *f[17] = {0};
            int nf = split_tabs(line, f, 17);
            if (nf >= 13) {
                const char *item_id = f[2];
                const char *tmdb = f[3];
                const char *ev = f[1];
                uint64_t watched_secs = (uint64_t)strtoull(f[12], NULL, 10);
                Item *match = NULL;
                for (int i = 0; i < g_item_count; i++) {
                    if (streqi(g_items[i].id, item_id) ||
                        (tmdb[0] && g_items[i].meta_tmdb_id[0] && streqi(g_items[i].meta_tmdb_id, tmdb))) {
                        match = &g_items[i];
                        break;
                    }
                }
                if (match) {
                    int already = 0;
                    for (int w = 0; w < wn; w++) if (streqi(watched[w], match->id)) { already = 1; break; }
                    if (!already && wn < 1024) copy_str(watched[wn++], 40, match->id);
                }
                uint64_t wgt = 0;
                if (!streqi(ev, "start")) wgt = watched_secs > 0 ? watched_secs : 60;
                if (wgt > 7200) wgt = 7200;
                if (wgt > 0) {
                    const char *gstr = (match && match->meta_genres[0]) ? match->meta_genres : (nf > 16 ? f[16] : "");
                    suggest_add_genres(genres, &gn, gstr, wgt);
                    if (match && match->meta_people[0]) suggest_add_people(people, &pn, match->meta_people, wgt * 2);
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
    for (int i = 0; i < g_item_count && i < 4096; i++) {
        if (state_played[i] || state_pos[i] > 0) {
            int already = 0;
            for (int w = 0; w < wn; w++) if (streqi(watched[w], g_items[i].id)) { already = 1; break; }
            if (!already && wn < 1024) copy_str(watched[wn++], 40, g_items[i].id);
            suggest_add_genres(genres, &gn, g_items[i].meta_genres, 30);
            suggest_add_people(people, &pn, g_items[i].meta_people, 60);
        }
    }
    StRecCand *cands = (StRecCand *)calloc((size_t)(g_item_count + 1), sizeof(StRecCand));
    int n = 0;
    if (cands) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            if (it->type == 0 && !want_movies) continue;
            if (it->type == 1 && !want_series) continue;
            if (it->type != 0 && it->type != 1) continue;
            int is_watched = 0;
            for (int w = 0; w < wn; w++) if (streqi(watched[w], it->id)) { is_watched = 1; break; }
            if (is_watched) continue;
            if (it->type == 0 && (state_played[i] || state_pos[i] > 0)) continue;
            if (it->type == 1) {
                if (state_played[i] || state_pos[i] > 0) continue;
                int any_ep = 0;
                for (int j = 0; j < g_item_count; j++) {
                    if (g_items[j].type == 3 && streqi(g_items[j].series_id, it->id) &&
                        (state_played[j] || state_pos[j] > 0)) { any_ep = 1; break; }
                }
                if (any_ep) continue;
            }
            uint64_t score = (uint64_t)(it->meta_rating * 10.0);
            if (it->meta_year > 0) score += (uint64_t)(it->meta_year / 100);
            char best_genre[80] = "";
            uint64_t best_genre_w = 0;
            char gcopy[256];
            copy_str(gcopy, sizeof(gcopy), it->meta_genres);
            char *gsave = NULL;
            for (char *tok = strtok_s(gcopy, "|", &gsave); tok; tok = strtok_s(NULL, "|", &gsave)) {
                while (*tok == ' ') tok++;
                uint64_t w = suggest_weight_of(genres, gn, tok);
                if (w > 0) {
                    if (w > 7200) w = 7200;
                    score += 25 + w / 60;
                    if (w > best_genre_w) { best_genre_w = w; copy_str(best_genre, sizeof(best_genre), tok); }
                }
            }
            char best_person[128] = "";
            uint64_t best_person_w = 0;
            const char *pp = it->meta_people;
            while (pp && *pp) {
                const char *end = strchr(pp, '^');
                size_t elen = end ? (size_t)(end - pp) : strlen(pp);
                if (elen >= 32) {
                    char entry[1024];
                    if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
                    memcpy(entry, pp, elen);
                    entry[elen] = 0;
                    char *f[5] = {0};
                    int nf = parse_person_entry(entry, f);
                    if (nf >= 4) {
                        uint64_t w = suggest_weight_of(people, pn, f[0]);
                        if (w > 0) {
                            if (w > 14400) w = 14400;
                            score += 40 + w / 40;
                            if (w > best_person_w) { best_person_w = w; copy_str(best_person, sizeof(best_person), f[1]); }
                        }
                    }
                }
                if (!end) break;
                pp = end + 1;
            }
            score += fnv1a(it->id, 0x9e3779b97f4a7c15ULL) % 17;
            StRecCand *c = &cands[n++];
            c->it = it;
            c->score = score;
            if (best_person_w > 0 && best_person_w >= best_genre_w) snprintf(c->reason, sizeof(c->reason), "More with %s", best_person);
            else if (best_genre_w > 0) snprintf(c->reason, sizeof(c->reason), "Because you like %s", best_genre);
            else snprintf(c->reason, sizeof(c->reason), "Unwatched pick for you");
        }
        for (int a = 1; a < n; a++) {
            StRecCand key = cands[a];
            int b = a - 1;
            while (b >= 0 && (cands[b].score < key.score ||
                   (cands[b].score == key.score && _stricmp(cands[b].it->name, key.it->name) > 0))) {
                cands[b + 1] = cands[b];
                b--;
            }
            cands[b + 1] = key;
        }
    }
    int take = n < limit ? n : limit;
    SB b;
    sb_init(&b);
    if (want_ids) {
        sb_add(&b, "{\"data\":{\"movies\":[");
        int em = 0;
        for (int i = 0; i < take; i++) if (cands && cands[i].it->type == 0) {
            if (em) sb_ch(&b, ',');
            json_escape(&b, cands[i].it->id);
            em++;
        }
        sb_add(&b, "],\"series\":[");
        int es = 0;
        for (int i = 0; i < take; i++) if (cands && cands[i].it->type == 1) {
            if (es) sb_ch(&b, ',');
            json_escape(&b, cands[i].it->id);
            es++;
        }
        sb_add(&b, "],\"total\":");
        sb_ll(&b, (long long)(em + es));
        sb_add(&b, "}}");
    } else {
        sb_add(&b, "{\"server\":");
        wl_server_json(&b);
        sb_add(&b, ",\"user\":{\"id\":");
        json_escape(&b, sess && sess->user_id[0] ? sess->user_id : "");
        sb_add(&b, ",\"name\":");
        json_escape(&b, sess && sess->username[0] ? sess->username : g_cfg.username);
        sb_add(&b, "},\"params\":{\"type\":");
        char tclean[40];
        sanitize_field(tclean, sizeof(tclean), typ);
        json_escape(&b, tclean);
        sb_add(&b, ",\"limit\":");
        sb_ll(&b, limit);
        if (jfid[0]) { sb_add(&b, ",\"jellyfinServerId\":"); json_escape(&b, jfid); }
        if (rangebuf[0]) { sb_add(&b, ",\"range\":"); json_escape(&b, rangebuf); }
        sb_add(&b, "},\"data\":[");
        for (int i = 0; i < take; i++) {
            const Item *it = cands[i].it;
            char nm[256];
            copy_str(nm, sizeof(nm), it->meta_title[0] ? it->meta_title : it->name);
            int year = it->meta_year > 0 ? it->meta_year : it->year;
            char sim[32];
            double sval = (double)cands[i].score / 200.0;
            if (sval > 0.99) sval = 0.99;
            if (sval < 0.01) sval = 0.01;
            snprintf(sim, sizeof(sim), "%.3f", sval);
            if (i) sb_ch(&b, ',');
            sb_add(&b, "{\"item\":");
            sb_ch(&b, '{');
            sb_kv_str(&b, "id", it->id, 0);
            sb_kv_str(&b, "name", nm, 1);
            sb_kv_str(&b, "type", it->type == 0 ? "Movie" : "Series", 1);
            sb_add(&b, ",\"primaryImageTag\":\"tl1\"");
            if (it->meta_backdrop[0]) sb_add(&b, ",\"backdropImageTag\":\"tl1\"");
            const char *ov = it->meta_overview[0] ? it->meta_overview : it->overview;
            if (ov[0]) sb_kv_str(&b, "overview", ov, 1);
            if (year > 0) sb_kv_ll(&b, "year", year, 1);
            sb_ch(&b, '}');
            sb_add(&b, ",\"similarity\":");
            sb_add(&b, sim);
            sb_add(&b, ",\"basedOn\":[],\"reason\":");
            json_escape(&b, cands[i].reason);
            sb_ch(&b, '}');
        }
        sb_add(&b, "]}");
    }
    LeaveCriticalSection(&g_lock);
    free(genres);
    free(people);
    free(watched);
    free(state_played);
    free(state_pos);
    if (cands) free(cands);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static int ss_json_key_present(const char *json, const char *key) {
    return json && json_value_ptr(json, key) != NULL;
}

static int ss_json_str_field(const char *json, const char *key, char *out, size_t cap) {
    if (cap) out[0] = 0;
    const char *p = json_value_ptr(json, key);
    if (!p || *p != '"') return 0;
    return json_str_value(json, key, out, cap);
}

static int ss_json_bool_field(const char *json, const char *key, int *out) {
    const char *p = json_value_ptr(json, key);
    if (!p) return 0;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}

static int st_parse_positive_int(const char *s, int *out) {
    if (!s || !s[0]) return 0;
    for (const char *p = s; *p; p++) if (*p < '0' || *p > '9') return 0;
    int v = atoi(s);
    if (v <= 0) return 0;
    *out = v;
    return 1;
}

static void ss_list_watchlists(Req *r, Session *sess, int promoted_only) {
    char fmt[24] = "", limbuf[24] = "", prevbuf[16] = "";
    req_query(r, "format", fmt, sizeof(fmt));
    req_query(r, "limit", limbuf, sizeof(limbuf));
    req_query(r, "includePreview", prevbuf, sizeof(prevbuf));
    int limit = limbuf[0] ? atoi(limbuf) : 100;
    if (limit <= 0) limit = 100;
    if (limit > 512) limit = 512;
    int include_preview = 1;
    if (prevbuf[0] && (streqi(prevbuf, "false") || streqi(prevbuf, "0"))) include_preview = 0;
    int want_ids = streqi(fmt, "ids");
    int sel_kind[512], sel_idx[512];
    int sel_n = 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    if (!promoted_only) {
        for (int i = 0; i < g_watchlist_count && sel_n < 512; i++) {
            UserWatchlist *w = &g_watchlists[i];
            if (!w->is_public && (!sess || strcmp(w->user_id, sess->user_id) != 0)) continue;
            sel_kind[sel_n] = 0;
            sel_idx[sel_n] = i;
            sel_n++;
        }
    }
    for (int i = 0; i < g_collection_count && sel_n < 512; i++) {
        sel_kind[sel_n] = 1;
        sel_idx[sel_n] = i;
        sel_n++;
    }
    if (sel_n > limit) sel_n = limit;
    if (promoted_only) {
        sb_add(&b, "{\"server\":");
        wl_server_json(&b);
        sb_add(&b, ",");
    } else {
        sb_add(&b, "{");
    }
    if (want_ids) {
        sb_add(&b, "\"data\":{\"watchlists\":[");
        int emitted = 0;
        for (int k = 0; k < sel_n; k++) {
            WatchlistView v;
            if (sel_kind[k] == 0) watchlist_view_from_user_locked(&g_watchlists[sel_idx[k]], &v);
            else watchlist_view_from_collection_locked(&g_collections[sel_idx[k]], &v);
            if (emitted) sb_ch(&b, ',');
            char idbuf[32];
            snprintf(idbuf, sizeof(idbuf), "%d", v.id);
            json_escape(&b, idbuf);
            emitted++;
        }
        sb_add(&b, "],\"total\":");
        sb_ll(&b, emitted);
        sb_add(&b, "}}");
    } else {
        sb_add(&b, "\"data\":[");
        for (int k = 0; k < sel_n; k++) {
            WatchlistView v;
            if (sel_kind[k] == 0) watchlist_view_from_user_locked(&g_watchlists[sel_idx[k]], &v);
            else watchlist_view_from_collection_locked(&g_collections[sel_idx[k]], &v);
            if (k) sb_ch(&b, ',');
            wl_dto_json(&b, &v, 0, include_preview);
        }
        sb_add(&b, "],\"total\":");
        sb_ll(&b, sel_n);
        sb_add(&b, "}");
    }
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_detail(Req *r, Session *sess, int id) {
    char fmt[24] = "";
    req_query(r, "format", fmt, sizeof(fmt));
    int want_ids = streqi(fmt, "ids");
    WatchlistView v;
    int found = 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    int ui = watchlist_user_find_locked(id);
    if (ui >= 0) {
        if (!g_watchlists[ui].is_public && (!sess || strcmp(g_watchlists[ui].user_id, sess->user_id) != 0)) {
            LeaveCriticalSection(&g_lock);
            sb_free(&b);
            respond_json_err(r->sock, 403, "Watchlist is private");
            return;
        }
        watchlist_view_from_user_locked(&g_watchlists[ui], &v);
        found = 1;
    } else {
        Collection *c = collection_find_numeric_locked(id, NULL);
        if (c) {
            watchlist_view_from_collection_locked(c, &v);
            found = 1;
        }
    }
    if (!found) {
        LeaveCriticalSection(&g_lock);
        sb_free(&b);
        respond_json_err(r->sock, 404, "Watchlist not found");
        return;
    }
    sb_add(&b, "{\"server\":");
    wl_server_json(&b);
    sb_add(&b, ",\"data\":");
    if (want_ids) {
        sb_ch(&b, '{');
        sb_kv_ll(&b, "id", id, 0);
        sb_kv_str(&b, "name", v.name, 1);
        sb_add(&b, ",\"items\":[");
        for (int i = 0; i < v.id_count; i++) {
            if (i) sb_ch(&b, ',');
            json_escape(&b, v.ids[i]);
        }
        sb_add(&b, "]}");
    } else {
        wl_dto_json(&b, &v, 1, 0);
    }
    sb_add(&b, "}");
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_create(Req *r, Session *sess) {
    const char *body = r->body ? r->body : "";
    char name[128] = "", desc[256] = "", allowed[16] = "", order[24] = "custom";
    if (!ss_json_str_field(body, "name", name, sizeof(name)) || !name[0]) {
        respond_json_err(r->sock, 400, "Name is required");
        return;
    }
    sanitize_field(name, sizeof(name), name);
    if (!name[0]) { respond_json_err(r->sock, 400, "Name is required"); return; }
    ss_json_str_field(body, "description", desc, sizeof(desc));
    sanitize_field(desc, sizeof(desc), desc);
    int is_public = 0;
    ss_json_bool_field(body, "isPublic", &is_public);
    if (ss_json_str_field(body, "allowedItemType", allowed, sizeof(allowed))) {
        if (!streqi(allowed, "Movie") && !streqi(allowed, "Series") && !streqi(allowed, "Episode")) allowed[0] = 0;
    }
    if (ss_json_str_field(body, "defaultSortOrder", order, sizeof(order))) {
        if (!streqi(order, "custom") && !streqi(order, "name") && !streqi(order, "dateAdded") && !streqi(order, "releaseDate")) copy_str(order, sizeof(order), "custom");
    } else copy_str(order, sizeof(order), "custom");
    WatchlistView v;
    int err = 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    if (watchlist_user_find_name_locked(sess ? sess->user_id : "", name) >= 0) {
        err = 409;
    } else if (g_watchlist_count >= TSERVER_MAX_WATCHLISTS) {
        err = 500;
    } else {
        int id = 1;
        for (int i = 0; i < g_watchlist_count; i++) if (g_watchlists[i].id >= id) id = g_watchlists[i].id + 1;
        UserWatchlist *w = &g_watchlists[g_watchlist_count++];
        memset(w, 0, sizeof(*w));
        w->id = id;
        copy_str(w->name, sizeof(w->name), name);
        copy_str(w->description, sizeof(w->description), desc);
        w->is_public = is_public;
        copy_str(w->allowed_item_type, sizeof(w->allowed_item_type), allowed);
        copy_str(w->default_sort_order, sizeof(w->default_sort_order), order);
        w->created_at = (int64_t)time(NULL);
        w->updated_at = w->created_at;
        copy_str(w->user_id, sizeof(w->user_id), sess ? sess->user_id : "");
        save_watchlists_locked();
        watchlist_view_from_user_locked(w, &v);
        sb_add(&b, "{\"data\":");
        wl_dto_json(&b, &v, 0, 0);
        sb_ch(&b, '}');
    }
    LeaveCriticalSection(&g_lock);
    if (err == 409) { sb_free(&b); respond_json_err(r->sock, 409, "A watchlist with that name exists"); return; }
    if (err) { sb_free(&b); respond_json_err(r->sock, err, "Could not create watchlist"); return; }
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_patch(Req *r, Session *sess, int id) {
    const char *body = r->body ? r->body : "";
    WatchlistView v;
    int err = 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    int ui = watchlist_user_find_locked(id);
    if (ui < 0) {
        int is_coll = collection_find_numeric_locked(id, NULL) != NULL;
        err = is_coll ? 403 : 404;
    } else if (sess && strcmp(g_watchlists[ui].user_id, sess->user_id) != 0) {
        err = 403;
    } else {
        UserWatchlist *w = &g_watchlists[ui];
        char tmp[256];
        if (ss_json_key_present(body, "name")) {
            ss_json_str_field(body, "name", tmp, sizeof(tmp));
            sanitize_field(tmp, sizeof(tmp), tmp);
            if (!tmp[0]) err = 400;
            else if (watchlist_user_find_name_locked(w->user_id, tmp) >= 0 && !streqi(w->name, tmp)) err = 409;
            else copy_str(w->name, sizeof(w->name), tmp);
        }
        if (!err && ss_json_key_present(body, "description")) {
            tmp[0] = 0;
            ss_json_str_field(body, "description", tmp, sizeof(tmp));
            sanitize_field(tmp, sizeof(tmp), tmp);
            copy_str(w->description, sizeof(w->description), tmp);
        }
        if (!err && ss_json_key_present(body, "isPublic")) {
            int val = 0;
            if (ss_json_bool_field(body, "isPublic", &val)) w->is_public = val;
        }
        if (!err && ss_json_key_present(body, "allowedItemType")) {
            tmp[0] = 0;
            ss_json_str_field(body, "allowedItemType", tmp, sizeof(tmp));
            if (streqi(tmp, "Movie") || streqi(tmp, "Series") || streqi(tmp, "Episode")) copy_str(w->allowed_item_type, sizeof(w->allowed_item_type), tmp);
            else w->allowed_item_type[0] = 0;
        }
        if (!err && ss_json_key_present(body, "defaultSortOrder")) {
            tmp[0] = 0;
            ss_json_str_field(body, "defaultSortOrder", tmp, sizeof(tmp));
            if (streqi(tmp, "custom") || streqi(tmp, "name") || streqi(tmp, "dateAdded") || streqi(tmp, "releaseDate")) copy_str(w->default_sort_order, sizeof(w->default_sort_order), tmp);
            else copy_str(w->default_sort_order, sizeof(w->default_sort_order), "custom");
        }
        if (!err) {
            w->updated_at = (int64_t)time(NULL);
            save_watchlists_locked();
            watchlist_view_from_user_locked(w, &v);
            sb_add(&b, "{\"data\":");
            wl_dto_json(&b, &v, 0, 0);
            sb_ch(&b, '}');
        }
    }
    LeaveCriticalSection(&g_lock);
    if (err) {
        sb_free(&b);
        respond_json_err(r->sock, err, err == 403 ? "Watchlist is read-only" : (err == 409 ? "A watchlist with that name exists" : (err == 400 ? "Name is required" : "Watchlist not found")));
        return;
    }
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_delete(Req *r, Session *sess, int id) {
    int err = 0;
    EnterCriticalSection(&g_lock);
    int ui = watchlist_user_find_locked(id);
    if (ui < 0) {
        err = collection_find_numeric_locked(id, NULL) ? 403 : 404;
    } else if (sess && strcmp(g_watchlists[ui].user_id, sess->user_id) != 0) {
        err = 403;
    } else {
        int out = 0;
        for (int i = 0; i < g_watchlist_item_count; i++) {
            if (g_watchlist_items[i].watchlist_id != id) g_watchlist_items[out++] = g_watchlist_items[i];
        }
        g_watchlist_item_count = out;
        for (int i = ui; i + 1 < g_watchlist_count; i++) g_watchlists[i] = g_watchlists[i + 1];
        g_watchlist_count--;
        save_watchlists_locked();
    }
    LeaveCriticalSection(&g_lock);
    if (err) { respond_json_err(r->sock, err, err == 403 ? "Promoted watchlists are read-only" : "Watchlist not found"); return; }
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"success\":true}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_add_item(Req *r, Session *sess, int id) {
    const char *body = r->body ? r->body : "";
    char item_id[64] = "";
    ss_json_str_field(body, "itemId", item_id, sizeof(item_id));
    char *ip = item_id;
    while (*ip == ' ') ip++;
    char clean_id[40];
    copy_str(clean_id, sizeof(clean_id), ip);
    int err = 0, pos = 0;
    int64_t added_at = (int64_t)time(NULL);
    WatchlistItemEntry existing;
    int has_existing = 0;
    SB b;
    sb_init(&b);
    EnterCriticalSection(&g_lock);
    int ui = watchlist_user_find_locked(id);
    if (ui < 0) {
        err = collection_find_numeric_locked(id, NULL) ? 403 : 404;
    } else if (sess && strcmp(g_watchlists[ui].user_id, sess->user_id) != 0) {
        err = 403;
    } else if (strlen(clean_id) != 32) {
        err = 400;
    } else {
        Item check;
        if (!copy_item_locked(clean_id, &check)) err = 404;
    }
    if (!err) {
        for (int i = 0; i < g_watchlist_item_count; i++) {
            if (g_watchlist_items[i].watchlist_id == id && streqi(g_watchlist_items[i].item_id, clean_id)) {
                existing = g_watchlist_items[i];
                has_existing = 1;
                break;
            }
        }
        if (has_existing) {
            pos = existing.position;
            added_at = existing.added_at;
        } else if (g_watchlist_item_count >= TSERVER_MAX_WATCHLIST_ITEMS) {
            err = 500;
        } else {
            pos = 1;
            for (int i = 0; i < g_watchlist_item_count; i++) {
                if (g_watchlist_items[i].watchlist_id == id && g_watchlist_items[i].position >= pos) pos = g_watchlist_items[i].position + 1;
            }
            WatchlistItemEntry *e = &g_watchlist_items[g_watchlist_item_count++];
            e->watchlist_id = id;
            copy_str(e->item_id, sizeof(e->item_id), clean_id);
            e->position = pos;
            e->added_at = added_at;
            save_watchlists_locked();
        }
    }
    LeaveCriticalSection(&g_lock);
    if (err) {
        sb_free(&b);
        const char *msg = err == 403 ? "Promoted watchlists are read-only" : (err == 404 ? "Item not found" : (err == 400 ? "Invalid item id" : "Could not add item"));
        respond_json_err(r->sock, err, msg);
        return;
    }
    char added_iso[40];
    iso_time((time_t)added_at, added_iso, sizeof(added_iso));
    sb_add(&b, "{\"data\":{");
    sb_kv_ll(&b, "id", (long long)(id * 100000 + pos), 0);
    sb_kv_ll(&b, "watchlistId", id, 1);
    sb_kv_str(&b, "itemId", clean_id, 1);
    sb_kv_ll(&b, "position", pos, 1);
    sb_kv_str(&b, "addedAt", added_iso, 1);
    sb_add(&b, "}}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void ss_watchlist_remove_item(Req *r, Session *sess, int id, const char *item_id) {
    int err = 0;
    EnterCriticalSection(&g_lock);
    int ui = watchlist_user_find_locked(id);
    if (ui < 0) {
        err = collection_find_numeric_locked(id, NULL) ? 403 : 404;
    } else if (sess && strcmp(g_watchlists[ui].user_id, sess->user_id) != 0) {
        err = 403;
    } else {
        int out = 0;
        for (int i = 0; i < g_watchlist_item_count; i++) {
            if (g_watchlist_items[i].watchlist_id == id && streqi(g_watchlist_items[i].item_id, item_id)) continue;
            g_watchlist_items[out++] = g_watchlist_items[i];
        }
        g_watchlist_item_count = out;
        save_watchlists_locked();
    }
    LeaveCriticalSection(&g_lock);
    if (err) { respond_json_err(r->sock, err, err == 403 ? "Promoted watchlists are read-only" : "Watchlist not found"); return; }
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"success\":true}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void handle_streamystats_api(Req *r, char segs[TSERVER_MAX_SEGS][256], int nseg) {
    Session sess;
    if (!auth_session(r, &sess)) return;
    if (nseg >= 2 && streqi(segs[1], "search") && nseg == 2) {
        if (!streqi(r->method, "GET")) { respond_json_err(r->sock, 405, "Method not allowed"); return; }
        handle_streamystats_search(r);
        return;
    }
    if (nseg >= 2 && streqi(segs[1], "recommendations") && nseg == 2) {
        if (!streqi(r->method, "GET")) { respond_json_err(r->sock, 405, "Method not allowed"); return; }
        handle_streamystats_recommendations(r, &sess);
        return;
    }
    if (nseg >= 2 && streqi(segs[1], "watchlists")) {
        if (nseg == 2) {
            if (streqi(r->method, "GET")) { ss_list_watchlists(r, &sess, 0); return; }
            if (streqi(r->method, "POST")) { ss_watchlist_create(r, &sess); return; }
            respond_json_err(r->sock, 405, "Method not allowed");
            return;
        }
        if (nseg == 3 && streqi(segs[2], "promoted")) {
            if (streqi(r->method, "GET")) { ss_list_watchlists(r, &sess, 1); return; }
            respond_json_err(r->sock, 405, "Method not allowed");
            return;
        }
        int wl_id = 0;
        if (!st_parse_positive_int(segs[2], &wl_id)) {
            respond_json_err(r->sock, 404, "Watchlist not found");
            return;
        }
        if (nseg == 3) {
            if (streqi(r->method, "GET")) { ss_watchlist_detail(r, &sess, wl_id); return; }
            if (streqi(r->method, "PATCH")) { ss_watchlist_patch(r, &sess, wl_id); return; }
            if (streqi(r->method, "DELETE")) { ss_watchlist_delete(r, &sess, wl_id); return; }
            respond_json_err(r->sock, 405, "Method not allowed");
            return;
        }
        if (nseg == 4 && streqi(segs[3], "items")) {
            if (streqi(r->method, "POST")) { ss_watchlist_add_item(r, &sess, wl_id); return; }
            respond_json_err(r->sock, 405, "Method not allowed");
            return;
        }
        if (nseg == 5 && streqi(segs[3], "items")) {
            if (streqi(r->method, "DELETE")) { ss_watchlist_remove_item(r, &sess, wl_id, segs[4]); return; }
            respond_json_err(r->sock, 405, "Method not allowed");
            return;
        }
    }
    respond_json_err(r->sock, 404, "Streamystats endpoint not found");
}

static void respond_show_children(Req *r, const char *series_id, int episodes_mode) {
    char season_filter[64] = "";
    req_query(r, "seasonId", season_filter, sizeof(season_filter));
    int season_num = -1;
    char season_buf[32] = "";
    if (req_query(r, "season", season_buf, sizeof(season_buf)) && season_buf[0]) season_num = atoi(season_buf);
    int start = 0, limit = 0;
    char buf[64];
    if (req_query(r, "startIndex", buf, sizeof(buf))) start = atoi(buf);
    if (req_query(r, "limit", buf, sizeof(buf))) limit = atoi(buf);
    const Item **list = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 16));
    if (!list) { respond_json_err(r->sock, 500, "out of memory"); return; }
    int n = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count; i++) {
        const Item *it = &g_items[i];
        if (episodes_mode) {
            if (it->type != 3 || strcmp(it->series_id, series_id) != 0) continue;
            if (season_filter[0] && strcmp(it->season_id, season_filter) != 0) continue;
            if (season_num >= 0 && it->season_num != season_num) continue;
        } else {
            if (it->type != 2 || strcmp(it->series_id, series_id) != 0) continue;
        }
        list[n++] = it;
    }
    if (episodes_mode) {
        for (int i = 1; i < n; i++) {
            const Item *key = list[i];
            int j = i - 1;
            while (j >= 0 && (list[j]->season_num > key->season_num ||
                              (list[j]->season_num == key->season_num && list[j]->ep_num > key->ep_num))) {
                list[j + 1] = list[j];
                j--;
            }
            list[j + 1] = key;
        }
    } else {
        for (int i = 1; i < n; i++) {
            const Item *key = list[i];
            int j = i - 1;
            while (j >= 0 && list[j]->season_num > key->season_num) {
                list[j + 1] = list[j];
                j--;
            }
            list[j + 1] = key;
        }
    }
    int total = n;
    if (episodes_mode) {
        char start_item[64] = "";
        if (req_query(r, "startItemId", start_item, sizeof(start_item)) && start_item[0]) {
            for (int i = 0; i < n; i++) {
                if (streqi(list[i]->id, start_item)) { start = i; break; }
            }
        }
    }
    if (start < 0) start = 0;
    if (start > n) start = n;
    int take = n - start;
    if (limit > 0 && take > limit) take = limit;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        item_dto_json(&b, list[start + i], 0);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", total, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    LeaveCriticalSection(&g_lock);
    free(list);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static int item_started_or_played_locked(const char *id, int *played_out, int64_t *last_out) {
    int played = 0;
    int64_t pos = 0, last = 0;
    for (int k = 0; k < g_state_count; k++) {
        if (strcmp(g_states[k].item_id, id) == 0) {
            played = g_states[k].played;
            pos = g_states[k].position_ticks;
            last = g_states[k].last_played;
            break;
        }
    }
    if (played_out) *played_out = played;
    if (last_out) *last_out = last;
    return played || pos > 0;
}

static void respond_next_up(Req *r) {
    char buf[64];
    int start = 0, limit = 10;
    if (req_query(r, "startIndex", buf, sizeof(buf))) start = atoi(buf);
    if (req_query(r, "limit", buf, sizeof(buf))) { int v = atoi(buf); if (v > 0) limit = v; }
    char series_filter[64] = "";
    req_query(r, "seriesId", series_filter, sizeof(series_filter));
    const Item **queue = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 16));
    if (!queue) { respond_json_err(r->sock, 500, "out of memory"); return; }
    int qn = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_item_count; i++) {
        const Item *series = &g_items[i];
        if (series->type != 1) continue;
        if (series_filter[0] && strcmp(series->id, series_filter) != 0) continue;
        const Item **eps = (const Item **)malloc(sizeof(Item *) * (size_t)(g_item_count + 1));
        if (!eps) continue;
        int en = 0;
        for (int j = 0; j < g_item_count; j++) {
            const Item *ep = &g_items[j];
            if (ep->type == 3 && strcmp(ep->series_id, series->id) == 0) eps[en++] = ep;
        }
        for (int a = 1; a < en; a++) {
            const Item *key = eps[a];
            int b = a - 1;
            while (b >= 0 && (eps[b]->season_num > key->season_num ||
                              (eps[b]->season_num == key->season_num && eps[b]->ep_num > key->ep_num))) {
                eps[b + 1] = eps[b];
                b--;
            }
            eps[b + 1] = key;
        }
        int last_idx = -1;
        for (int a = 0; a < en; a++) {
            int played = 0;
            if (item_started_or_played_locked(eps[a]->id, &played, NULL)) last_idx = a;
        }
        if (last_idx >= 0) {
            for (int a = last_idx + 1; a < en; a++) {
                int played = 0;
                item_started_or_played_locked(eps[a]->id, &played, NULL);
                if (!played) {
                    queue[qn++] = eps[a];
                    break;
                }
            }
        } else if (series_filter[0] && en > 0) {
            /* Series details "Play"/Next Up starts with the first episode. */
            queue[qn++] = eps[0];
        }
        free(eps);
    }
    if (start < 0) start = 0;
    if (start > qn) start = qn;
    int take = qn - start;
    if (take > limit) take = limit;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"Items\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        item_dto_json(&b, queue[start + i], 0);
    }
    sb_add(&b, "],");
    sb_kv_ll(&b, "TotalRecordCount", qn, 0);
    sb_ch(&b, ',');
    sb_kv_ll(&b, "StartIndex", start, 0);
    sb_ch(&b, '}');
    LeaveCriticalSection(&g_lock);
    free(queue);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_cultures(Req *r) {
    SB b;
    sb_init(&b);
    sb_add(&b, "[{\"Name\":\"en-US\",\"DisplayName\":\"English\",\"TwoLetterISOLanguageName\":\"en\",\"ThreeLetterISOLanguageName\":\"eng\"},");
    sb_add(&b, "{\"Name\":\"en-GB\",\"DisplayName\":\"English (UK)\",\"TwoLetterISOLanguageName\":\"en\",\"ThreeLetterISOLanguageName\":\"eng\"},");
    sb_add(&b, "{\"Name\":\"de-DE\",\"DisplayName\":\"Deutsch\",\"TwoLetterISOLanguageName\":\"de\",\"ThreeLetterISOLanguageName\":\"deu\"},");
    sb_add(&b, "{\"Name\":\"es-ES\",\"DisplayName\":\"Espa\\u00f1ol\",\"TwoLetterISOLanguageName\":\"es\",\"ThreeLetterISOLanguageName\":\"spa\"},");
    sb_add(&b, "{\"Name\":\"fr-FR\",\"DisplayName\":\"Fran\\u00e7ais\",\"TwoLetterISOLanguageName\":\"fr\",\"ThreeLetterISOLanguageName\":\"fra\"},");
    sb_add(&b, "{\"Name\":\"ja-JP\",\"DisplayName\":\"\\u65e5\\u672c\\u8a9e\",\"TwoLetterISOLanguageName\":\"ja\",\"ThreeLetterISOLanguageName\":\"jpn\"}]");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_system_info_public(Req *r, int full) {
    ServeCfg cfg;
    EnterCriticalSection(&g_lock);
    cfg = g_cfg;
    LeaveCriticalSection(&g_lock);
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "ServerName", cfg.server_name, 0);
    sb_kv_str(&b, "Version", "10.11.11", 1);
    sb_kv_str(&b, "ProductName", "Jellyfin Server", 1);
    sb_kv_str(&b, "OperatingSystem", "Windows", 1);
    sb_kv_str(&b, "Id", cfg.server_id, 1);
    sb_add(&b, ",\"StartupWizardCompleted\":true,\"HasPendingRestart\":false,\"IsShuttingDown\":false,\"SupportsLibraryMonitor\":false");
    sb_kv_ll(&b, "WebSocketPortNumber", cfg.port, 1);
    char local[256];
    snprintf(local, sizeof(local), "http://localhost:%d", cfg.port);
    sb_kv_str(&b, "LocalAddress", local, 1);
    sb_kv_str(&b, "ServerVersion", "10.11.11", 1);
    if (full) {
        /* Privacy: never disclose local filesystem paths to remote clients. */
        sb_kv_str(&b, "DataPath", "", 1);
        sb_kv_str(&b, "LogPath", "", 1);
        sb_kv_str(&b, "ConfigurationPath", "", 1);
        sb_kv_str(&b, "ItemsByNamePath", "", 1);
        sb_kv_str(&b, "CachePath", "", 1);
        sb_kv_str(&b, "MetadataPath", "", 1);
        sb_kv_ll(&b, "LibraryMonitorDelay", 60, 1);
        sb_kv_ll(&b, "LibraryUpdateDuration", 30, 1);
        sb_add(&b, ",\"CompletedInstallations\":[]");
    }
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_user_configuration(Req *r) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"AudioLanguagePreference\":\"\",\"PlayDefaultAudioTrack\":true,\"SubtitleLanguagePreference\":\"\",\"DisplayMissingEpisodes\":false,\"GroupedFolders\":[],\"SubtitleMode\":\"Default\",\"DisplayCollectionsView\":false,\"EnableLocalPassword\":false,\"OrderedViews\":[],\"LatestItemsExcludes\":[],\"MyMediaExcludes\":[],\"HidePlayedInLatest\":false,\"RememberAudioSelections\":true,\"RememberSubtitleSelections\":true,\"EnableNextEpisodeAutoPlay\":true}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void respond_display_preferences(Req *r, const char *display_id) {
    char client[128] = "";
    req_query(r, "client", client, sizeof(client));
    char key[300];
    display_pref_key(display_id, client, key, sizeof(key));
    char stored[12288] = "";
    EnterCriticalSection(&g_lock);
    DisplayPref *d = display_pref_find_locked(key);
    if (d) copy_str(stored, sizeof(stored), d->json);
    LeaveCriticalSection(&g_lock);
    if (stored[0]) {
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, stored, strlen(stored), 0, 0);
        return;
    }
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "Id", display_id, 0);
    sb_kv_str(&b, "Client", client, 1);
    sb_kv_bool(&b, "RememberIndexing", 0, 1);
    sb_kv_ll(&b, "PrimaryImageHeight", 0, 1);
    sb_kv_ll(&b, "PrimaryImageWidth", 0, 1);
    sb_add(&b, ",\"CustomPrefs\":{}");
    sb_kv_str(&b, "ScrollDirection", "Horizontal", 1);
    sb_kv_bool(&b, "ShowBackdrop", 0, 1);
    sb_kv_bool(&b, "RememberSorting", 0, 1);
    sb_kv_str(&b, "SortOrder", "Ascending", 1);
    sb_kv_bool(&b, "ShowSidebar", 0, 1);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void handle_display_preferences_update(Req *r, const char *display_id) {
    if (!r->body || !r->body[0]) { respond_empty(r->sock, 204); return; }
    char client[128] = "";
    req_query(r, "client", client, sizeof(client));
    char key[300];
    display_pref_key(display_id, client, key, sizeof(key));
    char clean[12288];
    copy_str(clean, sizeof(clean), r->body);
    for (char *p = clean; *p; p++) {
        if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';
    }
    EnterCriticalSection(&g_lock);
    DisplayPref *d = display_pref_find_locked(key);
    if (!d && g_display_pref_count < TSERVER_MAX_DISPLAY_PREFS) {
        d = &g_display_prefs[g_display_pref_count++];
        memset(d, 0, sizeof(*d));
        copy_str(d->key, sizeof(d->key), key);
    }
    if (d) {
        copy_str(d->json, sizeof(d->json), clean);
        save_display_prefs_locked();
    }
    LeaveCriticalSection(&g_lock);
    respond_empty(r->sock, 204);
}

static int parse_device_headers(const Req *r, char *client, size_t ccap, char *device, size_t dcap,
                                char *device_id, size_t idcap, char *version, size_t vcap) {
    char h[2048];
    client[0] = device[0] = device_id[0] = version[0] = 0;
    if (req_header(r, "X-Emby-Authorization", h, sizeof(h)) ||
        req_header(r, "Authorization", h, sizeof(h))) {
        extract_device_from_auth_header(h, client, ccap, device, dcap, device_id, idcap, version, vcap);
    }
    if (!device_id[0] && req_header(r, "X-Emby-Device-Id", h, sizeof(h))) copy_str(device_id, idcap, h);
    if (!device[0] && req_header(r, "X-Emby-Device-Name", h, sizeof(h))) copy_str(device, dcap, h);
    if (!client[0] && req_header(r, "X-Emby-Client", h, sizeof(h))) copy_str(client, ccap, h);
    if (!client[0]) {
        if (req_header(r, "User-Agent", h, sizeof(h))) {
            char *sp = strchr(h, '/');
            if (sp) *sp = 0;
            copy_str(client, ccap, h[0] ? h : "Streamyfin");
        } else copy_str(client, ccap, "Streamyfin");
    }
    if (!device[0]) copy_str(device, dcap, client);
    return 1;
}

static void handle_auth_login(Req *r) {
    char username[64] = "", password[64] = "";
    if (!r->body) { respond_json_err(r->sock, 400, "Missing request body"); return; }
    json_str_value(r->body, "Username", username, sizeof(username));
    json_str_value(r->body, "Pw", password, sizeof(password));
    ServeCfg cfg;
    EnterCriticalSection(&g_lock);
    cfg = g_cfg;
    LeaveCriticalSection(&g_lock);
    int64_t now_l = (int64_t)time(NULL);
    int locked = login_locked_for(r->remote_ip, now_l);
    if (locked > 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Too many failed attempts - try again in %d seconds", locked);
        char hdr[64];
        snprintf(hdr, sizeof(hdr), "Retry-After: %d", locked);
        SB eb;
        sb_init(&eb);
        sb_add(&eb, "{\"error\":");
        sb_jstr(&eb, msg);
        sb_ch(&eb, '}');
        send_response_raw(r->sock, 429, "application/json; charset=utf-8", hdr, eb.p ? eb.p : "{}", eb.n, 0, 0);
        sb_free(&eb);
        return;
    }
    if (!streqi(username, cfg.username) || !password_matches(&cfg, password)) {
        login_record_failure(r->remote_ip, now_l);
        respond_json_err(r->sock, 401, "Invalid username or password");
        return;
    }
    login_clear_failures(r->remote_ip);
    char client[64], device[128], device_id[128], version[32];
    parse_device_headers(r, client, sizeof(client), device, sizeof(device), device_id, sizeof(device_id), version, sizeof(version));
    char uid[33];
    compute_user_id(cfg.username, uid);
    Session sess;
    int session_ok = 0;
    EnterCriticalSection(&g_lock);
    Session *s = session_for_login_locked(cfg.username, uid, device_id, client, device, version, r->remote_ip);
    if (s) { sess = *s; session_ok = 1; }
    save_tokens_locked();
    LeaveCriticalSection(&g_lock);
    if (!session_ok) { respond_json_err(r->sock, 500, "Session table full"); return; }
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"User\":");
    user_dto_json(&b, cfg.username);
    sb_add(&b, ",\"SessionInfo\":");
    session_dto_json(&b, &sess, 1);
    sb_add(&b, ",\"AccessToken\":");
    sb_jstr(&b, sess.token);
    sb_add(&b, ",\"ServerId\":");
    sb_jstr(&b, cfg.server_id);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void handle_played_favorite(Req *r, const char *item_id, int favorite_op, int delete_op) {
    Item it;
    int exists;
    int is_collection = 0;
    EnterCriticalSection(&g_lock);
    exists = copy_item_locked(item_id, &it);
    if (!exists && favorite_op) {
        is_collection = collection_find_locked(item_id) != NULL;
        exists = is_collection;
    }
    if (exists) {
        int is_new = 0;
        UserState *st = state_find_or_add(item_id, &is_new);
        if (st) {
            if (favorite_op) st->favorite = delete_op ? 0 : 1;
            else if (!is_collection) {
                st->played = delete_op ? 0 : 1;
                if (!delete_op) st->position_ticks = 0;
                st->last_played = (int64_t)time(NULL);
                if (!delete_op) history_append_item(&it, "played", NULL, 0, 0, 1);
            }
            save_states_locked();
            if (favorite_op) load_collections_locked();
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!exists) { respond_json_err(r->sock, 404, "Item not found"); return; }
    respond_user_item_data(r, item_id);
}

static void handle_item_user_data_update(Req *r, const char *item_id) {
    Item it;
    int exists;
    int is_collection = 0;
    EnterCriticalSection(&g_lock);
    exists = copy_item_locked(item_id, &it);
    if (!exists) {
        is_collection = collection_find_locked(item_id) != NULL;
        exists = is_collection;
    }
    if (exists) {
        int is_new = 0;
        UserState *st = state_find_or_add(item_id, &is_new);
        if (st) {
            if (r->body) {
                int64_t pos = 0;
                int bval = 0;
                if (json_i64_value(r->body, "PlaybackPositionTicks", &pos)) st->position_ticks = pos;
                if (json_bool_value(r->body, "Played", &bval)) st->played = bval;
                if (json_bool_value(r->body, "IsPlayed", &bval)) st->played = bval;
                if (json_bool_value(r->body, "IsFavorite", &bval)) st->favorite = bval;
                st->last_played = (int64_t)time(NULL);
            }
            save_states_locked();
            if (is_collection) load_collections_locked();
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!exists) { respond_json_err(r->sock, 404, "Item not found"); return; }
    respond_user_item_data(r, item_id);
}

static void update_session_playback(Req *r, Session *sess, int kind) {
    /* kind 0 start, 1 progress, 2 stopped */
    char item_id[64] = "", item_name[256] = "";
    int64_t pos = 0;
    int paused = 0;
    if (r->body) {
        json_str_value(r->body, "ItemId", item_id, sizeof(item_id));
        normalize_uuids_in_place(item_id);
        json_i64_value(r->body, "PositionTicks", &pos);
        json_bool_value(r->body, "IsPaused", &paused);
    }
    if (!item_id[0]) copy_str(item_id, sizeof(item_id), sess->item_id);
    if (!item_id[0]) { respond_empty(r->sock, 204); return; }
    Item it;
    int has;
    EnterCriticalSection(&g_lock);
    has = copy_item_locked(item_id, &it);
    if (has) copy_str(item_name, sizeof(item_name), it.name);
    int sidx = session_find_token_locked(sess->token);
    if (sidx >= 0) {
        Session *s = &g_sessions[sidx];
        int64_t now_ts = (int64_t)time(NULL);
        if (kind == 0) {
            copy_str(s->item_id, sizeof(s->item_id), item_id);
            copy_str(s->item_name, sizeof(s->item_name), item_name);
            s->playing = 1;
            s->paused = paused;
            s->playback_start = now_ts;
            s->position_ticks = pos;
            s->hist_last_pos = pos;
            s->hist_last_ts = now_ts;
            if (has) history_append_item(&it, "start", s, 0, pos, 0);
        } else if (kind == 1) {
            int changed_item = (!s->item_id[0] || strcmp(s->item_id, item_id) != 0);
            if (changed_item) {
                copy_str(s->item_id, sizeof(s->item_id), item_id);
                copy_str(s->item_name, sizeof(s->item_name), item_name);
                s->hist_last_pos = pos;
                s->hist_last_ts = now_ts;
            }
            s->playing = 1;
            s->paused = paused;
            int64_t watched = 0;
            if (!changed_item && s->hist_last_ts > 0 && pos > s->hist_last_pos) {
                int64_t delta = pos - s->hist_last_pos;
                if (delta > 6000LL * 10000000LL) delta = 6000LL * 10000000LL;
                watched = delta / 10000000LL;
            }
            if (changed_item || pos > s->hist_last_pos) s->hist_last_pos = pos;
            s->hist_last_ts = now_ts;
            s->position_ticks = pos;
            if (has && watched > 0) {
                int comp = 0;
                if (it.meta_runtime_ticks > 0 && pos > 0 && pos * 10 >= it.meta_runtime_ticks * 9) comp = 1;
                history_append_item(&it, "progress", s, watched, pos, comp);
            }
        } else {
            int64_t watched = 0;
            if (s->hist_last_ts > 0 && pos > s->hist_last_pos) {
                int64_t delta = pos - s->hist_last_pos;
                if (delta > 6000LL * 10000000LL) delta = 6000LL * 10000000LL;
                watched = delta / 10000000LL;
            }
            s->playing = 0;
            s->paused = 0;
            s->position_ticks = pos;
            if (has) {
                int comp = 0;
                if (it.meta_runtime_ticks > 0 && pos > 0 && pos * 10 >= it.meta_runtime_ticks * 9) comp = 1;
                history_append_item(&it, "stop", s, watched, pos, comp);
            }
            s->item_id[0] = 0;
            s->item_name[0] = 0;
            s->hist_last_pos = 0;
            s->hist_last_ts = 0;
        }
        s->last_seen = now_ts;
    }
    if (has) {
        int is_new = 0;
        UserState *st = state_find_or_add(item_id, &is_new);
        if (st) {
            st->position_ticks = pos;
            st->last_played = (int64_t)time(NULL);
            if ((kind == 1 || kind == 2) && pos > 0 && it.meta_runtime_ticks > 0 &&
                pos * 10 >= it.meta_runtime_ticks * 9) {
                st->played = 1;
            }
            save_states_locked();
        }
    }
    LeaveCriticalSection(&g_lock);
    respond_empty(r->sock, 204);
}

static unsigned char *sha1_bytes(const unsigned char *data, size_t len) {
    static unsigned char digest[20];
    BCRYPT_ALG_HANDLE alg = NULL;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, NULL, 0) != 0) return NULL;
    NTSTATUS st = BCryptHash(alg, NULL, 0, (PUCHAR)data, (ULONG)len, digest, 20);
    BCryptCloseAlgorithmProvider(alg, 0);
    return st == 0 ? digest : NULL;
}

static void base64_encode(const unsigned char *in, size_t len, char *out, size_t cap) {
    static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < len && o + 5 < cap; i += 3) {
        unsigned int v = (unsigned int)in[i] << 16;
        if (i + 1 < len) v |= (unsigned int)in[i + 1] << 8;
        if (i + 2 < len) v |= (unsigned int)in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? tbl[v & 63] : '=';
    }
    if (cap) out[o < cap ? o : cap - 1] = 0;
}

static void ws_send_text(SOCKET sock, const char *text);

static int ws_recv_full(SOCKET sock, unsigned char *buf, size_t need) {
    size_t done = 0;
    while (done < need) {
        if (g_stop_flag) return 0;
        int got = recv(sock, (char *)buf + done, (int)(need - done), 0);
        if (got > 0) { done += (size_t)got; continue; }
        if (got == 0) return 0;
        int err = WSAGetLastError();
        if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK || err == WSAEINTR) continue;
        return 0;
    }
    return 1;
}

static void handle_websocket(Req *r, Session *sess) {
    char key[256];
    if (!req_header(r, "Sec-WebSocket-Key", key, sizeof(key)) || !key[0]) {
        respond_json_err(r->sock, 400, "Missing Sec-WebSocket-Key");
        return;
    }
    char combined[512];
    snprintf(combined, sizeof(combined), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    unsigned char *digest = sha1_bytes((const unsigned char *)combined, strlen(combined));
    if (!digest) { respond_json_err(r->sock, 500, "SHA1 unavailable"); return; }
    char accept[64];
    base64_encode(digest, 20, accept, sizeof(accept));
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    if (!send_all(r->sock, head, (size_t)n)) return;
    EnterCriticalSection(&g_lock);
    int idx = session_find_token_locked(sess->token);
    if (idx >= 0) {
        g_sessions[idx].ws_active = 1;
        g_sessions[idx].last_seen = (int64_t)time(NULL);
        g_sessions[idx].ws_sock = r->sock;
        g_sessions[idx].ws_has_sock = 1;
    }
    LeaveCriticalSection(&g_lock);
    DWORD timeout = 1000;
    setsockopt(r->sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    {
        char msgid[33];
        random_hex(msgid, 32);
        char hello[192];
        snprintf(hello, sizeof(hello),
                 "{\"MessageType\":\"ForceKeepAlive\",\"MessageId\":\"%s\",\"Data\":60}", msgid);
        ws_send_text(r->sock, hello);
    }
    unsigned char buf[65536];
    for (;;) {
        if (g_stop_flag) break;
        if (!ws_recv_full(r->sock, buf, 2)) break;
        unsigned char b0 = buf[0], b1 = buf[1];
        int opcode = b0 & 0x0f;
        int masked = (b1 & 0x80) != 0;
        unsigned long long plen = b1 & 0x7f;
        if (plen == 126) {
            unsigned char ext[2];
            if (!ws_recv_full(r->sock, ext, 2)) break;
            plen = ((unsigned long long)ext[0] << 8) | ext[1];
        } else if (plen == 127) {
            unsigned char ext[8];
            if (!ws_recv_full(r->sock, ext, 8)) break;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | ext[i];
        }
        if (plen > sizeof(buf)) break;
        unsigned char mask[4] = {0};
        if (masked && !ws_recv_full(r->sock, mask, 4)) break;
        size_t need = (size_t)plen;
        if (need > 0 && !ws_recv_full(r->sock, buf, need)) break;
        if (masked) for (size_t i = 0; i < need; i++) buf[i] ^= mask[i & 3];
        EnterCriticalSection(&g_lock);
        int idx2 = session_find_token_locked(sess->token);
        if (idx2 >= 0) g_sessions[idx2].last_seen = (int64_t)time(NULL);
        LeaveCriticalSection(&g_lock);
        if (opcode == 0x8) break;
        if (opcode == 0x9) {
            unsigned char pong[140];
            pong[0] = 0x8A;
            size_t outlen = 2;
            if (need < 126) {
                pong[1] = (unsigned char)need;
                memcpy(pong + 2, buf, need);
                outlen = 2 + need;
            } else {
                pong[1] = 126;
                pong[2] = (unsigned char)((need >> 8) & 0xff);
                pong[3] = (unsigned char)(need & 0xff);
                memcpy(pong + 4, buf, need > 120 ? 120 : need);
                outlen = 4 + (need > 120 ? 120 : need);
            }
            send_all(r->sock, (char *)pong, outlen);
        }
    }
    EnterCriticalSection(&g_lock);
    int idx3 = session_find_token_locked(sess->token);
    if (idx3 >= 0) {
        g_sessions[idx3].ws_active = 0;
        g_sessions[idx3].last_seen = (int64_t)time(NULL);
        if (g_sessions[idx3].ws_sock == r->sock) { g_sessions[idx3].ws_has_sock = 0; g_sessions[idx3].ws_sock = 0; }
    }
    LeaveCriticalSection(&g_lock);
}

static int session_find_key_locked(const char *key) {
    if (!key || !key[0]) return -1;
    for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
        if (!g_sessions[i].used) continue;
        if (strcmp(g_sessions[i].token, key) == 0) return i;
        if (g_sessions[i].device_id[0] && strcmp(g_sessions[i].device_id, key) == 0) return i;
    }
    return -1;
}

static void ws_send_text(SOCKET sock, const char *text) {
    if (sock == INVALID_SOCKET || !text) return;
    size_t len = strlen(text);
    unsigned char hdr[10];
    int hn = 0;
    hdr[0] = 0x81;
    if (len < 126) { hdr[1] = (unsigned char)len; hn = 2; }
    else if (len < 65536) {
        hdr[1] = 126;
        hdr[2] = (unsigned char)((len >> 8) & 0xff);
        hdr[3] = (unsigned char)(len & 0xff);
        hn = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; i++) hdr[2 + i] = (unsigned char)((len >> (56 - i * 8)) & 0xff);
        hn = 10;
    }
    if (!send_all(sock, (char *)hdr, (size_t)hn)) return;
    send_all(sock, text, len);
}

static void send_session_command(const char *key, const char *cmd, long long seek_ticks) {
    if (!key || !key[0] || !cmd || !cmd[0]) return;
    if (seek_ticks < 0) seek_ticks = 0;
    SOCKET sock = INVALID_SOCKET;
    char json[512] = "";
    EnterCriticalSection(&g_lock);
    int idx = session_find_key_locked(key);
    if (idx >= 0) {
        Session *s = &g_sessions[idx];
        if (streqi(cmd, "Stop")) {
            s->playing = 0;
            s->paused = 0;
            s->item_id[0] = 0;
            s->item_name[0] = 0;
            s->position_ticks = 0;
            s->hist_last_pos = 0;
            s->hist_last_ts = 0;
        } else if (streqi(cmd, "Pause")) {
            s->paused = 1;
        } else if (streqi(cmd, "Unpause") || streqi(cmd, "Play") || streqi(cmd, "Resume")) {
            s->paused = 0;
        } else if (streqi(cmd, "Seek")) {
            s->position_ticks = (int64_t)seek_ticks;
            s->hist_last_pos = (int64_t)seek_ticks;
        }
        if (s->ws_has_sock && s->ws_sock != INVALID_SOCKET) sock = s->ws_sock;
        char msgid[33];
        random_hex(msgid, 32);
        const char *out_cmd = cmd;
        if (streqi(cmd, "Play") || streqi(cmd, "Resume")) out_cmd = "Unpause";
        if (streqi(cmd, "Seek")) {
            snprintf(json, sizeof(json), "{\"MessageType\":\"Playstate\",\"MessageId\":\"%s\",\"Data\":{\"Command\":\"Seek\",\"SeekPositionTicks\":%lld}}", msgid, seek_ticks);
        } else {
            snprintf(json, sizeof(json), "{\"MessageType\":\"Playstate\",\"MessageId\":\"%s\",\"Data\":{\"Command\":\"%s\"}}", msgid, out_cmd);
        }
        s->last_seen = (int64_t)time(NULL);
    }
    LeaveCriticalSection(&g_lock);
    if (sock != INVALID_SOCKET && json[0]) ws_send_text(sock, json);
}

static void handle_item_subroute(Req *r, const char *item_id,
                                 char segs[TSERVER_MAX_SEGS][256], int nseg, int sub_idx, Session *sess) {
    if (sub_idx >= nseg) {
        respond_item_detail(r, item_id);
        return;
    }
    const char *sub = segs[sub_idx];
    if (streqi(sub, "PlaybackInfo")) {
        respond_playback_info(r, item_id);
    } else if (streqi(sub, "Images")) {
        const char *itype = (sub_idx + 1 < nseg) ? segs[sub_idx + 1] : "";
        respond_item_image(r, item_id, itype);
    } else if (streqi(sub, "Download")) {
        Item it;
        int has;
        EnterCriticalSection(&g_lock);
        has = copy_item_locked(item_id, &it);
        LeaveCriticalSection(&g_lock);
        if (!has) { respond_json_err(r->sock, 404, "Item not found"); return; }
        serve_file_response(r, &it);
    } else if (streqi(sub, "Similar")) {
        respond_similar(r, item_id);
    } else if (streqi(sub, "Children")) {
        ItemQuery q;
        parse_item_query(r, &q);
        respond_collection_children(r, &q, item_id);
    } else if (streqi(sub, "Collections")) {
        respond_empty_query(r);
    } else if (streqi(sub, "SpecialFeatures") || streqi(sub, "LocalTrailers")) {
        respond_empty_array(r);
    } else if (streqi(sub, "Intros")) {
        respond_empty_query(r);
    } else if (streqi(sub, "InstantMix")) {
        respond_empty_query(r);
    } else if (streqi(sub, "UserData")) {
        if (streqi(r->method, "POST")) handle_item_user_data_update(r, item_id);
        else respond_user_item_data(r, item_id);
    } else {
        respond_json_err(r->sock, 404, "Unknown item endpoint");
    }
    (void)sess;
}

static void serve_subtitle_response(Req *r, const char *item_id, int index) {
    int local = index - 2;
    if (local < 0) { respond_json_err(r->sock, 404, "Subtitle index not found"); return; }
    SubEntry sub;
    int has = 0;
    EnterCriticalSection(&g_lock);
    int seen = 0;
    for (int i = 0; i < g_sub_count; i++) {
        if (strcmp(g_subs[i].item_id, item_id) != 0) continue;
        if (seen == local) { sub = g_subs[i]; has = 1; break; }
        seen++;
    }
    LeaveCriticalSection(&g_lock);
    if (!has) { respond_json_err(r->sock, 404, "Subtitle not found"); return; }
    char app_lib[1024];
    app_library_dir(app_lib, sizeof(app_lib));
    if (!path_is_under(sub.path, app_lib)) {
        respond_json_err(r->sock, 403, "Subtitle is outside the Torlink library");
        return;
    }
    char *bytes = NULL;
    size_t blen = 0;
    if (!read_file_utf8(sub.path, &bytes, &blen) || !bytes) {
        respond_json_err(r->sock, 404, "Subtitle file missing");
        return;
    }
    const char *ctype = streqi(sub.codec, "vtt") ? "text/vtt; charset=utf-8"
        : streqi(sub.codec, "ass") || streqi(sub.codec, "ssa") ? "text/x-ssa; charset=utf-8"
        : "application/x-subrip; charset=utf-8";
    int head_only = streqi(r->method, "HEAD");
    send_response_raw(r->sock, 200, ctype, NULL, bytes, blen, head_only, 0);
    free(bytes);
}

#include "torlink_peer.inc"
#include "torlink_seerr_tmdb.inc"
#include "torlink_seerr.inc"
#include "torlink_marlin.inc"

static void route_request(Req *r) {
    if (streqi(r->method, "OPTIONS")) {
        send_response_raw(r->sock, 204, "text/plain", NULL, "", 0, 0, 0);
        return;
    }
    char segs[TSERVER_MAX_SEGS][256];
    int nseg = 0;
    split_path(r->path, segs, &nseg);
    for (int si = 0; si < nseg; si++) normalize_uuids_in_place(segs[si]);

    /* WebSocket upgrade: /socket?ApiKey=...&deviceId=... */
    if (streqi(r->path, "/socket") || streqi(r->path, "/socket/")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        handle_websocket(r, &sess);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "peer") && streqi(segs[1], "v1")) {
        handle_peer_api(r, segs, nseg);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "api") && streqi(segs[1], "v1")) {
        handle_seerr_api(r, segs, nseg);
        return;
    }

    if (nseg >= 1 && streqi(segs[0], "api")) {
        handle_streamystats_api(r, segs, nseg);
        return;
    }

    if (nseg == 1 && streqi(segs[0], "up")) {
        handle_marlin_up(r);
        return;
    }

    if (nseg == 1 && streqi(segs[0], "search")) {
        handle_marlin_search(r);
        return;
    }

    if (nseg == 1 && streqi(segs[0], "create-index")) {
        handle_marlin_admin_create(r);
        return;
    }

    if (nseg == 1 && streqi(segs[0], "clear-index")) {
        handle_marlin_admin_clear(r);
        return;
    }

    if (nseg == 1 && streqi(segs[0], "delete-index")) {
        handle_marlin_admin_delete(r);
        return;
    }

    if (nseg == 0) {
        const char *hello = "Torlink Streamyfin server (Jellyfin-compatible API + Streamystats + Seerr + Marlin)\n";
        send_response_raw(r->sock, 200, "text/plain; charset=utf-8", NULL,
                          hello, strlen(hello), 0, 0);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "System")) {
        if (streqi(segs[1], "Info") && nseg == 3 && streqi(segs[2], "Public") && streqi(r->method, "GET")) {
            respond_system_info_public(r, 0);
            return;
        }
        if (streqi(segs[1], "Ping")) {
            const char *pong = "Jellyfin Server";
            send_response_raw(r->sock, 200, "text/plain", NULL, pong, strlen(pong), 0, 0);
            return;
        }
        if (streqi(segs[1], "Info") && nseg == 2) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            respond_system_info_public(r, 1);
            return;
        }
        if (streqi(segs[1], "Endpoint")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            SB b;
            sb_init(&b);
            sb_add(&b, "{\"IsLocal\":true,\"IsInNetwork\":true,\"RemoteAddress\":");
            sb_jstr(&b, r->remote_ip);
            sb_add(&b, ",\"Protocol\":\"Http\",\"PlayableMediaTypes\":[\"Video\"],\"SupportedCommands\":[]}");
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
    }

    if (nseg >= 2 && streqi(segs[0], "Branding")) {
        if (streqi(segs[1], "Configuration")) {
            SB b;
            sb_init(&b);
            sb_add(&b, "{\"LoginDisclaimer\":\"Torlink Desktop Streamyfin server. Sign in with the credentials shown in Torlink Settings.\",\"CustomCss\":\"\",\"SplashscreenEnabled\":false,\"SplashscreenLocation\":\"\",\"EnableSplashScreen\":false,\"ShowWatermark\":false}");
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        if (streqi(segs[1], "Splashscreen")) {
            send_response_raw(r->sock, 204, "text/plain", NULL, "", 0, 0, 0);
            return;
        }
    }

    if (nseg >= 1 && streqi(segs[0], "Localization")) {
        if (nseg >= 2 && streqi(segs[1], "Cultures")) { respond_cultures(r); return; }
        if (nseg >= 2 && streqi(segs[1], "Options")) {
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, "[]", 2, 0, 0);
            return;
        }
    }

    if (nseg == 1 && streqi(segs[0], "Users")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        ServeCfg cfg;
        EnterCriticalSection(&g_lock); cfg = g_cfg; LeaveCriticalSection(&g_lock);
        SB b;
        sb_init(&b);
        sb_ch(&b, '[');
        user_dto_json(&b, cfg.username);
        sb_ch(&b, ']');
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "Users")) {
        if (streqi(segs[1], "Public") && nseg == 2) {
            ServeCfg cfg;
            EnterCriticalSection(&g_lock); cfg = g_cfg; LeaveCriticalSection(&g_lock);
            SB b;
            sb_init(&b);
            sb_ch(&b, '[');
            user_dto_json(&b, cfg.username);
            sb_ch(&b, ']');
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        if (streqi(segs[1], "AuthenticateByName") && nseg == 2 && streqi(r->method, "POST")) {
            handle_auth_login(r);
            return;
        }
        if (streqi(segs[1], "AuthenticateWithQuickConnect")) {
            respond_json_err(r->sock, 404, "Quick Connect is not available");
            return;
        }
        if (streqi(segs[1], "Me") || (nseg == 2 && strlen(segs[1]) == 32)) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            ServeCfg cfg;
            EnterCriticalSection(&g_lock); cfg = g_cfg; LeaveCriticalSection(&g_lock);
            SB b;
            sb_init(&b);
            user_dto_json(&b, cfg.username);
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        if (nseg == 3 && streqi(segs[2], "Views")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            respond_views(r);
            return;
        }
        if (nseg == 3 && streqi(segs[2], "Configuration")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            if (streqi(r->method, "GET")) respond_user_configuration(r);
            else send_response_raw(r->sock, 204, "text/plain", NULL, "", 0, 0, 0);
            return;
        }
        if (nseg == 4 && streqi(segs[2], "PlayedItems")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            int del = streqi(r->method, "DELETE");
            handle_played_favorite(r, segs[3], 0, del);
            return;
        }
        if (nseg == 4 && streqi(segs[2], "FavoriteItems")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            int del = streqi(r->method, "DELETE");
            handle_played_favorite(r, segs[3], 1, del);
            return;
        }
        if (nseg >= 3 && streqi(segs[2], "Items")) {
            if (nseg >= 6 && streqi(segs[4], "Images")) {
                respond_item_image(r, segs[3], nseg > 5 ? segs[5] : "");
                return;
            }
            Session sess;
            if (!auth_session(r, &sess)) return;
            if (nseg == 3) {
                ItemQuery q;
                parse_item_query(r, &q);
                respond_items_query(r, &q, 0, 0);
                return;
            }
            if (nseg == 4 && streqi(segs[3], "Latest")) {
                ItemQuery q;
                parse_item_query(r, &q);
                respond_items_query(r, &q, 1, 0);
                return;
            }
            if (nseg == 4 && streqi(segs[3], "Resume")) {
                ItemQuery q;
                parse_item_query(r, &q);
                respond_items_query(r, &q, 0, 1);
                return;
            }
            if (nseg == 4 && streqi(segs[3], "Suggestions")) {
                respond_suggestions(r);
                return;
            }
            handle_item_subroute(r, segs[3], segs, nseg, 4, &sess);
            return;
        }
    }

    if (nseg == 1 && streqi(segs[0], "UserViews")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_views(r);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "QuickConnect")) {
        if (nseg == 2 && streqi(segs[1], "Enabled")) {
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, "false", 5, 0, 0);
            return;
        }
        respond_json_err(r->sock, 404, "Quick Connect is not available");
        return;
    }

    if (streqi(segs[0], "Streamyfin")) {
        if (nseg == 4 && streqi(segs[1], "v1") && streqi(segs[2], "config") && streqi(segs[3], "resolved")) {
            handle_streamyfin_plugin_config(r, 0);
            return;
        }
        if (nseg == 2 && streqi(segs[1], "config")) {
            handle_streamyfin_plugin_config(r, 1);
            return;
        }
        respond_json_err(r->sock, 404, "Streamyfin plugin is not installed");
        return;
    }

    if (nseg == 2 && streqi(segs[0], "DisplayPreferences")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (streqi(r->method, "GET")) respond_display_preferences(r, segs[1]);
        else if (streqi(r->method, "POST")) handle_display_preferences_update(r, segs[1]);
        else respond_empty(r->sock, 204);
        return;
    }

    if (nseg == 2 && (streqi(segs[0], "UserPlayedItems") || streqi(segs[0], "UserFavoriteItems"))) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        int fav = streqi(segs[0], "UserFavoriteItems");
        int del = streqi(r->method, "DELETE");
        handle_played_favorite(r, segs[1], fav, del);
        return;
    }

    if (streqi(segs[0], "Genres")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (nseg == 1 && streqi(r->method, "GET")) { respond_genres(r); return; }
        if (nseg == 2 && streqi(r->method, "GET")) { respond_genre_detail(r, segs[1]); return; }
        respond_json_err(r->sock, 404, "Unknown genres endpoint");
        return;
    }

    if (nseg == 3 && streqi(segs[0], "Movies") && streqi(segs[2], "Similar")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_similar(r, segs[1]);
        return;
    }

    if (streqi(segs[0], "MediaSegments")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_empty_query(r);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "ClientLog") && streqi(segs[1], "Document")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        SB b;
        sb_init(&b);
        sb_add(&b, "{\"FileName\":\"torlink-client.log\"}");
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }

    if (streqi(segs[0], "Artists")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_empty_query(r);
        return;
    }

    if (nseg == 3 && streqi(segs[0], "Playlists") && streqi(segs[2], "Items")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_empty_query(r);
        return;
    }

    if (streqi(segs[0], "LiveTv")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (streqi(r->method, "GET")) respond_empty_query(r);
        else respond_empty(r->sock, 204);
        return;
    }

    if (streqi(segs[0], "GetUtcTime")) {
        char iso[40];
        iso_time(time(NULL), iso, sizeof(iso));
        SB b;
        sb_init(&b);
        sb_jstr(&b, iso);
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }

    if (nseg >= 2 && streqi(segs[0], "UserItems")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (nseg == 2 && streqi(segs[1], "Resume")) {
            ItemQuery q;
            parse_item_query(r, &q);
            respond_items_query(r, &q, 0, 1);
            return;
        }
        if (nseg == 3 && streqi(segs[2], "UserData")) {
            if (streqi(r->method, "POST")) handle_item_user_data_update(r, segs[1]);
            else respond_user_item_data(r, segs[1]);
            return;
        }
        if (nseg == 3 && streqi(segs[2], "Rating")) {
            respond_user_item_data(r, segs[1]);
            return;
        }
        respond_json_err(r->sock, 404, "Unknown UserItems endpoint");
        return;
    }

    if (streqi(segs[0], "Items")) {
        if (nseg == 1) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            ItemQuery q;
            parse_item_query(r, &q);
            respond_items_query(r, &q, 0, 0);
            return;
        }
        if (nseg == 3 && streqi(segs[2], "ThemeMedia")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            const char *tm = "{\"ThemeSongs\":{\"Items\":[],\"TotalRecordCount\":0,\"StartIndex\":0},\"ThemeVideos\":{\"Items\":[],\"TotalRecordCount\":0,\"StartIndex\":0}}";
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, tm, strlen(tm), 0, 0);
            return;
        }
        if (nseg == 2 && streqi(segs[1], "Suggestions")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            respond_suggestions(r);
            return;
        }
        if (nseg == 2 && (streqi(segs[1], "Filters") || streqi(segs[1], "Filters2"))) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            respond_filters(r);
            return;
        }
        if (nseg == 2 && (streqi(segs[1], "Latest") || streqi(segs[1], "Resume"))) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            ItemQuery q;
            parse_item_query(r, &q);
            if (streqi(segs[1], "Latest")) respond_items_query(r, &q, 1, 0);
            else respond_items_query(r, &q, 0, 1);
            return;
        }
        if (nseg == 2 && streqi(segs[1], "Root")) {
            Session sess;
            if (!auth_session(r, &sess)) return;
            SB b;
            sb_init(&b);
            sb_ch(&b, '{');
            char rid[33];
            hash32("torlink-root", rid);
            sb_kv_str(&b, "Name", "Media", 0);
            sb_kv_str(&b, "Id", rid, 1);
            sb_kv_str(&b, "Type", "CollectionFolder", 1);
            sb_kv_str(&b, "CollectionType", "folders", 1);
            sb_kv_bool(&b, "IsFolder", 1, 1);
            sb_kv_ll(&b, "ChildCount", 3, 1);
            sb_add(&b, ",\"ImageTags\":{},\"BackdropImageTags\":[]}");
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        if (nseg >= 4 && streqi(segs[2], "Images")) {
            respond_item_image(r, segs[1], nseg > 3 ? segs[3] : "");
            return;
        }
        Session sess;
        if (!auth_session(r, &sess)) return;
        handle_item_subroute(r, segs[1], segs, nseg, 2, &sess);
        return;
    }

    if (streqi(segs[0], "Shows")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (nseg == 2 && streqi(segs[1], "NextUp")) { respond_next_up(r); return; }
        if (nseg == 2 && streqi(segs[1], "Upcoming")) { respond_empty_query(r); return; }
        if (nseg == 2) { respond_item_detail(r, segs[1]); return; }
        if (nseg == 3 && streqi(segs[2], "Similar")) { respond_similar(r, segs[1]); return; }
        if (nseg == 3 && streqi(segs[2], "Seasons")) { respond_show_children(r, segs[1], 0); return; }
        if (nseg == 3 && streqi(segs[2], "Episodes")) { respond_show_children(r, segs[1], 1); return; }
        respond_json_err(r->sock, 404, "Unknown shows endpoint");
        return;
    }

    if (nseg == 2 && streqi(segs[0], "Videos") && streqi(segs[1], "ActiveEncodings")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        respond_empty(r->sock, 204);
        return;
    }

    if (streqi(segs[0], "Videos") && nseg >= 3) {
        int sub_at = -1;
        if (streqi(segs[2], "Subtitles")) sub_at = 3;
        else if (nseg >= 4 && streqi(segs[3], "Subtitles")) sub_at = 4;
        if (sub_at >= 0 && nseg > sub_at) {
            int index = atoi(segs[sub_at]);
            serve_subtitle_response(r, segs[1], index);
            return;
        }
        const char *sub = segs[2];
        if (starts_withi(sub, "stream") || streqi(sub, "original")) {
            Item it;
            int has;
            EnterCriticalSection(&g_lock);
            has = copy_item_locked(segs[1], &it);
            LeaveCriticalSection(&g_lock);
            if (!has) { respond_json_err(r->sock, 404, "Item not found"); return; }
            serve_file_response(r, &it);
            return;
        }
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (streqi(sub, "AdditionalParts")) { respond_empty_query(r); return; }
        respond_json_err(r->sock, 404, "Unknown video endpoint");
        return;
    }

    if (streqi(segs[0], "Sessions")) {
        Session sess;
        if (!auth_session(r, &sess)) return;
        if (nseg == 1 && streqi(r->method, "GET")) {
            SB b;
            sb_init(&b);
            char filter_dev[128] = "";
            req_query(r, "deviceId", filter_dev, sizeof(filter_dev));
            sb_ch(&b, '[');
            int first = 1;
            EnterCriticalSection(&g_lock);
            Session copy[TSERVER_MAX_SESSIONS];
            memcpy(copy, g_sessions, sizeof(copy));
            LeaveCriticalSection(&g_lock);
            for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
                if (!copy[i].used) continue;
                if (filter_dev[0] && strcmp(copy[i].device_id, filter_dev) != 0) continue;
                if (!first) sb_ch(&b, ',');
                first = 0;
                session_dto_json(&b, &copy[i], 0);
            }
            sb_ch(&b, ']');
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        if (nseg == 2 && streqi(segs[1], "Playing")) {
            if (streqi(r->method, "POST")) update_session_playback(r, &sess, 0);
            else respond_empty(r->sock, 204);
            return;
        }
        if (nseg == 4 && streqi(segs[2], "Playing") && streqi(r->method, "POST")) {
            const char *cmd = segs[3];
            long long seek = 0;
            if (streqi(cmd, "Seek") && r->body) {
                int64_t v = 0;
                if (json_i64_value(r->body, "PositionTicks", &v)) seek = v;
            }
            send_session_command(segs[1], cmd, seek);
            respond_empty(r->sock, 204);
            return;
        }
        if (nseg == 3 && streqi(segs[1], "Playing")) {
            if (streqi(segs[2], "Progress")) update_session_playback(r, &sess, 1);
            else if (streqi(segs[2], "Stopped")) update_session_playback(r, &sess, 2);
            else if (streqi(segs[2], "Ping")) respond_empty(r->sock, 204);
            else respond_empty(r->sock, 204);
            return;
        }
        if (nseg >= 2 && streqi(segs[1], "Capabilities")) {
            respond_empty(r->sock, 204);
            return;
        }
        if (nseg == 2 && streqi(segs[1], "Logout")) {
            EnterCriticalSection(&g_lock);
            int idx = session_find_token_locked(sess.token);
            if (idx >= 0) g_sessions[idx].used = 0;
            save_tokens_locked();
            LeaveCriticalSection(&g_lock);
            respond_empty(r->sock, 204);
            return;
        }
        if (nseg == 2 && streqi(r->method, "DELETE")) {
            EnterCriticalSection(&g_lock);
            for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
                if (g_sessions[i].used && (strcmp(g_sessions[i].token, segs[1]) == 0 ||
                                           strcmp(g_sessions[i].device_id, segs[1]) == 0)) {
                    g_sessions[i].used = 0;
                }
            }
            save_tokens_locked();
            LeaveCriticalSection(&g_lock);
            respond_empty(r->sock, 204);
            return;
        }
        respond_json_err(r->sock, 404, "Unknown sessions endpoint");
        return;
    }

    respond_json_err(r->sock, 404, "Endpoint not found");
}

static void process_control_file(void) {
    char *txt = NULL;
    size_t len = 0;
    if (!read_file_utf8(g_control_path, &txt, &len)) return;
    if (!txt || len == 0) { if (txt) free(txt); return; }
    DeleteFileA(g_control_path);
    int changed = 0;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    while (line) {
        while (*line == ' ' || *line == '\t') line++;
        if (strcmp(line, "revoke_all") == 0) {
            EnterCriticalSection(&g_lock);
            clear_sessions_locked();
            LeaveCriticalSection(&g_lock);
            changed = 1;
        } else if (strncmp(line, "session_", 8) == 0 && line[8]) {
            char *sf[3] = {0};
            int snf = split_tabs(line, sf, 3);
            if (snf >= 2) {
                const char *op = sf[0] + 8;
                long long seek = snf > 2 ? strtoll(sf[2], NULL, 10) : 0;
                if (strcmp(op, "stop") == 0) send_session_command(sf[1], "Stop", 0);
                else if (strcmp(op, "pause") == 0) send_session_command(sf[1], "Pause", 0);
                else if (strcmp(op, "resume") == 0) send_session_command(sf[1], "Unpause", 0);
                else if (strcmp(op, "seek") == 0) send_session_command(sf[1], "Seek", seek);
            }
        } else if (strcmp(line, "rescan") == 0) {
            EnterCriticalSection(&g_lock);
            scan_library_locked(g_cfg.media_dir);
            LeaveCriticalSection(&g_lock);
            changed = 1;
        } else if (strcmp(line, "reload_states") == 0) {
            EnterCriticalSection(&g_lock);
            load_states_locked();
            load_collections_locked();
            LeaveCriticalSection(&g_lock);
            changed = 1;
        } else if (strncmp(line, "state", 5) == 0 && line[5] == '\t') {
            char *sf[6] = {0};
            int snf = split_tabs(line, sf, 6);
            if (snf >= 5 && strlen(sf[1]) == 32) {
                EnterCriticalSection(&g_lock);
                int is_new = 0;
                UserState *st = state_find_or_add(sf[1], &is_new);
                if (st) {
                    st->position_ticks = (int64_t)strtoll(sf[2], NULL, 10);
                    st->played = atoi(sf[3]);
                    st->favorite = atoi(sf[4]);
                    st->last_played = snf > 5 ? (int64_t)strtoll(sf[5], NULL, 10) : (int64_t)time(NULL);
                    save_states_locked();
                    load_collections_locked();
                }
                LeaveCriticalSection(&g_lock);
            }
        } else if (strncmp(line, "revoke", 6) == 0 && (line[6] == '\t' || line[6] == ' ')) {
            const char *key = line + 7;
            while (*key == ' ' || *key == '\t') key++;
            if (*key) {
                EnterCriticalSection(&g_lock);
                for (int i = 0; i < TSERVER_MAX_SESSIONS; i++) {
                    Session *s = &g_sessions[i];
                    if (!s->used) continue;
                    if (strcmp(s->device_id, key) == 0 || strcmp(s->token, key) == 0 ||
                        strcmp(s->client, key) == 0) {
                        s->used = 0;
                    }
                }
                save_tokens_locked();
                LeaveCriticalSection(&g_lock);
                changed = 1;
            }
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
    (void)changed;
}

/* ---------------- HTTP connection / server loop ---------------- */

static void handle_client(SOCKET sock, struct sockaddr_in addr) {
    Req *r = (Req *)calloc(1, sizeof(Req));
    if (!r) return;
    r->sock = sock;
    inet_ntop(AF_INET, &addr.sin_addr, r->remote_ip, sizeof(r->remote_ip));
    int allow_lan = 0;
    EnterCriticalSection(&g_lock);
    allow_lan = g_cfg.allow_lan;
    LeaveCriticalSection(&g_lock);
    if (!allow_lan && !remote_is_allowed(r->remote_ip)) {
        respond_json_err(sock, 403, "This server only accepts Tailscale and localhost clients");
        free(r);
        return;
    }
    Rx *rx = (Rx *)calloc(1, sizeof(Rx));
    if (!rx) { free(r); return; }
    rx->s = sock;
    char line[4096];
    if (!rx_read_line(rx, line, sizeof(line)) || !line[0]) { free(rx); free(r); return; }
    /* method target version */
    char *sp1 = strchr(line, ' ');
    if (!sp1) { free(rx); free(r); return; }
    *sp1 = 0;
    copy_str(r->method, sizeof(r->method), line);
    char *target = sp1 + 1;
    char *sp2 = strchr(target, ' ');
    if (sp2) { *sp2 = 0; copy_str(r->version, sizeof(r->version), sp2 + 1); }
    copy_str(r->target, sizeof(r->target), target);
    char *q = strchr(r->target, '?');
    if (q) {
        copy_str(r->query, sizeof(r->query), q + 1);
        *q = 0;
    }
    url_decode_n(r->target, strlen(r->target), r->path, sizeof(r->path));
    normalize_uuids_in_place(r->path);
    normalize_uuids_in_place(r->query);
    int header_bytes = 0;
    for (;;) {
        if (!rx_read_line(rx, line, sizeof(line))) break;
        if (!line[0]) break;
        header_bytes += (int)strlen(line);
        if (header_bytes > 65536 || r->header_count >= TSERVER_MAX_HEADERS) break;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *val = colon + 1;
        while (*val == ' ' || *val == '\t') val++;
        copy_str(r->header_name[r->header_count], sizeof(r->header_name[0]), line);
        copy_str(r->header_val[r->header_count], sizeof(r->header_val[0]), val);
        r->header_count++;
    }
    char clbuf[64];
    int has_body = 0;
    size_t clen = 0;
    if (req_header(r, "Content-Length", clbuf, sizeof(clbuf))) {
        long v = strtol(clbuf, NULL, 10);
        if (v > 0 && v < 4 * 1024 * 1024) { clen = (size_t)v; has_body = 1; }
    }
    char te[64];
    int chunked = req_header(r, "Transfer-Encoding", te, sizeof(te)) && contains_i(te, "chunked");
    if (chunked) {
        SB body;
        sb_init(&body);
        for (;;) {
            if (!rx_read_line(rx, line, sizeof(line))) break;
            unsigned long sz = (unsigned long)strtoul(line, NULL, 16);
            if (sz == 0) {
                rx_read_line(rx, line, sizeof(line));
                break;
            }
            if (body.n + sz > 4 * 1024 * 1024) break;
            char *tmp = (char *)malloc(sz + 1);
            if (!tmp) break;
            if (!rx_read_exact(rx, tmp, sz)) { free(tmp); break; }
            sb_addn(&body, tmp, sz);
            free(tmp);
            rx_read_line(rx, line, sizeof(line));
        }
        r->body = body.p;
        r->body_len = body.n;
    } else if (has_body) {
        r->body = (char *)malloc(clen + 1);
        if (r->body) {
            if (rx_read_exact(rx, r->body, clen)) {
                r->body[clen] = 0;
                r->body_len = clen;
            } else { r->body[0] = 0; r->body_len = 0; }
        }
    }
    free(rx);
    route_request(r);
    if (r->body) free(r->body);
    free(r);
}

typedef struct {
    SOCKET sock;
    struct sockaddr_in addr;
} ConnArg;

static DWORD WINAPI client_thread_proc(LPVOID arg) {
    ConnArg *ca = (ConnArg *)arg;
    SOCKET sock = ca->sock;
    struct sockaddr_in addr = ca->addr;
    free(ca);
    DWORD timeout = 30000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
    handle_client(sock, addr);
    closesocket(sock);
    return 0;
}

static HANDLE g_singleton = NULL;
static HANDLE g_serve_lock = INVALID_HANDLE_VALUE;
static volatile LONG g_serve_active = 0;

static void serve_release_lock(void) {
    if (g_serve_lock != INVALID_HANDLE_VALUE) {
        CloseHandle(g_serve_lock);
        g_serve_lock = INVALID_HANDLE_VALUE;
    }
}

static int serve_acquire_lock(void) {
    char path[1300];
    snprintf(path, sizeof(path), "%s\\serve.lock", g_data_dir);
    g_serve_lock = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return g_serve_lock != INVALID_HANDLE_VALUE ? 1 : 0;
}

__declspec(dllexport) int32_t torlink_serve_active(void) {
    return (int32_t)InterlockedCompareExchange(&g_serve_active, 0, 0);
}

__declspec(dllexport) int32_t torlink_serve_run(void) {
    init_paths();
    ensure_dir_for_data();
    ServeCfg cfg;
    if (!load_cfg_file(&cfg)) return 0;
    if (!cfg.enabled && !peer_has_config()) return 0;
    wchar_t mutex_name[128];
    wcscpy(mutex_name, L"Local\\TorlinkServeSingleton");
    wchar_t multi[8];
    int allow_multi = GetEnvironmentVariableW(L"TORLINK_MULTI_INSTANCE", multi, 8) > 0 && multi[0] == L'1';
    if (allow_multi) {
        swprintf(mutex_name, 128, L"Local\\TorlinkServeSingleton-%lu", (unsigned long)GetCurrentProcessId());
    }
    if (!serve_acquire_lock()) return 0;
    g_singleton = CreateMutexW(NULL, TRUE, mutex_name);
    if (!g_singleton) {
        serve_release_lock();
        return 0;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_singleton);
        g_singleton = NULL;
        serve_release_lock();
        return 0;
    }
    InitializeCriticalSection(&g_lock);
    g_lock_init = 1;
    EnterCriticalSection(&g_lock);
    g_cfg = cfg;
    g_prev_cfg = cfg;
    load_states_locked();
    load_display_prefs_locked();
    load_watchlists_locked();
    load_seerr_state_locked();
    load_marlin_config_locked();
    load_tokens_locked(&cfg);
    g_started_at = time(NULL);
    g_started_iso[0] = 0;
    iso_time(g_started_at, g_started_iso, sizeof(g_started_iso));
    g_scan_ok = 1;
    g_scan_error[0] = 0;
    scan_library_locked(cfg.media_dir);
    LeaveCriticalSection(&g_lock);

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        write_stopped_status("Winsock startup failed");
        DeleteCriticalSection(&g_lock);
        ReleaseMutex(g_singleton);
        CloseHandle(g_singleton);
        g_singleton = NULL;
        serve_release_lock();
        return 1;
    }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        write_stopped_status("Could not create server socket");
        WSACleanup();
        DeleteCriticalSection(&g_lock);
        ReleaseMutex(g_singleton);
        CloseHandle(g_singleton);
        g_singleton = NULL;
        serve_release_lock();
        return 1;
    }
    int opt = 1;
#ifdef SO_EXCLUSIVEADDRUSE
    setsockopt(ls, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&opt, sizeof(opt));
#else
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
#endif
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons((u_short)cfg.port);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, SOMAXCONN) != 0) {
        char err[128];
        snprintf(err, sizeof(err), "Port %d is already in use or unavailable", cfg.port);
        write_stopped_status(err);
        closesocket(ls);
        WSACleanup();
        DeleteCriticalSection(&g_lock);
        ReleaseMutex(g_singleton);
        CloseHandle(g_singleton);
        g_singleton = NULL;
        serve_release_lock();
        return 1;
    }
    g_listen_sock = ls;
    g_stop_flag = 0;
    InterlockedExchange(&g_serve_active, 1);
    write_status_file(NULL);
    DWORD last_cfg_check = GetTickCount();
    DWORD last_status = GetTickCount();
    DWORD last_scan = GetTickCount();
    DWORD last_meta_reload = GetTickCount();
    while (!g_stop_flag) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ls, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 300000;
        int sel = select(0, &rfds, NULL, NULL, &tv);
        DWORD now_tick = GetTickCount();
        if (now_tick - last_cfg_check >= 600) {
            last_cfg_check = now_tick;
            process_control_file();
            ServeCfg nc;
            if (load_cfg_file(&nc)) {
                int creds_changed = 0;
                EnterCriticalSection(&g_lock);
                if (strcmp(nc.username, g_cfg.username) != 0 ||
                    strcmp(nc.password, g_cfg.password) != 0 ||
                    strcmp(nc.password_hash, g_cfg.password_hash) != 0 ||
                    strcmp(nc.password_salt, g_cfg.password_salt) != 0) {
                    creds_changed = 1;
                }
                int prev_port = g_cfg.port;
                int dir_changed = strcmp(nc.media_dir, g_cfg.media_dir) != 0;
                g_cfg = nc;
                if (creds_changed) {
                    clear_sessions_locked();
                    load_tokens_locked(&g_cfg);
                }
                LeaveCriticalSection(&g_lock);
                if (!nc.enabled && !peer_has_config()) break;
                if (nc.port != prev_port) break;
                if (dir_changed) {
                    EnterCriticalSection(&g_lock);
                    scan_library_locked(g_cfg.media_dir);
                    LeaveCriticalSection(&g_lock);
                }
            } else {
                break;
            }
        }
        if (now_tick - last_scan >= 8000) {
            last_scan = now_tick;
            EnterCriticalSection(&g_lock);
            scan_library_locked(g_cfg.media_dir);
            LeaveCriticalSection(&g_lock);
        }
        if (now_tick - last_meta_reload >= 1500) {
            last_meta_reload = now_tick;
            EnterCriticalSection(&g_lock);
            load_metadata_locked();
            apply_metadata_locked();
            load_collections_locked();
            load_marlin_config_locked();
            LeaveCriticalSection(&g_lock);
        }
        if (now_tick - last_status >= 800) {
            last_status = now_tick;
            write_status_file(NULL);
        }
        if (sel > 0 && FD_ISSET(ls, &rfds)) {
            struct sockaddr_in peer_addr;
            int clen = sizeof(peer_addr);
            memset(&peer_addr, 0, sizeof(peer_addr));
            SOCKET cs = accept(ls, (struct sockaddr *)&peer_addr, &clen);
            if (cs != INVALID_SOCKET) {
                ConnArg *arg = (ConnArg *)malloc(sizeof(ConnArg));
                if (arg) {
                    arg->sock = cs;
                    arg->addr = peer_addr;
                    DWORD timeout = 30000;
                    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
                    setsockopt(cs, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
                    HANDLE th = CreateThread(NULL, 0, client_thread_proc, arg, 0, NULL);
                    if (th) CloseHandle(th);
                    else { free(arg); closesocket(cs); }
                } else closesocket(cs);
            }
        }
    }
    InterlockedExchange(&g_serve_active, 0);
    g_listen_sock = INVALID_SOCKET;
    closesocket(ls);
    write_stopped_status(NULL);
    WSACleanup();
    DeleteCriticalSection(&g_lock);
    g_lock_init = 0;
    ReleaseMutex(g_singleton);
    CloseHandle(g_singleton);
    g_singleton = NULL;
    serve_release_lock();
    return 0;
}

static int has_socket_startup = 0;
static int ensure_wsa(void) {
    if (!has_socket_startup) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) has_socket_startup = 1;
    }
    return has_socket_startup;
}

