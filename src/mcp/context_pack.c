/*
 * context_pack.c — Certificate-guided, budgeted context packs (see context_pack.h).
 */
#include "mcp/context_pack.h"

#include <sqlite3.h>
#include <yyjson/yyjson.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* ── Tunables (v1, rule-based; see research/ for calibration) ───────── */

enum {
    CP_MAX_TERMS = 16,
    CP_MAX_IDENTS = 8,
    CP_TERM_LEN = 48,
    CP_MAX_CANDS = 800,
    CP_SEED_LIMIT = 300,
    CP_EXPAND_SEEDS = 25,
    CP_HOP_LIMIT = 40,
    CP_INDUCED_LIMIT = 200,
    CP_COST_WINDOW = 160,
    CP_MAX_FILE_BYTES = 4 * 1024 * 1024,
    CP_TEXT_SCAN_BYTES = 64 * 1024 * 1024, /* cap on source text scanned per call */
    CP_TEXT_CANDS = 300,
    CP_DEFAULT_BUDGET = 1500, /* small by default; ask for more when the verdict says so */
    CP_MIN_BUDGET = 256,
    CP_MAX_BUDGET = 32000,
    CP_DEFAULT_ITEMS = 40,
    CP_MAX_ITEMS = 120,
    CP_DEFAULT_BODY_LINES = 80,
    CP_MAX_ESCALATE = 8,
    CP_MAX_RISKS = 24,
    CP_PPR_ITERS = 30,
    CP_SIG_CHARS = 180,
    CP_TEXT_MAX_RISKS = 6,
    CP_FIT_MAX_ROUNDS = 64,
};

static const double CP_PPR_ALPHA = 0.25;
static const double CP_REL_SEED_W = 0.55;
static const double CP_REL_PPR_W = 0.45;
static const double CP_SIG_VALUE = 0.2;
static const double CP_FILE_DIVERSITY = 0.35;
static const double CP_STOP_FRAC = 0.01; /* default min_gain */
static const double CP_TRUNC_FRAC = 0.5;
/* Budgeted greedy by gain/cost alone over-selects tiny items; tempering the
 * cost (gain / cost^beta) is the usual remedy for budgeted coverage. */
static const double CP_COST_BETA = 0.5;
static const double CP_BODY_FLOOR = 0.08; /* min rel/max_rel for a body */
static const double CP_SIG_FLOOR = 0.05;  /* min rel/max_rel for a signature */

static double label_prior(const char *label) {
    if (strcmp(label, "Function") == 0 || strcmp(label, "Method") == 0 ||
        strcmp(label, "Route") == 0) {
        return 1.0;
    }
    if (strcmp(label, "Class") == 0 || strcmp(label, "Interface") == 0 ||
        strcmp(label, "Type") == 0 || strcmp(label, "Struct") == 0 ||
        strcmp(label, "Trait") == 0 || strcmp(label, "Enum") == 0) {
        return 0.85;
    }
    if (strcmp(label, "Macro") == 0) {
        return 0.6;
    }
    if (strcmp(label, "Section") == 0 || strcmp(label, "Document") == 0 ||
        strcmp(label, "Page") == 0) {
        return 0.4; /* documentation: useful context, rarely the edit site */
    }
    return 0.75;
}

/* ── Small helpers ─────────────────────────────────────────────────── */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} cp_sb_t;

static void sb_reserve(cp_sb_t *sb, size_t extra) {
    if (sb->oom || sb->len + extra + 1 <= sb->cap) {
        return;
    }
    size_t ncap = sb->cap ? sb->cap : 1024;
    while (ncap < sb->len + extra + 1) {
        ncap *= 2;
    }
    char *n = realloc(sb->buf, ncap);
    if (!n) {
        sb->oom = true;
        return;
    }
    sb->buf = n;
    sb->cap = ncap;
}

