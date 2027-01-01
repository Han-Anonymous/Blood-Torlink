/* Seerr/Overseerr-compatible API for Streamyfin's Seerr integration.
 * Included from torlink_serve.c just before route_request(). */

#define SEERR_MAX_REQUESTS 512
#define SEERR_MAX_META 1024
#define SEERR_MAX_SEASONS 64

#define SEERR_STATUS_PENDING 1
#define SEERR_STATUS_APPROVED 2
#define SEERR_STATUS_DECLINED 3
#define SEERR_STATUS_FAILED 4
#define SEERR_STATUS_COMPLETED 5

#define SEERR_MEDIA_UNKNOWN 1
#define SEERR_MEDIA_PENDING 2
#define SEERR_MEDIA_PROCESSING 3
#define SEERR_MEDIA_PARTIAL 4
#define SEERR_MEDIA_AVAILABLE 5

#define SEERR_PERMS_ADMIN 2u
#define SEERR_PERMS (SEERR_PERMS_ADMIN | 4u | 8u | 16u | 32u | 64u | 128u | 256u | 512u | 8192u | 16384u | 262144u | 524288u | 1048576u | 2097152u | 4194304u | 67108864u | 134217728u)

typedef struct {
    int id;
    int tmdb_id;
    char media_type[8];
    char title[256];
    int year;
    char poster_path[256];
    char backdrop_path[256];
    char overview[600];
    char date[24];
    char seasons[128];
    int status;
    char requested_by[80];
    int64_t created_at;
    int64_t updated_at;
    int is4k;
} SeerrRequest;

typedef struct {
    char media_type[8];
    int tmdb_id;
    char title[256];
    int year;
    char poster_path[256];
    char backdrop_path[256];
    char overview[600];
    char date[24];
} SeerrMeta;

static SeerrRequest g_seerr_requests[SEERR_MAX_REQUESTS];
static int g_seerr_request_count = 0;
static SeerrMeta g_seerr_meta[SEERR_MAX_META];
static int g_seerr_meta_count = 0;
static char g_seerr_api_key[80] = "";
static char g_seerr_sessions[64][33];
static int g_seerr_session_count = 0;
static char g_seerr_requests_path[1200] = "";
static char g_seerr_meta_path[1200] = "";
static char g_seerr_api_key_path[1200] = "";

