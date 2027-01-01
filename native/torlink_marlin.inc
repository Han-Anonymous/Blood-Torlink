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
 * original file name, series, overview, tagline, genres, studios, cast & crew,
 * year) with diacritic folding, typo tolerance, aliases, inline/URL filters
 * (genre/year/studio), configurable X-Marlin-Search-Token, Marlin admin index
 * endpoints and local search-history analytics. Person and BoxSet ids are
 * supported beyond Marlin's official item types. */

#define MARLIN_TYPE_MOVIE   1
#define MARLIN_TYPE_SERIES  2
#define MARLIN_TYPE_EPISODE 4
#define MARLIN_TYPE_SEASON  8
#define MARLIN_TYPE_BOXSET  16
#define MARLIN_TYPE_PERSON  32

#define MARLIN_MAX_TOKENS 24
#define MARLIN_TOKEN_CAP 96
#define MARLIN_RESULT_LIMIT 20
#define MARLIN_MAX_QUERY_VARIANTS 12
#define MARLIN_MAX_ALIASES 96
#define MARLIN_MAX_ALIAS_EXPS 6
#define MARLIN_PERSON_MAP_CAP 16384
#define MARLIN_MAX_UNIQUE_PEOPLE 4096

typedef struct {
    char tok[MARLIN_TOKEN_CAP];
} MarlinToken;

typedef struct {
    char norm[512];
    MarlinToken toks[MARLIN_MAX_TOKENS];
    int nt;
} MarlinQuery;

typedef struct {
    char trigger[160];
    char expansions[MARLIN_MAX_ALIAS_EXPS][160];
    int expansion_count;
} MarlinAlias;

typedef struct {
    char title[512];
    char alt[512];
    char series[512];
    char genres[512];
    char studios[512];
    char people[8192];
    char overview[2048];
    char tagline[1024];
    char year[16];
    int year_num;
    int type;
    double rating;
} MarlinFields;

typedef struct {
    char genres[6][128];
    int genre_count;
    char studios[6][128];
    int studio_count;
    int year_from;
    int year_to;
    int has_year;
} MarlinFilters;

typedef struct {
    char id[64];
    char name[256];
    int score;
} MarlinHit;

typedef struct {
    const char *trigger;
    const char *exps[4];
    int count;
} MarlinBuiltinAlias;

static MarlinAlias g_marlin_aliases[MARLIN_MAX_ALIASES];
static int g_marlin_alias_count = 0;
static char g_marlin_search_token[160] = "";
static char g_marlin_last_query[512] = "";
static char g_marlin_last_source[32] = "";
static int64_t g_marlin_last_log_ts = 0;

/* ---------------- normalization / UTF-8 folding ---------------- */

static int marlin_fold_cp(unsigned int cp, char *out, size_t cap) {
    if (!cap) return 0;
    out[0] = 0;
    if (cp >= 0x300u && cp <= 0x36Fu) return 1; /* combining marks -> drop */
    if (cp == 0x00A0u || cp == 0x00D7u || cp == 0x00F7u ||
        (cp >= 0x2000u && cp <= 0x200Bu) || cp == 0x2028u || cp == 0x2029u ||
        cp == 0x202Fu || (cp >= 0x2010u && cp <= 0x2015u) ||
        (cp >= 0x2018u && cp <= 0x201Fu) || cp == 0x2026u) {
        copy_str(out, cap, " ");
        return 1;
    }
    const char *mapped = NULL;
    if ((cp >= 0x00C0u && cp <= 0x00C5u) || (cp >= 0x00E0u && cp <= 0x00E5u)) mapped = "a";
    else if (cp == 0x00C6u || cp == 0x00E6u) mapped = "ae";
    else if (cp == 0x00C7u || cp == 0x00E7u) mapped = "c";
    else if ((cp >= 0x00C8u && cp <= 0x00CBu) || (cp >= 0x00E8u && cp <= 0x00EBu)) mapped = "e";
    else if ((cp >= 0x00CCu && cp <= 0x00CFu) || (cp >= 0x00ECu && cp <= 0x00EFu)) mapped = "i";
    else if (cp == 0x00D0u || cp == 0x00F0u) mapped = "d";
    else if (cp == 0x00D1u || cp == 0x00F1u) mapped = "n";
    else if ((cp >= 0x00D2u && cp <= 0x00D6u) || cp == 0x00D8u ||
             (cp >= 0x00F2u && cp <= 0x00F6u) || cp == 0x00F8u) mapped = "o";
    else if ((cp >= 0x00D9u && cp <= 0x00DCu) || (cp >= 0x00F9u && cp <= 0x00FCu)) mapped = "u";
    else if (cp == 0x00DDu || cp == 0x00FDu || cp == 0x00FFu) mapped = "y";
    else if (cp == 0x00DEu || cp == 0x00FEu) mapped = "th";
    else if (cp == 0x00DFu) mapped = "ss";
    else if (cp >= 0x0100u && cp <= 0x0105u) mapped = "a";
    else if (cp >= 0x0106u && cp <= 0x010Du) mapped = "c";
    else if (cp >= 0x010Eu && cp <= 0x0111u) mapped = "d";
    else if (cp >= 0x0112u && cp <= 0x011Bu) mapped = "e";
    else if (cp >= 0x011Cu && cp <= 0x0123u) mapped = "g";
    else if (cp >= 0x0124u && cp <= 0x0127u) mapped = "h";
    else if (cp >= 0x0128u && cp <= 0x0131u) mapped = "i";
    else if (cp == 0x0132u || cp == 0x0133u) mapped = "ij";
    else if (cp == 0x0134u || cp == 0x0135u) mapped = "j";
    else if (cp >= 0x0136u && cp <= 0x0138u) mapped = "k";
    else if (cp >= 0x0139u && cp <= 0x0142u) mapped = "l";
    else if (cp >= 0x0143u && cp <= 0x014Bu) mapped = "n";
    else if (cp >= 0x014Cu && cp <= 0x0151u) mapped = "o";
    else if (cp == 0x0152u || cp == 0x0153u) mapped = "oe";
    else if (cp >= 0x0154u && cp <= 0x0159u) mapped = "r";
    else if (cp >= 0x015Au && cp <= 0x0161u) mapped = "s";
    else if (cp >= 0x0162u && cp <= 0x0167u) mapped = "t";
    else if (cp >= 0x0168u && cp <= 0x0173u) mapped = "u";
    else if (cp >= 0x0174u && cp <= 0x0175u) mapped = "w";
    else if (cp >= 0x0176u && cp <= 0x0178u) mapped = "y";
    else if (cp >= 0x0179u && cp <= 0x017Eu) mapped = "z";
    else if (cp == 0x017Fu) mapped = "s";
    else if (cp == 0x0192u) mapped = "f";
    if (!mapped) return 0;
    copy_str(out, cap, mapped);
    return 1;
}