static void sb_putn(cp_sb_t *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    if (sb->oom) {
        return;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_puts(cp_sb_t *sb, const char *s) {
    sb_putn(sb, s, strlen(s));
}

static void sb_printf(cp_sb_t *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_printf(cp_sb_t *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        sb_putn(sb, tmp, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    if (!big) {
        sb->oom = true;
        return;
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_putn(sb, big, (size_t)n);
    free(big);
}

static char *cp_strdup(const char *s) {
    if (!s) {
        s = "";
    }
    size_t n = strlen(s);
    char *d = malloc(n + 1);
    if (d) {
        memcpy(d, s, n + 1);
    }
    return d;
}

static uint64_t fnv1a(const void *data, size_t n, uint64_t h) {
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static const uint64_t FNV_OFFSET = 1469598103934665603ULL;

int cbm_cpack_estimate_tokens(size_t bytes) {
    /* Selection plans with the typical ratio (median bytes/3.98 on the
     * calibration packs); the final fit enforces the upper bound
     * (cbm_cpack_upper_tokens) by dropping the weakest items. */
    return (int)((bytes * 4 + 14) / 15);
}

/* ── Session memory (session delta context) ─────────────────────────── */

struct cbm_cpack_session {
    uint64_t *keys; /* 0 = empty */
    uint8_t *levels;
    size_t cap;
    size_t count;
};

cbm_cpack_session_t *cbm_cpack_session_new(void) {
    return calloc(1, sizeof(cbm_cpack_session_t));
}

void cbm_cpack_session_free(cbm_cpack_session_t *s) {
    if (!s) {
        return;
    }
    free(s->keys);
    free(s->levels);
    free(s);
}

void cbm_cpack_session_reset(cbm_cpack_session_t *s) {
    if (!s) {
        return;
    }
    if (s->keys) {
        memset(s->keys, 0, s->cap * sizeof(uint64_t));
        memset(s->levels, 0, s->cap);
    }
    s->count = 0;
}

size_t cbm_cpack_session_size(const cbm_cpack_session_t *s) {
    return s ? s->count : 0;
}

static size_t session_slot(const cbm_cpack_session_t *s, uint64_t key) {
    size_t mask = s->cap - 1;
    size_t i = (size_t)(key * 11400714819323198485ULL) & mask;
    while (s->keys[i] != 0 && s->keys[i] != key) {
        i = (i + 1) & mask;
    }
    return i;
}

static int session_get(const cbm_cpack_session_t *s, uint64_t key) {
    if (!s || !s->cap) {
        return 0;
    }
    size_t i = session_slot(s, key);
    return s->keys[i] == key ? s->levels[i] : 0;
}

static bool session_grow(cbm_cpack_session_t *s) {
    size_t ncap = s->cap ? s->cap * 2 : 256;
    uint64_t *nk = calloc(ncap, sizeof(uint64_t));
    uint8_t *nl = calloc(ncap, 1);
    if (!nk || !nl) {
        free(nk);
        free(nl);
        return false;
    }
    cbm_cpack_session_t tmp = {nk, nl, ncap, 0};
    for (size_t i = 0; i < s->cap; i++) {
        if (s->keys[i]) {
            size_t j = session_slot(&tmp, s->keys[i]);
            nk[j] = s->keys[i];
            nl[j] = s->levels[i];
            tmp.count++;
        }
    }
    free(s->keys);
    free(s->levels);
    *s = tmp;
    return true;
}

static void session_put(cbm_cpack_session_t *s, uint64_t key, int level) {
    if (!s || key == 0) {
        return;
    }
    if ((s->count + 1) * 2 > s->cap && !session_grow(s)) {
        return;
    }
    size_t i = session_slot(s, key);
    if (s->keys[i] == 0) {
        s->keys[i] = key;
        s->count++;
    }
    if (level > s->levels[i]) {
        s->levels[i] = (uint8_t)level;
    }
}

/* ── Tokenizing the task ────────────────────────────────────────────── */

static const char *const CP_STOPWORDS[] = {
    "the",   "and",   "for",   "with",  "that",  "this",  "from",  "into",  "what",  "where",
    "when",  "which", "who",   "whom",  "why",   "how",   "does",  "did",   "are",   "was",
    "were",  "has",   "have",  "had",   "can",   "could", "should", "would", "will", "shall",
    "not",   "all",   "any",   "each",  "its",   "our",   "your",  "their", "there", "here",
    "about", "after", "before", "over", "under", "than",  "then",  "them",  "they",  "use",
    "used",  "uses",  "using", "code",  "file",  "files", "function", "functions", "method",
    "methods", "find", "show", "tell",  "explain", "make", "get",  "set",   "via",   "also",
    "only",  "some",  "such",  "more",  "most",  "other", "same",  "both",  "between", "please",
    "change", "fix",  "bug",   "issue", "add",   "new",   "need",  "want",  "like",  "work",
    "works", "called", "call", "calls", "where's", "implemented", "implement", "handle",
    "handles", "happens", "happen", "part", "logic", "responsible",
};

static bool is_stopword(const char *w) {
    for (size_t i = 0; i < sizeof(CP_STOPWORDS) / sizeof(CP_STOPWORDS[0]); i++) {
        if (strcmp(w, CP_STOPWORDS[i]) == 0) {
            return true;
        }
    }
    return false;
}

static int add_term(char terms[][CP_TERM_LEN], int n, int max, const char *s, size_t len) {
    if (n >= max || len < 3 || len >= CP_TERM_LEN) {
        return n;
    }
    char w[CP_TERM_LEN];
    for (size_t i = 0; i < len; i++) {
        w[i] = (char)tolower((unsigned char)s[i]);
    }
    w[len] = '\0';
    bool all_digits = true;
    for (size_t i = 0; i < len; i++) {
        if (!isdigit((unsigned char)w[i])) {
            all_digits = false;
        }
    }
    if (all_digits || is_stopword(w)) {
        return n;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(terms[i], w) == 0) {
            return n;
        }
    }
    memcpy(terms[n], w, len + 1);
    return n + 1;
}

/* Split one identifier-like word on '_' and camelCase boundaries. */
static int split_word(char terms[][CP_TERM_LEN], int n, int max, const char *w, size_t len) {
    size_t start = 0;
    for (size_t i = 1; i <= len; i++) {
        bool cut = false;
        if (i == len || w[i] == '_' || w[i] == '-') {
            cut = true;
        } else {
            unsigned char p = (unsigned char)w[i - 1];
            unsigned char c = (unsigned char)w[i];
            unsigned char nx = i + 1 < len ? (unsigned char)w[i + 1] : 0;
            if (islower(p) && isupper(c)) {
                cut = true;
            } else if (isupper(p) && isupper(c) && nx && islower(nx)) {
                cut = true;
            } else if (isalpha(p) && isdigit(c)) {
                cut = true;
            }
        }
        if (cut) {
            if (i > start) {
                size_t s0 = start;
                while (s0 < i && (w[s0] == '_' || w[s0] == '-')) {
                    s0++;
                }
                if (i > s0) {
                    n = add_term(terms, n, max, w + s0, i - s0);
                }
            }
            start = i;
        }
    }
    return n;
}

static bool is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/* Identifiers that look like code symbols (snake_case, camelCase, dotted tail). */
static int extract_idents(const char *task, char idents[][CP_TERM_LEN], int max) {
    int n = 0;
    for (const char *p = task; *p && n < max;) {
        if (!is_ident_char(*p)) {
            p++;
            continue;
        }
        const char *s = p;
        while (*p && is_ident_char(*p)) {
            p++;
        }
        size_t len = (size_t)(p - s);
        bool has_us = false, has_lower = false, has_upper_inner = false;
        for (size_t i = 0; i < len; i++) {
            if (s[i] == '_') {
                has_us = true;
            } else if (islower((unsigned char)s[i])) {
                has_lower = true;
            } else if (i > 0 && isupper((unsigned char)s[i])) {
                has_upper_inner = true;
            }
        }
        if (len >= 4 && len < CP_TERM_LEN && (has_us || (has_lower && has_upper_inner))) {
            for (size_t i = 0; i < len; i++) {
                idents[n][i] = (char)tolower((unsigned char)s[i]);
            }
            idents[n][len] = '\0';
            n++;
        }
    }
    return n;
}

int cbm_cpack_tokenize(const char *task, char terms[][CP_TERM_LEN], int max_terms) {
    int n = 0;
    if (!task) {
        return 0;
    }
    for (const char *p = task; *p && n < max_terms;) {
        if (!isalnum((unsigned char)*p) && *p != '_') {
            p++;
            continue;
        }
        const char *s = p;
        while (*p && (isalnum((unsigned char)*p) || *p == '_')) {
            p++;
        }
        n = split_word(terms, n, max_terms, s, (size_t)(p - s));
    }
    return n;
}

/* ── Candidates, files and the subgraph ─────────────────────────────── */

typedef struct {
    int64_t id;
    char *label;
    char *name;
    char *qn;
    char *file;
    int sl;
    int el;
    double seed;
    double ppr;
    double rel;
    int file_idx;  /* into the file cache, -1 when unreadable */
    int sig_cost;  /* tokens */
    int body_cost; /* tokens */
    uint64_t content_hash;
    int seen_level; /* what the session already holds */
    int level;      /* chosen: 0 none, 1 signature, 2 body */
    bool costed;
    bool body_truncated;
} cp_cand_t;

typedef struct {
    char *path;
    char *data;
    size_t len;
    int *line_off; /* start offset of line i (0-based), line_count + 1 entries */
    int line_count;
    bool loaded;
    bool readable;
    int selected; /* items chosen from this file */
    bool header_paid;
} cp_file_t;

typedef struct {
    int a;
    int b;
    double w;
} cp_edge_t;

typedef struct {
    sqlite3 *db;
    const char *project;
    const char *root;
    char terms[CP_MAX_TERMS][CP_TERM_LEN];
    int term_count;
    double idf[CP_MAX_TERMS]; /* rarity of each term among symbol names */
    double idf_sum;
    char idents[CP_MAX_IDENTS][CP_TERM_LEN];
    int ident_count;

    cp_cand_t *cands;
    int ncands;
    int64_t *idx_keys; /* open addressing: node id -> cand index */
    int *idx_vals;
    int idx_cap;

    cp_edge_t *edges;
    int nedges;
    int edge_cap;

    cp_file_t *files;
    int nfiles;
    int file_cap;

    bool no_ppr;        /* ablation: rank by seeds only */
    bool no_text;       /* ablation: no source-text seeding channel */
    bool text_truncated; /* the text scan hit CP_TEXT_SCAN_BYTES */
    double *text_score; /* per candidate, IDF-weighted task-term coverage of its body */
    bool no_signatures; /* ablation: bodies only (no render levels) */
    sqlite3_stmt *node_stmt;
    sqlite3_stmt *out_stmt;
    sqlite3_stmt *in_stmt;
} cp_ctx_t;

static const char *const CP_SKIP_LABELS[] = {
    "File",  "Folder", "Project", "Variable", "Field",     "Branch",
    "EnvVar", "Process", "Package", "Import", "Parameter", "Module",
};

static bool label_skipped(const char *label) {
    for (size_t i = 0; i < sizeof(CP_SKIP_LABELS) / sizeof(CP_SKIP_LABELS[0]); i++) {
        if (strcmp(label, CP_SKIP_LABELS[i]) == 0) {
            return true;
        }
    }
    return false;
}

static double edge_weight(const char *type) {
    static const struct {
        const char *t;
        double w;
    } W[] = {
        {"CALLS", 1.0},       {"CALL_REFERENCE", 0.8}, {"HTTP_CALLS", 0.8}, {"ASYNC_CALLS", 0.8},
        {"INHERITS", 0.7},    {"IMPLEMENTS", 0.7},     {"OVERRIDE", 0.6},   {"DATA_FLOWS", 0.6},
        {"USAGE", 0.4},
    };
    for (size_t i = 0; i < sizeof(W) / sizeof(W[0]); i++) {
        if (strcmp(type, W[i].t) == 0) {
            return W[i].w;
        }
    }
    return 0.0;
}

#define CP_EDGE_TYPES                                                                              \
    "('CALLS','CALL_REFERENCE','HTTP_CALLS','ASYNC_CALLS','INHERITS','IMPLEMENTS','OVERRIDE',"     \
    "'DATA_FLOWS','USAGE')"

static bool idx_grow(cp_ctx_t *c) {
    int ncap = c->idx_cap ? c->idx_cap * 2 : 2048;
    int64_t *nk = malloc(sizeof(int64_t) * (size_t)ncap);
    int *nv = malloc(sizeof(int) * (size_t)ncap);
    if (!nk || !nv) {
        free(nk);
        free(nv);
        return false;
    }
    for (int i = 0; i < ncap; i++) {
        nk[i] = -1;
    }
    for (int i = 0; i < c->idx_cap; i++) {
        if (c->idx_keys[i] >= 0) {
            int j = (int)((uint64_t)c->idx_keys[i] * 2654435761ULL % (uint64_t)ncap);
            while (nk[j] >= 0) {
                j = (j + 1) % ncap;
            }
            nk[j] = c->idx_keys[i];
            nv[j] = c->idx_vals[i];
        }
    }
    free(c->idx_keys);
    free(c->idx_vals);
    c->idx_keys = nk;
    c->idx_vals = nv;
    c->idx_cap = ncap;
    return true;
}

static int idx_find(const cp_ctx_t *c, int64_t id) {
    if (!c->idx_cap) {
        return -1;
    }
    int j = (int)((uint64_t)id * 2654435761ULL % (uint64_t)c->idx_cap);
    while (c->idx_keys[j] >= 0) {
        if (c->idx_keys[j] == id) {
            return c->idx_vals[j];
        }
        j = (j + 1) % c->idx_cap;
    }
    return -1;
}

static void idx_put(cp_ctx_t *c, int64_t id, int v) {
    if ((c->ncands + 1) * 2 > c->idx_cap && !idx_grow(c)) {
        return;
    }
    int j = (int)((uint64_t)id * 2654435761ULL % (uint64_t)c->idx_cap);
    while (c->idx_keys[j] >= 0 && c->idx_keys[j] != id) {
        j = (j + 1) % c->idx_cap;
    }
    c->idx_keys[j] = id;
    c->idx_vals[j] = v;
}

/* Add (or find) a candidate from the current row of a node query with
 * columns id,label,name,qualified_name,file_path,start_line,end_line. */
static int cand_from_row(cp_ctx_t *c, sqlite3_stmt *st) {
    int64_t id = sqlite3_column_int64(st, 0);
    int existing = idx_find(c, id);
    if (existing >= 0) {
        return existing;
    }
    const char *label = (const char *)sqlite3_column_text(st, 1);
    if (!label || label_skipped(label) || c->ncands >= CP_MAX_CANDS) {
        return -1;
    }
    cp_cand_t *k = &c->cands[c->ncands];
    memset(k, 0, sizeof(*k));
    k->id = id;
    k->label = cp_strdup(label);
    k->name = cp_strdup((const char *)sqlite3_column_text(st, 2));
    k->qn = cp_strdup((const char *)sqlite3_column_text(st, 3));
    k->file = cp_strdup((const char *)sqlite3_column_text(st, 4));
    k->sl = sqlite3_column_int(st, 5);
    k->el = sqlite3_column_int(st, 6);
    k->file_idx = -1;
    if (!k->label || !k->name || !k->qn || !k->file) {
        free(k->label);
        free(k->name);
        free(k->qn);
        free(k->file);
        return -1;
    }
    if (k->el < k->sl) {
        k->el = k->sl;
    }
    idx_put(c, id, c->ncands);
    return c->ncands++;
}

static int cand_by_id(cp_ctx_t *c, int64_t id) {
    int existing = idx_find(c, id);
    if (existing >= 0) {
        return existing;
    }
    sqlite3_reset(c->node_stmt);
    sqlite3_bind_int64(c->node_stmt, 1, id);
    int r = -1;
    if (sqlite3_step(c->node_stmt) == SQLITE_ROW) {
        r = cand_from_row(c, c->node_stmt);
    }
    sqlite3_reset(c->node_stmt);
    return r;
}

static void add_edge(cp_ctx_t *c, int a, int b, double w) {
    if (a < 0 || b < 0 || a == b || w <= 0.0) {
        return;
    }
    if (c->nedges >= c->edge_cap) {
        int ncap = c->edge_cap ? c->edge_cap * 2 : 1024;
        cp_edge_t *n = realloc(c->edges, sizeof(cp_edge_t) * (size_t)ncap);
        if (!n) {
            return;
        }
        c->edges = n;
        c->edge_cap = ncap;
    }
    c->edges[c->nedges++] = (cp_edge_t){a, b, w};
}

/* ── Step 1: seeds ──────────────────────────────────────────────────── */

static int count_term_hits(const cp_ctx_t *c, const char *s) {
    char low[512];
    size_t n = strlen(s);
    if (n >= sizeof(low)) {
        n = sizeof(low) - 1;
    }
    for (size_t i = 0; i < n; i++) {
        low[i] = (char)tolower((unsigned char)s[i]);
    }
    low[n] = '\0';
    int hits = 0;
    for (int i = 0; i < c->term_count; i++) {
        if (strstr(low, c->terms[i])) {
            hits++;
        }
    }
    return hits;
}

/* IDF of each task term over the name column, so common words ("full",
 * "block") count less than distinctive ones ("arena"). */
static void compute_idf(cp_ctx_t *c) {
    double total = 1.0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(c->db, "SELECT COUNT(*) FROM nodes WHERE project=?1", -1, &st, NULL) ==
        SQLITE_OK) {
        sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            total = (double)sqlite3_column_int64(st, 0) + 1.0;
        }
    }
    sqlite3_finalize(st);
    st = NULL;
    const char *sql = "SELECT COUNT(*) FROM (SELECT rowid FROM nodes_fts WHERE nodes_fts MATCH ?1 "
                      "LIMIT 20000)";
    bool ok = sqlite3_prepare_v2(c->db, sql, -1, &st, NULL) == SQLITE_OK;
    c->idf_sum = 0.0;
    for (int i = 0; i < c->term_count; i++) {
        double df = 1.0;
        if (ok) {
            char q[CP_TERM_LEN + 16];
            snprintf(q, sizeof(q), "name:\"%s\"*", c->terms[i]);
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, q, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) {
                df = (double)sqlite3_column_int64(st, 0) + 1.0;
            }
        }
        double idf = log(total / df);
        c->idf[i] = idf < 0.1 ? 0.1 : idf;
        c->idf_sum += c->idf[i];
    }
    sqlite3_finalize(st);
}

static double weighted_term_hits(const cp_ctx_t *c, const char *s) {
    char low[512];
    size_t n = strlen(s);
    if (n >= sizeof(low)) {
        n = sizeof(low) - 1;
    }
    for (size_t i = 0; i < n; i++) {
        low[i] = (char)tolower((unsigned char)s[i]);
    }
    low[n] = '\0';
    double w = 0.0;
    for (int i = 0; i < c->term_count; i++) {
        if (strstr(low, c->terms[i])) {
            w += c->idf[i];
        }
    }
    return c->idf_sum > 0.0 ? w / c->idf_sum : 0.0;
}

typedef struct {
    int idx;
    double key;
} cp_order_t;

static int cmp_order_desc(const void *a, const void *b) {
    const cp_order_t *x = a, *y = b;
    if (x->key < y->key) {
        return 1;
    }
    if (x->key > y->key) {
        return -1;
    }
    return x->idx - y->idx;
}

/* ── Step 1b: source-text seeding ─────────────────────────────────────
 * The node FTS index holds names and docstrings, not code. Scan the source of
 * indexed files for task terms and attribute each hit line to its innermost
 * enclosing symbol, so words that only occur inside bodies still seed. */

typedef struct {
    int64_t id;
    int sl;
    int el;
    uint32_t mask; /* task terms present in this symbol's lines */
} cp_span_t;

static int file_index(cp_ctx_t *c, const char *path);
static void file_load(cp_ctx_t *c, cp_file_t *f);

static void text_seed(cp_ctx_t *c, double **out_ids_scores, int64_t **out_ids, int *out_n) {
    *out_ids_scores = NULL;
    *out_ids = NULL;
    *out_n = 0;
    if (c->term_count == 0 || !c->root) {
        return;
    }
    sqlite3_stmt *fs = NULL, *ns = NULL;
    const char *files_sql =
        "SELECT DISTINCT file_path FROM nodes WHERE project=?1 AND label IN "
        "('Function','Method','Class','Interface','Type','Struct','Enum','Trait','Route')";
    const char *nodes_sql =
        "SELECT id, start_line, end_line FROM nodes WHERE project=?1 AND file_path=?2 AND label IN "
        "('Function','Method','Class','Interface','Type','Struct','Enum','Trait','Route')";
    if (sqlite3_prepare_v2(c->db, files_sql, -1, &fs, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(c->db, nodes_sql, -1, &ns, NULL) != SQLITE_OK) {
        sqlite3_finalize(fs);
        sqlite3_finalize(ns);
        return;
    }
    sqlite3_bind_text(fs, 1, c->project, -1, SQLITE_TRANSIENT);
    size_t scanned = 0;
    int df[CP_MAX_TERMS] = {0};
    int nfiles_total = 0;
    cp_span_t *spans = NULL;
    int nspans = 0, cap = 0;
    size_t tlen[CP_MAX_TERMS];
    for (int t = 0; t < c->term_count; t++) {
        tlen[t] = strlen(c->terms[t]);
    }
    while (sqlite3_step(fs) == SQLITE_ROW) {
        const char *path = (const char *)sqlite3_column_text(fs, 0);
        if (!path || !path[0]) {
            continue;
        }
        nfiles_total++;
        if (scanned >= CP_TEXT_SCAN_BYTES) {
            c->text_truncated = true;
            continue;
        }
        /* Scan without caching unless a term occurs: most files never match. */
        int fi = file_index(c, path);
        if (fi < 0) {
            continue;
        }
        cp_file_t *f = &c->files[fi];
        file_load(c, f);
        if (!f->readable) {
            continue;
        }
        scanned += f->len;
        uint32_t *line_mask = NULL;
        uint32_t file_mask = 0;
        for (int ln = 0; ln < f->line_count; ln++) {
            const char *a = f->data + f->line_off[ln];
            const char *b = f->data + f->line_off[ln + 1];
            uint32_t m = 0;
            for (int t = 0; t < c->term_count; t++) {
                size_t L = tlen[t];
                for (const char *p = a; p + L <= b; p++) {
                    if ((*p | 0x20) == c->terms[t][0] && strncasecmp(p, c->terms[t], L) == 0) {
                        m |= 1u << t;
                        break;
                    }
                }
            }
            if (m) {
                if (!line_mask) {
                    line_mask = calloc((size_t)f->line_count + 1, sizeof(uint32_t));
                    if (!line_mask) {
                        break;
                    }
                }
                line_mask[ln + 1] = m;
                file_mask |= m;
            }
        }
        for (int t = 0; t < c->term_count; t++) {
            if (file_mask & (1u << t)) {
                df[t]++;
            }
        }
        if (!line_mask) {
            /* No hit: drop the file text again to bound memory. */
            free(f->data);
            free(f->line_off);
            f->data = NULL;
            f->line_off = NULL;
            f->readable = false;
            f->loaded = false;
            continue;
        }
        sqlite3_reset(ns);
        sqlite3_bind_text(ns, 1, c->project, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ns, 2, path, -1, SQLITE_TRANSIENT);
        int first = nspans;
        while (sqlite3_step(ns) == SQLITE_ROW) {
            if (nspans >= cap) {
                int ncap = cap ? cap * 2 : 1024;
                cp_span_t *n = realloc(spans, sizeof(cp_span_t) * (size_t)ncap);
                if (!n) {
                    break;
                }
                spans = n;
                cap = ncap;
            }
            cp_span_t *sp = &spans[nspans++];
            sp->id = sqlite3_column_int64(ns, 0);
            sp->sl = sqlite3_column_int(ns, 1);
            sp->el = sqlite3_column_int(ns, 2);
            if (sp->el < sp->sl) {
                sp->el = sp->sl;
            }
            sp->mask = 0;
        }
        /* Innermost enclosing symbol per hit line. */
        for (int ln = 1; ln <= f->line_count; ln++) {
            if (!line_mask[ln]) {
                continue;
            }
            int best = -1;
            for (int k = first; k < nspans; k++) {
                if (spans[k].sl <= ln && spans[k].el >= ln &&
                    (best < 0 || spans[k].el - spans[k].sl < spans[best].el - spans[best].sl)) {
                    best = k;
                }
            }
            if (best >= 0) {
                spans[best].mask |= line_mask[ln];
            }
        }
        free(line_mask);
    }
    sqlite3_finalize(fs);
    sqlite3_finalize(ns);
    if (nspans == 0) {
        free(spans);
        return;
    }
    double idf[CP_MAX_TERMS], idf_sum = 0.0;
    for (int t = 0; t < c->term_count; t++) {
        idf[t] = log(((double)nfiles_total + 1.0) / ((double)df[t] + 1.0)) + 0.1;
        idf_sum += idf[t];
    }
    double *scores = malloc(sizeof(double) * (size_t)nspans);
    int64_t *ids = malloc(sizeof(int64_t) * (size_t)nspans);
    int n = 0;
    if (scores && ids) {
        for (int k = 0; k < nspans; k++) {
            if (!spans[k].mask) {
                continue;
            }
            double w = 0.0;
            for (int t = 0; t < c->term_count; t++) {
                if (spans[k].mask & (1u << t)) {
                    w += idf[t];
                }
            }
            scores[n] = idf_sum > 0.0 ? w / idf_sum : 0.0;
            ids[n] = spans[k].id;
            n++;
        }
    }
    free(spans);
    *out_ids_scores = scores;
    *out_ids = ids;
    *out_n = n;
}

static int seed_candidates(cp_ctx_t *c) {
    compute_idf(c);
    if (c->term_count == 0 && c->ident_count == 0) {
        return 0;
    }
    /* FTS query: "t1"* OR "t2"* ... — terms are [a-z0-9]+, so quoting is safe. */
    cp_sb_t q = {0};
    for (int i = 0; i < c->term_count; i++) {
        sb_printf(&q, "%s\"%s\"*", i ? " OR " : "", c->terms[i]);
    }
    double best_bm = 0.0;
    double *raw_bm = calloc(CP_MAX_CANDS, sizeof(double));
    if (!raw_bm) {
        free(q.buf);
        return -1;
    }
    if (q.buf && !q.oom) {
        const char *sql =
            "SELECT n.id, n.label, n.name, n.qualified_name, n.file_path, n.start_line, "
            "n.end_line, f.score FROM ("
            "  SELECT rowid, bm25(nodes_fts, 3.0, 1.0, 0.0, 0.5, 1.0) AS score FROM nodes_fts "
            "  WHERE nodes_fts MATCH ?1 ORDER BY score LIMIT 3000"
            ") f JOIN nodes n ON n.id = f.rowid WHERE n.project = ?2 "
            "AND n.label NOT IN ('File','Folder','Project','Variable','Field','Branch','EnvVar',"
            "'Process','Package') ORDER BY f.score LIMIT ?3";
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(c->db, sql, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, q.buf, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, c->project, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(st, 3, CP_SEED_LIMIT);
            while (sqlite3_step(st) == SQLITE_ROW) {
                int k = cand_from_row(c, st);
                if (k < 0) {
                    continue;
                }
                double bm = -sqlite3_column_double(st, 7); /* bm25: lower is better */
                if (bm > raw_bm[k]) {
                    raw_bm[k] = bm;
                }
                if (bm > best_bm) {
                    best_bm = bm;
                }
            }
        }
        sqlite3_finalize(st);
    }
    free(q.buf);

    /* Exact identifier matches from the task text ("cbm_arena_alloc"). */
    bool *exact = calloc(CP_MAX_CANDS, sizeof(bool));
    if (exact && c->ident_count > 0) {
        sqlite3_stmt *st = NULL;
        const char *sql = "SELECT id, label, name, qualified_name, file_path, start_line, end_line "
                          "FROM nodes WHERE project = ?1 AND lower(name) = ?2 LIMIT 20";
        if (sqlite3_prepare_v2(c->db, sql, -1, &st, NULL) == SQLITE_OK) {
            for (int i = 0; i < c->ident_count; i++) {
                sqlite3_reset(st);
                sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, c->idents[i], -1, SQLITE_TRANSIENT);
                while (sqlite3_step(st) == SQLITE_ROW) {
                    int k = cand_from_row(c, st);
                    if (k >= 0) {
                        exact[k] = true;
                    }
                }
            }
        }
        sqlite3_finalize(st);
    }

    /* Source-text channel: add the strongest body matches as candidates. */
    double *text = calloc(CP_MAX_CANDS, sizeof(double));
    if (text && !c->no_text) {
        double *tscores = NULL;
        int64_t *tids = NULL;
        int tn = 0;
        text_seed(c, &tscores, &tids, &tn);
        cp_order_t *tord = tn > 0 ? malloc(sizeof(cp_order_t) * (size_t)tn) : NULL;
        if (tord) {
            for (int i = 0; i < tn; i++) {
                tord[i] = (cp_order_t){i, tscores[i]};
            }
            qsort(tord, (size_t)tn, sizeof(cp_order_t), cmp_order_desc);
            int take = tn < CP_TEXT_CANDS ? tn : CP_TEXT_CANDS;
            for (int i = 0; i < take; i++) {
                int k = cand_by_id(c, tids[tord[i].idx]);
                if (k >= 0 && tord[i].key > text[k]) {
                    text[k] = tord[i].key;
                }
            }
            free(tord);
        }
        free(tscores);
        free(tids);
    }
    int seeds = 0;
    for (int k = 0; k < c->ncands; k++) {
        cp_cand_t *x = &c->cands[k];
        double bm = best_bm > 0.0 ? raw_bm[k] / best_bm : 0.0;
        double name_w = weighted_term_hits(c, x->name);
        double tw = text ? text[k] : 0.0;
        double s = c->no_text ? 0.5 * bm + 0.5 * name_w : 0.3 * bm + 0.3 * name_w + 0.4 * tw;
        if (exact && exact[k]) {
            s += 1.0;
        }
        x->seed = s;
        if (s > 0.0) {
            seeds++;
        }
    }
    free(raw_bm);
    free(exact);
    free(text);
    return seeds;
}

/* ── Step 2: expansion + personalized PageRank ──────────────────────── */

static void hop(cp_ctx_t *c, sqlite3_stmt *st, int from, bool outbound) {
    sqlite3_reset(st);
    sqlite3_bind_int64(st, 1, c->cands[from].id);
    sqlite3_bind_int(st, 2, CP_HOP_LIMIT);
    int64_t ids[CP_HOP_LIMIT];
    double ws[CP_HOP_LIMIT];
    int n = 0;
    while (n < CP_HOP_LIMIT && sqlite3_step(st) == SQLITE_ROW) {
        ids[n] = sqlite3_column_int64(st, 0);
        ws[n] = edge_weight((const char *)sqlite3_column_text(st, 1));
        n++;
    }
    sqlite3_reset(st);
    for (int i = 0; i < n; i++) {
        int k = cand_by_id(c, ids[i]);
        if (k >= 0) {
            if (outbound) {
                add_edge(c, from, k, ws[i]);
            } else {
                add_edge(c, k, from, ws[i]);
            }
        }
    }
}

static void expand_and_rank(cp_ctx_t *c) {
    int base = c->ncands;
    cp_order_t *ord = malloc(sizeof(cp_order_t) * (size_t)(base ? base : 1));
    if (!ord) {
        return;
    }
    for (int i = 0; i < base; i++) {
        ord[i] = (cp_order_t){i, c->cands[i].seed};
    }
    qsort(ord, (size_t)base, sizeof(cp_order_t), cmp_order_desc);
    int nexp = base < CP_EXPAND_SEEDS ? base : CP_EXPAND_SEEDS;
    for (int i = 0; i < nexp; i++) {
        if (c->cands[ord[i].idx].seed <= 0.0) {
            break;
        }
        hop(c, c->out_stmt, ord[i].idx, true);
        hop(c, c->in_stmt, ord[i].idx, false);
    }
    free(ord);

    /* Induced edges among the remaining candidates (outbound only; the
     * expanded seeds already contributed both directions). */
    for (int i = 0; i < c->ncands; i++) {
        sqlite3_reset(c->out_stmt);
        sqlite3_bind_int64(c->out_stmt, 1, c->cands[i].id);
        sqlite3_bind_int(c->out_stmt, 2, CP_INDUCED_LIMIT);
        while (sqlite3_step(c->out_stmt) == SQLITE_ROW) {
            int k = idx_find(c, sqlite3_column_int64(c->out_stmt, 0));
            if (k >= 0 && k >= base) {
                add_edge(c, i, k, edge_weight((const char *)sqlite3_column_text(c->out_stmt, 1)));
            }
        }
        sqlite3_reset(c->out_stmt);
    }

    /* Personalized PageRank on the undirected weighted subgraph. */
    int n = c->ncands;
    double *p = calloc((size_t)n, sizeof(double));
    double *r = calloc((size_t)n, sizeof(double));
    double *nr = calloc((size_t)n, sizeof(double));
    double *deg = calloc((size_t)n, sizeof(double));
    if (!p || !r || !nr || !deg) {
        free(p);
        free(r);
        free(nr);
        free(deg);
        return;
    }
    double ps = 0.0;
    for (int i = 0; i < n; i++) {
        p[i] = c->cands[i].seed > 0.0 ? c->cands[i].seed : 0.0;
        ps += p[i];
    }
    if (ps <= 0.0) {
        ps = 1.0;
    }
    for (int i = 0; i < n; i++) {
        p[i] /= ps;
        r[i] = p[i];
    }
    for (int e = 0; e < c->nedges; e++) {
        deg[c->edges[e].a] += c->edges[e].w;
        deg[c->edges[e].b] += c->edges[e].w;
    }
    for (int it = 0; it < CP_PPR_ITERS; it++) {
        for (int i = 0; i < n; i++) {
            nr[i] = CP_PPR_ALPHA * p[i];
        }
        double dangling = 0.0;
        for (int i = 0; i < n; i++) {
            if (deg[i] <= 0.0) {
                dangling += r[i];
            }
        }
        for (int e = 0; e < c->nedges; e++) {
            const cp_edge_t *x = &c->edges[e];
            nr[x->b] += (1.0 - CP_PPR_ALPHA) * r[x->a] * x->w / deg[x->a];
            nr[x->a] += (1.0 - CP_PPR_ALPHA) * r[x->b] * x->w / deg[x->b];
        }
        for (int i = 0; i < n; i++) {
            nr[i] += (1.0 - CP_PPR_ALPHA) * dangling * p[i];
        }
        double *t = r;
        r = nr;
        nr = t;
    }
    double max_seed = 0.0, max_ppr = 0.0;
    for (int i = 0; i < n; i++) {
        c->cands[i].ppr = r[i];
        if (c->cands[i].seed > max_seed) {
            max_seed = c->cands[i].seed;
        }
        if (r[i] > max_ppr) {
            max_ppr = r[i];
        }
    }
    for (int i = 0; i < n; i++) {
        double s = max_seed > 0.0 ? c->cands[i].seed / max_seed : 0.0;
        double q = max_ppr > 0.0 ? c->cands[i].ppr / max_ppr : 0.0;
        double w_seed = c->no_ppr ? 1.0 : CP_REL_SEED_W;
        double w_ppr = c->no_ppr ? 0.0 : CP_REL_PPR_W;
        c->cands[i].rel = (w_seed * s + w_ppr * q) * label_prior(c->cands[i].label);
    }
    /* Hierarchical relevance: a file whose symbols match the task as a whole
     * lifts its other symbols (edits cluster in files). */
    double *fsum = calloc((size_t)n, sizeof(double));
    if (fsum) {
        double fmax = 0.0;
        for (int i = 0; i < n; i++) {
            for (int j = 0; j <= i; j++) {
                if (strcmp(c->cands[j].file, c->cands[i].file) == 0) {
                    fsum[j] += c->cands[i].seed;
                    if (j != i) {
                        break;
                    }
                }
            }
        }
        /* fsum[j] is accumulated on the first candidate of each file. */
        double *fval = calloc((size_t)n, sizeof(double));
        if (fval) {
            for (int i = 0; i < n; i++) {
                for (int j = 0; j <= i; j++) {
                    if (strcmp(c->cands[j].file, c->cands[i].file) == 0) {
                        fval[i] = fsum[j];
                        break;
                    }
                }
                if (fval[i] > fmax) {
                    fmax = fval[i];
                }
            }
            for (int i = 0; i < n && fmax > 0.0; i++) {
                c->cands[i].rel = 0.8 * c->cands[i].rel + 0.2 * (fval[i] / fmax);
            }
            free(fval);
        }
        free(fsum);
    }
    free(p);
    free(r);
    free(nr);
    free(deg);
}

/* ── Step 3: source access and costs ────────────────────────────────── */

static int file_index(cp_ctx_t *c, const char *path) {
    for (int i = 0; i < c->nfiles; i++) {
        if (strcmp(c->files[i].path, path) == 0) {
            return i;
        }
    }
    if (c->nfiles >= c->file_cap) {
        int ncap = c->file_cap ? c->file_cap * 2 : 32;
        cp_file_t *n = realloc(c->files, sizeof(cp_file_t) * (size_t)ncap);
        if (!n) {
            return -1;
        }
        c->files = n;
        c->file_cap = ncap;
    }
    cp_file_t *f = &c->files[c->nfiles];
    memset(f, 0, sizeof(*f));
    f->path = cp_strdup(path);
    if (!f->path) {
        return -1;
    }
    return c->nfiles++;
}

static void file_load(cp_ctx_t *c, cp_file_t *f) {
    if (f->loaded) {
        return;
    }
    f->loaded = true;
    if (!c->root || !c->root[0] || !f->path[0]) {
        return;
    }
    size_t plen = strlen(c->root) + strlen(f->path) + 2;
    char *full = malloc(plen);
    if (!full) {
        return;
    }
    snprintf(full, plen, "%s/%s", c->root, f->path);
    FILE *fp = fopen(full, "rb");
    free(full);
    if (!fp) {
        return;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return;
    }
    long sz = ftell(fp);
    if (sz < 0 || sz > CP_MAX_FILE_BYTES || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    f->data = malloc((size_t)sz + 1);
    if (!f->data) {
        fclose(fp);
        return;
    }
    f->len = fread(f->data, 1, (size_t)sz, fp);
    f->data[f->len] = '\0';
    fclose(fp);
    int lines = 1;
    for (size_t i = 0; i < f->len; i++) {
        if (f->data[i] == '\n') {
            lines++;
        }
    }
    f->line_off = malloc(sizeof(int) * (size_t)(lines + 1));
    if (!f->line_off) {
        return;
    }
    int li = 0;
    f->line_off[li++] = 0;
    for (size_t i = 0; i < f->len; i++) {
        if (f->data[i] == '\n') {
            f->line_off[li++] = (int)(i + 1);
        }
    }
    f->line_off[li] = (int)f->len;
    f->line_count = li;
    f->readable = true;
}

/* Text of 1-based lines [sl, el] (clamped). */
static const char *file_lines(const cp_file_t *f, int sl, int el, size_t *len) {
    *len = 0;
    if (!f->readable || f->line_count == 0) {
        return NULL;
    }
    if (sl < 1) {
        sl = 1;
    }
    if (el > f->line_count) {
        el = f->line_count;
    }
    if (el < sl) {
        return NULL;
    }
    int a = f->line_off[sl - 1];
    int b = el < f->line_count ? f->line_off[el] : (int)f->len;
    *len = (size_t)(b - a);
    return f->data + a;
}

static void signature_text(const cp_file_t *f, const cp_cand_t *k, char *out, size_t outsz) {
    out[0] = '\0';
    for (int line = k->sl; line <= k->el && line <= k->sl + 5; line++) {
        size_t len = 0;
        const char *t = file_lines(f, line, line, &len);
        if (!t) {
            return;
        }
        while (len > 0 && isspace((unsigned char)*t)) {
            t++;
            len--;
        }
        while (len > 0 && isspace((unsigned char)t[len - 1])) {
            len--;
        }
        if (len == 0) {
            continue;
        }
        if (len > CP_SIG_CHARS) {
            len = CP_SIG_CHARS;
        }
        if (len >= outsz) {
            len = outsz - 1;
        }
        memcpy(out, t, len);
        out[len] = '\0';
        return;
    }
}

static const char *short_qn(const cp_ctx_t *c, const char *qn) {
    size_t pl = strlen(c->project);
    if (strncmp(qn, c->project, pl) == 0 && qn[pl] == '.') {
        return qn + pl + 1;
    }
    return qn;
}

static uint64_t session_key(const cp_cand_t *k) {
    uint64_t h = fnv1a(&k->id, sizeof(k->id), FNV_OFFSET);
    h = fnv1a(&k->content_hash, sizeof(k->content_hash), h);
    return h ? h : 1;
}

static void cost_candidate(cp_ctx_t *c, cp_cand_t *k, int max_body_lines,
                           const cbm_cpack_session_t *session) {
    if (k->costed) {
        return;
    }
    k->costed = true;
    k->file_idx = file_index(c, k->file);
    cp_file_t *f = k->file_idx >= 0 ? &c->files[k->file_idx] : NULL;
    if (f) {
        file_load(c, f);
    }
    char sig[CP_SIG_CHARS + 1];
    sig[0] = '\0';
    if (f) {
        signature_text(f, k, sig, sizeof(sig));
    }
    const char *sq = short_qn(c, k->qn);
    size_t sig_bytes = strlen(k->label) + strlen(sq) + strlen(sig) + 24;
    k->sig_cost = cbm_cpack_estimate_tokens(sig_bytes);
    int el = k->el;
    if (el - k->sl + 1 > max_body_lines) {
        el = k->sl + max_body_lines - 1;
        k->body_truncated = true;
    }
    size_t blen = 0;
    const char *body = f ? file_lines(f, k->sl, el, &blen) : NULL;
    bool body_ok = body && strcmp(k->label, "Module") != 0;
    k->content_hash = body ? fnv1a(body, blen, FNV_OFFSET) : 0;
    k->body_cost = body_ok ? cbm_cpack_estimate_tokens(blen + strlen(sq) + strlen(k->label) + 32)
                           : 0; /* 0 = body unavailable */
    if (k->body_cost > 0 && k->body_cost < k->sig_cost) {
        k->body_cost = k->sig_cost + 1;
    }
    k->seen_level = session ? session_get(session, session_key(k)) : 0;
}

/* ── Step 3b: budgeted greedy selection ─────────────────────────────── */

typedef struct {
    int used;
    int items;
    int bodies;
    int sigs;
    int seen;
} cp_usage_t;

static const int CP_SEEN_COST = 14;
static const int CP_FILE_HEADER_COST = 8;

static double level_value(int level) {
    return level == 2 ? 1.0 : (level == 1 ? CP_SIG_VALUE : 0.0);
}

static int level_cost(const cp_cand_t *k, int level) {
    if (level == 0) {
        return 0;
    }
    if (k->seen_level >= level) {
        return CP_SEEN_COST;
    }
    return level == 2 ? k->body_cost : k->sig_cost;
}

static void select_greedy(cp_ctx_t *c, int *window, int nwin, int budget, int max_items,
                          double max_rel, double min_gain, cp_usage_t *u) {
    memset(u, 0, sizeof(*u));
    u->used = 60; /* header + certificate overhead reserve */
    for (;;) {
        if (u->items >= max_items) {
            break;
        }
        int best = -1, best_level = 0, best_cost = 0;
        double best_gain = 0.0, best_ratio = 0.0;
        for (int w = 0; w < nwin; w++) {
            cp_cand_t *k = &c->cands[window[w]];
            cp_file_t *f = k->file_idx >= 0 ? &c->files[k->file_idx] : NULL;
            int others = f ? f->selected - (k->level > 0 ? 1 : 0) : 0;
            double div = 1.0 / (1.0 + CP_FILE_DIVERSITY * (double)others);
            for (int lv = k->level + 1; lv <= 2; lv++) {
                if (lv == 2 && k->body_cost == 0) {
                    continue;
                }
                if (lv == 1 && c->no_signatures) {
                    continue;
                }
                double floor_frac = lv == 2 ? CP_BODY_FLOOR : CP_SIG_FLOOR;
                if (k->rel < floor_frac * max_rel) {
                    continue;
                }
                int cost = level_cost(k, lv) - level_cost(k, k->level);
                if (k->level == 0 && f && !f->header_paid) {
                    cost += CP_FILE_HEADER_COST;
                }
                if (cost <= 0) {
                    cost = 1;
                }
                if (u->used + cost > budget) {
                    continue;
                }
                /* Cubed relevance concentrates the budget on strong items. */
                double gain =
                    k->rel * k->rel * k->rel * div * (level_value(lv) - level_value(k->level));
                double ratio = gain / pow((double)cost, CP_COST_BETA);
                if (ratio > best_ratio) {
                    best_ratio = ratio;
                    best = window[w];
                    best_level = lv;
                    best_cost = cost;
                    best_gain = gain;
                }
            }
        }
        if (best < 0 || best_gain < min_gain * max_rel * max_rel * max_rel) {
            break;
        }
        cp_cand_t *k = &c->cands[best];
        cp_file_t *f = k->file_idx >= 0 ? &c->files[k->file_idx] : NULL;
        if (k->level == 0) {
            u->items++;
            if (f) {
                f->selected++;
                f->header_paid = true;
            }
        }
        k->level = best_level;
        u->used += best_cost;
    }
    for (int w = 0; w < nwin; w++) {
        const cp_cand_t *k = &c->cands[window[w]];
        if (k->level > 0 && k->seen_level >= k->level) {
            u->seen++;
        } else if (k->level == 2) {
            u->bodies++;
        } else if (k->level == 1) {
            u->sigs++;
        }
    }
}

/* ── Step 4: the certificate ────────────────────────────────────────── */

typedef struct {
    const char *kind;
    char subject[256];
    char detail[128];
    double penalty;
} cp_risk_t;

typedef struct {
    char file[512];
    int sl;
    int el;
    const char *why;
    double priority;
} cp_escalate_t;

typedef struct {
    int partial_overlap;
    int unusable;
    int skipped_relevant;
    int unresolved_hard;
    int unresolved_soft;
    int missing_callers;
    int dispatch;
    int stale;
    int truncated;
    double term_coverage;
    double top_seed;
    int items;
} cp_features_t;

typedef struct {
    cp_risk_t risks[CP_MAX_RISKS];
    int nrisks;
    cp_escalate_t esc[CP_MAX_ESCALATE * 4];
    int nesc;
    cp_features_t f;
    double completeness;
    const char *verdict;
    char omitted[8][256];
    int nomitted;
} cp_cert_t;

static void add_risk(cp_cert_t *cert, const char *kind, const char *subject, const char *detail,
                     double penalty) {
    if (cert->nrisks >= CP_MAX_RISKS) {
        return;
    }
    cp_risk_t *r = &cert->risks[cert->nrisks++];
    r->kind = kind;
    snprintf(r->subject, sizeof(r->subject), "%s", subject ? subject : "");
    snprintf(r->detail, sizeof(r->detail), "%s", detail ? detail : "");
    r->penalty = penalty;
}

static void add_escalate(cp_cert_t *cert, const char *file, int sl, int el, const char *why,
                         double priority) {
    if (cert->nesc >= (int)(sizeof(cert->esc) / sizeof(cert->esc[0]))) {
        return;
    }
    for (int i = 0; i < cert->nesc; i++) {
        cp_escalate_t *e = &cert->esc[i];
        if (strcmp(e->file, file) == 0 && sl <= e->el + 3 && el >= e->sl - 3) {
            if (sl < e->sl) {
                e->sl = sl;
            }
            if (el > e->el) {
                e->el = el;
            }
            if (priority > e->priority) {
                e->priority = priority;
                e->why = why;
            }
            return;
        }
    }
    cp_escalate_t *e = &cert->esc[cert->nesc++];
    snprintf(e->file, sizeof(e->file), "%s", file);
    e->sl = sl < 1 ? 1 : sl;
    e->el = el < e->sl ? e->sl : el;
    e->why = why;
    e->priority = priority;
}

static bool path_has_term(const cp_ctx_t *c, const char *path) {
    return count_term_hits(c, path) > 0;
}

/* parse_partial detail: "a-b,c-d[+N]". Calls fn for each range. */
static int overlapping_ranges(const char *detail, int sl, int el, int *out_a, int *out_b, int max) {
    int n = 0;
    const char *p = detail;
    while (p && *p && n < max) {
        char *end = NULL;
        long a = strtol(p, &end, 10);
        if (end == p) {
            break;
        }
        long b = a;
        p = end;
        if (*p == '-') {
            b = strtol(p + 1, &end, 10);
            p = end;
        }
        if (a <= el && b >= sl) {
            out_a[n] = (int)a;
            out_b[n] = (int)b;
            n++;
        }
        while (*p && *p != ',') {
            p++;
        }
        if (*p == ',') {
            p++;
        }
    }
    return n;
}

static void cert_coverage(cp_ctx_t *c, cp_cert_t *cert) {
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT kind, detail FROM index_coverage WHERE project=?1 AND rel_path=?2 "
                      "AND kind IN ('parse_partial','parse_unusable')";
    if (sqlite3_prepare_v2(c->db, sql, -1, &st, NULL) != SQLITE_OK) {
        sqlite3_finalize(st);
        return;
    }
    for (int i = 0; i < c->nfiles; i++) {
        if (c->files[i].selected == 0) {
            continue;
        }
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, c->files[i].path, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *kind = (const char *)sqlite3_column_text(st, 0);
            const char *detail = (const char *)sqlite3_column_text(st, 1);
            if (!kind) {
                continue;
            }
            if (strcmp(kind, "parse_unusable") == 0) {
                cert->f.unusable++;
                add_risk(cert, "parse_unusable", c->files[i].path, "", 0.4);
                add_escalate(cert, c->files[i].path, 1, c->files[i].line_count, "parse_unusable",
                             0.9);
                continue;
            }
            for (int k = 0; k < c->ncands; k++) {
                const cp_cand_t *x = &c->cands[k];
                if (x->level == 0 || x->file_idx != i) {
                    continue;
                }
                int ra[4], rb[4];
                int n = overlapping_ranges(detail, x->sl, x->el, ra, rb, 4);
                if (n > 0) {
                    cert->f.partial_overlap++;
                    char d[64];
                    snprintf(d, sizeof(d), "lines %d-%d", ra[0], rb[0]);
                    add_risk(cert, "parse_partial", short_qn(c, x->qn), d, 0.12);
                    for (int r = 0; r < n; r++) {
                        add_escalate(cert, x->file, ra[r] - 3, rb[r] + 3, "parse_partial", 0.7);
                    }
                }
            }
        }
    }
    sqlite3_finalize(st);

    /* Files the index skipped whose path names a task term. */
    const char *skip_sql = "SELECT rel_path, kind FROM index_coverage WHERE project=?1 AND kind IN "
                           "('read','extract','oversized','not_indexed_dir') LIMIT 5000";
    if (sqlite3_prepare_v2(c->db, skip_sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
        int added = 0;
        while (sqlite3_step(st) == SQLITE_ROW && added < 4) {
            const char *path = (const char *)sqlite3_column_text(st, 0);
            const char *kind = (const char *)sqlite3_column_text(st, 1);
            if (path && path_has_term(c, path)) {
                cert->f.skipped_relevant++;
                add_risk(cert, "not_indexed", path, kind ? kind : "", 0.2);
                add_escalate(cert, path, 1, 200, "not_indexed", 0.8);
                added++;
            }
        }
    }
    sqlite3_finalize(st);
}

static void cert_unresolved(cp_ctx_t *c, cp_cert_t *cert) {
    sqlite3_stmt *st = NULL;
    const char *sql =
        "SELECT json_extract(j.value,'$.caller'), json_extract(j.value,'$.reason'), "
        "json_extract(j.value,'$.leaf') FROM index_coverage ic, json_each(ic.detail) j "
        "WHERE ic.project=?1 AND ic.rel_path=?2 AND ic.kind='unresolved_calls' "
        "AND json_valid(ic.detail)";
    if (sqlite3_prepare_v2(c->db, sql, -1, &st, NULL) == SQLITE_OK) {
        for (int i = 0; i < c->nfiles; i++) {
            if (c->files[i].selected == 0) {
                continue;
            }
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, c->files[i].path, -1, SQLITE_TRANSIENT);
            while (sqlite3_step(st) == SQLITE_ROW) {
                const char *caller = (const char *)sqlite3_column_text(st, 0);
                const char *reason = (const char *)sqlite3_column_text(st, 1);
                const char *leaf = (const char *)sqlite3_column_text(st, 2);
                if (!caller) {
                    continue;
                }
                int k = -1;
                for (int x = 0; x < c->ncands; x++) {
                    if (c->cands[x].level > 0 && c->cands[x].file_idx == i &&
                        strcmp(c->cands[x].qn, caller) == 0) {
                        k = x;
                        break;
                    }
                }
                if (k < 0) {
                    continue;
                }
                bool hard = reason && strcmp(reason, "function_not_in_registry") != 0;
                if (hard) {
                    cert->f.unresolved_hard++;
                    add_risk(cert, "unresolved_call", short_qn(c, caller), leaf ? leaf : "", 0.06);
                    if (c->cands[k].level == 1) {
                        add_escalate(cert, c->cands[k].file, c->cands[k].sl, c->cands[k].el,
                                     "unresolved_call", 0.5);
                    }
                } else {
                    cert->f.unresolved_soft++;
                }
            }
        }
    }
    sqlite3_finalize(st);

    /* Possible missing callers: an unresolved call somewhere names this symbol. */
    const char *msql = "SELECT COUNT(*) FROM index_unresolved_candidates WHERE project=?1 AND "
                       "candidate=?2";
    if (sqlite3_prepare_v2(c->db, msql, -1, &st, NULL) == SQLITE_OK) {
        for (int k = 0; k < c->ncands; k++) {
            const cp_cand_t *x = &c->cands[k];
            if (x->level == 0) {
                continue;
            }
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, x->name, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) > 0) {
                cert->f.missing_callers++;
                add_risk(cert, "possible_missing_callers", short_qn(c, x->qn), "", 0.05);
            }
        }
    }
    sqlite3_finalize(st);
}

