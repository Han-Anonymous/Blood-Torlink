/* Marlin Search-compatible API for Streamyfin's Marlin integration.
 * Included from torlink_serve.c just before route_request().
 *
 * Streamyfin's Marlin search engine calls:
 *   GET /up       - reachability
 *   GET /search?q=...&includeItemTypes=Movie&includeItemTypes=Series...
 * and expects {"ids":["<jellyfin item id>", ...]}. Streamyfin then resolves
 * those ids through the normal Jellyfin /Items?ids= endpoint.
 *
 * Torlink's library is already indexed in memory and reloaded live by the
 * background server, so the search runs directly over metadata (title,
 * original file name, series, overview, genres, cast & crew, year) with
 * relevance ranking, and can also return Person and BoxSet ids. */

#define MARLIN_TYPE_MOVIE   1
#define MARLIN_TYPE_SERIES  2
#define MARLIN_TYPE_EPISODE 4
#define MARLIN_TYPE_SEASON  8
#define MARLIN_TYPE_BOXSET  16
#define MARLIN_TYPE_PERSON  32

#define MARLIN_MAX_TOKENS 24
#define MARLIN_TOKEN_CAP 96
#define MARLIN_RESULT_LIMIT 20
#define MARLIN_PERSON_MAP_CAP 16384
#define MARLIN_MAX_UNIQUE_PEOPLE 4096

typedef struct {
    char tok[MARLIN_TOKEN_CAP];
} MarlinToken;

typedef struct {
    char id[64];
    char name[256];
    int score;
} MarlinHit;

static void marlin_norm_text(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    size_t o = 0;
    int pending_space = 0;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && o + 1 < cap; p++) {
            unsigned char c = *p;
            if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 0x80) {
                if (pending_space && o > 0 && o + 1 < cap) dst[o++] = ' ';
                pending_space = 0;
                dst[o++] = (char)c;
            } else {
                pending_space = 1;
            }
        }
    }
    dst[o] = 0;
}

static int marlin_tokenize_query(const char *q, MarlinToken *toks, int max,
                                 char *qnorm, size_t qcap) {
    marlin_norm_text(q, qnorm, qcap);
    int n = 0;
    const char *p = qnorm;
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ' ') p++;
        size_t l = (size_t)(p - st);
        if (l >= sizeof(toks[n].tok)) l = sizeof(toks[n].tok) - 1;
        memcpy(toks[n].tok, st, l);
        toks[n].tok[l] = 0;
        n++;
    }
    return n;
}

static void marlin_people_haystack(const char *people, char *dst, size_t cap) {
    if (!cap) return;
    dst[0] = 0;
    if (!people || !people[0]) return;
    size_t o = 0;
    const char *p = people;
    while (p && *p) {
        const char *end = strchr(p, '^');
        size_t elen = end ? (size_t)(end - p) : strlen(p);
        char entry[1024];
        if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
        memcpy(entry, p, elen);
        entry[elen] = 0;
        char *f[5] = {0};
        int nf = parse_person_entry(entry, f);
        for (int k = 1; k <= 3 && k < nf; k++) {
            if (!f[k] || !f[k][0]) continue;
            char tmp[512];
            marlin_norm_text(f[k], tmp, sizeof(tmp));
            size_t tl = strlen(tmp);
            if (!tl) continue;
            if (o > 0 && o + 1 < cap) dst[o++] = ' ';
            if (o + tl >= cap) tl = cap - o - 1;
            memcpy(dst + o, tmp, tl);
            o += tl;
            dst[o] = 0;
        }
        if (!end) break;
        p = end + 1;
    }
}

static int marlin_item_type_bit(int type) {
    if (type == 0) return MARLIN_TYPE_MOVIE;
    if (type == 1) return MARLIN_TYPE_SERIES;
    if (type == 2) return MARLIN_TYPE_SEASON;
    if (type == 3) return MARLIN_TYPE_EPISODE;
    return 0;
}