static void marlin_norm_text(const char *src, char *dst, size_t cap) {
    if (!cap) return;
    size_t o = 0;
    int pending_space = 0;
    if (!src) { dst[0] = 0; return; }
    const unsigned char *p = (const unsigned char *)src;
    while (*p && o + 2 < cap) {
        unsigned char b = *p;
        if (b < 0x80) {
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
            if ((b >= 'a' && b <= 'z') || (b >= '0' && b <= '9')) {
                if (pending_space && o > 0) dst[o++] = ' ';
                pending_space = 0;
                dst[o++] = (char)b;
            } else {
                pending_space = 1;
            }
            p++;
            continue;
        }
        int seq = 0;
        if ((b & 0xE0u) == 0xC0u) seq = 2;
        else if ((b & 0xF0u) == 0xE0u) seq = 3;
        else if ((b & 0xF8u) == 0xF0u) seq = 4;
        if (seq == 0) { pending_space = 1; p++; continue; }
        int valid = 1;
        for (int k = 1; k < seq; k++) {
            if ((p[k] & 0xC0u) != 0x80u) { valid = 0; break; }
        }
        if (!valid) { pending_space = 1; p++; continue; }
        unsigned int cp = 0;
        if (seq == 2) cp = ((unsigned int)(b & 0x1Fu) << 6) | (unsigned int)(p[1] & 0x3Fu);
        else if (seq == 3) cp = ((unsigned int)(b & 0x0Fu) << 12) | ((unsigned int)(p[1] & 0x3Fu) << 6) | (unsigned int)(p[2] & 0x3Fu);
        else cp = ((unsigned int)(b & 0x07u) << 18) | ((unsigned int)(p[1] & 0x3Fu) << 12) |
                  ((unsigned int)(p[2] & 0x3Fu) << 6) | (unsigned int)(p[3] & 0x3Fu);
        if (cp >= 0x80u && cp <= 0x9Fu) { pending_space = 1; p += seq; continue; }
        char mapped[16];
        if (marlin_fold_cp(cp, mapped, sizeof(mapped))) {
            for (const char *m = mapped; *m && o + 1 < cap; m++) {
                if (*m == ' ') pending_space = 1;
                else {
                    if (pending_space && o > 0) dst[o++] = ' ';
                    pending_space = 0;
                    dst[o++] = *m;
                }
            }
        } else {
            if (pending_space && o > 0 && o + 2 < cap) dst[o++] = ' ';
            pending_space = 0;
            for (int k = 0; k < seq && o + 2 < cap; k++) dst[o++] = (char)p[k];
        }
        p += seq;
    }
    dst[o] = 0;
}

/* ---------------- filters / query parsing ---------------- */

static int marlin_is_space_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void marlin_trim_range(const char *s, size_t len, char *out, size_t cap) {
    size_t a = 0, b = len;
    while (a < b && marlin_is_space_char(s[a])) a++;
    while (b > a && marlin_is_space_char(s[b - 1])) b--;
    size_t n = b - a;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(out, s + a, n);
    out[n] = 0;
}

static void marlin_filters_add(char arr[][128], int *count, int max, const char *val) {
    if (!val || !val[0] || *count >= max) return;
    for (int i = 0; i < *count; i++) {
        if (strcmp(arr[i], val) == 0) return;
    }
    copy_str(arr[*count], 128, val);
    (*count)++;
}

