/* Peer-to-peer machine interop API for Torlink Desktop.
 * Included from torlink_serve.c before route_request().
 *
 * Storage lives beside the other server data files:
 *   peers.tsv                   paired machines (id/name/url/protected-secret/...)
 *   peer-pair.txt               active one-time pairing code
 *   peer-local-downloads.json   local jobs exposed to peers (written by Blood)
 *   peer-download-inbox.tsv     download requests from paired machines
 *   peer-download-actions.tsv   pause/resume/cancel requests from paired machines
 *   peer-sync-records.tsv       shared CRDT/LWW record store
 */
#ifndef TORLINK_PEER_INC
#define TORLINK_PEER_INC

extern int32_t torlink_dpapi_protect(const uint8_t *plain, size_t plain_len, uint8_t *out, size_t out_cap);
extern int32_t torlink_dpapi_unprotect(const uint8_t *blob, size_t blob_len, uint8_t *out, size_t out_cap);
extern int32_t torlink_secret_hmac_hex(const uint8_t *key, size_t key_len,
                                       const uint8_t *msg, size_t msg_len,
                                       char *out, size_t out_cap);

#define PEER_MAX_RECORDS 4096
#define PEER_MAX_REC_LEN 512
#define PEER_MAX_SYNC_VALUE (4u * 1024u * 1024u)

typedef struct {
    char id[64];
    char name[128];
    char url[512];
    char secret_prot[2048];
    char secret[128];
} PeerRec;

typedef struct {
    char key[PEER_MAX_REC_LEN];
    char *value;
    int64_t updated_at;
    char origin[64];
    int64_t rev;
    int tombstone;
} PeerSyncRec;

static char g_peer_peers_path[1200] = "";
static char g_peer_code_path[1200] = "";
static char g_peer_local_downloads_path[1200] = "";
static char g_peer_download_inbox_path[1200] = "";
static char g_peer_download_actions_path[1200] = "";
static char g_peer_sync_records_path[1200] = "";

static void peer_paths(void) {
    if (g_peer_peers_path[0]) return;
    snprintf(g_peer_peers_path, sizeof(g_peer_peers_path), "%s\\peers.tsv", g_data_dir);
    snprintf(g_peer_code_path, sizeof(g_peer_code_path), "%s\\peer-pair.txt", g_data_dir);
    snprintf(g_peer_local_downloads_path, sizeof(g_peer_local_downloads_path), "%s\\peer-local-downloads.json", g_data_dir);
    snprintf(g_peer_download_inbox_path, sizeof(g_peer_download_inbox_path), "%s\\peer-download-inbox.tsv", g_data_dir);
    snprintf(g_peer_download_actions_path, sizeof(g_peer_download_actions_path), "%s\\peer-download-actions.tsv", g_data_dir);
    snprintf(g_peer_sync_records_path, sizeof(g_peer_sync_records_path), "%s\\peer-sync-records.tsv", g_data_dir);
}

static int peer_status_counts(int *total, int *online) {
    peer_paths();
    if (total) *total = 0;
    if (online) *online = 0;
    int t = 0, o = 0;
    char *txt = NULL;
    if (read_file_utf8(g_peer_peers_path, &txt, NULL) && txt) {
        char *save = NULL;
        for (char *line = strtok_s(txt, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            if (line[0] && line[0] != '#') t++;
        }
        free(txt);
    }
    char spath[1300];
    snprintf(spath, sizeof(spath), "%s\\peer-status.tsv", g_data_dir);
    txt = NULL;
    if (read_file_utf8(spath, &txt, NULL) && txt) {
        char *save = NULL;
        for (char *line = strtok_s(txt, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            char *f[3] = {0};
            int nf = split_tabs(line, f, 3);
            if (nf >= 3 && strcmp(f[2], "1") == 0) o++;
        }
        free(txt);
    }
    if (total) *total = t;
    if (online) *online = o;
    return 1;
}

/* Peer-facing machine display name: a customized Stream server_name wins,
 * otherwise use the Windows computer name so two machines with the default
 * "Torlink Stream" server name do not collide (and never echo the caller's
 * own name back during pairing). */
static void peer_machine_name(char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (g_cfg.machine_name[0]) {
        copy_str(out, cap, g_cfg.machine_name);
        return;
    }
    if (g_cfg.server_name[0] && strcmp(g_cfg.server_name, "Torlink Stream") != 0) {
        copy_str(out, cap, g_cfg.server_name);
        return;
    }
    DWORD n = GetEnvironmentVariableA("COMPUTERNAME", out, (DWORD)cap);
    if (n > 0 && (size_t)n < cap) {
        char *p = out;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (p != out) memmove(out, p, strlen(p) + 1);
        size_t len = strlen(out);
        while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '\t' || out[len - 1] == '\r' || out[len - 1] == '\n')) out[--len] = 0;
        if (len > 0) return;
    }
    copy_str(out, cap, g_cfg.server_name[0] ? g_cfg.server_name : "Torlink PC");
}

static volatile LONG g_peer_fail_window = 0;
static volatile LONG g_peer_fail_count = 0;

static int peer_rate_limited(void) {
    LONG now = (LONG)time(NULL);
    LONG win = InterlockedCompareExchange(&g_peer_fail_window, 0, 0);
    if (now - win >= 10) return 0;
    return InterlockedCompareExchange(&g_peer_fail_count, 0, 0) >= 30;
}

static void peer_note_auth_fail(void) {
    LONG now = (LONG)time(NULL);
    LONG win = InterlockedCompareExchange(&g_peer_fail_window, 0, 0);
    if (now - win >= 10) {
        InterlockedExchange(&g_peer_fail_window, now);
        InterlockedExchange(&g_peer_fail_count, 1);
    } else {
        InterlockedIncrement(&g_peer_fail_count);
    }
}

static int peer_has_config(void) {
    peer_paths();
    if (GetFileAttributesA(g_peer_peers_path) != INVALID_FILE_ATTRIBUTES) return 1;
    if (GetFileAttributesA(g_peer_code_path) != INVALID_FILE_ATTRIBUTES) return 1;
    return 0;
}