static void cert_dispatch_and_stale(cp_ctx_t *c, cp_cert_t *cert) {
    sqlite3_stmt *st = NULL;
    const char *dsql = "SELECT COUNT(*) FROM nodes WHERE project=?1 AND name=?2 AND label='Method'";
    if (sqlite3_prepare_v2(c->db, dsql, -1, &st, NULL) == SQLITE_OK) {
        for (int k = 0; k < c->ncands; k++) {
            const cp_cand_t *x = &c->cands[k];
            if (x->level == 0 || strcmp(x->label, "Method") != 0) {
                continue;
            }
            sqlite3_reset(st);
            sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 2, x->name, -1, SQLITE_TRANSIENT);
            int same = 0;
            if (sqlite3_step(st) == SQLITE_ROW) {
                same = sqlite3_column_int(st, 0);
            }
            if (same >= 3) {
                cert->f.dispatch++;
                char d[32];
                snprintf(d, sizeof(d), "%d implementations", same);
                add_risk(cert, "dispatch_ambiguity", short_qn(c, x->qn), d, 0.06);
            }
        }
    }
    sqlite3_finalize(st);

    const char *hsql = "SELECT mtime_ns, size FROM file_hashes WHERE project=?1 AND rel_path=?2";
    if (sqlite3_prepare_v2(c->db, hsql, -1, &st, NULL) != SQLITE_OK) {
        sqlite3_finalize(st);
        return;
    }
    for (int i = 0; i < c->nfiles; i++) {
        cp_file_t *f = &c->files[i];
        if (f->selected == 0 || !c->root) {
            continue;
        }
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, c->project, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 2, f->path, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) != SQLITE_ROW) {
            continue;
        }
        int64_t mtime_ns = sqlite3_column_int64(st, 0);
        int64_t size = sqlite3_column_int64(st, 1);
        if (mtime_ns == 0 && size == 0) {
            continue; /* no recorded stat: freshness unknown, not stale */
        }
        char full[4096];
        snprintf(full, sizeof(full), "%s/%s", c->root, f->path);
        struct stat sb;
        bool stale = false;
        if (stat(full, &sb) != 0) {
            stale = true;
        } else if ((int64_t)sb.st_size != size ||
                   (int64_t)sb.st_mtime != (int64_t)(mtime_ns / 1000000000LL)) {
            stale = true;
        }
        if (stale) {
            cert->f.stale++;
            add_risk(cert, "stale_file", f->path, "changed since indexing", 0.2);
            for (int k = 0; k < c->ncands; k++) {
                if (c->cands[k].level > 0 && c->cands[k].file_idx == i) {
                    add_escalate(cert, f->path, c->cands[k].sl, c->cands[k].el, "stale_file",
                                 0.95);
                }
            }
        }
    }
    sqlite3_finalize(st);
}