static void marlin_parse_year_value(const char *raw, MarlinFilters *f) {
    char v[128];
    marlin_trim_range(raw ? raw : "", strlen(raw ? raw : ""), v, sizeof(v));
    if (!v[0]) return;
    if (v[0] == '>' && v[1] == '=') {
        int n = atoi(v + 2);
        if (n > 0) { f->has_year = 1; f->year_from = n; f->year_to = 9999; }
        return;
    }
    if (v[0] == '<' && v[1] == '=') {
        int n = atoi(v + 2);
        if (n > 0) { f->has_year = 1; f->year_from = 0; f->year_to = n; }
        return;
    }
    char *dash = strchr(v, '-');
    if (dash) {
        *dash = 0;
        int a = atoi(v);
        int b = atoi(dash + 1);
        if (a > 0 || b > 0) {
            f->has_year = 1;
            f->year_from = a;
            f->year_to = b > 0 ? b : 9999;
        }
    } else {
        int n = atoi(v);
        if (n > 0) { f->has_year = 1; f->year_from = n; f->year_to = n; }
    }
}

static void marlin_parse_query(const char *raw, char *text_out, size_t text_cap, MarlinFilters *f) {
    if (text_cap) text_out[0] = 0;
    size_t to = 0;
    const char *s = raw ? raw : "";
    size_t n = strlen(s);
    size_t i = 0;
    while (i < n) {
        while (i < n && marlin_is_space_char(s[i])) i++;
        if (i >= n) break;
        size_t tok_start = i, j = i;
        while (j < n && s[j] != ':' && !marlin_is_space_char(s[j])) j++;
        if (j < n && s[j] == ':') {
            char key[32];
            size_t kl = j - tok_start;
            if (kl >= sizeof(key)) kl = sizeof(key) - 1;
            for (size_t k = 0; k < kl; k++) {
                char c = s[tok_start + k];
                if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                key[k] = c;
            }
            key[kl] = 0;
            if (strcmp(key, "genre") == 0 || strcmp(key, "studio") == 0 || strcmp(key, "year") == 0) {
                size_t vi = j + 1;
                size_t vs = vi, ve = vi;
                if (vi < n && s[vi] == '"') {
                    vs = vi + 1;
                    ve = vs;
                    while (ve < n && s[ve] != '"') ve++;
                    i = (ve < n) ? ve + 1 : ve;
                } else {
                    vs = vi;
                    ve = vi;
                    while (ve < n && !marlin_is_space_char(s[ve])) ve++;
                    i = ve;
                }
                char val[256];
                marlin_trim_range(s + vs, ve - vs, val, sizeof(val));
                if (strcmp(key, "year") == 0) {
                    marlin_parse_year_value(val, f);
                } else {
                    for (char *vp = val; *vp; vp++) if (*vp == '_') *vp = ' ';
                    char norm[256];
                    marlin_norm_text(val, norm, sizeof(norm));
                    if (norm[0]) {
                        if (strcmp(key, "genre") == 0) marlin_filters_add(f->genres, &f->genre_count, 6, norm);
                        else marlin_filters_add(f->studios, &f->studio_count, 6, norm);
                    }
                }
                continue;
            }
        }
        size_t ti = tok_start;
        int in_quote = 0;
        if (ti < n && s[ti] == '"') { in_quote = 1; ti++; }
        while (ti < n) {
            if (s[ti] == '"') { in_quote = 0; ti++; continue; }
            if (!in_quote && marlin_is_space_char(s[ti])) break;
            ti++;
        }
        char tok[512];
        marlin_trim_range(s + tok_start, ti - tok_start, tok, sizeof(tok));
        if (tok[0] && text_cap) {
            size_t tl = strlen(tok);
            if (to + tl + 2 < text_cap) {
                if (to > 0) text_out[to++] = ' ';
                memcpy(text_out + to, tok, tl);
                to += tl;
                text_out[to] = 0;
            }
        }
        i = ti;
    }
}

static void marlin_parse_url_filters(const Req *r, MarlinFilters *f) {
    if (!r->query[0]) return;
    const char *p = r->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        if (eq) {
            char key[64], val[512];
            url_decode_n(p, (size_t)(eq - p), key, sizeof(key));
            url_decode_n(eq + 1, (size_t)(end - (eq + 1)), val, sizeof(val));
            if (streqi(key, "genre") || streqi(key, "studio")) {
                char copy[512];
                copy_str(copy, sizeof(copy), val);
                char *save = NULL;
                for (char *tok = strtok_s(copy, ",", &save); tok; tok = strtok_s(NULL, ",", &save)) {
                    char norm[256];
                    marlin_norm_text(tok, norm, sizeof(norm));
                    if (norm[0]) {
                        if (streqi(key, "genre")) marlin_filters_add(f->genres, &f->genre_count, 6, norm);
                        else marlin_filters_add(f->studios, &f->studio_count, 6, norm);
                    }
                }
            } else if (streqi(key, "year")) {
                marlin_parse_year_value(val, f);
            } else if (streqi(key, "yearFrom")) {
                int y = atoi(val);
                if (y > 0) { f->has_year = 1; f->year_from = y; if (f->year_to <= 0) f->year_to = 9999; }
            } else if (streqi(key, "yearTo")) {
                int y = atoi(val);
                if (y > 0) { f->has_year = 1; f->year_to = y; if (f->year_from < 0) f->year_from = 0; }
            }
        }
        if (!amp) break;
        p = amp + 1;
    }
}

static int marlin_filters_active(const MarlinFilters *f) {
    return f && (f->has_year || f->genre_count > 0 || f->studio_count > 0);
}