static void seerr_clean_copy(char *dst, size_t cap, const char *src) {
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

static void seerr_save_meta_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < g_seerr_meta_count; i++) {
        SeerrMeta *m = &g_seerr_meta[i];
        char title[300], poster[300], backdrop[300], overview[650], date[40];
        seerr_clean_copy(title, sizeof(title), m->title);
        seerr_clean_copy(poster, sizeof(poster), m->poster_path);
        seerr_clean_copy(backdrop, sizeof(backdrop), m->backdrop_path);
        seerr_clean_copy(overview, sizeof(overview), m->overview);
        seerr_clean_copy(date, sizeof(date), m->date);
        char line[2400];
        snprintf(line, sizeof(line), "%s\t%d\t%s\t%d\t%s\t%s\t%s\t%s\n",
                 m->media_type, m->tmdb_id, title, m->year, poster, backdrop, overview, date);
        sb_add(&b, line);
    }
    write_file_atomic_utf8(g_seerr_meta_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void seerr_save_requests_locked(void) {
    SB b;
    sb_init(&b);
    for (int i = 0; i < g_seerr_request_count; i++) {
        SeerrRequest *q = &g_seerr_requests[i];
        char title[300], poster[300], backdrop[300], overview[650], seasons[160], user[100], date[40];
        seerr_clean_copy(title, sizeof(title), q->title);
        seerr_clean_copy(poster, sizeof(poster), q->poster_path);
        seerr_clean_copy(backdrop, sizeof(backdrop), q->backdrop_path);
        seerr_clean_copy(overview, sizeof(overview), q->overview);
        seerr_clean_copy(seasons, sizeof(seasons), q->seasons);
        seerr_clean_copy(user, sizeof(user), q->requested_by);
        seerr_clean_copy(date, sizeof(date), q->date);
        char line[2600];
        snprintf(line, sizeof(line),
                 "%d\t%d\t%s\t%s\t%d\t%s\t%s\t%s\t%s\t%d\t%s\t%lld\t%lld\t%d\t%s\n",
                 q->id, q->tmdb_id, q->media_type, title, q->year, poster, backdrop, overview,
                 seasons, q->status, user, (long long)q->created_at, (long long)q->updated_at,
                 q->is4k, date);
        sb_add(&b, line);
    }
    write_file_atomic_utf8(g_seerr_requests_path, b.p ? b.p : "", b.n);
    sb_free(&b);
}

static void load_seerr_state_locked(void) {
    if (!g_seerr_requests_path[0]) {
        snprintf(g_seerr_requests_path, sizeof(g_seerr_requests_path), "%s\\serve-requests.tsv", g_data_dir);
        snprintf(g_seerr_meta_path, sizeof(g_seerr_meta_path), "%s\\serve-seerr-meta.tsv", g_data_dir);
        snprintf(g_seerr_api_key_path, sizeof(g_seerr_api_key_path), "%s\\serve-seerr-api-key.txt", g_data_dir);
    }
    char *keytxt = NULL;
    size_t klen = 0;
    if (read_file_utf8(g_seerr_api_key_path, &keytxt, &klen) && keytxt) {
        char *p = keytxt;
        while (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t') p++;
        char *e = p + strlen(p);
        while (e > p && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\n' || e[-1] == '\t')) e--;
        *e = 0;
        if (*p) copy_str(g_seerr_api_key, sizeof(g_seerr_api_key), p);
        free(keytxt);
    }
    if (!g_seerr_api_key[0]) {
        char tmp[64];
        random_hex(tmp, 32);
        copy_str(g_seerr_api_key, sizeof(g_seerr_api_key), tmp);
        write_file_atomic_utf8(g_seerr_api_key_path, g_seerr_api_key, strlen(g_seerr_api_key));
    }
    g_seerr_meta_count = 0;
    char *txt = NULL;
    if (read_file_utf8(g_seerr_meta_path, &txt, NULL)) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line && g_seerr_meta_count < SEERR_MAX_META) {
            if (line[0]) {
                char *f[8] = {0};
                int nf = split_tabs(line, f, 8);
                if (nf >= 2 && f[0][0]) {
                    SeerrMeta *m = &g_seerr_meta[g_seerr_meta_count++];
                    memset(m, 0, sizeof(*m));
                    copy_str(m->media_type, sizeof(m->media_type), f[0]);
                    m->tmdb_id = atoi(f[1]);
                    if (nf > 2) copy_str(m->title, sizeof(m->title), f[2]);
                    if (nf > 3) m->year = atoi(f[3]);
                    if (nf > 4) copy_str(m->poster_path, sizeof(m->poster_path), f[4]);
                    if (nf > 5) copy_str(m->backdrop_path, sizeof(m->backdrop_path), f[5]);
                    if (nf > 6) copy_str(m->overview, sizeof(m->overview), f[6]);
                    if (nf > 7) copy_str(m->date, sizeof(m->date), f[7]);
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
    g_seerr_request_count = 0;
    txt = NULL;
    if (read_file_utf8(g_seerr_requests_path, &txt, NULL)) {
        char *save = NULL;
        char *line = strtok_s(txt, "\r\n", &save);
        while (line && g_seerr_request_count < SEERR_MAX_REQUESTS) {
            if (line[0]) {
                char *f[17] = {0};
                int nf = split_tabs(line, f, 17);
                if (nf >= 13) {
                    SeerrRequest *q = &g_seerr_requests[g_seerr_request_count++];
                    memset(q, 0, sizeof(*q));
                    q->id = atoi(f[0]);
                    q->tmdb_id = atoi(f[1]);
                    copy_str(q->media_type, sizeof(q->media_type), f[2]);
                    copy_str(q->title, sizeof(q->title), f[3]);
                    q->year = atoi(f[4]);
                    copy_str(q->poster_path, sizeof(q->poster_path), f[5]);
                    copy_str(q->backdrop_path, sizeof(q->backdrop_path), f[6]);
                    copy_str(q->overview, sizeof(q->overview), f[7]);
                    copy_str(q->seasons, sizeof(q->seasons), f[8]);
                    q->status = atoi(f[9]);
                    copy_str(q->requested_by, sizeof(q->requested_by), f[10]);
                    q->created_at = (int64_t)strtoll(f[11], NULL, 10);
                    q->updated_at = (int64_t)strtoll(f[12], NULL, 10);
                    if (nf > 13) q->is4k = atoi(f[13]);
                    if (nf > 14) copy_str(q->date, sizeof(q->date), f[14]);
                }
            }
            line = strtok_s(NULL, "\r\n", &save);
        }
        free(txt);
    }
}

static SeerrMeta *seerr_meta_find_locked(const char *mt, int tmdb_id) {
    for (int i = 0; i < g_seerr_meta_count; i++) {
        if (g_seerr_meta[i].tmdb_id == tmdb_id && streqi(g_seerr_meta[i].media_type, mt)) return &g_seerr_meta[i];
    }
    return NULL;
}

static void seerr_meta_store_locked(const char *mt, int tmdb_id, const char *title, int year,
                                    const char *poster, const char *backdrop, const char *overview,
                                    const char *date) {
    SeerrMeta *m = seerr_meta_find_locked(mt, tmdb_id);
    if (!m) {
        if (g_seerr_meta_count >= SEERR_MAX_META) return;
        m = &g_seerr_meta[g_seerr_meta_count++];
        memset(m, 0, sizeof(*m));
        copy_str(m->media_type, sizeof(m->media_type), mt);
        m->tmdb_id = tmdb_id;
    }
    if (title && title[0]) copy_str(m->title, sizeof(m->title), title);
    if (year > 0) m->year = year;
    if (poster) copy_str(m->poster_path, sizeof(m->poster_path), poster);
    if (backdrop) copy_str(m->backdrop_path, sizeof(m->backdrop_path), backdrop);
    if (overview && overview[0]) copy_str(m->overview, sizeof(m->overview), overview);
    if (date && date[0]) copy_str(m->date, sizeof(m->date), date);
    seerr_save_meta_locked();
}

static int seerr_cache_meta_from_raw_locked(const char *mt, int tmdb_id, const char *raw) {
    if (!raw) return 0;
    char title[256] = "", date[40] = "", poster[256] = "", backdrop[256] = "", overview[600] = "";
    if (streqi(mt, "movie")) {
        json_str_value(raw, "title", title, sizeof(title));
        json_str_value(raw, "release_date", date, sizeof(date));
    } else {
        json_str_value(raw, "name", title, sizeof(title));
        json_str_value(raw, "first_air_date", date, sizeof(date));
    }
    json_str_value(raw, "poster_path", poster, sizeof(poster));
    json_str_value(raw, "backdrop_path", backdrop, sizeof(backdrop));
    json_str_value(raw, "overview", overview, sizeof(overview));
    int year = 0;
    if (strlen(date) >= 4) year = atoi(date);
    if (!title[0] && !poster[0] && !overview[0]) return 0;
    seerr_meta_store_locked(mt, tmdb_id, title, year, poster, backdrop, overview, date);
    return 1;
}

static int seerr_find_item_tmdb_locked(const char *mt, int tmdb_id, Item *out) {
    int want_type = streqi(mt, "tv") ? 1 : 0;
    char idbuf[32];
    snprintf(idbuf, sizeof(idbuf), "%d", tmdb_id);
    for (int i = 0; i < g_item_count; i++) {
        if (g_items[i].type != want_type) continue;
        if (g_items[i].meta_tmdb_id[0] && strcmp(g_items[i].meta_tmdb_id, idbuf) == 0) {
            if (out) *out = g_items[i];
            return 1;
        }
    }
    return 0;
}

static int seerr_count_active_requests_locked(const char *mt, int tmdb_id) {
    int n = 0;
    for (int i = 0; i < g_seerr_request_count; i++) {
        SeerrRequest *q = &g_seerr_requests[i];
        if (q->tmdb_id == tmdb_id && streqi(q->media_type, mt) &&
            (q->status == SEERR_STATUS_PENDING || q->status == SEERR_STATUS_APPROVED ||
             q->status == SEERR_STATUS_COMPLETED)) n++;
    }
    return n;
}

static int seerr_media_status_locked(const char *mt, int tmdb_id) {
    Item it;
    if (seerr_find_item_tmdb_locked(mt, tmdb_id, &it)) return SEERR_MEDIA_AVAILABLE;
    int any_approved = 0, any_pending = 0;
    for (int i = 0; i < g_seerr_request_count; i++) {
        SeerrRequest *q = &g_seerr_requests[i];
        if (q->tmdb_id != tmdb_id || !streqi(q->media_type, mt)) continue;
        if (q->status == SEERR_STATUS_APPROVED || q->status == SEERR_STATUS_COMPLETED) any_approved = 1;
        if (q->status == SEERR_STATUS_PENDING) any_pending = 1;
    }
    if (any_approved) return SEERR_MEDIA_PROCESSING;
    if (any_pending) return SEERR_MEDIA_PENDING;
    return SEERR_MEDIA_UNKNOWN;
}

static void seerr_write_user_json(SB *b) {
    char username[64];
    char jfid[33];
    EnterCriticalSection(&g_lock);
    copy_str(username, sizeof(username), g_cfg.username);
    LeaveCriticalSection(&g_lock);
    compute_user_id(username, jfid);
    char nowiso[40];
    iso_time(time(NULL), nowiso, sizeof(nowiso));
    char email[96];
    snprintf(email, sizeof(email), "%s@torlink.local", username);
    sb_ch(b, '{');
    sb_kv_ll(b, "id", 1, 0);
    sb_kv_str(b, "email", email, 1);
    sb_kv_str(b, "displayName", username, 1);
    sb_kv_str(b, "username", username, 1);
    sb_kv_str(b, "jellyfinUserId", jfid, 1);
    sb_kv_str(b, "jellyfinUsername", username, 1);
    sb_kv_ll(b, "userType", 3, 1);
    sb_kv_ll(b, "permissions", SEERR_PERMS, 1);
    sb_kv_ll(b, "requestCount", 0, 1);
    sb_add(b, ",\"movieQuotaDays\":null,\"movieQuotaLimit\":null,\"tvQuotaDays\":null,\"tvQuotaLimit\":null");
    sb_kv_str(b, "createdAt", nowiso, 1);
    sb_kv_str(b, "updatedAt", nowiso, 1);
    sb_add(b, ",\"settings\":{},\"warnings\":[]}");
    (void)nowiso;
}

static void seerr_write_seasons_array(SB *b, const SeerrRequest *q) {
    sb_ch(b, '[');
    if (!streqi(q->media_type, "tv") || !q->seasons[0]) { sb_ch(b, ']'); return; }
    char copy[160];
    copy_str(copy, sizeof(copy), q->seasons);
    char *save = NULL;
    int first = 1;
    for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
        while (*tok == ' ') tok++;
        if (!*tok) continue;
        int sn = atoi(tok);
        if (!first) sb_ch(b, ',');
        first = 0;
        sb_ch(b, '{');
        sb_kv_ll(b, "id", (long long)(q->id * 1000 + sn), 0);
        sb_kv_ll(b, "seasonNumber", sn, 1);
        sb_kv_ll(b, "status", q->status == SEERR_STATUS_COMPLETED ? SEERR_MEDIA_AVAILABLE : q->status, 1);
        sb_ch(b, '}');
    }
    sb_ch(b, ']');
}

static void seerr_write_request_core_json(SB *b, const SeerrRequest *q, int include_media) {
    (void)include_media;
    char cre[40], upd[40];
    iso_time((time_t)(q->created_at > 0 ? q->created_at : time(NULL)), cre, sizeof(cre));
    iso_time((time_t)(q->updated_at > 0 ? q->updated_at : time(NULL)), upd, sizeof(upd));
    sb_ch(b, '{');
    sb_kv_ll(b, "id", q->id, 0);
    sb_kv_ll(b, "status", q->status, 1);
    sb_kv_str(b, "type", q->media_type, 1);
    sb_add(b, ",\"seasons\":");
    seerr_write_seasons_array(b, q);
    int season_count = 0;
    if (streqi(q->media_type, "tv") && q->seasons[0]) {
        const char *p = q->seasons;
        while (*p) {
            if (*p == ',') season_count++;
            p++;
        }
        season_count++;
    }
    if (season_count > 0) sb_kv_ll(b, "seasonCount", season_count, 1);
    sb_kv_bool(b, "is4k", q->is4k, 1);
    sb_kv_str(b, "createdAt", cre, 1);
    sb_kv_str(b, "updatedAt", upd, 1);
    sb_add(b, ",\"requestedBy\":");
    seerr_write_user_json(b);
    sb_add(b, ",\"modifiedBy\":null,\"serverId\":null,\"profileId\":null,\"rootFolder\":null,\"tags\":[],\"languageProfileId\":null");
    sb_ch(b, '}');
}

static void seerr_write_media_info_json(SB *b, const char *mt, int tmdb_id, int include_requests) {
    Item it;
    int has_item = seerr_find_item_tmdb_locked(mt, tmdb_id, &it);
    int status = seerr_media_status_locked(mt, tmdb_id);
    char nowiso[40];
    int64_t added = has_item ? it.mtime : (int64_t)time(NULL);
    iso_time((time_t)added, nowiso, sizeof(nowiso));
    sb_ch(b, '{');
    sb_kv_ll(b, "id", tmdb_id, 0);
    sb_kv_ll(b, "tmdbId", tmdb_id, 1);
    sb_kv_str(b, "mediaType", streqi(mt, "tv") ? "tv" : "movie", 1);
    sb_kv_ll(b, "status", status, 1);
    if (has_item) {
        sb_kv_str(b, "jellyfinMediaId", it.id, 1);
        char nm[256];
        copy_str(nm, sizeof(nm), it.meta_title[0] ? it.meta_title : it.name);
        sb_kv_str(b, "title", nm, 1);
        int yr = it.meta_year > 0 ? it.meta_year : it.year;
        if (yr > 0) sb_kv_ll(b, "productionYear", yr, 1);
        if (it.meta_overview[0]) sb_kv_str(b, "overview", it.meta_overview, 1);
    } else {
        SeerrMeta *m = seerr_meta_find_locked(mt, tmdb_id);
        const char *mtitle = m ? m->title : "";
        const char *moverview = m ? m->overview : "";
        const char *mposter = m ? m->poster_path : "";
        const char *mbackdrop = m ? m->backdrop_path : "";
        int myear = m ? m->year : 0;
        char rtitle[256] = "", roverview[600] = "", rposter[256] = "", rbackdrop[256] = "";
        int ryear = 0;
        if (!mtitle[0] || !mposter[0]) {
            for (int i = 0; i < g_seerr_request_count; i++) {
                SeerrRequest *q = &g_seerr_requests[i];
                if (q->tmdb_id == tmdb_id && streqi(q->media_type, mt)) {
                    if (!rtitle[0]) {
                        copy_str(rtitle, sizeof(rtitle), q->title);
                        copy_str(roverview, sizeof(roverview), q->overview);
                        copy_str(rposter, sizeof(rposter), q->poster_path);
                        copy_str(rbackdrop, sizeof(rbackdrop), q->backdrop_path);
                        ryear = q->year;
                    }
                }
            }
        }
        if (!mtitle[0] && rtitle[0]) mtitle = rtitle;
        if (!moverview[0] && roverview[0]) moverview = roverview;
        if (!mposter[0] && rposter[0]) mposter = rposter;
        if (!mbackdrop[0] && rbackdrop[0]) mbackdrop = rbackdrop;
        if (myear <= 0) myear = ryear;
        if (mtitle[0]) sb_kv_str(b, "title", mtitle, 1);
        if (myear > 0) sb_kv_ll(b, "productionYear", myear, 1);
        if (moverview[0]) sb_kv_str(b, "overview", moverview, 1);
        if (mposter[0]) sb_kv_str(b, "posterPath", mposter, 1);
        if (mbackdrop[0]) sb_kv_str(b, "backdropPath", mbackdrop, 1);
    }
    sb_kv_str(b, "mediaAddedAt", nowiso, 1);
    sb_kv_str(b, "createdAt", nowiso, 1);
    sb_kv_str(b, "updatedAt", nowiso, 1);
    sb_add(b, ",\"downloadStatus\":[]");
    if (streqi(mt, "tv") && has_item) {
        int seasons[SEERR_MAX_SEASONS];
        int sn = 0;
        for (int i = 0; i < g_item_count && sn < SEERR_MAX_SEASONS; i++) {
            if (g_items[i].type != 3) continue;
            if (!streqi(g_items[i].series_id, it.id)) continue;
            int num = g_items[i].season_num;
            int seen = 0;
            for (int k = 0; k < sn; k++) if (seasons[k] == num) { seen = 1; break; }
            if (!seen) seasons[sn++] = num;
        }
        sb_add(b, ",\"seasons\":[");
        for (int i = 0; i < sn; i++) {
            if (i) sb_ch(b, ',');
            sb_ch(b, '{');
            sb_kv_ll(b, "seasonNumber", seasons[i], 0);
            sb_kv_ll(b, "status", SEERR_MEDIA_AVAILABLE, 1);
            sb_ch(b, '}');
        }
        sb_ch(b, ']');
    }
    if (include_requests) {
        sb_add(b, ",\"requests\":[");
        int first = 1;
        for (int i = 0; i < g_seerr_request_count; i++) {
            SeerrRequest *q = &g_seerr_requests[i];
            if (q->tmdb_id != tmdb_id || !streqi(q->media_type, mt)) continue;
            if (!first) sb_ch(b, ',');
            first = 0;
            seerr_write_request_core_json(b, q, 0);
        }
        sb_ch(b, ']');
    } else {
        sb_add(b, ",\"requests\":[]");
    }
    sb_ch(b, '}');
}

static int seerr_has_media_info_locked(const char *mt, int tmdb_id) {
    Item it;
    if (seerr_find_item_tmdb_locked(mt, tmdb_id, &it)) return 1;
    return seerr_count_active_requests_locked(mt, tmdb_id) > 0;
}

static void seerr_write_full_request_json(SB *b, const SeerrRequest *q) {
    char cre[40], upd[40];
    iso_time((time_t)(q->created_at > 0 ? q->created_at : time(NULL)), cre, sizeof(cre));
    iso_time((time_t)(q->updated_at > 0 ? q->updated_at : time(NULL)), upd, sizeof(upd));
    sb_ch(b, '{');
    sb_kv_ll(b, "id", q->id, 0);
    sb_kv_ll(b, "status", q->status, 1);
    sb_kv_str(b, "type", q->media_type, 1);
    sb_add(b, ",\"media\":");
    seerr_write_media_info_json(b, q->media_type, q->tmdb_id, 0);
    sb_add(b, ",\"seasons\":");
    seerr_write_seasons_array(b, q);
    int season_count = 0;
    if (streqi(q->media_type, "tv") && q->seasons[0]) {
        const char *p = q->seasons;
        while (*p) { if (*p == ',') season_count++; p++; }
        season_count++;
    }
    if (season_count > 0) sb_kv_ll(b, "seasonCount", season_count, 1);
    sb_kv_bool(b, "is4k", q->is4k, 1);
    sb_kv_str(b, "createdAt", cre, 1);
    sb_kv_str(b, "updatedAt", upd, 1);
    sb_add(b, ",\"requestedBy\":");
    seerr_write_user_json(b);
    sb_add(b, ",\"modifiedBy\":null,\"serverId\":null,\"profileId\":null,\"rootFolder\":null,\"tags\":[],\"languageProfileId\":null}");
}

static void seerr_respond_error(SOCKET s, int code, const char *msg) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"message\":");
    json_escape(&b, msg ? msg : "Error");
    sb_add(&b, ",\"error\":");
    json_escape(&b, msg ? msg : "Error");
    sb_ch(&b, '}');
    respond_json(s, code, &b);
    sb_free(&b);
}

static void seerr_send_json_cookie(SOCKET s, int code, SB *b, const char *token) {
    char head[2048];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %d %s\r\nContent-Type: application/json; charset=utf-8\r\n"
                     "Connection: close\r\nCache-Control: no-store\r\n"
                     "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Headers: *\r\n"
                     "Access-Control-Allow-Methods: GET, POST, PATCH, DELETE, OPTIONS, HEAD\r\n"
                     "Set-Cookie: connect.sid=s%%3A%s; Path=/; HttpOnly; SameSite=Lax\r\n"
                     "Content-Length: %zu\r\n\r\n",
                     code, status_text(code), token, b && b->p ? b->n : 2);
    if (!send_all(s, head, (size_t)n)) return;
    if (b && b->p && b->n) send_all(s, b->p, b->n);
}

static int seerr_session_has(const char *cookie_header) {
    if (!cookie_header || !cookie_header[0]) return 0;
    EnterCriticalSection(&g_lock);
    int ok = 0;
    for (int i = 0; i < g_seerr_session_count; i++) {
        if (g_seerr_sessions[i][0] && strstr(cookie_header, g_seerr_sessions[i])) { ok = 1; break; }
    }
    LeaveCriticalSection(&g_lock);
    return ok;
}

static int seerr_authenticated(Req *r) {
    char h[2048];
    if (req_header(r, "X-Api-Key", h, sizeof(h)) && h[0]) {
        EnterCriticalSection(&g_lock);
        int ok = g_seerr_api_key[0] && strcmp(h, g_seerr_api_key) == 0;
        LeaveCriticalSection(&g_lock);
        if (ok) return 1;
    }
    if (req_header(r, "Cookie", h, sizeof(h)) && seerr_session_has(h)) return 1;
    char tok[128];
    if (extract_token(r, tok, sizeof(tok)) && tok[0]) {
        EnterCriticalSection(&g_lock);
        int idx = session_find_token_locked(tok);
        LeaveCriticalSection(&g_lock);
        if (idx >= 0) return 1;
    }
    return 0;
}

static int seerr_require_auth(Req *r) {
    if (seerr_authenticated(r)) return 1;
    seerr_respond_error(r->sock, 401, "Unauthorized: missing or expired connect.sid session cookie");
    return 0;
}

static void seerr_add_session(const char *token) {
    EnterCriticalSection(&g_lock);
    if (g_seerr_session_count < 64) {
        copy_str(g_seerr_sessions[g_seerr_session_count++], 33, token);
    } else {
        for (int i = 1; i < 64; i++) copy_str(g_seerr_sessions[i - 1], 33, g_seerr_sessions[i]);
        copy_str(g_seerr_sessions[63], 33, token);
    }
    LeaveCriticalSection(&g_lock);
}

static int seerr_parse_seasons_array(const char *body, int *out, int max) {
    int n = 0;
    if (!body) return 0;
    const char *p = strstr(body, "\"seasons\"");
    if (!p) return 0;
    p = strchr(p + 9, '[');
    if (!p) return 0;
    p++;
    while (*p && *p != ']' && n < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']') break;
        if (*p >= '0' && *p <= '9') {
            char *end = NULL;
            long v = strtol(p, &end, 10);
            out[n++] = (int)v;
            p = end;
        } else break;
    }
    return n;
}