static double clamp01(double x) {
    return x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x);
}

static int cmp_esc(const void *a, const void *b) {
    const cp_escalate_t *x = a, *y = b;
    if (x->priority < y->priority) {
        return 1;
    }
    if (x->priority > y->priority) {
        return -1;
    }
    return strcmp(x->file, y->file);
}

static void build_certificate(cp_ctx_t *c, cp_cert_t *cert, const int *window, int nwin,
                              double max_rel, const cp_usage_t *u) {
    memset(cert, 0, sizeof(*cert));
    cert->f.items = u->items;
    cert->f.top_seed = 0.0;
    for (int i = 0; i < c->ncands; i++) {
        if (c->cands[i].seed > cert->f.top_seed) {
            cert->f.top_seed = c->cands[i].seed;
        }
    }

    cert_coverage(c, cert);
    cert_unresolved(c, cert);
    cert_dispatch_and_stale(c, cert);

    /* Budget truncation: strong candidates left out. */
    for (int w = 0; w < nwin; w++) {
        const cp_cand_t *k = &c->cands[window[w]];
        if (k->level == 0 && k->rel >= CP_TRUNC_FRAC * max_rel) {
            cert->f.truncated++;
            if (cert->nomitted < 8) {
                snprintf(cert->omitted[cert->nomitted++], sizeof(cert->omitted[0]), "%s",
                         short_qn(c, k->qn));
            }
        }
    }
    if (cert->f.truncated > 0) {
        char d[48];
        snprintf(d, sizeof(d), "%d strong candidates omitted", cert->f.truncated);
        add_risk(cert, "budget_truncated", "", d, 0.0);
    }

    /* Task-term coverage: terms present in what the pack shows. */
    int covered = 0;
    for (int t = 0; t < c->term_count; t++) {
        bool hit = false;
        for (int k = 0; k < c->ncands && !hit; k++) {
            const cp_cand_t *x = &c->cands[k];
            if (x->level == 0) {
                continue;
            }
            char low[512];
            snprintf(low, sizeof(low), "%s %s", x->qn, x->file);
            for (char *p = low; *p; p++) {
                *p = (char)tolower((unsigned char)*p);
            }
            if (strstr(low, c->terms[t])) {
                hit = true;
                break;
            }
            if (x->level == 2 && x->file_idx >= 0) {
                size_t blen = 0;
                const char *b = file_lines(&c->files[x->file_idx], x->sl, x->el, &blen);
                for (size_t i = 0; b && i + strlen(c->terms[t]) <= blen && !hit; i++) {
                    if (strncasecmp(b + i, c->terms[t], strlen(c->terms[t])) == 0) {
                        hit = true;
                    }
                }
            }
        }
        if (hit) {
            covered++;
        }
    }
    cert->f.term_coverage = c->term_count ? (double)covered / (double)c->term_count : 0.0;
    if (c->term_count > 0 && cert->f.term_coverage < 0.6) {
        char d[48];
        snprintf(d, sizeof(d), "%d of %d task terms found", covered, c->term_count);
        add_risk(cert, "low_term_coverage", "", d, 0.0);
    }

    /* Rule-based completeness (v1). Each family is capped so one noisy signal
     * cannot dominate; the product treats families as independent failure
     * sources. */
    const cp_features_t *f = &cert->f;
    double fam[9];
    fam[0] = fmin(0.4, 0.12 * f->partial_overlap);
    fam[1] = fmin(0.6, 0.4 * f->unusable);
    fam[2] = fmin(0.5, 0.2 * f->skipped_relevant);
    fam[3] = fmin(0.3, 0.06 * f->unresolved_hard + 0.005 * f->unresolved_soft);
    fam[4] = fmin(0.25, 0.05 * f->missing_callers);
    fam[5] = fmin(0.25, 0.06 * f->dispatch);
    fam[6] = fmin(0.6, 0.2 * f->stale);
    fam[7] = fmin(0.3, 0.08 * f->truncated);
    fam[8] = 0.6 * (1.0 - f->term_coverage);
    double comp = 1.0;
    for (int i = 0; i < 9; i++) {
        comp *= 1.0 - fam[i];
    }
    if (u->items == 0) {
        comp = 0.0;
    }
    cert->completeness = clamp01(comp);
    cert->verdict = cert->completeness >= 0.75   ? "likely_complete"
                    : cert->completeness >= 0.45 ? "partial"
                                                 : "unreliable";
    qsort(cert->esc, (size_t)cert->nesc, sizeof(cp_escalate_t), cmp_esc);
    if (cert->nesc > CP_MAX_ESCALATE) {
        cert->nesc = CP_MAX_ESCALATE;
    }
}