static int marlin_contains_phrase(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t hn = strlen(hay), nl = strlen(needle);
    if (nl > hn) return 0;
    for (size_t i = 0; i + nl <= hn; i++) {
        if (i > 0 && hay[i - 1] != ' ') continue;
        if (i + nl < hn && hay[i + nl] != ' ') continue;
        if (memcmp(hay + i, needle, nl) == 0) return 1;
    }
    return 0;
}

/* ---------------- aliases ---------------- */

static void marlin_set_alias_locked(const char *trigger, const char *const *exps, int count) {
    if (!trigger || !trigger[0] || count <= 0) return;
    char trig[160];
    marlin_norm_text(trigger, trig, sizeof(trig));
    if (!trig[0]) return;
    int idx = -1;
    for (int i = 0; i < g_marlin_alias_count; i++) {
        if (strcmp(g_marlin_aliases[i].trigger, trig) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        if (g_marlin_alias_count >= MARLIN_MAX_ALIASES) return;
        idx = g_marlin_alias_count++;
        memset(&g_marlin_aliases[idx], 0, sizeof(g_marlin_aliases[idx]));
        copy_str(g_marlin_aliases[idx].trigger, sizeof(g_marlin_aliases[idx].trigger), trig);
    }
    g_marlin_aliases[idx].expansion_count = 0;
    for (int e = 0; e < count && e < MARLIN_MAX_ALIAS_EXPS; e++) {
        char exp[160];
        marlin_norm_text(exps[e], exp, sizeof(exp));
        if (!exp[0]) continue;
        int dup = 0;
        for (int k = 0; k < g_marlin_aliases[idx].expansion_count; k++) {
            if (strcmp(g_marlin_aliases[idx].expansions[k], exp) == 0) { dup = 1; break; }
        }
        if (dup || strcmp(exp, trig) == 0) continue;
        copy_str(g_marlin_aliases[idx].expansions[g_marlin_aliases[idx].expansion_count++],
                 sizeof(g_marlin_aliases[idx].expansions[0]), exp);
    }
}

static void marlin_load_builtin_aliases_locked(void) {
    static const MarlinBuiltinAlias builtins[] = {
        { "scifi", { "sci fi", "science fiction", NULL, NULL }, 2 },
        { "sci-fi", { "science fiction", "scifi", NULL, NULL }, 2 },
        { "sci fi", { "science fiction", "scifi", NULL, NULL }, 2 },
        { "lotr", { "lord of the rings", NULL, NULL, NULL }, 1 },
        { "got", { "game of thrones", NULL, NULL, NULL }, 1 },
        { "sw", { "star wars", NULL, NULL, NULL }, 1 },
        { "st", { "star trek", NULL, NULL, NULL }, 1 },
        { "romcom", { "romantic comedy", NULL, NULL, NULL }, 1 },
        { "spiderman", { "spider man", NULL, NULL, NULL }, 1 },
        { "spider-man", { "spider man", NULL, NULL, NULL }, 1 },
        { "postapocalyptic", { "post apocalyptic", NULL, NULL, NULL }, 1 },
        { "dystopia", { "dystopian", NULL, NULL, NULL }, 1 },
        { "potter", { "harry potter", NULL, NULL, NULL }, 1 },
        { "mcu", { "marvel", NULL, NULL, NULL }, 1 },
        { "dcu", { "dc universe", NULL, NULL, NULL }, 1 },
    };
    int n = (int)(sizeof(builtins) / sizeof(builtins[0]));
    for (int i = 0; i < n; i++) {
        marlin_set_alias_locked(builtins[i].trigger, builtins[i].exps, builtins[i].count);
    }
}

static void marlin_trim_inplace(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && marlin_is_space_char(s[n - 1])) s[--n] = 0;
    size_t a = 0;
    while (s[a] && marlin_is_space_char(s[a])) a++;
    if (a > 0) memmove(s, s + a, n - a + 1);
}