static int peer_hex_decode(const char *hex, unsigned char *out, size_t cap, size_t *out_len) {
    size_t n = hex ? strlen(hex) : 0;
    if ((n & 1u) != 0) return 0;
    size_t bytes = n / 2u;
    if (bytes > cap) return 0;
    for (size_t i = 0; i < bytes; i++) {
        int hi = hex_nib((unsigned char)hex[i * 2u]);
        int lo = hex_nib((unsigned char)hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = (unsigned char)((hi << 4) | lo);
    }
    if (out_len) *out_len = bytes;
    return 1;
}

static void peer_hex_encode(const unsigned char *in, size_t n, char *out, size_t cap) {
    static const char *hex = "0123456789abcdef";
    if (!cap) return;
    size_t o = 0;
    for (size_t i = 0; i < n && o + 2 < cap; i++) {
        out[o++] = hex[(in[i] >> 4) & 0xf];
        out[o++] = hex[in[i] & 0xf];
    }
    out[o] = 0;
}

static void peer_clean_field(char *dst, size_t cap, const char *src) {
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

static int peer_protect_secret(const char *plain, char *prot_hex, size_t cap) {
    if (!plain || !plain[0]) { if (cap) prot_hex[0] = 0; return 0; }
    uint8_t blob[2048];
    int32_t n = torlink_dpapi_protect((const uint8_t *)plain, strlen(plain), blob, sizeof(blob));
    if (n <= 0) return 0;
    peer_hex_encode(blob, (size_t)n, prot_hex, cap);
    return prot_hex[0] != 0;
}

static int peer_unprotect_secret(const char *prot_hex, char *out, size_t cap) {
    if (cap) out[0] = 0;
    if (!prot_hex || !prot_hex[0]) return 0;
    unsigned char blob[2048];
    size_t blen = 0;
    if (!peer_hex_decode(prot_hex, blob, sizeof(blob), &blen)) return 0;
    uint8_t plain[512];
    int32_t n = torlink_dpapi_unprotect(blob, blen, plain, sizeof(plain) - 1);
    if (n <= 0) return 0;
    if ((size_t)n >= cap) n = (int32_t)(cap - 1);
    memcpy(out, plain, (size_t)n);
    out[n] = 0;
    SecureZeroMemory(plain, sizeof(plain));
    return 1;
}

static int peer_load_all(PeerRec *out, int cap) {
    peer_paths();
    if (!out || cap <= 0) return 0;
    int count = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_peer_peers_path, &txt, NULL) || !txt) return 0;
    char *save = NULL;
    for (char *line = strtok_s(txt, "\r\n", &save); line && count < cap; line = strtok_s(NULL, "\r\n", &save)) {
        if (!line[0] || line[0] == '#') continue;
        char *f[8] = {0};
        int nf = split_tabs(line, f, 8);
        if (nf < 4 || !f[0][0]) continue;
        PeerRec *p = &out[count++];
        memset(p, 0, sizeof(*p));
        copy_str(p->id, sizeof(p->id), f[0]);
        copy_str(p->name, sizeof(p->name), f[1]);
        copy_str(p->url, sizeof(p->url), f[2]);
        copy_str(p->secret_prot, sizeof(p->secret_prot), f[3]);
        peer_unprotect_secret(p->secret_prot, p->secret, sizeof(p->secret));
    }
    free(txt);
    return count;
}

static PeerRec *peer_find(PeerRec *all, int n, const char *id) {
    for (int i = 0; i < n; i++) {
        if (streqi(all[i].id, id)) return &all[i];
    }
    return NULL;
}

static int peer_ct_hex_eq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb || la == 0) return 0;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++) {
        diff |= (unsigned char)(tolower((unsigned char)a[i]) ^ tolower((unsigned char)b[i]));
    }
    return diff == 0;
}

static int peer_hmac_verify(const char *secret, const char *msg, size_t msg_len, const char *sig) {
    if (!secret || !secret[0] || !sig || strlen(sig) != 64) return 0;
    char want[96];
    int32_t n = torlink_secret_hmac_hex((const uint8_t *)secret, strlen(secret),
                                        (const uint8_t *)msg, msg_len, want, sizeof(want));
    if (n != 64) return 0;
    return peer_ct_hex_eq(want, sig);
}

#define PEER_NONCE_CAP 1024
typedef struct {
    char peer[64];
    char nonce[128];
    int64_t until;
} PeerNonce;
static PeerNonce g_peer_nonces[PEER_NONCE_CAP];
static int g_peer_nonce_next = 0;

static int peer_nonce_accept(const char *peer, const char *nonce, int64_t now) {
    int dup = 0;
    int slot = -1;
    if (g_lock_init) EnterCriticalSection(&g_lock);
    for (int i = 0; i < PEER_NONCE_CAP; i++) {
        if (g_peer_nonces[i].until > now) {
            if (strcmp(g_peer_nonces[i].peer, peer) == 0 && strcmp(g_peer_nonces[i].nonce, nonce) == 0) {
                dup = 1;
                break;
            }
        } else if (slot < 0) {
            slot = i;
        }
    }
    if (!dup) {
        if (slot < 0) {
            slot = g_peer_nonce_next;
            g_peer_nonce_next = (g_peer_nonce_next + 1) % PEER_NONCE_CAP;
        }
        memset(&g_peer_nonces[slot], 0, sizeof(g_peer_nonces[slot]));
        copy_str(g_peer_nonces[slot].peer, sizeof(g_peer_nonces[slot].peer), peer);
        copy_str(g_peer_nonces[slot].nonce, sizeof(g_peer_nonces[slot].nonce), nonce);
        g_peer_nonces[slot].until = now + 600;
    }
    if (g_lock_init) LeaveCriticalSection(&g_lock);
    return !dup;
}

static int peer_auth_signed_request(const Req *r, PeerRec *who) {
    char pid[128] = "", tsb[32] = "", nonce[128] = "", sig[128] = "";
    if (!req_header(r, "X-Torlink-Peer-Id", pid, sizeof(pid))) return 0;
    if (!req_header(r, "X-Torlink-Timestamp", tsb, sizeof(tsb))) return 0;
    if (!req_header(r, "X-Torlink-Nonce", nonce, sizeof(nonce))) return 0;
    if (!req_header(r, "X-Torlink-Signature", sig, sizeof(sig))) return 0;
    if (!pid[0] || !tsb[0] || !nonce[0] || !sig[0]) return 0;
    size_t nl = strlen(nonce);
    if (nl < 16 || nl > 127) return 0;
    int64_t ts = strtoll(tsb, NULL, 10);
    int64_t now = (int64_t)time(NULL);
    if (ts < now - 300 || ts > now + 300) return 0;
    PeerRec peers[32];
    int n = peer_load_all(peers, 32);
    PeerRec *p = peer_find(peers, n, pid);
    if (!p || !p->secret[0]) return 0;
    const char *body = r->body ? r->body : "";
    size_t body_len = r->body ? r->body_len : 0;
    size_t need = strlen(r->method) + strlen(r->path) + strlen(r->query) + strlen(tsb) + nl + body_len + 16;
    char *msg = (char *)malloc(need);
    if (!msg) return 0;
    int m = snprintf(msg, need, "%s\n%s\n%s\n%s\n%s\n", r->method, r->path, r->query, tsb, nonce);
    if (m < 0 || (size_t)m + body_len >= need) { free(msg); return 0; }
    if (body_len > 0) memcpy(msg + m, body, body_len);
    size_t total = (size_t)m + body_len;
    int ok = peer_hmac_verify(p->secret, msg, total, sig);
    free(msg);
    if (!ok) return 0;
    if (!peer_nonce_accept(p->id, nonce, now)) return 0;
    if (who) *who = *p;
    return 1;
}

static int peer_auth_media_token(const Req *r, PeerRec *who) {
    char pid[128] = "", expb[32] = "", nonce[128] = "", sig[128] = "";
    if (!req_query(r, "peer_id", pid, sizeof(pid))) return 0;
    if (!req_query(r, "exp", expb, sizeof(expb))) return 0;
    if (!req_query(r, "nonce", nonce, sizeof(nonce))) return 0;
    if (!req_query(r, "sig", sig, sizeof(sig))) return 0;
    if (!pid[0] || !expb[0] || !nonce[0] || !sig[0]) return 0;
    size_t nl = strlen(nonce);
    if (nl < 16 || nl > 127) return 0;
    int64_t exp = strtoll(expb, NULL, 10);
    int64_t now = (int64_t)time(NULL);
    if (exp <= now || exp > now + 7200) return 0;
    PeerRec peers[32];
    int n = peer_load_all(peers, 32);
    PeerRec *p = peer_find(peers, n, pid);
    if (!p || !p->secret[0]) return 0;
    char msg[4096];
    int m = snprintf(msg, sizeof(msg), "media\n%s\n%s\n%s\n%s", pid, r->path, expb, nonce);
    if (m <= 0 || (size_t)m >= sizeof(msg)) return 0;
    if (!peer_hmac_verify(p->secret, msg, (size_t)m, sig)) return 0;
    if (who) *who = *p;
    return 1;
}