static void seerr_seasons_to_csv(const int *seasons, int n, char *out, size_t cap) {
    if (cap) out[0] = 0;
    for (int i = 0; i < n; i++) {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%s%d", i ? "," : "", seasons[i]);
        if (strlen(out) + strlen(tmp) + 1 < cap) strcat(out, tmp);
    }
}

static int seerr_request_seasons_overlap(const char *csv, const int *seasons, int n) {
    if (!csv || !csv[0] || n <= 0) return 1;
    char copy[160];
    copy_str(copy, sizeof(copy), csv);
    char *save = NULL;
    for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
        int s = atoi(tok);
        for (int i = 0; i < n; i++) if (seasons[i] == s) return 1;
    }
    return 0;
}

static SeerrRequest *seerr_request_find_locked(int id) {
    for (int i = 0; i < g_seerr_request_count; i++) {
        if (g_seerr_requests[i].id == id) return &g_seerr_requests[i];
    }
    return NULL;
}

static void seerr_respond_tmdb_error(SOCKET s, int status) {
    if (status == -2) seerr_respond_error(s, 503, "TMDB API key is not configured in Torlink Stream settings");
    else if (status == 404) seerr_respond_error(s, 404, "Title not found on TMDB");
    else if (status == 401 || status == 403) seerr_respond_error(s, 502, "TMDB rejected the configured API key");
    else seerr_respond_error(s, 502, "TMDB request failed");
}