static int marlin_score_item(const Item *it, const char *qnorm,
                             const MarlinToken *toks, int nt) {
    if (nt <= 0) return 0;
    char tnorm[512], snorm[512], gnorm[512], pnorm[8192], onorm[2048];
    char year[16] = "";
    const char *disp_title = it->meta_title[0] ? it->meta_title : it->name;
    marlin_norm_text(disp_title, tnorm, sizeof(tnorm));
    marlin_norm_text(it->series_name, snorm, sizeof(snorm));
    marlin_norm_text(it->meta_genres, gnorm, sizeof(gnorm));
    marlin_people_haystack(it->meta_people, pnorm, sizeof(pnorm));
    marlin_norm_text(it->meta_overview[0] ? it->meta_overview : it->overview,
                     onorm, sizeof(onorm));
    int yr = it->meta_year > 0 ? it->meta_year : it->year;
    if (yr > 0) snprintf(year, sizeof(year), "%d", yr);

    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (!strstr(tnorm, t) && !strstr(snorm, t) && !strstr(gnorm, t) &&
            !strstr(pnorm, t) && !strstr(onorm, t) && !strstr(year, t))
            return 0;
    }

    int score = 10;
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (strstr(tnorm, t)) {
            score += 110;
            if (starts_withi(tnorm, t)) score += 45;
        }
        if (snorm[0] && strstr(snorm, t)) score += 45;
        if (pnorm[0] && strstr(pnorm, t)) score += 55;
        if (gnorm[0] && strstr(gnorm, t)) score += 28;
        if (onorm[0] && strstr(onorm, t)) score += 10;
        if (year[0] && strstr(year, t)) score += 35;
    }
    if (qnorm[0]) {
        if (strcmp(tnorm, qnorm) == 0) score += 900;
        else if (starts_withi(tnorm, qnorm)) score += 380;
        else if (strstr(tnorm, qnorm)) score += 240;
        if (snorm[0]) {
            if (strcmp(snorm, qnorm) == 0) score += 260;
            else if (strstr(snorm, qnorm)) score += 120;
        }
        if (pnorm[0] && strstr(pnorm, qnorm)) score += 160;
        if (gnorm[0] && strstr(gnorm, qnorm)) score += 60;
        if (year[0] && strcmp(year, qnorm) == 0) score += 80;
    }
    if (it->type == 3) score += 5;
    if (it->meta_rating > 0.0) score += (int)(it->meta_rating * 2.0);
    return score;
}

static int marlin_score_boxset(const Collection *c, const char *qnorm,
                               const MarlinToken *toks, int nt) {
    if (nt <= 0) return 0;
    char nnorm[512], onorm[1024];
    marlin_norm_text(c->name, nnorm, sizeof(nnorm));
    marlin_norm_text(c->overview, onorm, sizeof(onorm));
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (!strstr(nnorm, t) && !strstr(onorm, t)) return 0;
    }
    int score = 10;
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (strstr(nnorm, t)) {
            score += 110;
            if (starts_withi(nnorm, t)) score += 45;
        }
        if (onorm[0] && strstr(onorm, t)) score += 12;
    }
    if (qnorm[0]) {
        if (strcmp(nnorm, qnorm) == 0) score += 900;
        else if (starts_withi(nnorm, qnorm)) score += 380;
        else if (strstr(nnorm, qnorm)) score += 240;
        if (onorm[0] && strstr(onorm, qnorm)) score += 60;
    }
    return score;
}

static int marlin_score_person(const char *name, const char *role, const char *ptype,
                               const char *qnorm, const MarlinToken *toks, int nt) {
    if (nt <= 0) return 0;
    char nnorm[256], rnorm[256], tnorm[64];
    marlin_norm_text(name, nnorm, sizeof(nnorm));
    marlin_norm_text(role, rnorm, sizeof(rnorm));
    marlin_norm_text(ptype, tnorm, sizeof(tnorm));
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (!strstr(nnorm, t) && !strstr(rnorm, t) && !strstr(tnorm, t)) return 0;
    }
    int score = 10;
    for (int i = 0; i < nt; i++) {
        const char *t = toks[i].tok;
        if (strstr(nnorm, t)) {
            score += 120;
            if (starts_withi(nnorm, t)) score += 40;
        }
        if (rnorm[0] && strstr(rnorm, t)) score += 25;
        if (tnorm[0] && strstr(tnorm, t)) score += 5;
    }
    if (qnorm[0]) {
        if (strcmp(nnorm, qnorm) == 0) score += 900;
        else if (starts_withi(nnorm, qnorm)) score += 400;
        else if (strstr(nnorm, qnorm)) score += 240;
        if (rnorm[0] && strstr(rnorm, qnorm)) score += 40;
    }
    if (streqi(ptype, "Actor") || streqi(ptype, "Director") || streqi(ptype, "Writer")) score += 20;
    return score;
}