static int peer_read_pair_code(char *code_out, size_t cap, int64_t *expires_out) {
    peer_paths();
    if (cap) code_out[0] = 0;
    if (expires_out) *expires_out = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_peer_code_path, &txt, NULL) || !txt) return 0;
    char *save = NULL;
    char *line = strtok_s(txt, "\r\n", &save);
    while (line) {
        while (*line == ' ' || *line == '\t') line++;
        size_t ll = strlen(line);
        while (ll > 0 && (line[ll - 1] == ' ' || line[ll - 1] == '\t')) line[--ll] = 0;
        if (ll > 0) {
            char *f[4] = {0};
            int nf = split_tabs(line, f, 4);
            if (nf >= 1 && f[0][0]) {
                copy_str(code_out, cap, f[0]);
                if (nf >= 2 && expires_out) *expires_out = strtoll(f[1], NULL, 10);
                free(txt);
                return 1;
            }
        }
        line = strtok_s(NULL, "\r\n", &save);
    }
    free(txt);
    return 0;
}

static int peer_check_pair_code(const char *code) {
    if (!code || !code[0]) return 0;
    char saved[128] = "";
    int64_t exp = 0;
    if (!peer_read_pair_code(saved, sizeof(saved), &exp)) return 0;
    if (exp > 0 && (int64_t)time(NULL) > exp) return 0;
    return streqi(saved, code);
}

static void peer_append_line(const char *path, const char *line) {
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    // Ensure a leading newline if the previous file does not end with one.
    DWORD sz = GetFileSize(h, NULL);
    if (sz > 0) {
        HANDLE rh = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (rh != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER pos;
            pos.QuadPart = sz - 1;
            SetFilePointerEx(rh, pos, NULL, FILE_BEGIN);
            char last = 0;
            DWORD got = 0;
            if (ReadFile(rh, &last, 1, &got, NULL) && got == 1 && last != '\n') {
                DWORD wrote = 0;
                WriteFile(h, "\n", 1, &wrote, NULL);
            }
            CloseHandle(rh);
        }
    }
    DWORD wrote = 0;
    WriteFile(h, line, (DWORD)strlen(line), &wrote, NULL);
    CloseHandle(h);
}

static void peer_json_response_text(Req *r, int code, const char *text) {
    if (!text || !text[0]) text = "{}";
    send_response_raw(r->sock, code, "application/json; charset=utf-8", NULL, text, strlen(text), 0, 0);
}

static void peer_handle_pair(Req *r, const char *sub, int init_step) {
    if (!streqi(r->method, "POST")) { respond_json_err(r->sock, 405, "POST required"); return; }
    char code[128] = "", device_id[128] = "", device_name[128] = "", url[512] = "";
    json_str_value(r->body ? r->body : "", "code", code, sizeof(code));
    json_str_value(r->body ? r->body : "", "device_id", device_id, sizeof(device_id));
    json_str_value(r->body ? r->body : "", "device_name", device_name, sizeof(device_name));
    json_str_value(r->body ? r->body : "", "url", url, sizeof(url));
    if (!peer_check_pair_code(code)) {
        peer_note_auth_fail();
        respond_json_err(r->sock, 403, "Invalid or expired pairing code");
        return;
    }
    if (init_step) {
        SB b;
        sb_init(&b);
        sb_ch(&b, '{');
        sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
        char mname[128];
        peer_machine_name(mname, sizeof(mname));
        sb_kv_str(&b, "device_name", mname, 1);
        char challenge[65];
        char seed[256];
        snprintf(seed, sizeof(seed), "torlink-peer:%s:%s", g_cfg.server_id, code);
        hash32(seed, challenge);
        sb_kv_str(&b, "challenge", challenge, 1);
        sb_ch(&b, '}');
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    if (strlen(device_id) < 8 || device_id[0] == 0 || url[0] == 0 ||
        (!starts_withi(url, "http://") && !starts_withi(url, "https://"))) {
        respond_json_err(r->sock, 400, "device_id and http(s) url are required");
        return;
    }
    peer_paths();
    char secret[65];
    random_hex(secret, 64);
    char secret_prot[2048];
    if (!peer_protect_secret(secret, secret_prot, sizeof(secret_prot))) {
        respond_json_err(r->sock, 500, "Could not protect peer secret");
        return;
    }
    PeerRec peers[64];
    int n = peer_load_all(peers, 64);
    char idc[128], namec[128], urlc[512], protc[2048];
    peer_clean_field(idc, sizeof(idc), device_id);
    peer_clean_field(namec, sizeof(namec), device_name[0] ? device_name : "Torlink PC");
    peer_clean_field(urlc, sizeof(urlc), url);
    size_t ul = strlen(urlc);
    while (ul > 0 && urlc[ul - 1] == '/') urlc[--ul] = 0;
    copy_str(protc, sizeof(protc), secret_prot);
    int replaced = 0;
    for (int i = 0; i < n; i++) {
        if (streqi(peers[i].id, idc)) {
            copy_str(peers[i].name, sizeof(peers[i].name), namec);
            copy_str(peers[i].url, sizeof(peers[i].url), urlc);
            copy_str(peers[i].secret_prot, sizeof(peers[i].secret_prot), protc);
            copy_str(peers[i].secret, sizeof(peers[i].secret), secret);
            replaced = 1;
            break;
        }
    }
    if (!replaced && n < 64) {
        PeerRec *p = &peers[n++];
        memset(p, 0, sizeof(*p));
        copy_str(p->id, sizeof(p->id), idc);
        copy_str(p->name, sizeof(p->name), namec);
        copy_str(p->url, sizeof(p->url), urlc);
        copy_str(p->secret_prot, sizeof(p->secret_prot), protc);
        copy_str(p->secret, sizeof(p->secret), secret);
    }
    SB out;
    sb_init(&out);
    for (int i = 0; i < n; i++) {
        char line[3000];
        snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\n",
                 peers[i].id, peers[i].name, peers[i].url, peers[i].secret_prot);
        sb_add(&out, line);
    }
    write_file_atomic_utf8(g_peer_peers_path, out.p ? out.p : "", out.n);
    sb_free(&out);
    DeleteFileA(g_peer_code_path);
    peer_wake_event();
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
    char mname[128];
    peer_machine_name(mname, sizeof(mname));
    sb_kv_str(&b, "device_name", mname, 1);
    sb_kv_str(&b, "name", mname, 1);
    sb_kv_str(&b, "secret", secret, 1);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
    (void)sub;
}

static void peer_respond_me(Req *r, const PeerRec *who) {
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
    char mname[128];
    peer_machine_name(mname, sizeof(mname));
    sb_kv_str(&b, "device_name", mname, 1);
    sb_kv_str(&b, "peer_id", who ? who->id : "", 1);
    sb_kv_str(&b, "peer_name", who ? who->name : "", 1);
    sb_kv_str(&b, "api", "peer-v1", 1);
    sb_add(&b, ",\"server_api\":");
    sb_ll(&b, TSERVER_API_VERSION);
    sb_add(&b, ",\"capabilities\":[\"library\",\"stream\",\"subtitles\",\"downloads\",\"sync\",\"transfer\"]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

typedef struct {
    char suffix[256];
    uint64_t deleted_at;
} PeerIgnoredSub;

static uint64_t peer_filetime_unix_secs(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart >= 116444736000000000ULL
        ? (uint64_t)((u.QuadPart - 116444736000000000ULL) / 10000000ULL) : 0ULL;
}

static int peer_ignored_suffix_valid(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n < 2 || n > 200) return 0;
    if (s[0] != '.') return 0;
    if (strstr(s, "..")) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_')) return 0;
    }
    const char *dot = strrchr(s, '.');
    if (!dot || !dot[1]) return 0;
    return streqi(dot + 1, "srt") || streqi(dot + 1, "vtt") || streqi(dot + 1, "ass") || streqi(dot + 1, "ssa");
}