static void load_marlin_config_locked(void) {
    if (!g_data_dir[0]) return;
    char path[1200];
    snprintf(path, sizeof(path), "%s\\serve-marlin-search-token.txt", g_data_dir);
    char *txt = NULL;
    g_marlin_search_token[0] = 0;
    if (read_file_utf8(path, &txt, NULL) && txt) {
        marlin_trim_inplace(txt);
        copy_str(g_marlin_search_token, sizeof(g_marlin_search_token), txt);
        free(txt);
        txt = NULL;
    }

    g_marlin_alias_count = 0;
    marlin_load_builtin_aliases_locked();

    snprintf(path, sizeof(path), "%s\\search-aliases.tsv", g_data_dir);
    if (read_file_utf8(path, &txt, NULL) && txt) {
        char *save = NULL;
        for (char *line = strtok_s(txt, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            while (*line && marlin_is_space_char(*line)) line++;
            if (!line[0] || line[0] == '#') continue;
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = 0;
            char trigger[160];
            marlin_trim_inplace(line);
            copy_str(trigger, sizeof(trigger), line);
            if (!trigger[0]) continue;
            const char *exps[MARLIN_MAX_ALIAS_EXPS];
            int en = 0;
            char *ep = tab + 1;
            while (ep && *ep && en < MARLIN_MAX_ALIAS_EXPS) {
                char *bar = strchr(ep, '|');
                if (bar) *bar = 0;
                char *one = ep;
                marlin_trim_inplace(one);
                if (one[0]) exps[en++] = one;
                if (!bar) break;
                ep = bar + 1;
            }
            if (en > 0) marlin_set_alias_locked(trigger, exps, en);
        }
        free(txt);
        txt = NULL;
    }
}

static int marlin_replace_phrase(const char *hay, const char *needle, const char *repl,
                                 char *out, size_t cap) {
    if (!hay || !needle || !needle[0] || !repl || !cap) return 0;
    size_t hn = strlen(hay), nl = strlen(needle), rl = strlen(repl);
    if (nl > hn) return 0;
    char raw[1024];
    size_t o = 0;
    int changed = 0;
    size_t i = 0;
    while (i + nl <= hn) {
        int boundary = (i == 0 || hay[i - 1] == ' ') && (i + nl == hn || hay[i + nl] == ' ');
        if (boundary && memcmp(hay + i, needle, nl) == 0) {
            if (o + rl + 1 >= sizeof(raw)) return 0;
            memcpy(raw + o, repl, rl);
            o += rl;
            changed = 1;
            i += nl;
        } else {
            if (o + 2 >= sizeof(raw)) return 0;
            raw[o++] = hay[i++];
        }
    }
    while (i < hn) {
        if (o + 2 >= sizeof(raw)) return 0;
        raw[o++] = hay[i++];
    }
    raw[o] = 0;
    if (!changed) return 0;
    char norm[1024];
    marlin_norm_text(raw, norm, sizeof(norm));
    copy_str(out, cap, norm);
    return 1;
}

static void marlin_tokenize_into(MarlinQuery *q, const char *norm_text) {
    memset(q, 0, sizeof(*q));
    copy_str(q->norm, sizeof(q->norm), norm_text);
    const char *p = q->norm;
    while (*p && q->nt < MARLIN_MAX_TOKENS) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ' ') p++;
        size_t l = (size_t)(p - st);
        if (l >= sizeof(q->toks[q->nt].tok)) l = sizeof(q->toks[q->nt].tok) - 1;
        memcpy(q->toks[q->nt].tok, st, l);
        q->toks[q->nt].tok[l] = 0;
        q->nt++;
    }
}

static int marlin_build_queries_locked(const char *base_norm, MarlinQuery *queries, int max) {
    int qn = 0;
    if (base_norm && base_norm[0]) marlin_tokenize_into(&queries[qn++], base_norm);
    for (int ai = 0; ai < g_marlin_alias_count; ai++) {
        MarlinAlias *a = &g_marlin_aliases[ai];
        if (!a->trigger[0] || a->expansion_count <= 0) continue;
        int snapshot = qn;
        for (int vi = 0; vi < snapshot && qn < max; vi++) {
            for (int ei = 0; ei < a->expansion_count && qn < max; ei++) {
                char nv[512];
                if (!marlin_replace_phrase(queries[vi].norm, a->trigger, a->expansions[ei], nv, sizeof(nv))) continue;
                if (!nv[0]) continue;
                int dup = 0;
                for (int k = 0; k < qn; k++) {
                    if (strcmp(queries[k].norm, nv) == 0) { dup = 1; break; }
                }
                if (dup) continue;
                marlin_tokenize_into(&queries[qn++], nv);
            }
        }
    }
    return qn;
}

/* ---------------- scoring ---------------- */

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

static void marlin_prepare_item(const Item *it, MarlinFields *f) {
    memset(f, 0, sizeof(*f));
    const char *disp_title = it->meta_title[0] ? it->meta_title : it->name;
    marlin_norm_text(disp_title, f->title, sizeof(f->title));
    marlin_norm_text(it->name, f->alt, sizeof(f->alt));
    marlin_norm_text(it->series_name, f->series, sizeof(f->series));
    marlin_norm_text(it->meta_genres, f->genres, sizeof(f->genres));
    marlin_norm_text(it->meta_studios, f->studios, sizeof(f->studios));
    marlin_people_haystack(it->meta_people, f->people, sizeof(f->people));
    marlin_norm_text(it->meta_overview[0] ? it->meta_overview : it->overview, f->overview, sizeof(f->overview));
    marlin_norm_text(it->meta_tagline, f->tagline, sizeof(f->tagline));
    f->year_num = it->meta_year > 0 ? it->meta_year : it->year;
    if (f->year_num > 0) snprintf(f->year, sizeof(f->year), "%d", f->year_num);
    f->type = it->type;
    f->rating = it->meta_rating;
}

static int marlin_fields_match_filters(const MarlinFields *f, const MarlinFilters *flt) {
    if (!marlin_filters_active(flt)) return 1;
    if (flt->has_year) {
        if (f->year_num <= 0 || f->year_num < flt->year_from || f->year_num > flt->year_to) return 0;
    }
    for (int i = 0; i < flt->genre_count; i++) {
        if (!marlin_contains_phrase(f->genres, flt->genres[i])) return 0;
    }
    for (int i = 0; i < flt->studio_count; i++) {
        if (!marlin_contains_phrase(f->studios, flt->studios[i])) return 0;
    }
    return 1;
}

