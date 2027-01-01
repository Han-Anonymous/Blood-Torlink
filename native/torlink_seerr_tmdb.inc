/* Seerr/Overseerr-compatible TMDB + HTTP helpers for Torlink's built-in server.
 * Included from torlink_serve.c after the core helpers are defined. */

static int seerr_dpapi_unprotect_bytes(const unsigned char *blob, size_t blob_len,
                                       unsigned char *out, size_t out_cap) {
    if (!blob || blob_len == 0 || !out || out_cap == 0) return -1;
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

static int seerr_hex_decode(const char *hex, unsigned char *out, size_t cap) {
    size_t n = 0, len = strlen(hex);
    for (size_t i = 0; i + 1 < len; i += 2) {
        int h = hexval((unsigned char)hex[i]);
        int l = hexval((unsigned char)hex[i + 1]);
        if (h < 0 || l < 0) return -1;
        if (n >= cap) return -1;
        out[n++] = (unsigned char)((h << 4) | l);
    }
    return (int)n;
}

static int seerr_get_tmdb_key(char *out, size_t cap) {
    if (cap == 0) return 0;
    out[0] = 0;
    char path[1400];
    snprintf(path, sizeof(path), "%s\\stream.json", g_data_dir);
    char *txt = NULL;
    if (!read_file_utf8(path, &txt, NULL)) return 0;
    char hex[8192];
    hex[0] = 0;
    int ok = 0;
    if (json_str_value(txt, "api_key_protected", hex, sizeof(hex)) && hex[0]) {
        unsigned char *blob = (unsigned char *)malloc(strlen(hex) / 2 + 4);
        if (blob) {
            int blen = seerr_hex_decode(hex, blob, strlen(hex) / 2 + 2);
            unsigned char plain[1024];
            if (blen > 0) {
                int n = seerr_dpapi_unprotect_bytes(blob, (size_t)blen, plain, sizeof(plain) - 1);
                if (n > 0) {
                    size_t take = (size_t)n < cap - 1 ? (size_t)n : cap - 1;
                    memcpy(out, plain, take);
                    out[take] = 0;
                    ok = 1;
                }
            }
            free(blob);
        }
    } else if (json_str_value(txt, "api_key", hex, sizeof(hex)) && hex[0]) {
        copy_str(out, cap, hex);
        ok = 1;
    }
    free(txt);
    return ok;
}

static void seerr_url_encode(const char *s, char *out, size_t cap) {
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    if (cap) out[0] = 0;
    if (!s) return;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        int unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            if (o + 1 < cap) out[o++] = (char)c;
        } else {
            if (o + 3 < cap) {
                out[o++] = '%';
                out[o++] = hex[(c >> 4) & 15];
                out[o++] = hex[c & 15];
            }
        }
    }
    if (cap) out[o < cap ? o : cap - 1] = 0;
}

static char *seerr_winhttp_get(const char *path_query, const char *bearer, int *status_out) {
    if (status_out) *status_out = 0;
    if (!path_query || !path_query[0]) return NULL;
    wchar_t wpath[4096];
    int wn = MultiByteToWideChar(CP_UTF8, 0, path_query, -1, wpath, 4096);
    if (wn <= 0) return NULL;
    HINTERNET session = WinHttpOpen(L"Torlink Desktop/1.0",
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"Torlink Desktop/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) return NULL;
    WinHttpSetTimeouts(session, 8000, 8000, 12000, 12000);
    HINTERNET connect = WinHttpConnect(session, L"api.themoviedb.org", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) { WinHttpCloseHandle(session); return NULL; }
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", wpath, NULL,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
    if (!request) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return NULL;
    }
    wchar_t headers[2048];
    const wchar_t *hdr = L"Accept: application/json\r\n";
    if (bearer && bearer[0]) {
        wchar_t wb[1024];
        if (MultiByteToWideChar(CP_UTF8, 0, bearer, -1, wb, 1024) > 0) {
            swprintf(headers, 2048, L"Accept: application/json\r\nAuthorization: Bearer %ls\r\n", wb);
            hdr = headers;
        }
    }
    char *result = NULL;
    if (WinHttpSendRequest(request, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, NULL)) {
        DWORD status = 0, sl = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX);
        if (status_out) *status_out = (int)status;
        if (status >= 200 && status < 300) {
            size_t len = 0, cap = 65536;
            char *buf = (char *)malloc(cap);
            if (buf) {
                for (;;) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(request, &avail) || avail == 0) break;
                    if (len + avail + 1 > cap) {
                        size_t nc = cap * 2;
                        while (nc < len + avail + 1) nc *= 2;
                        char *nb = (char *)realloc(buf, nc);
                        if (!nb) { free(buf); buf = NULL; break; }
                        buf = nb;
                        cap = nc;
                    }
                    DWORD got = 0;
                    if (!WinHttpReadData(request, buf + len, avail, &got) || got == 0) break;
                    len += got;
                    if (len > 8 * 1024 * 1024) break;
                }
                if (buf) {
                    buf[len] = 0;
                    result = buf;
                }
            }
        }
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return result;
}