static void marlin_add_hit(MarlinHit **hits, int *count, int *cap,
                           const char *id, const char *name, int score) {
    if (!id || !id[0]) return;
    if (*count >= *cap) {
        int nc = *cap ? *cap * 2 : 32;
        MarlinHit *nh = (MarlinHit *)realloc(*hits, (size_t)nc * sizeof(MarlinHit));
        if (!nh) return;
        *hits = nh;
        *cap = nc;
    }
    MarlinHit *h = &(*hits)[(*count)++];
    memset(h, 0, sizeof(*h));
    copy_str(h->id, sizeof(h->id), id);
    copy_str(h->name, sizeof(h->name), name ? name : "");
    h->score = score;
}

static int marlin_hit_cmp(const void *a, const void *b) {
    const MarlinHit *x = (const MarlinHit *)a;
    const MarlinHit *y = (const MarlinHit *)b;
    if (x->score != y->score) return y->score - x->score;
    int c = _stricmp(x->name, y->name);
    if (c) return c;
    return strcmp(x->id, y->id);
}

static unsigned int marlin_hash_id(const char *s) {
    unsigned int h = 2166136261u;
    while (s && *s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

static int marlin_is_alpha_ascii(const char *s) {
    if (!s || !s[0]) return 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) return 0;
    }
    return 1;
}