static int marlin_edit_le(const char *a, const char *b, int max) {
    int la = (int)strlen(a);
    int lb = (int)strlen(b);
    if (la > 128 || lb > 128) return 0;
    if (la > lb + max || lb > la + max) return 0;
    int prev[130], cur[130];
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int v = prev[j] + 1;
            int ins = cur[j - 1] + 1;
            int sub = prev[j - 1] + cost;
            if (ins < v) v = ins;
            if (sub < v) v = sub;
            cur[j] = v;
        }
        for (int j = 0; j <= lb; j++) prev[j] = cur[j];
    }
    return prev[lb] <= max;
}

static int marlin_token_in_hay(const char *hay, const char *tok, int allow_typo) {
    if (!tok || !tok[0]) return 1;
    if (!hay || !hay[0]) return 0;
    if (strstr(hay, tok)) return 1;
    if (!allow_typo) return 0;
    size_t tl = strlen(tok);
    int max = tl >= 8 ? 2 : (tl >= 4 ? 1 : 0);
    if (max <= 0) return 0;
    const char *p = hay;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != ' ') p++;
        size_t wl = (size_t)(p - st);
        if (wl > 128) continue;
        if (wl + (size_t)max < tl || tl + (size_t)max < wl) continue;
        char w[132];
        memcpy(w, st, wl);
        w[wl] = 0;
        if (marlin_edit_le(w, tok, max)) return 1;
    }
    return 0;
}

static int marlin_score_fields(const MarlinFields *f, const MarlinQuery *q) {
    if (!q || q->nt <= 0) return 0;
    int score = 10;
    for (int i = 0; i < q->nt; i++) {
        const char *t = q->toks[i].tok;
        int hit = 0;
        if (marlin_token_in_hay(f->title, t, 1)) {
            hit = 1;
            score += 110;
            if (starts_withi(f->title, t)) score += 45;
        }
        if (f->alt[0] && strcmp(f->alt, f->title) != 0 && marlin_token_in_hay(f->alt, t, 1)) {
            hit = 1;
            score += 55;
        }
        if (f->series[0] && marlin_token_in_hay(f->series, t, 1)) { hit = 1; score += 45; }
        if (f->people[0] && marlin_token_in_hay(f->people, t, 1)) { hit = 1; score += 55; }
        if (f->genres[0] && marlin_token_in_hay(f->genres, t, 1)) { hit = 1; score += 28; }
        if (f->studios[0] && marlin_token_in_hay(f->studios, t, 1)) { hit = 1; score += 35; }
        if (f->overview[0] && marlin_token_in_hay(f->overview, t, 0)) { hit = 1; score += 10; }
        if (f->tagline[0] && marlin_token_in_hay(f->tagline, t, 1)) { hit = 1; score += 15; }
        if (f->year[0] && strstr(f->year, t)) { hit = 1; score += 35; }
        if (!hit) return 0;
    }
    const char *qnorm = q->norm;
    if (qnorm[0]) {
        if (strcmp(f->title, qnorm) == 0) score += 900;
        else if (starts_withi(f->title, qnorm)) score += 380;
        else if (strstr(f->title, qnorm)) score += 240;
        if (f->series[0]) {
            if (strcmp(f->series, qnorm) == 0) score += 260;
            else if (strstr(f->series, qnorm)) score += 120;
        }
        if (f->people[0] && strstr(f->people, qnorm)) score += 160;
        if (f->genres[0] && strstr(f->genres, qnorm)) score += 60;
        if (f->studios[0] && strstr(f->studios, qnorm)) score += 70;
        if (f->overview[0] && strstr(f->overview, qnorm)) score += 15;
        if (f->tagline[0] && strstr(f->tagline, qnorm)) score += 20;
        if (f->year[0] && strcmp(f->year, qnorm) == 0) score += 80;
    }
    if (f->type == 3) score += 5;
    if (f->rating > 0.0) score += (int)(f->rating * 2.0);
    return score;
}

static int marlin_score_boxset(const Collection *c, const MarlinQuery *queries, int qn) {
    char nnorm[512], onorm[1024];
    marlin_norm_text(c->name, nnorm, sizeof(nnorm));
    marlin_norm_text(c->overview, onorm, sizeof(onorm));
    int best = 0;
    for (int qi = 0; qi < qn; qi++) {
        const MarlinQuery *q = &queries[qi];
        if (q->nt <= 0) continue;
        int ok = 1;
        for (int i = 0; i < q->nt; i++) {
            const char *t = q->toks[i].tok;
            if (!marlin_token_in_hay(nnorm, t, 1) && !marlin_token_in_hay(onorm, t, 0)) { ok = 0; break; }
        }
        if (!ok) continue;
        int score = 10;
        for (int i = 0; i < q->nt; i++) {
            const char *t = q->toks[i].tok;
            if (marlin_token_in_hay(nnorm, t, 1)) {
                score += 110;
                if (starts_withi(nnorm, t)) score += 45;
            }
            if (onorm[0] && strstr(onorm, t)) score += 12;
        }
        if (q->norm[0]) {
            if (strcmp(nnorm, q->norm) == 0) score += 900;
            else if (starts_withi(nnorm, q->norm)) score += 380;
            else if (strstr(nnorm, q->norm)) score += 240;
            if (onorm[0] && strstr(onorm, q->norm)) score += 60;
        }
        if (score > best) best = score;
    }
    return best;
}