/* ── Step 5: rendering ──────────────────────────────────────────────── */

typedef struct {
    const cp_cand_t *k;
    int idx;
} cp_render_ref_t;

static int cmp_render(const void *a, const void *b) {
    const cp_cand_t *x = ((const cp_render_ref_t *)a)->k;
    const cp_cand_t *y = ((const cp_render_ref_t *)b)->k;
    int r = strcmp(x->file, y->file);
    if (r != 0) {
        return r;
    }
    if (x->sl != y->sl) {
        return x->sl - y->sl;
    }
    return x->id < y->id ? -1 : (x->id > y->id ? 1 : 0);
}

static yyjson_mut_val *cert_json(yyjson_mut_doc *d, const cp_cert_t *cert, bool features,
                                  int max_risks) {
    yyjson_mut_val *o = yyjson_mut_obj(d);
    yyjson_mut_obj_add_real(d, o, "completeness", floor(cert->completeness * 100.0 + 0.5) / 100.0);
    yyjson_mut_obj_add_str(d, o, "verdict", cert->verdict);
    yyjson_mut_val *risks = yyjson_mut_arr(d);
    int shown_risks = max_risks > 0 && cert->nrisks > max_risks ? max_risks : cert->nrisks;
    for (int i = 0; i < shown_risks; i++) {
        const cp_risk_t *r = &cert->risks[i];
        yyjson_mut_val *ro = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, ro, "kind", r->kind);
        if (r->subject[0]) {
            yyjson_mut_obj_add_strcpy(d, ro, "at", r->subject);
        }
        if (r->detail[0]) {
            yyjson_mut_obj_add_strcpy(d, ro, "detail", r->detail);
        }
        yyjson_mut_arr_add_val(risks, ro);
    }
    yyjson_mut_obj_add_val(d, o, "risks", risks);
    if (shown_risks < cert->nrisks) {
        yyjson_mut_obj_add_int(d, o, "more_risks", cert->nrisks - shown_risks);
    }
    yyjson_mut_val *esc = yyjson_mut_arr(d);
    for (int i = 0; i < cert->nesc; i++) {
        const cp_escalate_t *e = &cert->esc[i];
        yyjson_mut_val *eo = yyjson_mut_obj(d);
        yyjson_mut_obj_add_strcpy(d, eo, "file", e->file);
        yyjson_mut_val *lines = yyjson_mut_arr(d);
        yyjson_mut_arr_add_int(d, lines, e->sl);
        yyjson_mut_arr_add_int(d, lines, e->el);
        yyjson_mut_obj_add_val(d, eo, "lines", lines);
        yyjson_mut_obj_add_str(d, eo, "why", e->why);
        yyjson_mut_arr_add_val(esc, eo);
    }
    yyjson_mut_obj_add_val(d, o, "escalate", esc);
    if (cert->nomitted > 0) {
        yyjson_mut_val *om = yyjson_mut_arr(d);
        for (int i = 0; i < cert->nomitted; i++) {
            yyjson_mut_arr_add_strcpy(d, om, cert->omitted[i]);
        }
        yyjson_mut_obj_add_val(d, o, "expand", om);
    }
    if (features) {
        const cp_features_t *f = &cert->f;
        yyjson_mut_val *fo = yyjson_mut_obj(d);
        yyjson_mut_obj_add_int(d, fo, "partial_overlap", f->partial_overlap);
        yyjson_mut_obj_add_int(d, fo, "unusable", f->unusable);
        yyjson_mut_obj_add_int(d, fo, "skipped_relevant", f->skipped_relevant);
        yyjson_mut_obj_add_int(d, fo, "unresolved_hard", f->unresolved_hard);
        yyjson_mut_obj_add_int(d, fo, "unresolved_soft", f->unresolved_soft);
        yyjson_mut_obj_add_int(d, fo, "missing_callers", f->missing_callers);
        yyjson_mut_obj_add_int(d, fo, "dispatch", f->dispatch);
        yyjson_mut_obj_add_int(d, fo, "stale", f->stale);
        yyjson_mut_obj_add_int(d, fo, "truncated", f->truncated);
        yyjson_mut_obj_add_real(d, fo, "term_coverage", f->term_coverage);
        yyjson_mut_obj_add_real(d, fo, "top_seed", f->top_seed);
        yyjson_mut_obj_add_int(d, fo, "items", f->items);
        yyjson_mut_obj_add_val(d, o, "features", fo);
    }
    return o;
}