static char *seerr_tmdb_fetch(const char *path_with_query, int *status_out) {
    if (status_out) *status_out = 0;
    char key[512];
    if (!seerr_get_tmdb_key(key, sizeof(key))) {
        if (status_out) *status_out = -2;
        return NULL;
    }
    char full[4096];
    int is_bearer = key[0] == 'e' && key[1] == 'y' && key[2] == 'J';
    if (is_bearer) {
        snprintf(full, sizeof(full), "/3%s", path_with_query);
        return seerr_winhttp_get(full, key, status_out);
    }
    char sep = strchr(path_with_query, '?') ? '&' : '?';
    snprintf(full, sizeof(full), "/3%s%capi_key=%s", path_with_query, sep, key);
    return seerr_winhttp_get(full, NULL, status_out);
}

static void seerr_snake_to_camel(const char *key, char *out, size_t cap) {
    size_t o = 0;
    int up = 0;
    for (const char *p = key; *p && o + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '_') { up = 1; continue; }
        if (up) { c = (unsigned char)toupper(c); up = 0; }
        out[o++] = (char)c;
    }
    if (cap) out[o] = 0;
}

static void seerr_camelize_json(SB *out, const char *json) {
    if (!json) return;
    size_t i = 0, n = strlen(json);
    while (i < n) {
        char c = json[i];
        if (c == '"') {
            size_t start = i;
            i++;
            char keybuf[160];
            size_t kl = 0;
            int esc = 0;
            while (i < n) {
                char d = json[i];
                if (esc) {
                    esc = 0;
                    if (kl + 2 < sizeof(keybuf)) keybuf[kl++] = d;
                } else if (d == '\\') {
                    esc = 1;
                    if (kl + 2 < sizeof(keybuf)) keybuf[kl++] = d;
                } else if (d == '"') {
                    break;
                } else {
                    if (kl + 1 < sizeof(keybuf)) keybuf[kl++] = d;
                }
                i++;
            }
            size_t end = i;
            if (i < n) i++;
            keybuf[kl] = 0;
            size_t j = i;
            while (j < n && (unsigned char)json[j] <= ' ') j++;
            if (j < n && json[j] == ':') {
                char camel[160];
                seerr_snake_to_camel(keybuf, camel, sizeof(camel));
                sb_ch(out, '"');
                sb_add(out, camel);
                sb_ch(out, '"');
            } else {
                sb_addn(out, json + start, end - start + 1);
            }
        } else {
            sb_ch(out, c);
            i++;
        }
    }
}

static void seerr_inject_result_media_type(SB *out, const char *json, const char *media_type) {
    if (!json) return;
    const char *res = strstr(json, "\"results\"");
    if (!res) { sb_add(out, json); return; }
    const char *colon = strchr(res + 9, ':');
    if (!colon) { sb_add(out, json); return; }
    const char *br = strchr(colon, '[');
    if (!br) { sb_add(out, json); return; }
    sb_addn(out, json, (size_t)(br - json));
    sb_ch(out, '[');
    const char *p = br + 1;
    int depth = 1, instr = 0, esc = 0;
    while (*p && depth > 0) {
        char c = *p;
        if (instr) {
            sb_ch(out, c);
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') instr = 0;
            p++;
            continue;
        }
        if (c == '"') { instr = 1; sb_ch(out, c); p++; continue; }
        if (c == '{') {
            if (depth == 1) {
                sb_ch(out, '{');
                sb_add(out, "\"mediaType\":\"");
                sb_add(out, media_type);
                sb_add(out, "\",");
                depth++;
                p++;
                continue;
            }
            depth++;
            sb_ch(out, c);
            p++;
            continue;
        }
        if (c == '[') { depth++; sb_ch(out, c); p++; continue; }
        if (c == '}' || c == ']') { depth--; sb_ch(out, c); p++; continue; }
        sb_ch(out, c);
        p++;
    }
    sb_add(out, p);
}

static void seerr_inject_top_json(SB *out, const char *json, const char *body_fields) {
    if (!json) return;
    size_t n = strlen(json);
    size_t last = n;
    while (last > 0 && json[last - 1] != '}') last--;
    if (last == 0) { sb_add(out, json); return; }
    size_t before = last - 1;
    while (before > 0 && (unsigned char)json[before - 1] <= ' ') before--;
    sb_addn(out, json, last - 1);
    if (before > 0 && json[before - 1] != '{') sb_ch(out, ',');
    sb_add(out, body_fields);
    sb_ch(out, '}');
}