static int marlin_score_person(const char *name, const char *role, const char *ptype,
                               const MarlinQuery *queries, int qn) {
    char nnorm[256], rnorm[256], tnorm[64];
    marlin_norm_text(name, nnorm, sizeof(nnorm));
    marlin_norm_text(role, rnorm, sizeof(rnorm));
    marlin_norm_text(ptype, tnorm, sizeof(tnorm));
    int best = 0;
    for (int qi = 0; qi < qn; qi++) {
        const MarlinQuery *q = &queries[qi];
        if (q->nt <= 0) continue;
        int ok = 1;
        for (int i = 0; i < q->nt; i++) {
            const char *t = q->toks[i].tok;
            if (!marlin_token_in_hay(nnorm, t, 1) && !marlin_token_in_hay(rnorm, t, 1) &&
                !strstr(tnorm, t)) { ok = 0; break; }
        }
        if (!ok) continue;
        int score = 10;
        for (int i = 0; i < q->nt; i++) {
            const char *t = q->toks[i].tok;
            if (marlin_token_in_hay(nnorm, t, 1)) {
                score += 120;
                if (starts_withi(nnorm, t)) score += 40;
            }
            if (rnorm[0] && marlin_token_in_hay(rnorm, t, 1)) score += 25;
            if (tnorm[0] && strstr(tnorm, t)) score += 5;
        }
        if (q->norm[0]) {
            if (strcmp(nnorm, q->norm) == 0) score += 900;
            else if (starts_withi(nnorm, q->norm)) score += 400;
            else if (strstr(nnorm, q->norm)) score += 240;
            if (rnorm[0] && strstr(rnorm, q->norm)) score += 40;
        }
        if (streqi(ptype, "Actor") || streqi(ptype, "Director") || streqi(ptype, "Writer")) score += 20;
        if (score > best) best = score;
    }
    return best;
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

/* ---------------- auth / history helpers ---------------- */

static int marlin_require_search_token(Req *r) {
    char token[160];
    EnterCriticalSection(&g_lock);
    copy_str(token, sizeof(token), g_marlin_search_token);
    LeaveCriticalSection(&g_lock);
    if (!token[0]) return 1;
    char got[256];
    if (!req_header(r, "X-Marlin-Search-Token", got, sizeof(got)) || strcmp(got, token) != 0) {
        respond_json_err(r->sock, 403, "Forbidden: Invalid search token");
        return 0;
    }
    return 1;
}

static int marlin_require_admin_token(Req *r) {
    char token[160];
    EnterCriticalSection(&g_lock);
    copy_str(token, sizeof(token), g_marlin_search_token);
    LeaveCriticalSection(&g_lock);
    if (!token[0]) {
        respond_json_err(r->sock, 403, "Forbidden: Invalid token");
        return 0;
    }
    char got[512];
    int ok = 0;
    if (req_header(r, "Authorization", got, sizeof(got)) && strcmp(got, token) == 0) ok = 1;
    if (!ok && req_header(r, "X-Marlin-Search-Token", got, sizeof(got)) && strcmp(got, token) == 0) ok = 1;
    if (!ok) {
        respond_json_err(r->sock, 403, "Forbidden: Invalid token");
        return 0;
    }
    return 1;
}

static void marlin_log_search(const char *query, int result_count) {
    if (!query || !query[0] || !g_search_history_path[0]) return;
    char clean[512];
    size_t o = 0;
    for (const char *p = query; *p && o + 1 < sizeof(clean); p++) {
        char c = *p;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        clean[o++] = c;
    }
    clean[o] = 0;
    marlin_trim_inplace(clean);
    if (!clean[0]) return;
    char norm[512];
    marlin_norm_text(clean, norm, sizeof(norm));
    if (!norm[0]) return;
    int64_t now = (int64_t)time(NULL);
    int do_log = 0;
    EnterCriticalSection(&g_lock);
    if (g_marlin_last_log_ts > 0 && strcmp(g_marlin_last_source, "marlin") == 0 &&
        strcmp(g_marlin_last_query, norm) == 0 && now - g_marlin_last_log_ts < 2) {
        do_log = 0;
    } else {
        copy_str(g_marlin_last_query, sizeof(g_marlin_last_query), norm);
        copy_str(g_marlin_last_source, sizeof(g_marlin_last_source), "marlin");
        g_marlin_last_log_ts = now;
        do_log = 1;
    }
    LeaveCriticalSection(&g_lock);
    if (!do_log) return;
    char line[1200];
    snprintf(line, sizeof(line), "%lld\tmarlin\t%s\t%d\n", (long long)now, clean, result_count);
    torlink_search_history_append((const uint8_t *)line, strlen(line));
}

/* ---------------- endpoints ---------------- */

static void handle_marlin_up(Req *r) {
    int head = streqi(r->method, "HEAD");
    if (!streqi(r->method, "GET") && !head) {
        respond_json_err(r->sock, 405, "Method not allowed");
        return;
    }
    send_response_raw(r->sock, 200, "text/plain; charset=utf-8", NULL, "OK", 2, head, 0);
}

static void handle_marlin_admin_create(Req *r) {
    if (!streqi(r->method, "POST")) { respond_json_err(r->sock, 405, "Method not allowed"); return; }
    if (!marlin_require_admin_token(r)) return;
    EnterCriticalSection(&g_lock);
    scan_library_locked(g_cfg.media_dir);
    load_metadata_locked();
    apply_metadata_locked();
    load_collections_locked();
    load_marlin_config_locked();
    LeaveCriticalSection(&g_lock);
    const char *body = "{\"status\":\"success\",\"message\":\"Torlink library index refreshed.\"}";
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, body, strlen(body), 0, 0);
}