static void marlin_parse_include_types(const Req *r, int *mask, int *had_any, int *invalid) {
    *mask = 0;
    *had_any = 0;
    *invalid = 0;
    if (!r->query[0]) return;
    const char *p = r->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const char *kend = eq ? eq : end;
        char kbuf[128];
        url_decode_n(p, (size_t)(kend - p), kbuf, sizeof(kbuf));
        if (streqi(kbuf, "includeItemTypes")) {
            *had_any = 1;
            char vbuf[256];
            if (eq) url_decode_n(eq + 1, (size_t)(end - (eq + 1)), vbuf, sizeof(vbuf));
            else vbuf[0] = 0;
            if (!vbuf[0]) { *invalid = 1; return; }
            char *save = NULL;
            for (char *tok = strtok_s(vbuf, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                while (*tok == ' ' || *tok == '\t') tok++;
                size_t tl = strlen(tok);
                while (tl > 0 && (tok[tl - 1] == ' ' || tok[tl - 1] == '\t')) tok[--tl] = 0;
                if (!marlin_is_alpha_ascii(tok)) { *invalid = 1; return; }
                if (streqi(tok, "Movie") || streqi(tok, "Movies")) *mask |= MARLIN_TYPE_MOVIE;
                else if (streqi(tok, "Series")) *mask |= MARLIN_TYPE_SERIES;
                else if (streqi(tok, "Episode")) *mask |= MARLIN_TYPE_EPISODE;
                else if (streqi(tok, "Season")) *mask |= MARLIN_TYPE_SEASON;
                else if (streqi(tok, "BoxSet")) *mask |= MARLIN_TYPE_BOXSET;
                else if (streqi(tok, "Person")) *mask |= MARLIN_TYPE_PERSON;
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
}

static void handle_marlin_up(Req *r) {
    int head = streqi(r->method, "HEAD");
    if (!streqi(r->method, "GET") && !head) {
        respond_json_err(r->sock, 405, "Method not allowed");
        return;
    }
    send_response_raw(r->sock, 200, "text/plain; charset=utf-8", NULL,
                      "OK", 2, head, 0);
}

static void handle_marlin_search(Req *r) {
    int head = streqi(r->method, "HEAD");
    if (!streqi(r->method, "GET") && !head) {
        respond_json_err(r->sock, 405, "Method not allowed");
        return;
    }
    char qbuf[512] = "";
    if (!req_query(r, "q", qbuf, sizeof(qbuf))) qbuf[0] = 0;
    char qtrim[512];
    copy_str(qtrim, sizeof(qtrim), qbuf);
    char *qs = qtrim;
    while (*qs == ' ' || *qs == '\t') qs++;
    size_t ql = strlen(qs);
    while (ql > 0 && (qs[ql - 1] == ' ' || qs[ql - 1] == '\t')) qs[--ql] = 0;
    if (!qs[0]) {
        respond_json_err(r->sock, 400, "q must be a nonblank string");
        return;
    }

    int mask = 0, had_any = 0, invalid = 0;
    marlin_parse_include_types(r, &mask, &had_any, &invalid);
    if (invalid) {
        respond_json_err(r->sock, 400, "includeItemTypes must contain Jellyfin item type names");
        return;
    }
    if (!had_any) {
        mask = MARLIN_TYPE_MOVIE | MARLIN_TYPE_SERIES | MARLIN_TYPE_EPISODE |
               MARLIN_TYPE_SEASON | MARLIN_TYPE_BOXSET | MARLIN_TYPE_PERSON;
    }
    if (mask == 0) {
        const char *empty = "{\"ids\":[]}";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          empty, strlen(empty), head, 0);
        return;
    }

    char qnorm[512];
    MarlinToken toks[MARLIN_MAX_TOKENS];
    int nt = marlin_tokenize_query(qs, toks, MARLIN_MAX_TOKENS, qnorm, sizeof(qnorm));
    if (nt <= 0) {
        const char *empty = "{\"ids\":[]}";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          empty, strlen(empty), head, 0);
        return;
    }

    MarlinHit *hits = NULL;
    int hn = 0, hcap = 0;
    int *person_map = NULL;
    int unique_people = 0;
    if (mask & MARLIN_TYPE_PERSON) {
        person_map = (int *)calloc(MARLIN_PERSON_MAP_CAP, sizeof(int));
    }

    EnterCriticalSection(&g_lock);
    if (mask & (MARLIN_TYPE_MOVIE | MARLIN_TYPE_SERIES | MARLIN_TYPE_EPISODE | MARLIN_TYPE_SEASON)) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            int bit = marlin_item_type_bit(it->type);
            if (!bit || !(mask & bit)) continue;
            int score = marlin_score_item(it, qnorm, toks, nt);
            if (score <= 0) continue;
            const char *disp_name = it->meta_title[0] ? it->meta_title : it->name;
            marlin_add_hit(&hits, &hn, &hcap, it->id, disp_name, score);
        }
    }
    if (mask & MARLIN_TYPE_BOXSET) {
        for (int i = 0; i < g_collection_count; i++) {
            const Collection *c = &g_collections[i];
            int score = marlin_score_boxset(c, qnorm, toks, nt);
            if (score > 0) marlin_add_hit(&hits, &hn, &hcap, c->id, c->name, score);
        }
    }
    if ((mask & MARLIN_TYPE_PERSON) && person_map) {
        for (int i = 0; i < g_meta_count; i++) {
            const char *pp = g_meta[i].people;
            while (pp && *pp) {
                const char *end = strchr(pp, '^');
                size_t elen = end ? (size_t)(end - pp) : strlen(pp);
                char entry[1024];
                if (elen >= sizeof(entry)) elen = sizeof(entry) - 1;
                memcpy(entry, pp, elen);
                entry[elen] = 0;
                char *f[5] = {0};
                int nf = parse_person_entry(entry, f);
                if (nf >= 4 && f[0][0] && f[1][0] && strlen(f[0]) == 32) {
                    int score = marlin_score_person(f[1], f[2], f[3], qnorm, toks, nt);
                    if (score > 0) {
                        unsigned int slot = marlin_hash_id(f[0]) & (MARLIN_PERSON_MAP_CAP - 1);
                        int found = -1;
                        while (person_map[slot]) {
                            int hidx = person_map[slot] - 1;
                            if (hidx >= 0 && hidx < hn && streqi(hits[hidx].id, f[0])) {
                                found = hidx;
                                break;
                            }
                            slot = (slot + 1u) & (MARLIN_PERSON_MAP_CAP - 1);
                        }
                        if (found >= 0) {
                            if (score > hits[found].score) {
                                hits[found].score = score;
                                copy_str(hits[found].name, sizeof(hits[found].name), f[1]);
                            }
                        } else if (unique_people < MARLIN_MAX_UNIQUE_PEOPLE) {
                            marlin_add_hit(&hits, &hn, &hcap, f[0], f[1], score);
                            if (hn > 0) {
                                person_map[slot] = hn;
                                unique_people++;
                            }
                        }
                    }
                }
                if (!end) break;
                pp = end + 1;
            }
        }
    }
    LeaveCriticalSection(&g_lock);
    if (person_map) free(person_map);

    if (hn > 1) qsort(hits, (size_t)hn, sizeof(MarlinHit), marlin_hit_cmp);
    int take = hn < MARLIN_RESULT_LIMIT ? hn : MARLIN_RESULT_LIMIT;
    SB b;
    sb_init(&b);
    sb_add(&b, "{\"ids\":[");
    for (int i = 0; i < take; i++) {
        if (i) sb_ch(&b, ',');
        json_escape(&b, hits[i].id);
    }
    sb_add(&b, "]}");
    if (hits) free(hits);
    if (head) {
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          b.p ? b.p : "{\"ids\":[]}", b.p ? b.n : 10, 1, 0);
    } else {
        respond_json(r->sock, 200, &b);
    }
    sb_free(&b);
}