static char *write_doc(yyjson_mut_doc *d) {
    size_t len = 0;
    char *s = yyjson_mut_write(d, 0, &len);
    return s;
}

static void render_body(cp_sb_t *sb, const cp_ctx_t *c, const cp_cand_t *k) {
    size_t blen = 0;
    const char *b = file_lines(&c->files[k->file_idx], k->sl, k->el, &blen);
    if (!b) {
        return;
    }
    sb_putn(sb, b, blen);
    if (blen > 0 && b[blen - 1] != '\n') {
        sb_puts(sb, "\n");
    }
}

static char *render(cp_ctx_t *c, const char *task, int budget, int *window, int nwin,
                    const cp_usage_t *u, const cp_cert_t *cert, bool as_json, bool features,
                    int max_body_lines) {
    cp_render_ref_t *refs = malloc(sizeof(cp_render_ref_t) * (size_t)(nwin ? nwin : 1));
    int *sel = malloc(sizeof(int) * (size_t)(nwin ? nwin : 1));
    if (!sel || !refs) {
        free(sel);
        free(refs);
        return NULL;
    }
    int nsel = 0;
    for (int w = 0; w < nwin; w++) {
        if (c->cands[window[w]].level > 0) {
            refs[nsel].k = &c->cands[window[w]];
            refs[nsel].idx = window[w];
            nsel++;
        }
    }
    /* Deterministic file/line order keeps repeated packs prefix-cache friendly. */
    qsort(refs, (size_t)nsel, sizeof(cp_render_ref_t), cmp_render);
    for (int i = 0; i < nsel; i++) {
        sel[i] = refs[i].idx;
    }
    free(refs);

    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        free(sel);
        return NULL;
    }
    char *out = NULL;
    if (as_json) {
        yyjson_mut_val *root = yyjson_mut_obj(d);
        yyjson_mut_doc_set_root(d, root);
        yyjson_mut_obj_add_strcpy(d, root, "task", task);
        yyjson_mut_obj_add_int(d, root, "token_budget", budget);
        yyjson_mut_val *terms = yyjson_mut_arr(d);
        for (int i = 0; i < c->term_count; i++) {
            yyjson_mut_arr_add_strcpy(d, terms, c->terms[i]);
        }
        yyjson_mut_obj_add_val(d, root, "terms", terms);
        yyjson_mut_obj_add_int(d, root, "candidates", c->ncands);
        yyjson_mut_obj_add_int(d, root, "subgraph_edges", c->nedges);
        yyjson_mut_val *items = yyjson_mut_arr(d);
        for (int i = 0; i < nsel; i++) {
            const cp_cand_t *k = &c->cands[sel[i]];
            yyjson_mut_val *io = yyjson_mut_obj(d);
            yyjson_mut_obj_add_strcpy(d, io, "qn", k->qn);
            yyjson_mut_obj_add_strcpy(d, io, "name", k->name);
            yyjson_mut_obj_add_strcpy(d, io, "label", k->label);
            yyjson_mut_obj_add_strcpy(d, io, "file", k->file);
            yyjson_mut_obj_add_int(d, io, "start_line", k->sl);
            yyjson_mut_obj_add_int(d, io, "end_line", k->el);
            yyjson_mut_obj_add_str(d, io, "level",
                                   k->seen_level >= k->level ? "seen"
                                   : k->level == 2           ? "body"
                                                             : "signature");
            yyjson_mut_obj_add_real(d, io, "rel", floor(k->rel * 1000.0 + 0.5) / 1000.0);
            yyjson_mut_arr_add_val(items, io);
        }
        yyjson_mut_obj_add_val(d, root, "items", items);
        yyjson_mut_obj_add_val(d, root, "certificate", cert_json(d, cert, features, 0));
        out = write_doc(d);
        yyjson_mut_doc_free(d);
        free(sel);
        return out;
    }

    cp_sb_t sb = {0};
    /* The estimate is patched in by the caller once the final text is known. */
    sb_printf(&sb, "context_pack items=%d (body %d, signature %d, seen %d) est_tokens=%06d/%d\n",
              u->items, u->bodies, u->sigs, u->seen, 0, budget);
    const char *cur_file = NULL;
    for (int i = 0; i < nsel; i++) {
        const cp_cand_t *k = &c->cands[sel[i]];
        if (!cur_file || strcmp(cur_file, k->file) != 0) {
            sb_printf(&sb, "## %s\n", k->file);
            cur_file = k->file;
        }
        const char *sq = short_qn(c, k->qn);
        if (k->seen_level >= k->level) {
            sb_printf(&sb, "- [seen] %s %s L%d-%d\n", k->label, sq, k->sl, k->el);
            continue;
        }
        if (k->level == 1) {
            char sig[CP_SIG_CHARS + 1] = "";
            if (k->file_idx >= 0) {
                signature_text(&c->files[k->file_idx], k, sig, sizeof(sig));
            }
            sb_printf(&sb, "- %s %s L%d-%d: %s\n", k->label, sq, k->sl, k->el, sig);
            continue;
        }
        int el = k->el;
        if (k->body_truncated) {
            el = k->sl + max_body_lines - 1;
        }
        sb_printf(&sb, "### %s %s L%d-%d\n```\n", k->label, sq, k->sl, k->el);
        cp_cand_t clipped = *k;
        clipped.el = el;
        render_body(&sb, c, &clipped);
        if (k->body_truncated) {
            sb_printf(&sb, "... (%d more lines)\n", k->el - el);
        }
        sb_puts(&sb, "```\n");
    }
    yyjson_mut_doc_set_root(d, cert_json(d, cert, features, CP_TEXT_MAX_RISKS));
    char *cj = write_doc(d);
    sb_printf(&sb, "certificate: %s\n", cj ? cj : "{}");
    free(cj);
    if (strcmp(cert->verdict, "likely_complete") == 0) {
        sb_puts(&sb, "next: answer from this pack.\n");
    } else {
        sb_puts(&sb, "next: read only the escalate ranges, expand listed symbols with trace_path "
                     "if needed, then answer.\n");
    }
    yyjson_mut_doc_free(d);
    free(sel);
    if (sb.oom) {
        free(sb.buf);
        return NULL;
    }
    return sb.buf;
}