static void handle_marlin_admin_clear(Req *r) {
    if (!streqi(r->method, "POST")) { respond_json_err(r->sock, 405, "Method not allowed"); return; }
    if (!marlin_require_admin_token(r)) return;
    const char *body = "{\"status\":\"success\",\"message\":\"Torlink's index is generated live from the library; nothing separate to clear.\"}";
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, body, strlen(body), 0, 0);
}

static void handle_marlin_admin_delete(Req *r) {
    if (!streqi(r->method, "DELETE")) { respond_json_err(r->sock, 405, "Method not allowed"); return; }
    if (!marlin_require_admin_token(r)) return;
    const char *body = "{\"status\":\"success\",\"message\":\"Torlink's index is generated live from the library and was not deleted.\"}";
    send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL, body, strlen(body), 0, 0);
}

static void handle_marlin_search(Req *r) {
    int head = streqi(r->method, "HEAD");
    if (!streqi(r->method, "GET") && !head) {
        respond_json_err(r->sock, 405, "Method not allowed");
        return;
    }
    if (!marlin_require_search_token(r)) return;

    char qbuf[512] = "";
    if (!req_query(r, "q", qbuf, sizeof(qbuf))) qbuf[0] = 0;
    char qtrim[512];
    marlin_trim_range(qbuf, strlen(qbuf), qtrim, sizeof(qtrim));
    if (!qtrim[0]) {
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

    MarlinFilters filters;
    memset(&filters, 0, sizeof(filters));
    char text_only[512];
    marlin_parse_query(qtrim, text_only, sizeof(text_only), &filters);
    marlin_parse_url_filters(r, &filters);
    int has_filters = marlin_filters_active(&filters);

    char base_norm[512];
    marlin_norm_text(text_only, base_norm, sizeof(base_norm));
    if (!base_norm[0] && !has_filters) {
        const char *empty = "{\"ids\":[]}";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          empty, strlen(empty), head, 0);
        return;
    }

    MarlinQuery *queries = (MarlinQuery *)calloc(MARLIN_MAX_QUERY_VARIANTS, sizeof(MarlinQuery));
    if (!queries) {
        respond_json_err(r->sock, 500, "out of memory");
        return;
    }

    MarlinHit *hits = NULL;
    int hn = 0, hcap = 0;
    int *person_map = NULL;
    int unique_people = 0;
    if ((mask & MARLIN_TYPE_PERSON) && !has_filters) {
        person_map = (int *)calloc(MARLIN_PERSON_MAP_CAP, sizeof(int));
    }

    EnterCriticalSection(&g_lock);
    int qn = marlin_build_queries_locked(base_norm, queries, MARLIN_MAX_QUERY_VARIANTS);
    if (qn == 0 && !has_filters) {
        LeaveCriticalSection(&g_lock);
        free(queries);
        if (person_map) free(person_map);
        const char *empty = "{\"ids\":[]}";
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          empty, strlen(empty), head, 0);
        return;
    }
    if (mask & (MARLIN_TYPE_MOVIE | MARLIN_TYPE_SERIES | MARLIN_TYPE_EPISODE | MARLIN_TYPE_SEASON)) {
        for (int i = 0; i < g_item_count; i++) {
            const Item *it = &g_items[i];
            int bit = marlin_item_type_bit(it->type);
            if (!bit || !(mask & bit)) continue;
            MarlinFields fields;
            marlin_prepare_item(it, &fields);
            if (has_filters && !marlin_fields_match_filters(&fields, &filters)) continue;
            int best = 0;
            if (qn == 0) {
                if (has_filters) best = 10;
            } else {
                for (int qi = 0; qi < qn; qi++) {
                    int sc = marlin_score_fields(&fields, &queries[qi]);
                    if (sc > best) best = sc;
                }
            }
            if (best <= 0) continue;
            const char *disp_name = it->meta_title[0] ? it->meta_title : it->name;
            marlin_add_hit(&hits, &hn, &hcap, it->id, disp_name, best);
        }
    }
    if ((mask & MARLIN_TYPE_BOXSET) && !has_filters && qn > 0) {
        for (int i = 0; i < g_collection_count; i++) {
            const Collection *c = &g_collections[i];
            int score = marlin_score_boxset(c, queries, qn);
            if (score > 0) marlin_add_hit(&hits, &hn, &hcap, c->id, c->name, score);
        }
    }
    if ((mask & MARLIN_TYPE_PERSON) && person_map && !has_filters && qn > 0) {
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
                    int score = marlin_score_person(f[1], f[2], f[3], queries, qn);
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
    free(queries);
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
    marlin_log_search(qtrim, take);
    if (head) {
        send_response_raw(r->sock, 200, "application/json; charset=utf-8", NULL,
                          b.p ? b.p : "{\"ids\":[]}", b.p ? b.n : 10, 1, 0);
    } else {
        respond_json(r->sock, 200, &b);
    }
    sb_free(&b);
}