static void seerr_tmdb_respond(Req *r, const char *path_query, const char *inject_mt, const char *extra_json) {
    int status = 0;
    char *raw = seerr_tmdb_fetch(path_query, &status);
    if (!raw) { seerr_respond_tmdb_error(r->sock, status); return; }
    SB camel;
    sb_init(&camel);
    seerr_camelize_json(&camel, raw);
    SB mid;
    sb_init(&mid);
    const char *base = camel.p ? camel.p : "{}";
    if (inject_mt && inject_mt[0]) {
        seerr_inject_result_media_type(&mid, base, inject_mt);
    } else {
        sb_add(&mid, base);
    }
    SB out;
    sb_init(&out);
    if (extra_json && extra_json[0]) {
        seerr_inject_top_json(&out, mid.p ? mid.p : "{}", extra_json);
    } else {
        sb_add(&out, mid.p ? mid.p : "{}");
    }
    respond_json(r->sock, 200, &out);
    sb_free(&out);
    sb_free(&mid);
    sb_free(&camel);
    free(raw);
}

static void seerr_handle_login(Req *r) {
    const char *body = r->body ? r->body : "";
    char username[128] = "", password[128] = "";
    json_str_value(body, "username", username, sizeof(username));
    if (!username[0]) json_str_value(body, "email", username, sizeof(username));
    json_str_value(body, "password", password, sizeof(password));
    ServeCfg cfg;
    EnterCriticalSection(&g_lock);
    cfg = g_cfg;
    LeaveCriticalSection(&g_lock);
    if (!username[0] || !streqi(username, cfg.username) || !password_matches(&cfg, password)) {
        seerr_respond_error(r->sock, 401, "Invalid username or password");
        return;
    }
    char token[33];
    random_hex(token, 32);
    seerr_add_session(token);
    SB b;
    sb_init(&b);
    seerr_write_user_json(&b);
    seerr_send_json_cookie(r->sock, 200, &b, token);
    sb_free(&b);
}