/* ── Budget fitting ───────────────────────────────────────────────────── */

/* Upper-bound token estimate for rendered packs: o200k_base counts stayed at or
 * below bytes/3.46 on 48 calibration packs (median bytes/3.98), so bytes/3.45
 * bounds them while spending about 88% of a budget on average. */
int cbm_cpack_upper_tokens(size_t bytes) {
    return (int)((bytes * 4 + 14) / 15);
}

/* Downgrade the lowest-value selected item one level (body -> signature,
 * signature -> dropped). Returns false when nothing is left to remove. */
static bool shrink_weakest(cp_ctx_t *c, const int *window, int nwin, cp_usage_t *u) {
    int worst = -1;
    double worst_v = 0.0;
    for (int w = 0; w < nwin; w++) {
        const cp_cand_t *k = &c->cands[window[w]];
        if (k->level == 0) {
            continue;
        }
        double v = k->rel * k->rel * k->rel * level_value(k->level);
        if (worst < 0 || v < worst_v) {
            worst = window[w];
            worst_v = v;
        }
    }
    if (worst < 0) {
        return false;
    }
    cp_cand_t *k = &c->cands[worst];
    k->level -= 1;
    if (k->level == 0 && k->file_idx >= 0 && c->files[k->file_idx].selected > 0) {
        c->files[k->file_idx].selected--;
    }
    memset(u, 0, sizeof(*u));
    for (int w = 0; w < nwin; w++) {
        const cp_cand_t *x = &c->cands[window[w]];
        if (x->level == 0) {
            continue;
        }
        u->items++;
        if (x->seen_level >= x->level) {
            u->seen++;
        } else if (x->level == 2) {
            u->bodies++;
        } else {
            u->sigs++;
        }
    }
    return true;
}