static int peer_load_ignored_subs(const char *video_path, PeerIgnoredSub *out, int max) {
    int count = 0;
    if (!video_path || !video_path[0] || !out || max <= 0) return 0;
    wchar_t *w = NULL;
    if (!utf8_to_wide_alloc(video_path, &w)) return 0;
    wchar_t marker[2200];
    int mn = swprintf(marker, 2200, L"%ls.torlink-ignored-subs", w);
    free(w);
    if (mn <= 0) return 0;
    HANDLE h = CreateFileW(marker, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FILETIME ft;
    uint64_t fallback = 0;
    if (GetFileTime(h, NULL, NULL, &ft)) fallback = peer_filetime_unix_secs(ft);
    char buf[16385];
    DWORD rd = 0;
    if (!ReadFile(h, buf, 16384, &rd, NULL)) rd = 0;
    CloseHandle(h);
    buf[rd] = 0;
    char *save = NULL;
    for (char *line = strtok_s(buf, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
        while (*line == ' ' || *line == '\t') line++;
        size_t ll = strlen(line);
        while (ll > 0 && (line[ll - 1] == ' ' || line[ll - 1] == '\t')) line[--ll] = 0;
        if (!ll) continue;
        char *tab = strchr(line, '\t');
        uint64_t ts = fallback;
        if (tab) {
            *tab = 0;
            size_t sl0 = strlen(line);
            while (sl0 > 0 && line[sl0 - 1] == ' ') line[--sl0] = 0;
            ts = (uint64_t)strtoull(tab + 1, NULL, 10);
        }
        char low[256];
        size_t sl = strlen(line);
        if (sl >= sizeof(low)) continue;
        for (size_t i = 0; i < sl; i++) low[i] = (char)tolower((unsigned char)line[i]);
        low[sl] = 0;
        if (!peer_ignored_suffix_valid(low)) continue;
        int found = -1;
        for (int i = 0; i < count; i++) {
            if (strcmp(out[i].suffix, low) == 0) { found = i; break; }
        }
        if (found >= 0) {
            if (ts > out[found].deleted_at) out[found].deleted_at = ts;
        } else if (count < max) {
            copy_str(out[count].suffix, sizeof(out[count].suffix), low);
            out[count].deleted_at = ts;
            count++;
        }
    }
    return count;
}

static void peer_respond_library(Req *r) {
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
    char mname[128];
    peer_machine_name(mname, sizeof(mname));
    sb_kv_str(&b, "device_name", mname, 1);
    sb_add(&b, ",\"items\":[");
    EnterCriticalSection(&g_lock);
    int first = 1;
    for (int i = 0; i < g_item_count; i++) {
        Item *it = &g_items[i];
        if (it->type != 0 && it->type != 3) continue;
        if (!it->path_utf8[0]) continue;
        if (!first) sb_ch(&b, ',');
        first = 0;
        const char *title = it->meta_title[0] ? it->meta_title : it->name;
        int runtime = (int)(it->meta_runtime_ticks / 10000000LL);
        PeerIgnoredSub ignored_subs[32];
        int ignored_n = peer_load_ignored_subs(it->path_utf8, ignored_subs, 32);
        sb_ch(&b, '{');
        sb_kv_str(&b, "id", it->id, 0);
        sb_kv_str(&b, "kind", it->type == 0 ? "movie" : "episode", 1);
        sb_kv_str(&b, "base_name", it->name, 1);
        sb_kv_str(&b, "name", it->name, 1);
        sb_kv_str(&b, "title", title, 1);
        sb_kv_ll(&b, "year", it->meta_year > 0 ? it->meta_year : it->year, 1);
        sb_kv_str(&b, "series_id", it->series_id, 1);
        sb_kv_str(&b, "series_name", it->meta_title[0] && it->type == 3 ? it->meta_title : it->series_name, 1);
        sb_kv_ll(&b, "season", it->season_num, 1);
        sb_kv_ll(&b, "episode", it->ep_num, 1);
        sb_kv_str(&b, "container", it->container, 1);
        sb_kv_ll(&b, "size", (long long)it->file_size, 1);
        sb_kv_bool(&b, "enhanced_audio", it->enhanced_audio ? 1 : 0, 1);
        sb_kv_ll(&b, "runtime_ticks", (long long)it->meta_runtime_ticks, 1);
        sb_kv_ll(&b, "runtime_mins", runtime, 1);
        sb_kv_str(&b, "overview", it->meta_overview[0] ? it->meta_overview : it->overview, 1);
        sb_kv_str(&b, "genres", it->meta_genres, 1);
        char rating[32] = "";
        if (it->meta_rating > 0.0) snprintf(rating, sizeof(rating), "%.1f", it->meta_rating);
        sb_kv_str(&b, "rating", rating, 1);
        sb_kv_str(&b, "tmdb_id", it->meta_tmdb_id, 1);
        sb_add(&b, ",\"subs\":[");
        int sfirst = 1, local = 0;
        for (int k = 0; k < g_sub_count; k++) {
            if (strcmp(g_subs[k].item_id, it->id) != 0) continue;
            if (!sfirst) sb_ch(&b, ',');
            sfirst = 0;
            sb_ch(&b, '{');
            sb_kv_ll(&b, "index", 2 + local, 0);
            sb_kv_str(&b, "lang", g_subs[k].lang, 1);
            sb_kv_str(&b, "codec", g_subs[k].codec, 1);
            sb_kv_str(&b, "title", g_subs[k].title, 1);
            sb_kv_str(&b, "suffix", g_subs[k].suffix, 1);
            sb_kv_ll(&b, "size", (long long)g_subs[k].size, 1);
            sb_kv_ll(&b, "mtime", (long long)g_subs[k].mtime, 1);
            sb_kv_str(&b, "hash", g_subs[k].hash, 1);
            sb_ch(&b, '}');
            local++;
        }
        sb_ch(&b, ']');
        sb_add(&b, ",\"ignored_subs\":[");
        for (int gi = 0; gi < ignored_n; gi++) {
            if (gi > 0) sb_ch(&b, ',');
            sb_ch(&b, '{');
            sb_kv_str(&b, "suffix", ignored_subs[gi].suffix, 0);
            sb_kv_ll(&b, "deleted_at", (long long)ignored_subs[gi].deleted_at, 1);
            sb_ch(&b, '}');
        }
        sb_ch(&b, ']');
        sb_ch(&b, '}');
    }
    LeaveCriticalSection(&g_lock);
    sb_add(&b, "]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void peer_handle_media(Req *r, char segs[TSERVER_MAX_SEGS][256], int nseg) {
    if (nseg < 4) { respond_json_err(r->sock, 404, "Media endpoint not found"); return; }
    const char *id = segs[3];
    if (nseg >= 5 && streqi(segs[4], "stream")) {
        Item it;
        EnterCriticalSection(&g_lock);
        int has = copy_item_locked(id, &it);
        LeaveCriticalSection(&g_lock);
        if (!has) { respond_json_err(r->sock, 404, "Item not found"); return; }
        serve_file_response(r, &it);
        return;
    }
    if (nseg >= 6 && streqi(segs[4], "subtitles")) {
        int idx = atoi(segs[5]);
        serve_subtitle_response(r, id, idx);
        return;
    }
    if (nseg >= 6 && streqi(segs[4], "image")) {
        respond_item_image(r, id, segs[5]);
        return;
    }
    respond_json_err(r->sock, 404, "Media endpoint not found");
}

static void peer_handle_downloads(Req *r, char segs[TSERVER_MAX_SEGS][256], int nseg, const PeerRec *who) {
    peer_paths();
    if (nseg == 3) {
        if (streqi(r->method, "GET")) {
            char *txt = NULL;
            size_t len = 0;
            if (read_file_utf8(g_peer_local_downloads_path, &txt, &len) && txt && len > 0 && txt[0] == '{') {
                send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, txt, len, 0, 0);
                free(txt);
            } else {
                if (txt) free(txt);
                peer_json_response_text(r, 200, "{\"downloads\":[]}");
            }
            return;
        }
        if (streqi(r->method, "POST")) {
            char clean[8192];
            peer_clean_field(clean, sizeof(clean), r->body ? r->body : "{}");
            char line[9000];
            snprintf(line, sizeof(line), "%lld\t%s\n", (long long)time(NULL), clean);
            peer_append_line(g_peer_download_inbox_path, line);
            peer_json_response_text(r, 200, "{\"ok\":true,\"queued\":true}");
            return;
        }
    }
    if (nseg == 5 && streqi(r->method, "POST")) {
        const char *id = segs[3] ? segs[3] : "";
        const char *op = segs[4] ? segs[4] : "";
        if (streqi(op, "pause") || streqi(op, "resume") || streqi(op, "cancel") || streqi(op, "remove")) {
            char line[512];
            snprintf(line, sizeof(line), "%s\t%s\n", id, op);
            peer_append_line(g_peer_download_actions_path, line);
            peer_json_response_text(r, 200, "{\"ok\":true}");
            return;
        }
    }
    respond_json_err(r->sock, 404, "Download endpoint not found");
    (void)who;
}

static void peer_sync_free(PeerSyncRec *recs, int count) {
    if (!recs) return;
    for (int i = 0; i < count; i++) {
        free(recs[i].value);
        recs[i].value = NULL;
    }
}

static void peer_sync_load(PeerSyncRec *recs, int *count) {
    peer_paths();
    *count = 0;
    char *txt = NULL;
    if (!read_file_utf8(g_peer_sync_records_path, &txt, NULL) || !txt) return;
    char *save = NULL;
    for (char *line = strtok_s(txt, "\r\n", &save); line && *count < PEER_MAX_RECORDS; line = strtok_s(NULL, "\r\n", &save)) {
        if (!line[0]) continue;
        char *f[8] = {0};
        int nf = split_tabs(line, f, 8);
        if (nf < 6) continue;
        PeerSyncRec *rec = &recs[(*count)++];
        memset(rec, 0, sizeof(*rec));
        copy_str(rec->key, sizeof(rec->key), f[0]);
        size_t hxlen = f[1] ? strlen(f[1]) : 0;
        if (hxlen > 0 && (hxlen & 1u) == 0 && hxlen / 2u <= PEER_MAX_SYNC_VALUE) {
            size_t cap = hxlen / 2u;
            unsigned char *buf = (unsigned char *)malloc(cap + 1u);
            if (buf) {
                size_t blen = 0;
                if (peer_hex_decode(f[1], buf, cap, &blen)) {
                    rec->value = (char *)malloc(blen + 1u);
                    if (rec->value) {
                        if (blen) memcpy(rec->value, buf, blen);
                        rec->value[blen] = 0;
                    }
                }
                free(buf);
            }
        }
        if (!rec->value) {
            rec->value = (char *)malloc(1u);
            if (rec->value) rec->value[0] = 0;
        }
        rec->updated_at = strtoll(f[2], NULL, 10);
        copy_str(rec->origin, sizeof(rec->origin), f[3]);
        rec->rev = strtoll(f[4], NULL, 10);
        rec->tombstone = atoi(f[5]);
    }
    free(txt);
}

static void peer_sync_save(PeerSyncRec *recs, int count) {
    peer_paths();
    SB b;
    sb_init(&b);
    for (int i = 0; i < count; i++) {
        char keyc[PEER_MAX_REC_LEN];
        peer_clean_field(keyc, sizeof(keyc), recs[i].key);
        const char *val = recs[i].value ? recs[i].value : "";
        size_t vlen = strlen(val);
        char *hx = (char *)malloc(vlen * 2u + 1u);
        if (!hx) continue;
        peer_hex_encode((const unsigned char *)val, vlen, hx, vlen * 2u + 1u);
        size_t lcap = PEER_MAX_REC_LEN + vlen * 2u + 512u;
        char *line = (char *)malloc(lcap);
        if (line) {
            snprintf(line, lcap, "%s\t%s\t%lld\t%s\t%lld\t%d\n",
                     keyc, hx, (long long)recs[i].updated_at, recs[i].origin,
                     (long long)recs[i].rev, recs[i].tombstone ? 1 : 0);
            sb_add(&b, line);
            free(line);
        }
        free(hx);
    }
    write_file_atomic_utf8(g_peer_sync_records_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void peer_handle_sync(Req *r, const PeerRec *who) {
    peer_paths();
    if (streqi(r->method, "GET")) {
        int64_t since = 0;
        char sbuf[64] = "";
        if (req_query(r, "since", sbuf, sizeof(sbuf))) since = strtoll(sbuf, NULL, 10);
        PeerSyncRec *recs = (PeerSyncRec *)calloc(PEER_MAX_RECORDS, sizeof(PeerSyncRec));
        if (!recs) { respond_json_err(r->sock, 500, "out of memory"); return; }
        int n = 0;
        peer_sync_load(recs, &n);
        int64_t maxrev = since;
        SB b;
        sb_init(&b);
        sb_ch(&b, '{');
        sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
        char mname[128];
        peer_machine_name(mname, sizeof(mname));
        sb_kv_str(&b, "device_name", mname, 1);
        sb_kv_str(&b, "machine_name", mname, 1);
        sb_add(&b, ",\"records\":[");
        int first = 1;
        for (int i = 0; i < n; i++) {
            if (recs[i].rev > maxrev) maxrev = recs[i].rev;
            if (recs[i].rev <= since) continue;
            if (strncmp(recs[i].key, "secret:", 7) == 0) continue;
            if (!first) sb_ch(&b, ',');
            first = 0;
            sb_ch(&b, '{');
            sb_kv_str(&b, "key", recs[i].key, 0);
            sb_kv_str(&b, "value", recs[i].value ? recs[i].value : "", 1);
            sb_kv_ll(&b, "updated_at", (long long)recs[i].updated_at, 1);
            sb_kv_str(&b, "origin", recs[i].origin, 1);
            sb_kv_ll(&b, "rev", (long long)recs[i].rev, 1);
            sb_kv_bool(&b, "tombstone", recs[i].tombstone, 1);
            sb_ch(&b, '}');
        }
        sb_add(&b, "],");
        sb_kv_ll(&b, "cursor", (long long)maxrev, 0);
        sb_ch(&b, '}');
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        peer_sync_free(recs, n);
        free(recs);
        return;
    }
    if (streqi(r->method, "POST")) {
        PeerSyncRec *recs = (PeerSyncRec *)calloc(PEER_MAX_RECORDS, sizeof(PeerSyncRec));
        if (!recs) { respond_json_err(r->sock, 500, "out of memory"); return; }
        int n = 0;
        peer_sync_load(recs, &n);
        int64_t maxrev = 0;
        for (int i = 0; i < n; i++) if (recs[i].rev > maxrev) maxrev = recs[i].rev;
        int changed = 0;
        const char *body = r->body ? r->body : "";
        const char *p = strstr(body, "\"records\"");
        if (p) {
            p = strchr(p, '[');
            if (p) p++;
            while (p && *p) {
                while (*p && *p != '{' && *p != ']') p++;
                if (!*p || *p == ']') break;
                const char *start = p;
                int depth = 0, in_str = 0, esc = 0;
                for (; *p; p++) {
                    char c = *p;
                    if (in_str) {
                        if (esc) esc = 0;
                        else if (c == '\\') esc = 1;
                        else if (c == '"') in_str = 0;
                    } else {
                        if (c == '"') in_str = 1;
                        else if (c == '{') depth++;
                        else if (c == '}') {
                            depth--;
                            if (depth == 0) { p++; break; }
                        }
                    }
                }
                size_t olen = (size_t)(p - start);
                if (olen == 0 || olen > PEER_MAX_SYNC_VALUE) break;
                char *obj = (char *)malloc(olen + 1u);
                if (!obj) break;
                memcpy(obj, start, olen);
                obj[olen] = 0;
                char key[PEER_MAX_REC_LEN] = "", origin[64] = "";
                int64_t updated_at = 0;
                int tomb = 0;
                json_str_value(obj, "key", key, sizeof(key));
                json_i64_value(obj, "updated_at", &updated_at);
                json_str_value(obj, "origin", origin, sizeof(origin));
                json_bool_value(obj, "tombstone", &tomb);
                char *value = (char *)malloc(olen + 1u);
                if (!value) { free(obj); break; }
                value[0] = 0;
                json_str_value(obj, "value", value, olen + 1u);
                free(obj);
                if (key[0]) {
                    if (!origin[0]) copy_str(origin, sizeof(origin), who ? who->id : "remote");
                    int found = -1;
                    for (int i = 0; i < n; i++) {
                        if (strcmp(recs[i].key, key) == 0) { found = i; break; }
                    }
                    int take = 0;
                    if (found < 0) take = 1;
                    else if (updated_at > recs[found].updated_at) take = 1;
                    else if (updated_at == recs[found].updated_at && strcmp(origin, recs[found].origin) > 0) take = 1;
                    if (take) {
                        int slot = found;
                        if (slot < 0) {
                            if (n >= PEER_MAX_RECORDS) slot = -1;
                            else slot = n++;
                        }
                        if (slot >= 0) {
                            free(recs[slot].value);
                            recs[slot].value = NULL;
                            copy_str(recs[slot].key, sizeof(recs[slot].key), key);
                            recs[slot].value = value;
                            value = NULL;
                            recs[slot].updated_at = updated_at;
                            copy_str(recs[slot].origin, sizeof(recs[slot].origin), origin);
                            recs[slot].rev = ++maxrev;
                            recs[slot].tombstone = tomb;
                            changed = 1;
                        }
                    }
                }
                free(value);
            }
        }
        if (changed) {
            peer_sync_save(recs, n);
            peer_wake_event();
        }
        SB b;
        sb_init(&b);
        sb_ch(&b, '{');
        sb_kv_bool(&b, "ok", 1, 0);
        sb_kv_ll(&b, "cursor", (long long)maxrev, 1);
        sb_ch(&b, '}');
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        peer_sync_free(recs, n);
        free(recs);
        return;
    }
    respond_json_err(r->sock, 405, "GET or POST required");
}

static void peer_respond_events(Req *r) {
    peer_paths();
    long long cursor = 0;
    PeerSyncRec *recs = (PeerSyncRec *)calloc(PEER_MAX_RECORDS, sizeof(PeerSyncRec));
    if (recs) {
        int n = 0;
        peer_sync_load(recs, &n);
        for (int i = 0; i < n; i++) if (recs[i].rev > cursor) cursor = recs[i].rev;
        peer_sync_free(recs, n);
        free(recs);
    }
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_str(&b, "device_id", g_cfg.server_id, 0);
    char mname[128];
    peer_machine_name(mname, sizeof(mname));
    sb_kv_str(&b, "device_name", mname, 1);
    sb_kv_ll(&b, "cursor", cursor, 1);
    sb_kv_str(&b, "protocol", "peer-v1", 1);
    sb_add(&b, ",\"events\":[]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void handle_peer_api(Req *r, char segs[TSERVER_MAX_SEGS][256], int nseg) {
    peer_paths();
    if (peer_rate_limited()) {
        respond_json_err(r->sock, 429, "Too many failed peer authentication attempts; retry shortly");
        return;
    }
    if (nseg >= 3 && streqi(segs[2], "pair")) {
        if (streqi(r->method, "POST")) {
            if (nseg >= 4 && streqi(segs[3], "init")) { peer_handle_pair(r, "init", 1); return; }
            if (nseg >= 4 && streqi(segs[3], "confirm")) { peer_handle_pair(r, "confirm", 0); return; }
            // bare /pair behaves as confirm for convenience
            if (nseg == 3) { peer_handle_pair(r, "confirm", 0); return; }
        }
        respond_json_err(r->sock, 404, "Pair endpoint not found");
        return;
    }
    PeerRec who;
    memset(&who, 0, sizeof(who));
    int peer_authed = peer_auth_signed_request(r, &who);
    if (!peer_authed && nseg >= 3 && streqi(segs[2], "media")) {
        peer_authed = peer_auth_media_token(r, &who);
    }
    if (!peer_authed) {
        peer_note_auth_fail();
        respond_json_err(r->sock, 401, "Peer authentication required");
        return;
    }
    if (nseg >= 3 && streqi(segs[2], "me")) { peer_respond_me(r, &who); return; }
    if (nseg >= 3 && streqi(segs[2], "events")) { peer_respond_events(r); return; }
    if (nseg >= 3 && streqi(segs[2], "library")) { peer_respond_library(r); return; }
    if (nseg >= 3 && streqi(segs[2], "media")) { peer_handle_media(r, segs, nseg); return; }
    if (nseg >= 3 && streqi(segs[2], "downloads")) { peer_handle_downloads(r, segs, nseg, &who); return; }
    if (nseg >= 3 && streqi(segs[2], "sync")) { peer_handle_sync(r, &who); return; }
    respond_json_err(r->sock, 404, "Peer endpoint not found");
}

/* AES-256-CBC with a random IV for encrypted user-data sync (secrets, etc.).
 * The key is derived as SHA-256(raw key material); output is IV || ciphertext. */
static int peer_sha256(const uint8_t *in, size_t inlen, uint8_t out[32]) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return 0;
    int ok = 0;
    if (BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) == 0) {
        if (BCryptHashData(hash, (PUCHAR)in, (ULONG)inlen, 0) == 0 &&
            BCryptFinishHash(hash, out, 32, 0) == 0) ok = 1;
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

__declspec(dllexport) int32_t torlink_peer_encrypt(const uint8_t *plain, size_t plain_len,
                                                   const uint8_t *key, size_t key_len,
                                                   uint8_t *out, size_t out_cap) {
    if (!plain || !key || key_len == 0 || !out || out_cap < 32) return -1;
    uint8_t akey[32];
    if (!peer_sha256(key, key_len, akey)) return -1;
    BCRYPT_ALG_HANDLE hAes = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    int32_t result = -1;
    if (BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, NULL, 0) == 0) {
        if (BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                              sizeof(BCRYPT_CHAIN_MODE_CBC), 0) == 0 &&
            BCryptGenerateSymmetricKey(hAes, &hKey, NULL, 0, akey, 32, 0) == 0) {
            uint8_t iv[16];
            if (BCryptGenRandom(NULL, iv, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
                uint8_t iv2[16];
                memcpy(iv2, iv, 16);
                ULONG need = 0;
                if (BCryptEncrypt(hKey, (PUCHAR)plain, (ULONG)plain_len, NULL, iv2, 16, NULL, 0,
                                  &need, BCRYPT_BLOCK_PADDING) == 0 && 16u + need <= out_cap) {
                    memcpy(out, iv, 16);
                    ULONG got = 0;
                    memcpy(iv2, iv, 16);
                    if (BCryptEncrypt(hKey, (PUCHAR)plain, (ULONG)plain_len, NULL, iv2, 16,
                                      out + 16, (ULONG)(out_cap - 16), &got, BCRYPT_BLOCK_PADDING) == 0) {
                        result = (int32_t)(16u + got);
                    }
                }
            }
            BCryptDestroyKey(hKey);
        }
        BCryptCloseAlgorithmProvider(hAes, 0);
    }
    SecureZeroMemory(akey, sizeof(akey));
    return result;
}

__declspec(dllexport) int32_t torlink_peer_decrypt(const uint8_t *cipher, size_t cipher_len,
                                                   const uint8_t *key, size_t key_len,
                                                   uint8_t *out, size_t out_cap) {
    if (!cipher || cipher_len <= 16 || !key || key_len == 0 || !out) return -1;
    uint8_t akey[32];
    if (!peer_sha256(key, key_len, akey)) return -1;
    BCRYPT_ALG_HANDLE hAes = NULL;
    BCRYPT_KEY_HANDLE hKey = NULL;
    int32_t result = -1;
    if (BCryptOpenAlgorithmProvider(&hAes, BCRYPT_AES_ALGORITHM, NULL, 0) == 0) {
        if (BCryptSetProperty(hAes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                              sizeof(BCRYPT_CHAIN_MODE_CBC), 0) == 0 &&
            BCryptGenerateSymmetricKey(hAes, &hKey, NULL, 0, akey, 32, 0) == 0) {
            uint8_t iv[16];
            memcpy(iv, cipher, 16);
            ULONG got = 0;
            if (BCryptDecrypt(hKey, (PUCHAR)(cipher + 16), (ULONG)(cipher_len - 16), NULL,
                              iv, 16, out, (ULONG)out_cap, &got, BCRYPT_BLOCK_PADDING) == 0) {
                result = (int32_t)got;
            }
            BCryptDestroyKey(hKey);
        }
        BCryptCloseAlgorithmProvider(hAes, 0);
    }
    SecureZeroMemory(akey, sizeof(akey));
    return result;
}

/* Stream an HTTP(S) URL to a local file with WinHTTP (used by Download to this
 * device). Supports Range resume into a partial file, cancellation via a marker
 * file, and live progress (`done\ttotal`) written to a progress file.
 * Returns final bytes on disk, -2 when cancelled, or <=0 on failure. */
static void peer_write_transfer_progress_w(const wchar_t *wprogress, int64_t done, int64_t total) {
    if (!wprogress || !wprogress[0]) return;
    HANDLE h = CreateFileW(wprogress, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char line[80];
    int n = snprintf(line, sizeof(line), "%lld\t%lld\n", (long long)done, (long long)total);
    DWORD wrote = 0;
    if (n > 0) WriteFile(h, line, (DWORD)n, &wrote, NULL);
    CloseHandle(h);
}

static int64_t peer_file_size_w(const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return 0;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 0;
    LARGE_INTEGER li;
    li.HighPart = (LONG)d.nFileSizeHigh;
    li.LowPart = d.nFileSizeLow;
    return (int64_t)li.QuadPart;
}

static int peer_cancel_marker_w(const wchar_t *wcancel) {
    if (!wcancel || !wcancel[0]) return 0;
    return GetFileAttributesW(wcancel) != INVALID_FILE_ATTRIBUTES;
}

__declspec(dllexport) int64_t torlink_peer_download_file_ex(const uint8_t *url, size_t url_len,
                                                            const uint8_t *headers, size_t headers_len,
                                                            const uint8_t *dest, size_t dest_len,
                                                            const uint8_t *progress, size_t progress_len,
                                                            const uint8_t *cancel, size_t cancel_len) {
    if (!url || url_len == 0 || url_len > 1800 || !dest || dest_len == 0 || dest_len > 1500) return -1;
    char url8[1900], dest8[1600], prog8[1600] = "", canc8[1600] = "";
    memcpy(url8, url, url_len); url8[url_len] = 0;
    memcpy(dest8, dest, dest_len); dest8[dest_len] = 0;
    if (progress && progress_len > 0 && progress_len < sizeof(prog8)) {
        memcpy(prog8, progress, progress_len); prog8[progress_len] = 0;
    }
    if (cancel && cancel_len > 0 && cancel_len < sizeof(canc8)) {
        memcpy(canc8, cancel, cancel_len); canc8[cancel_len] = 0;
    }
    wchar_t *wurl = NULL, *wdest = NULL, *wprog = NULL, *wcanc = NULL;
    if (!utf8_to_wide_alloc(url8, &wurl) || !utf8_to_wide_alloc(dest8, &wdest)) {
        if (wurl) free(wurl);
        if (wdest) free(wdest);
        return -1;
    }
    if (prog8[0]) utf8_to_wide_alloc(prog8, &wprog);
    if (canc8[0]) utf8_to_wide_alloc(canc8, &wcanc);
    if (peer_cancel_marker_w(wcanc)) {
        free(wurl); free(wdest);
        if (wprog) free(wprog);
        if (wcanc) free(wcanc);
        return -2;
    }
    DWORD delay_ms = 0;
    char env_delay[32] = "";
    if (GetEnvironmentVariableA("TORLINK_PEER_TRANSFER_CHUNK_DELAY_MS", env_delay, sizeof(env_delay)) > 0) {
        int dv = atoi(env_delay);
        if (dv > 0 && dv <= 5000) delay_ms = (DWORD)dv;
    }
    int64_t existing = peer_file_size_w(wdest);
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t host[512] = L"", path[2048] = L"";
    uc.lpszHostName = host;
    uc.dwHostNameLength = 511;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2047;
    int64_t result = -1;
    if (WinHttpCrackUrl(wurl, 0, 0, &uc)) {
        HINTERNET session = WinHttpOpen(L"Torlink Desktop/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (session) {
            WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
            HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
            if (connect) {
                HINTERNET request = WinHttpOpenRequest(connect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                                       WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                       uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
                if (request) {
                    if (existing > 0) {
                        wchar_t range_hdr[128];
                        swprintf(range_hdr, 128, L"Range: bytes=%lld-", (long long)existing);
                        WinHttpAddRequestHeaders(request, range_hdr, (DWORD)-1L,
                                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                    }
                    LPCWSTR hdrs = WINHTTP_NO_ADDITIONAL_HEADERS;
                    DWORD hdr_len = 0;
                    wchar_t *whdr = NULL;
                    if (headers && headers_len > 0 && headers_len < 2048) {
                        char h8[2100];
                        memcpy(h8, headers, headers_len); h8[headers_len] = 0;
                        if (utf8_to_wide_alloc(h8, &whdr)) {
                            hdrs = whdr;
                            hdr_len = (DWORD)-1L;
                        }
                    }
                    int sent = WinHttpSendRequest(request, hdrs, hdr_len, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                               WinHttpReceiveResponse(request, NULL);
                    if (whdr) free(whdr);
                    if (sent) {
                        DWORD status = 0, sl = sizeof(status);
                        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX);
                        int resume = 0;
                        if (existing > 0 && status == 206) resume = 1;
                        else if (status >= 200 && status < 300) resume = 0;
                        else if (existing > 0 && status == 416) resume = 2;
                        else resume = -1;
                        if (resume == 2) {
                            peer_write_transfer_progress_w(wprog, existing, existing);
                            result = existing;
                        }
                        if (resume >= 0 && resume != 2) {
                            DWORD clen = 0, csz = sizeof(clen);
                            int64_t total = 0;
                            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                                    WINHTTP_HEADER_NAME_BY_INDEX, &clen, &csz, WINHTTP_NO_HEADER_INDEX)) {
                                total = clen;
                            }
                            if (resume && total > 0) total += existing;
                            create_dirs_for_w(wdest);
                            HANDLE fh = CreateFileW(wdest, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                    NULL, resume ? OPEN_ALWAYS : CREATE_ALWAYS,
                                                    FILE_ATTRIBUTE_NORMAL, NULL);
                            if (fh != INVALID_HANDLE_VALUE) {
                                int64_t done = resume ? existing : 0;
                                if (resume) {
                                    LARGE_INTEGER pos;
                                    pos.QuadPart = existing;
                                    SetFilePointerEx(fh, pos, NULL, FILE_BEGIN);
                                    SetEndOfFile(fh);
                                }
                                peer_write_transfer_progress_w(wprog, done, total);
                                DWORD last_prog = GetTickCount();
                                char *buf = (char *)malloc(65536);
                                int ok = 1, canceled = 0;
                                if (buf) {
                                    for (;;) {
                                        if (peer_cancel_marker_w(wcanc)) { canceled = 1; break; }
                                        if (delay_ms > 0) Sleep(delay_ms);
                                        DWORD avail = 0;
                                        if (!WinHttpQueryDataAvailable(request, &avail)) { ok = 0; break; }
                                        if (avail == 0) break;
                                        DWORD got = 0;
                                        DWORD want = avail > 65536 ? 65536 : avail;
                                        if (!WinHttpReadData(request, buf, want, &got) || got == 0) { ok = 0; break; }
                                        DWORD wrote = 0;
                                        if (!WriteFile(fh, buf, got, &wrote, NULL) || wrote != got) { ok = 0; break; }
                                        done += (int64_t)wrote;
                                        if (total <= 0) total = done;
                                        DWORD now_prog = GetTickCount();
                                        if (now_prog - last_prog >= 200) {
                                            peer_write_transfer_progress_w(wprog, done, total);
                                            last_prog = now_prog;
                                        }
                                    }
                                    free(buf);
                                } else {
                                    ok = 0;
                                }
                                CloseHandle(fh);
                                if (canceled) {
                                    peer_write_transfer_progress_w(wprog, done, total);
                                    result = -2;
                                } else if (ok) {
                                    if (total <= 0) total = done;
                                    peer_write_transfer_progress_w(wprog, done, total);
                                    result = done;
                                } else {
                                    peer_write_transfer_progress_w(wprog, done, total);
                                    result = -1;
                                }
                            }
                        }
                    }
                    WinHttpCloseHandle(request);
                }
                WinHttpCloseHandle(connect);
            }
            WinHttpCloseHandle(session);
        }
    }
    free(wurl);
    free(wdest);
    if (wprog) free(wprog);
    if (wcanc) free(wcanc);
    return result;
}

__declspec(dllexport) int64_t torlink_peer_download_file(const uint8_t *url, size_t url_len,
                                                         const uint8_t *headers, size_t headers_len,
                                                         const uint8_t *dest, size_t dest_len) {
    return torlink_peer_download_file_ex(url, url_len, headers, headers_len, dest, dest_len,
                                         NULL, 0, NULL, 0);
}

__declspec(dllexport) int32_t torlink_peer_move_file(const uint8_t *src, size_t src_len,
                                                     const uint8_t *dst, size_t dst_len) {
    if (!src || src_len == 0 || src_len > 1500 || !dst || dst_len == 0 || dst_len > 1500) return 0;
    char s8[1600], d8[1600];
    memcpy(s8, src, src_len); s8[src_len] = 0;
    memcpy(d8, dst, dst_len); d8[dst_len] = 0;
    wchar_t *ws = NULL, *wd = NULL;
    if (!utf8_to_wide_alloc(s8, &ws) || !utf8_to_wide_alloc(d8, &wd)) {
        if (ws) free(ws);
        if (wd) free(wd);
        return 0;
    }
    create_dirs_for_w(wd);
    int ok = 0;
    if (MoveFileExW(ws, wd, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ok = 1;
    } else if (CopyFileW(ws, wd, FALSE)) {
        DeleteFileW(ws);
        ok = 1;
    }
    free(ws);
    free(wd);
    return ok;
}
/* Spawn a detached aria2c RPC daemon when none is listening on the Torlink
 * local RPC port. Used by the headless peer daemon so remote downloads work
 * even when the desktop UI is closed. */
__declspec(dllexport) int32_t torlink_peer_ensure_aria2(const uint8_t *dir, size_t dir_len) {
    if (!dir || dir_len == 0) return 0;
    char envport[32] = "";
    int rpc_port = 16800;
    if (GetEnvironmentVariableA("TORLINK_RPC_PORT", envport, sizeof(envport)) > 0) {
        int p = atoi(envport);
        if (p > 0 && p < 65536) rpc_port = p;
    }
    char envsec[128] = "";
    if (GetEnvironmentVariableA("TORLINK_RPC_SECRET", envsec, sizeof(envsec)) == 0 || !envsec[0]) {
        copy_str(envsec, sizeof(envsec), "torlink-local");
    }
    char envbt[64] = "";
    if (GetEnvironmentVariableA("TORLINK_ARIA2_BT_PORT", envbt, sizeof(envbt)) == 0 || !envbt[0]) {
        copy_str(envbt, sizeof(envbt), "6881-6999");
    }
    // Quick probe of the loopback RPC port: an existing engine already serves us.
    SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe != INVALID_SOCKET) {
        u_long nonblock = 1;
        ioctlsocket(probe, FIONBIO, &nonblock);
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons((u_short)rpc_port);
        sa.sin_addr.s_addr = inet_addr("127.0.0.1");
        connect(probe, (struct sockaddr *)&sa, sizeof(sa));
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(probe, &wfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 150000;
        int ready = select(0, NULL, &wfds, NULL, &tv);
        int soerr = 1;
        int slen = sizeof(soerr);
        if (ready > 0) getsockopt(probe, SOL_SOCKET, SO_ERROR, (char *)&soerr, &slen);
        closesocket(probe);
        if (ready > 0 && soerr == 0) return 1;
    }
    char dirc[1024];
    size_t dn = dir_len < sizeof(dirc) - 1 ? dir_len : sizeof(dirc) - 1;
    memcpy(dirc, dir, dn);
    dirc[dn] = 0;
    wchar_t *wdir = NULL;
    if (!utf8_to_wide_alloc(dirc, &wdir)) return 0;
    wchar_t exe[4096];
    DWORD elen = GetModuleFileNameW(NULL, exe, 4096);
    wchar_t aria[4096] = L"aria2c.exe";
    if (elen > 0 && elen < 4096) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) {
            *slash = 0;
            wchar_t cand[4096];
            swprintf(cand, 4096, L"%ls\\tools\\aria2c.exe", exe);
            if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) wcsncpy(aria, cand, 4095);
            else {
                swprintf(cand, 4096, L"%ls\\aria2c.exe", exe);
                if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) wcsncpy(aria, cand, 4095);
            }
        }
    }
    wchar_t cmd[8192];
    swprintf(cmd, 8192,
             L"\"%ls\" --enable-rpc=true --rpc-listen-all=false --rpc-listen-port=%d"
             L" --rpc-secret=%hs --dir=\"%ls\" --continue=true --seed-ratio=0.0"
             L" --follow-torrent=mem --summary-interval=0 --console-log-level=error --quiet=true"
             L" --bt-enable-lpd=false --enable-dht=true --listen-port=%hs --dht-listen-port=%hs",
             aria, rpc_port, envsec, wdir, envbt, envbt);
    free(wdir);
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!ok) return 0;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

#endif