static void seerr_handle_discover(Req *r, const char *kind) {
    char pagebuf[32] = "", gte[64] = "";
    req_query(r, "page", pagebuf, sizeof(pagebuf));
    int page = pagebuf[0] ? atoi(pagebuf) : 1;
    if (page < 1) page = 1;
    char path[1024];
    const char *inject_mt = NULL;
    if (streqi(kind, "trending")) {
        snprintf(path, sizeof(path), "/trending/all/week?page=%d&language=en-US", page);
    } else if (streqi(kind, "movies")) {
        req_query(r, "primaryReleaseDateGte", gte, sizeof(gte));
        if (gte[0]) {
            for (char *p = gte; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '-')) *p = 0;
            snprintf(path, sizeof(path), "/discover/movie?sort_by=popularity.desc&include_adult=false&language=en-US&page=%d&primary_release_date.gte=%s", page, gte);
        } else {
            snprintf(path, sizeof(path), "/discover/movie?sort_by=popularity.desc&include_adult=false&language=en-US&page=%d", page);
        }
        inject_mt = "movie";
    } else if (streqi(kind, "tv")) {
        req_query(r, "firstAirDateGte", gte, sizeof(gte));
        if (gte[0]) {
            for (char *p = gte; *p; p++) if (!((*p >= '0' && *p <= '9') || *p == '-')) *p = 0;
            snprintf(path, sizeof(path), "/discover/tv?sort_by=popularity.desc&include_adult=false&language=en-US&page=%d&first_air_date.gte=%s", page, gte);
        } else {
            snprintf(path, sizeof(path), "/discover/tv?sort_by=popularity.desc&include_adult=false&language=en-US&page=%d", page);
        }
        inject_mt = "tv";
    } else {
        seerr_respond_error(r->sock, 404, "Unknown discover endpoint");
        return;
    }
    int status = 0;
    char *raw = seerr_tmdb_fetch(path, &status);
    if (!raw) {
        if (status == -2) {
            SB b;
            sb_init(&b);
            sb_add(&b, "{\"page\":1,\"totalPages\":1,\"totalResults\":0,\"results\":[]}");
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        seerr_respond_tmdb_error(r->sock, status);
        return;
    }
    SB camel;
    sb_init(&camel);
    seerr_camelize_json(&camel, raw);
    SB out;
    sb_init(&out);
    if (inject_mt) seerr_inject_result_media_type(&out, camel.p ? camel.p : "{}", inject_mt);
    else sb_add(&out, camel.p ? camel.p : "{}");
    respond_json(r->sock, 200, &out);
    sb_free(&out);
    sb_free(&camel);
    free(raw);
}

static void seerr_handle_search(Req *r) {
    char q[512] = "", pagebuf[32] = "";
    req_query(r, "query", q, sizeof(q));
    if (!q[0]) req_query(r, "q", q, sizeof(q));
    req_query(r, "page", pagebuf, sizeof(pagebuf));
    int page = pagebuf[0] ? atoi(pagebuf) : 1;
    if (page < 1) page = 1;
    if (!q[0]) {
        SB b;
        sb_init(&b);
        sb_add(&b, "{\"page\":1,\"totalPages\":0,\"totalResults\":0,\"results\":[]}");
        respond_json(r->sock, 200, &b);
        sb_free(&b);
        return;
    }
    char enc[2048];
    seerr_url_encode(q, enc, sizeof(enc));
    char path[2600];
    snprintf(path, sizeof(path), "/search/multi?query=%s&include_adult=false&language=en-US&page=%d", enc, page);
    int status = 0;
    char *raw = seerr_tmdb_fetch(path, &status);
    if (!raw) {
        if (status == -2) {
            SB b;
            sb_init(&b);
            sb_add(&b, "{\"page\":1,\"totalPages\":0,\"totalResults\":0,\"results\":[]}");
            respond_json(r->sock, 200, &b);
            sb_free(&b);
            return;
        }
        seerr_respond_tmdb_error(r->sock, status);
        return;
    }
    SB camel;
    sb_init(&camel);
    seerr_camelize_json(&camel, raw);
    SB out;
    sb_init(&out);
    sb_add(&out, camel.p ? camel.p : "{}");
    respond_json(r->sock, 200, &out);
    sb_free(&out);
    sb_free(&camel);
    free(raw);
}

static void seerr_handle_movie_detail(Req *r, int id) {
    char path[512];
    snprintf(path, sizeof(path), "/movie/%d?append_to_response=credits,external_ids&language=en-US", id);
    int status = 0;
    char *raw = seerr_tmdb_fetch(path, &status);
    if (!raw) { seerr_respond_tmdb_error(r->sock, status); return; }
    SB camel;
    sb_init(&camel);
    seerr_camelize_json(&camel, raw);
    SB extra;
    sb_init(&extra);
    EnterCriticalSection(&g_lock);
    seerr_cache_meta_from_raw_locked("movie", id, raw);
    if (seerr_has_media_info_locked("movie", id)) {
        sb_add(&extra, "\"mediaInfo\":");
        seerr_write_media_info_json(&extra, "movie", id, 1);
    }
    LeaveCriticalSection(&g_lock);
    SB out;
    sb_init(&out);
    if (extra.n > 0) seerr_inject_top_json(&out, camel.p ? camel.p : "{}", extra.p);
    else sb_add(&out, camel.p ? camel.p : "{}");
    respond_json(r->sock, 200, &out);
    sb_free(&out);
    sb_free(&extra);
    sb_free(&camel);
    free(raw);
}

static void seerr_handle_tv_detail(Req *r, int id) {
    char path[512];
    snprintf(path, sizeof(path), "/tv/%d?append_to_response=credits,external_ids&language=en-US", id);
    int status = 0;
    char *raw = seerr_tmdb_fetch(path, &status);
    if (!raw) { seerr_respond_tmdb_error(r->sock, status); return; }
    SB camel;
    sb_init(&camel);
    seerr_camelize_json(&camel, raw);
    SB extra;
    sb_init(&extra);
    EnterCriticalSection(&g_lock);
    seerr_cache_meta_from_raw_locked("tv", id, raw);
    if (seerr_has_media_info_locked("tv", id)) {
        sb_add(&extra, "\"mediaInfo\":");
        seerr_write_media_info_json(&extra, "tv", id, 1);
    }
    LeaveCriticalSection(&g_lock);
    SB out;
    sb_init(&out);
    if (extra.n > 0) seerr_inject_top_json(&out, camel.p ? camel.p : "{}", extra.p);
    else sb_add(&out, camel.p ? camel.p : "{}");
    respond_json(r->sock, 200, &out);
    sb_free(&out);
    sb_free(&extra);
    sb_free(&camel);
    free(raw);
}