/* Replace the zero placeholder in the header with the final estimate. */
static void patch_estimate(char *out, int est) {
    char *p = strstr(out, "est_tokens=");
    if (!p) {
        return;
    }
    p += strlen("est_tokens=");
    char digits[8];
    snprintf(digits, sizeof(digits), "%06d", est > 999999 ? 999999 : est);
    memcpy(p, digits, 6);
}

/* ── Entry point ────────────────────────────────────────────────────── */

static void ctx_free(cp_ctx_t *c) {
    for (int i = 0; i < c->ncands; i++) {
        free(c->cands[i].label);
        free(c->cands[i].name);
        free(c->cands[i].qn);
        free(c->cands[i].file);
    }
    free(c->cands);
    free(c->idx_keys);
    free(c->idx_vals);
    free(c->edges);
    for (int i = 0; i < c->nfiles; i++) {
        free(c->files[i].path);
        free(c->files[i].data);
        free(c->files[i].line_off);
    }
    free(c->files);
    sqlite3_finalize(c->node_stmt);
    sqlite3_finalize(c->out_stmt);
    sqlite3_finalize(c->in_stmt);
}

static int json_int(yyjson_val *root, const char *key, int def, int lo, int hi) {
    yyjson_val *v = yyjson_obj_get(root, key);
    if (!v || !yyjson_is_int(v)) {
        return def;
    }
    int64_t x = yyjson_get_sint(v);
    if (yyjson_is_uint(v)) {
        x = (int64_t)yyjson_get_uint(v);
    }
    return x < lo ? lo : (x > hi ? hi : (int)x);
}

static bool json_bool(yyjson_val *root, const char *key, bool def) {
    yyjson_val *v = yyjson_obj_get(root, key);
    return v && yyjson_is_bool(v) ? yyjson_get_bool(v) : def;
}

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) {
        snprintf(err, n, "%s", msg);
    }
}

char *cbm_context_pack(sqlite3 *db, const char *project, const char *root_path,
                       const char *args_json, cbm_cpack_session_t *session, char *err,
                       size_t err_size) {
    if (!db || !project || !args_json) {
        set_err(err, err_size, "context_pack: project store unavailable");
        return NULL;
    }
    yyjson_doc *adoc = yyjson_read(args_json, strlen(args_json), 0);
    yyjson_val *aroot = adoc ? yyjson_doc_get_root(adoc) : NULL;
    const char *task = aroot ? yyjson_get_str(yyjson_obj_get(aroot, "task")) : NULL;
    if (!task || !task[0]) {
        yyjson_doc_free(adoc);
        set_err(err, err_size,
                "context_pack: task is required (the question or change request in plain words)");
        return NULL;
    }
    int budget =
        json_int(aroot, "token_budget", CP_DEFAULT_BUDGET, CP_MIN_BUDGET, CP_MAX_BUDGET);
    /* Item and body caps scale with the budget so a larger budget buys both
     * more symbols and longer bodies. */
    int scaled_items = budget / 100;
    scaled_items = scaled_items < CP_DEFAULT_ITEMS ? CP_DEFAULT_ITEMS
                   : scaled_items > CP_MAX_ITEMS   ? CP_MAX_ITEMS
                                                   : scaled_items;
    int scaled_lines = budget / 40;
    scaled_lines = scaled_lines < CP_DEFAULT_BODY_LINES ? CP_DEFAULT_BODY_LINES
                   : scaled_lines > 300                 ? 300
                                                        : scaled_lines;
    int max_items = json_int(aroot, "max_items", scaled_items, 1, CP_MAX_ITEMS);
    int max_body_lines = json_int(aroot, "max_body_lines", scaled_lines, 5, 400);
    bool dedupe = json_bool(aroot, "dedupe", true);
    bool features = json_bool(aroot, "features", false);
    bool no_ppr = json_bool(aroot, "ablate_ppr", false);
    bool no_text = json_bool(aroot, "ablate_text", false);
    double min_gain = CP_STOP_FRAC;
    yyjson_val *mg = yyjson_obj_get(aroot, "min_gain");
    if (mg && yyjson_is_num(mg)) {
        min_gain = yyjson_get_num(mg);
        min_gain = min_gain < 0.0 ? 0.0 : (min_gain > 1.0 ? 1.0 : min_gain);
    }
    bool no_signatures = json_bool(aroot, "ablate_levels", false);
    const char *fmt = yyjson_get_str(yyjson_obj_get(aroot, "format"));
    bool as_json = fmt && strcmp(fmt, "json") == 0;
    cbm_cpack_session_t *sess = dedupe ? session : NULL;

    cp_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.db = db;
    c.project = project;
    c.root = root_path;
    c.no_ppr = no_ppr;
    c.no_text = no_text;
    c.no_signatures = no_signatures;
    c.term_count = cbm_cpack_tokenize(task, c.terms, CP_MAX_TERMS);
    c.ident_count = extract_idents(task, c.idents, CP_MAX_IDENTS);
    c.cands = calloc(CP_MAX_CANDS, sizeof(cp_cand_t));
    char *task_copy = cp_strdup(task);
    yyjson_doc_free(adoc);
    if (!c.cands || !task_copy) {
        free(c.cands);
        free(task_copy);
        set_err(err, err_size, "context_pack: out of memory");
        return NULL;
    }
    const char *node_sql = "SELECT id, label, name, qualified_name, file_path, start_line, "
                           "end_line FROM nodes WHERE id = ?1";
    const char *out_sql = "SELECT target_id, type FROM edges WHERE source_id = ?1 AND type IN "
                          CP_EDGE_TYPES " LIMIT ?2";
    const char *in_sql = "SELECT source_id, type FROM edges WHERE target_id = ?1 AND type IN "
                         CP_EDGE_TYPES " LIMIT ?2";
    if (sqlite3_prepare_v2(db, node_sql, -1, &c.node_stmt, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db, out_sql, -1, &c.out_stmt, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(db, in_sql, -1, &c.in_stmt, NULL) != SQLITE_OK) {
        ctx_free(&c);
        free(task_copy);
        set_err(err, err_size, "context_pack: store is not queryable");
        return NULL;
    }

    if (seed_candidates(&c) < 0) {
        ctx_free(&c);
        free(task_copy);
        set_err(err, err_size, "context_pack: out of memory");
        return NULL;
    }
    expand_and_rank(&c);

    /* Cost window: the strongest candidates by relevance. */
    cp_order_t *ord = malloc(sizeof(cp_order_t) * (size_t)(c.ncands ? c.ncands : 1));
    int *window = malloc(sizeof(int) * CP_COST_WINDOW);
    if (!ord || !window) {
        free(ord);
        free(window);
        ctx_free(&c);
        free(task_copy);
        set_err(err, err_size, "context_pack: out of memory");
        return NULL;
    }
    for (int i = 0; i < c.ncands; i++) {
        ord[i] = (cp_order_t){i, c.cands[i].rel};
    }
    qsort(ord, (size_t)c.ncands, sizeof(cp_order_t), cmp_order_desc);
    int nwin = 0;
    double max_rel = c.ncands > 0 ? ord[0].key : 0.0;
    for (int i = 0; i < c.ncands && nwin < CP_COST_WINDOW; i++) {
        if (ord[i].key <= 0.0) {
            break;
        }
        window[nwin++] = ord[i].idx;
        cost_candidate(&c, &c.cands[ord[i].idx], max_body_lines, sess);
    }
    free(ord);

    cp_usage_t usage;
    select_greedy(&c, window, nwin, budget, max_items, max_rel, min_gain, &usage);
    cp_cert_t *cert = calloc(1, sizeof(cp_cert_t));
    char *out = NULL;
    if (cert) {
        /* Hard budget: render, measure with a conservative estimate, and drop or
         * downgrade the weakest selected item until the text fits. The JSON form
         * is for tooling and is not budgeted. */
        /* The selection is fitted on the text form in both formats, so the JSON
         * form always describes exactly what an agent would receive. */
        for (int round = 0; round < CP_FIT_MAX_ROUNDS; round++) {
            build_certificate(&c, cert, window, nwin, max_rel, &usage);
            free(out);
            out = render(&c, task_copy, budget, window, nwin, &usage, cert, false, false,
                         max_body_lines);
            if (!out) {
                break;
            }
            int est = cbm_cpack_upper_tokens(strlen(out));
            if (est <= budget || !shrink_weakest(&c, window, nwin, &usage)) {
                patch_estimate(out, est);
                break;
            }
        }
        if (out && as_json) {
            free(out);
            out = render(&c, task_copy, budget, window, nwin, &usage, cert, as_json, features,
                         max_body_lines);
        }
    }
    if (out && sess) {
        for (int w = 0; w < nwin; w++) {
            const cp_cand_t *k = &c.cands[window[w]];
            if (k->level > 0) {
                session_put(sess, session_key(k), k->level);
            }
        }
    }
    free(cert);
    free(window);
    ctx_free(&c);
    free(task_copy);
    if (!out) {
        set_err(err, err_size, "context_pack: out of memory");
    }
    return out;
}