static void seerr_handle_media_list(Req *r) {
    char takebuf[16] = "";
    req_query(r, "take", takebuf, sizeof(takebuf));
    int take = takebuf[0] ? atoi(takebuf) : 20;
    if (take <= 0) take = 20;
    if (take > 100) take = 100;
    int *idx = (int *)malloc(sizeof(int) * (size_t)(g_item_count + 1));
    int n = 0;
    EnterCriticalSection(&g_lock);
    if (idx) {
        for (int i = 0; i < g_item_count; i++) {
            if (g_items[i].type != 0 && g_items[i].type != 1) continue;
            if (!g_items[i].meta_tmdb_id[0]) continue;
            idx[n++] = i;
        }
        for (int a = 1; a < n; a++) {
            int key = idx[a];
            int b = a - 1;
            while (b >= 0 && g_items[idx[b]].mtime < g_items[key].mtime) {
                idx[b + 1] = idx[b];
                b--;
            }
            idx[b + 1] = key;
        }
    }
    int total = n;
    int count = n < take ? n : take;
    SB out;
    sb_init(&out);
    sb_add(&out, "{\"page\":1,\"totalPages\":1,\"totalResults\":");
    sb_ll(&out, total);
    sb_add(&out, ",\"results\":[");
    for (int i = 0; i < count; i++) {
        const Item *it = &g_items[idx[i]];
        const char *mt = it->type == 0 ? "movie" : "tv";
        int tmdb = atoi(it->meta_tmdb_id);
        if (i) sb_ch(&out, ',');
        seerr_write_media_info_json(&out, mt, tmdb, 0);
    }
    sb_add(&out, "]}");
    LeaveCriticalSection(&g_lock);
    if (idx) free(idx);
    respond_json(r->sock, 200, &out);
    sb_free(&out);
}

static void seerr_handle_request_list(Req *r) {
    char filt[32] = "all", takebuf[16] = "", skipbuf[16] = "";
    req_query(r, "filter", filt, sizeof(filt));
    req_query(r, "take", takebuf, sizeof(takebuf));
    req_query(r, "skip", skipbuf, sizeof(skipbuf));
    int take = takebuf[0] ? atoi(takebuf) : 20;
    int skip = skipbuf[0] ? atoi(skipbuf) : 0;
    if (take <= 0) take = 20;
    if (take > 100) take = 100;
    if (skip < 0) skip = 0;
    int ids[SEERR_MAX_REQUESTS];
    int n = 0;
    EnterCriticalSection(&g_lock);
    for (int i = g_seerr_request_count - 1; i >= 0 && n < SEERR_MAX_REQUESTS; i--) {
        SeerrRequest *q = &g_seerr_requests[i];
        int keep = 1;
        if (streqi(filt, "pending")) keep = q->status == SEERR_STATUS_PENDING;
        else if (streqi(filt, "approved")) keep = q->status == SEERR_STATUS_APPROVED || q->status == SEERR_STATUS_COMPLETED;
        else if (streqi(filt, "declined")) keep = q->status == SEERR_STATUS_DECLINED;
        else if (streqi(filt, "failed")) keep = q->status == SEERR_STATUS_FAILED;
        else if (streqi(filt, "available")) keep = seerr_media_status_locked(q->media_type, q->tmdb_id) == SEERR_MEDIA_AVAILABLE;
        if (!keep) continue;
        ids[n++] = i;
    }
    int total = n;
    int start = skip > n ? n : skip;
    int count = n - start;
    if (count > take) count = take;
    SB out;
    sb_init(&out);
    sb_add(&out, "{\"page\":1,\"totalPages\":1,\"totalResults\":");
    sb_ll(&out, total);
    sb_add(&out, ",\"results\":[");
    for (int i = 0; i < count; i++) {
        if (i) sb_ch(&out, ',');
        seerr_write_full_request_json(&out, &g_seerr_requests[ids[start + i]]);
    }
    sb_add(&out, "]}");
    LeaveCriticalSection(&g_lock);
    respond_json(r->sock, 200, &out);
    sb_free(&out);
}

static void seerr_handle_request_create(Req *r) {
    const char *body = r->body ? r->body : "";
    char mt[16] = "movie", title[256] = "", poster[256] = "", backdrop[256] = "", overview[600] = "", date[40] = "";
    json_str_value(body, "mediaType", mt, sizeof(mt));
    if (mt[0] == 0) copy_str(mt, sizeof(mt), "movie");
    if (!streqi(mt, "movie") && !streqi(mt, "tv")) {
        seerr_respond_error(r->sock, 400, "Invalid mediaType");
        return;
    }
    int64_t media_id_i = 0;
    if (!json_i64_value(body, "mediaId", &media_id_i) || media_id_i <= 0) {
        if (!json_i64_value(body, "tmdbId", &media_id_i) || media_id_i <= 0) {
            seerr_respond_error(r->sock, 400, "mediaId is required");
            return;
        }
    }
    int tmdb_id = (int)media_id_i;
    int seasons[SEERR_MAX_SEASONS];
    int season_n = seerr_parse_seasons_array(body, seasons, SEERR_MAX_SEASONS);
    char seasons_csv[128] = "";
    seerr_seasons_to_csv(seasons, season_n, seasons_csv, sizeof(seasons_csv));
    int is4k = 0;
    json_bool_value(body, "is4k", &is4k);
    int status_code = 0;
    SB out;
    sb_init(&out);
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_seerr_request_count; i++) {
        SeerrRequest *q = &g_seerr_requests[i];
        if (q->tmdb_id != tmdb_id || !streqi(q->media_type, mt)) continue;
        if (q->status == SEERR_STATUS_DECLINED || q->status == SEERR_STATUS_FAILED) continue;
        if (streqi(mt, "movie")) { status_code = 409; break; }
        if (seerr_request_seasons_overlap(q->seasons, seasons, season_n)) { status_code = 409; break; }
    }
    if (status_code == 0 && g_seerr_request_count >= SEERR_MAX_REQUESTS) status_code = 507;
    if (status_code == 0) {
        SeerrMeta *m = seerr_meta_find_locked(mt, tmdb_id);
        if (m) {
            copy_str(title, sizeof(title), m->title);
            copy_str(poster, sizeof(poster), m->poster_path);
            copy_str(backdrop, sizeof(backdrop), m->backdrop_path);
            copy_str(overview, sizeof(overview), m->overview);
            copy_str(date, sizeof(date), m->date);
        }
        int year = 0;
        if (m && m->year > 0) year = m->year;
        if (!title[0]) {
            Item it;
            if (seerr_find_item_tmdb_locked(mt, tmdb_id, &it)) {
                copy_str(title, sizeof(title), it.meta_title[0] ? it.meta_title : it.name);
                year = it.meta_year > 0 ? it.meta_year : it.year;
                if (it.meta_overview[0]) copy_str(overview, sizeof(overview), it.meta_overview);
            }
        }
        if (!title[0]) snprintf(title, sizeof(title), "TMDB %d", tmdb_id);
        SeerrRequest *q = &g_seerr_requests[g_seerr_request_count++];
        memset(q, 0, sizeof(*q));
        int maxid = 0;
        for (int i = 0; i < g_seerr_request_count - 1; i++) if (g_seerr_requests[i].id > maxid) maxid = g_seerr_requests[i].id;
        q->id = maxid + 1;
        q->tmdb_id = tmdb_id;
        copy_str(q->media_type, sizeof(q->media_type), mt);
        copy_str(q->title, sizeof(q->title), title);
        q->year = year;
        copy_str(q->poster_path, sizeof(q->poster_path), poster);
        copy_str(q->backdrop_path, sizeof(q->backdrop_path), backdrop);
        copy_str(q->overview, sizeof(q->overview), overview);
        copy_str(q->date, sizeof(q->date), date);
        copy_str(q->seasons, sizeof(q->seasons), seasons_csv);
        q->status = SEERR_STATUS_APPROVED;
        copy_str(q->requested_by, sizeof(q->requested_by), g_cfg.username);
        q->created_at = (int64_t)time(NULL);
        q->updated_at = q->created_at;
        q->is4k = is4k;
        seerr_save_requests_locked();
        seerr_write_full_request_json(&out, q);
    }
    LeaveCriticalSection(&g_lock);
    if (status_code == 409) {
        sb_free(&out);
        seerr_respond_error(r->sock, 409, streqi(mt, "movie") ? "This movie has already been requested." : "These seasons have already been requested.");
        return;
    }
    if (status_code) {
        sb_free(&out);
        seerr_respond_error(r->sock, status_code, "Could not save request");
        return;
    }
    respond_json(r->sock, 201, &out);
    sb_free(&out);
}

static void seerr_handle_request_action(Req *r, const char *action, int id) {
    SB out;
    sb_init(&out);
    int found = 0;
    EnterCriticalSection(&g_lock);
    SeerrRequest *q = seerr_request_find_locked(id);
    if (q) {
        if (streqi(action, "approve")) q->status = SEERR_STATUS_APPROVED;
        else if (streqi(action, "decline")) q->status = SEERR_STATUS_DECLINED;
        q->updated_at = (int64_t)time(NULL);
        seerr_save_requests_locked();
        seerr_write_full_request_json(&out, q);
        found = 1;
    }
    LeaveCriticalSection(&g_lock);
    if (!found) { sb_free(&out); seerr_respond_error(r->sock, 404, "Request not found"); return; }
    respond_json(r->sock, 200, &out);
    sb_free(&out);
}

static void seerr_handle_request_detail(Req *r, int id) {
    SB out;
    sb_init(&out);
    int found = 0;
    EnterCriticalSection(&g_lock);
    SeerrRequest *q = seerr_request_find_locked(id);
    if (q) { seerr_write_full_request_json(&out, q); found = 1; }
    LeaveCriticalSection(&g_lock);
    if (!found) { sb_free(&out); seerr_respond_error(r->sock, 404, "Request not found"); return; }
    respond_json(r->sock, 200, &out);
    sb_free(&out);
}

static void seerr_handle_request_count(Req *r) {
    int pending = 0, approved = 0, declined = 0, completed = 0, available = 0;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_seerr_request_count; i++) {
        SeerrRequest *q = &g_seerr_requests[i];
        if (q->status == SEERR_STATUS_PENDING) pending++;
        else if (q->status == SEERR_STATUS_APPROVED) approved++;
        else if (q->status == SEERR_STATUS_DECLINED) declined++;
        else if (q->status == SEERR_STATUS_COMPLETED) completed++;
        if (seerr_media_status_locked(q->media_type, q->tmdb_id) == SEERR_MEDIA_AVAILABLE) available++;
    }
    LeaveCriticalSection(&g_lock);
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_ll(&b, "total", g_seerr_request_count, 0);
    sb_kv_ll(&b, "pending", pending, 1);
    sb_kv_ll(&b, "approved", approved, 1);
    sb_kv_ll(&b, "declined", declined, 1);
    sb_kv_ll(&b, "completed", completed, 1);
    sb_kv_ll(&b, "available", available, 1);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void seerr_handle_issue_create(Req *r) {
    const char *body = r->body ? r->body : "";
    int64_t media_id = 0;
    json_i64_value(body, "mediaId", &media_id);
    int issue_type = 1;
    json_int_value(body, "issueType", &issue_type);
    char message[512] = "";
    json_str_value(body, "message", message, sizeof(message));
    SB b;
    sb_init(&b);
    sb_ch(&b, '{');
    sb_kv_ll(&b, "id", 1, 0);
    sb_kv_ll(&b, "status", 1, 1);
    sb_kv_ll(&b, "issueType", issue_type, 1);
    sb_kv_str(&b, "message", message, 1);
    sb_add(&b, ",\"media\":{");
    sb_kv_ll(&b, "id", media_id, 0);
    sb_ch(&b, '}');
    char nowiso[40];
    iso_time(time(NULL), nowiso, sizeof(nowiso));
    sb_kv_str(&b, "createdAt", nowiso, 1);
    sb_kv_str(&b, "updatedAt", nowiso, 1);
    sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void seerr_handle_settings_discover(Req *r) {
    const char *sliders =
        "["
        "{\"id\":1,\"type\":1,\"title\":\"Recently Added\",\"enabled\":true,\"order\":0},"
        "{\"id\":2,\"type\":2,\"title\":\"Recent Requests\",\"enabled\":true,\"order\":1},"
        "{\"id\":3,\"type\":4,\"title\":\"Trending\",\"enabled\":true,\"order\":2},"
        "{\"id\":4,\"type\":5,\"title\":\"Popular Movies\",\"enabled\":true,\"order\":3},"
        "{\"id\":5,\"type\":9,\"title\":\"Popular TV\",\"enabled\":true,\"order\":4}"
        "]";
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, sliders, strlen(sliders), 0, 0);
}

static void seerr_handle_settings_public(Req *r) {
    const char *pub =
        "{\"initialized\":true,\"cacheImages\":false,\"enableSpecialEpisodes\":true,"
        "\"partialRequestsEnabled\":true,\"localLogin\":true,\"applicationTitle\":\"Torlink\","
        "\"applicationUrl\":\"\",\"hideAvailable\":false,\"mediaServerType\":3,\"version\":\"3.4.1\"}";
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, pub, strlen(pub), 0, 0);
}

static void seerr_handle_user_jellyfin(Req *r) {
    SB b;
    sb_init(&b);
    seerr_write_user_json(&b);
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void seerr_handle_user_list(Req *r) {
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"page\":1,\"totalPages\":1,\"totalResults\":1,\"results\":[");
    seerr_write_user_json(&b);
    sb_add(&b, "]}");
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}

static void handle_seerr_api(Req *r, char segs[TSERVER_MAX_SEGS][256], int nseg) {
    const char *res = nseg > 2 ? segs[2] : "";
    if (nseg == 3 && streqi(res, "status")) {
        char nowiso[40];
        iso_time(time(NULL), nowiso, sizeof(nowiso));
        const char *body = "{\"version\":\"3.4.1\",\"commitTag\":\"local\",\"updateAvailable\":false,\"commitsBehind\":0,\"restartRequired\":false}";
        (void)nowiso;
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, body, strlen(body), 0, 0);
        return;
    }
    if (nseg == 4 && streqi(res, "settings") && streqi(segs[3], "public")) {
        seerr_handle_settings_public(r);
        return;
    }
    if (nseg == 4 && streqi(res, "auth") && streqi(segs[3], "jellyfin") && streqi(r->method, "POST")) {
        seerr_handle_login(r);
        return;
    }
    if (nseg >= 4 && streqi(res, "auth") && streqi(segs[3], "jellyfin")) {
        seerr_respond_error(r->sock, 404, "Quick Connect is not available");
        return;
    }
    if (!seerr_require_auth(r)) return;
    if (nseg == 4 && streqi(res, "auth") && streqi(segs[3], "me")) {
        seerr_handle_user_jellyfin(r);
        return;
    }
    if (nseg == 4 && streqi(res, "settings") && streqi(segs[3], "discover")) {
        seerr_handle_settings_discover(r);
        return;
    }
    if (nseg == 3 && streqi(res, "discover")) {
        seerr_respond_error(r->sock, 404, "Unknown discover endpoint");
        return;
    }
    if (nseg == 4 && streqi(res, "discover")) {
        if (streqi(segs[3], "trending")) { seerr_handle_discover(r, "trending"); return; }
        if (streqi(segs[3], "movies")) { seerr_handle_discover(r, "movies"); return; }
        if (streqi(segs[3], "tv")) { seerr_handle_discover(r, "tv"); return; }
        if (streqi(segs[3], "genreslider")) { const char *e = "[]"; send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, 2, 0, 0); return; }
        seerr_respond_error(r->sock, 404, "Unknown discover endpoint");
        return;
    }
    if (nseg >= 5 && streqi(res, "discover") && streqi(segs[3], "genreslider")) {
        const char *e = "[]";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, 2, 0, 0);
        return;
    }
    if (nseg == 3 && streqi(res, "search")) {
        seerr_handle_search(r);
        return;
    }
    if (nseg == 3 && streqi(res, "media")) {
        seerr_handle_media_list(r);
        return;
    }
    if (nseg >= 4 && streqi(res, "movie")) {
        int id = atoi(segs[3]);
        if (nseg == 5 && streqi(segs[4], "ratings")) {
            const char *e = "{}";
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, 2, 0, 0);
            return;
        }
        if (nseg == 4 && id > 0) { seerr_handle_movie_detail(r, id); return; }
        seerr_respond_error(r->sock, 404, "Unknown movie endpoint");
        return;
    }
    if (nseg >= 4 && streqi(res, "tv")) {
        int id = atoi(segs[3]);
        if (nseg == 5 && streqi(segs[4], "ratings")) {
            const char *e = "{}";
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, 2, 0, 0);
            return;
        }
        if (nseg == 4 && id > 0) { seerr_handle_tv_detail(r, id); return; }
        if (nseg == 6 && streqi(segs[4], "season")) {
            int season = atoi(segs[5]);
            char path[512];
            snprintf(path, sizeof(path), "/tv/%d/season/%d?append_to_response=credits,external_ids&language=en-US", id, season);
            seerr_tmdb_respond(r, path, NULL, NULL);
            return;
        }
        seerr_respond_error(r->sock, 404, "Unknown tv endpoint");
        return;
    }
    if (nseg >= 4 && streqi(res, "person")) {
        int id = atoi(segs[3]);
        if (id <= 0) { seerr_respond_error(r->sock, 400, "Invalid person id"); return; }
        if (nseg == 4) {
            char path[512];
            snprintf(path, sizeof(path), "/person/%d?append_to_response=external_ids&language=en-US", id);
            seerr_tmdb_respond(r, path, NULL, NULL);
            return;
        }
        if (nseg == 5 && streqi(segs[4], "combined_credits")) {
            char path[512];
            snprintf(path, sizeof(path), "/person/%d/combined_credits?language=en-US", id);
            seerr_tmdb_respond(r, path, NULL, NULL);
            return;
        }
        seerr_respond_error(r->sock, 404, "Unknown person endpoint");
        return;
    }
    if (nseg >= 3 && streqi(res, "request")) {
        if (nseg == 3) {
            if (streqi(r->method, "GET")) { seerr_handle_request_list(r); return; }
            if (streqi(r->method, "POST")) { seerr_handle_request_create(r); return; }
            seerr_respond_error(r->sock, 405, "Method not allowed");
            return;
        }
        if (nseg == 4 && streqi(segs[3], "count")) {
            seerr_handle_request_count(r);
            return;
        }
        int id = atoi(segs[3]);
        if (nseg == 4 && id > 0) {
            if (streqi(r->method, "GET")) { seerr_handle_request_detail(r, id); return; }
            if (streqi(r->method, "DELETE")) {
                int removed = 0;
                EnterCriticalSection(&g_lock);
                for (int i = 0; i < g_seerr_request_count; i++) {
                    if (g_seerr_requests[i].id == id) {
                        for (int k = i; k + 1 < g_seerr_request_count; k++) g_seerr_requests[k] = g_seerr_requests[k + 1];
                        g_seerr_request_count--;
                        removed = 1;
                        seerr_save_requests_locked();
                        break;
                    }
                }
                LeaveCriticalSection(&g_lock);
                if (removed) respond_empty(r->sock, 204);
                else seerr_respond_error(r->sock, 404, "Request not found");
                return;
            }
            seerr_respond_error(r->sock, 405, "Method not allowed");
            return;
        }
        if (nseg == 5 && id > 0 && (streqi(segs[4], "approve") || streqi(segs[4], "decline"))) {
            seerr_handle_request_action(r, segs[4], id);
            return;
        }
        seerr_respond_error(r->sock, 404, "Unknown request endpoint");
        return;
    }
    if (nseg >= 3 && streqi(res, "user")) {
        if (nseg == 4 && streqi(segs[3], "jellyfin") && nseg == 4) {
            seerr_handle_user_jellyfin(r);
            return;
        }
        if (nseg == 5 && streqi(segs[3], "jellyfin")) {
            seerr_handle_user_jellyfin(r);
            return;
        }
        if (nseg == 3) {
            seerr_handle_user_list(r);
            return;
        }
        if (nseg == 5 && streqi(segs[4], "quota")) {
            const char *q = "{\"movie\":{},\"tv\":{}}";
            send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, q, strlen(q), 0, 0);
            return;
        }
        if (nseg == 4) {
            seerr_handle_user_jellyfin(r);
            return;
        }
        seerr_respond_error(r->sock, 404, "Unknown user endpoint");
        return;
    }
    if (nseg == 3 && streqi(res, "issue")) {
        if (streqi(r->method, "POST")) { seerr_handle_issue_create(r); return; }
        const char *e = "{\"results\":[],\"page\":1,\"totalPages\":1,\"totalResults\":0}";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, strlen(e), 0, 0);
        return;
    }
    if (nseg >= 4 && streqi(res, "service")) {
        const char *e = "[]";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, e, 2, 0, 0);
        return;
    }
    seerr_respond_error(r->sock, 404, "Seerr endpoint not found");
}

static void handle_streamyfin_plugin_config(Req *r, int legacy) {
    Session sess;
    if (!auth_session(r, &sess)) return;
    char host[256] = "";
    if (!req_header(r, "Host", host, sizeof(host)) || !host[0]) {
        snprintf(host, sizeof(host), "127.0.0.1:%d", g_cfg.port);
    }
    char clean_host[256];
    seerr_clean_copy(clean_host, sizeof(clean_host), host);
    if (!strchr(clean_host, ':')) {
        size_t fl = strlen(clean_host);
        if (fl + 8 < sizeof(clean_host)) snprintf(clean_host + fl, sizeof(clean_host) - fl, ":%d", g_cfg.port);
    }
    char key[80];
    EnterCriticalSection(&g_lock);
    copy_str(key, sizeof(key), g_seerr_api_key);
    LeaveCriticalSection(&g_lock);
    char url[400];
    snprintf(url, sizeof(url), "http://%s", clean_host);
    SB b;
    sb_init(&b);
    if (legacy) sb_add(&b, "{\"settings\":{");
    else sb_ch(&b, '{');
    sb_add(&b, "\"seerrServerUrl\":{\"value\":");
    json_escape(&b, url);
    sb_add(&b, ",\"locked\":true},\"seerrApiKey\":{\"value\":");
    json_escape(&b, key);
    sb_add(&b, ",\"locked\":true}");
    sb_add(&b, ",\"marlinServerUrl\":{\"value\":");
    json_escape(&b, url);
    sb_add(&b, ",\"locked\":false},\"streamyStatsServerUrl\":{\"value\":");
    json_escape(&b, url);
    sb_add(&b, ",\"locked\":false},\"searchEngine\":{\"value\":\"Marlin\",\"locked\":false}");
    if (legacy) sb_add(&b, "}}");
    else sb_ch(&b, '}');
    respond_json(r->sock, 200, &b);
    sb_free(&b);
}
