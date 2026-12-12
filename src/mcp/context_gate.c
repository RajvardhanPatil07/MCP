/*
 * context_gate.c — write-time, cache-safe gating of file reads (see context_gate.h).
 */
#include "mcp/context_gate.h"

#include "cbm.h"
#include "discover/discover.h"
#include "foundation/compat_fs.h"
#include "foundation/platform.h"

#include <yyjson/yyjson.h>

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    GATE_DEFAULT_MIN_TOKENS = 800,
    GATE_MAX_FILE_BYTES = 2 * 1024 * 1024,
    GATE_MAX_TERMS = 96,
    GATE_TERM_LEN = 48,
    GATE_TEXT_FIELD = 2000,
    GATE_PARSE_TIMEOUT_US = 400000,
    GATE_DIFF_CONTEXT = 2,
    GATE_RUN_KEEP_HEAD = 30,
    GATE_RUN_KEEP_TAIL = 4,
    GATE_RUN_MAX = 80,
    GATE_MIN_BODY_BUDGET = 600,
};
#define GATE_DEFAULT_KEEP_SHARE 0.2
#define GATE_MAX_FOCUS_SHARE 0.75
#define GATE_MAX_DIFF_SHARE 0.5
/* A body is shown only when its score reaches both floors. Tuned on the dev
 * transcripts (research/gate/replay.py), frozen before the test split. */
static double GATE_MIN_SCORE = 3.0;
static double GATE_REL_FLOOR = 0.4;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} sbuf_t;

static void sb_reserve(sbuf_t *b, size_t extra) {
    if (b->oom || b->len + extra + 1 <= b->cap) {
        return;
    }
    size_t cap = b->cap ? b->cap : 1024;
    while (cap < b->len + extra + 1) {
        cap *= 2;
    }
    char *n = realloc(b->buf, cap);
    if (!n) {
        b->oom = true;
        return;
    }
    b->buf = n;
    b->cap = cap;
}

static void sb_add(sbuf_t *b, const char *s, size_t n) {
    sb_reserve(b, n);
    if (b->oom) {
        return;
    }
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void sb_str(sbuf_t *b, const char *s) {
    sb_add(b, s, strlen(s));
}

static void sb_fmt(sbuf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_fmt(sbuf_t *b, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        sb_add(b, tmp, (size_t)n);
        return;
    }
    char *big = malloc((size_t)n + 1);
    if (!big) {
        b->oom = true;
        return;
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    sb_add(b, big, (size_t)n);
    free(big);
}

static int cbm_self_exe_path(char *out, size_t n) {
#ifdef __APPLE__
    char buf[4096];
    uint32_t sz = sizeof(buf);
    if (_NSGetExecutablePath(buf, &sz) != 0) {
        return -1;
    }
    char real[4096];
    snprintf(out, n, "%s", realpath(buf, real) ? real : buf);
    return 0;
#elif defined(__linux__)
    ssize_t len = readlink("/proc/self/exe", out, n - 1);
    if (len <= 0) {
        return -1;
    }
    out[len] = '\0';
    return 0;
#else
    (void)out;
    (void)n;
    return -1;
#endif
}

int cbm_gate_estimate_tokens(size_t bytes) {
    return (int)((bytes + 3) / 4);
}

uint64_t cbm_gate_hash(const char *data, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

const char *cbm_gate_mode_name(cbm_gate_mode_t mode) {
    switch (mode) {
    case CBM_GATE_FULL:
        return "full";
    case CBM_GATE_STUB:
        return "unchanged";
    case CBM_GATE_DIFF:
        return "diff";
    case CBM_GATE_FOCUS:
        return "focus";
    case CBM_GATE_PASS:
    default:
        return "pass";
    }
}

static cbm_gate_mode_t mode_from_name(const char *s) {
    if (strcmp(s, "full") == 0) {
        return CBM_GATE_FULL;
    }
    if (strcmp(s, "unchanged") == 0) {
        return CBM_GATE_STUB;
    }
    if (strcmp(s, "diff") == 0) {
        return CBM_GATE_DIFF;
    }
    if (strcmp(s, "focus") == 0) {
        return CBM_GATE_FOCUS;
    }
    return CBM_GATE_PASS;
}

/* Lines of a buffer: starts[i] .. starts[i] + lens[i] (without newline). */
typedef struct {
    const char **starts;
    int *lens;
    int count;
} lines_t;

static bool split_lines(const char *s, size_t len, lines_t *out) {
    int n = 1;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n' && i + 1 < len) {
            n++;
        }
    }
    out->starts = malloc(sizeof(char *) * (size_t)n);
    out->lens = malloc(sizeof(int) * (size_t)n);
    if (!out->starts || !out->lens) {
        free(out->starts);
        free(out->lens);
        return false;
    }
    int k = 0;
    size_t b = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || s[i] == '\n') {
            if (i == len && b == len && k > 0) {
                break;
            }
            size_t e = i;
            if (e > b && s[e - 1] == '\r') {
                e--;
            }
            out->starts[k] = s + b;
            out->lens[k] = (int)(e - b);
            k++;
            b = i + 1;
            if (k == n) {
                break;
            }
        }
    }
    out->count = k;
    return true;
}

static void free_lines(lines_t *l) {
    free(l->starts);
    free(l->lens);
    l->starts = NULL;
    l->lens = NULL;
    l->count = 0;
}

static void sb_line(sbuf_t *b, int lineno, const char *s, int n) {
    sb_fmt(b, "%6d\t", lineno);
    sb_add(b, s, (size_t)n);
    sb_add(b, "\n", 1);
}

static void clean_field(const char *in, char *out, size_t out_size) {
    size_t k = 0;
    for (size_t i = 0; in && in[i] && k + 1 < out_size; i++) {
        char c = in[i];
        out[k++] = (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
    }
    out[k] = '\0';
}

/* ------------------------------------------------------------------ */
/* Directories                                                         */
/* ------------------------------------------------------------------ */

bool cbm_gate_root_dir(char *out, size_t out_size) {
    const char *cache = getenv("CBM_GATE_DIR");
    if (cache && cache[0]) {
        snprintf(out, out_size, "%s", cache);
        return true;
    }
    cache = cbm_resolve_cache_dir();
    if (!cache || !cache[0] || cache[0] == '\x1f') {
        return false;
    }
    int n = snprintf(out, out_size, "%s/gate", cache);
    return n > 0 && (size_t)n < out_size;
}

bool cbm_gate_session_dir(const char *session, char *out, size_t out_size, bool create) {
    char root[1024];
    if (!cbm_gate_root_dir(root, sizeof(root))) {
        return false;
    }
    char name[96];
    size_t k = 0;
    const char *s = session && session[0] ? session : "default";
    for (size_t i = 0; s[i] && k + 1 < sizeof(name) - 20; i++) {
        unsigned char c = (unsigned char)s[i];
        name[k++] = (char)((isalnum(c) || c == '-' || c == '_' || c == '.') ? c : '_');
    }
    name[k] = '\0';
    if (k == 0 || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        snprintf(name, sizeof(name), "s%016llx",
                 (unsigned long long)cbm_gate_hash(s, strlen(s)));
    }
    int n = snprintf(out, out_size, "%s/%s", root, name);
    if (n <= 0 || (size_t)n >= out_size) {
        return false;
    }
    if (create) {
        char snap[1200];
        snprintf(snap, sizeof(snap), "%s/snap", out);
        if (!cbm_mkdir_p(snap, 0700)) {
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Ledger                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    int seq;
    int epoch;
    char kind[12];
    cbm_gate_mode_t mode;
    int tin;
    int tout;
    uint64_t hash;
    long long when;
    char *text; /* path for read/edit, words for prompt/search */
} gate_event_t;

typedef struct {
    gate_event_t *ev;
    int count;
    int epoch; /* current epoch */
} ledger_t;

static void ledger_free(ledger_t *l) {
    for (int i = 0; i < l->count; i++) {
        free(l->ev[i].text);
    }
    free(l->ev);
    memset(l, 0, sizeof(*l));
}

static char *slurp(const char *path, size_t *len_out, size_t max) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || (size_t)size > max) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *buf = malloc((size_t)size + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';
    if (len_out) {
        *len_out = got;
    }
    return buf;
}

static void ledger_load(const char *dir, ledger_t *l) {
    memset(l, 0, sizeof(*l));
    char path[1200];
    snprintf(path, sizeof(path), "%s/events.tsv", dir);
    size_t len = 0;
    char *buf = slurp(path, &len, 64u * 1024u * 1024u);
    if (!buf) {
        return;
    }
    int cap = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *f[9] = {0};
        int nf = 0;
        char *p = line;
        f[nf++] = p;
        while (*p && nf < 9) {
            if (*p == '\t') {
                *p = '\0';
                f[nf++] = p + 1;
            }
            p++;
        }
        if (nf < 9) {
            continue;
        }
        if (l->count == cap) {
            cap = cap ? cap * 2 : 64;
            gate_event_t *n = realloc(l->ev, sizeof(*n) * (size_t)cap);
            if (!n) {
                break;
            }
            l->ev = n;
        }
        gate_event_t *e = &l->ev[l->count];
        memset(e, 0, sizeof(*e));
        e->seq = atoi(f[0]);
        e->epoch = atoi(f[1]);
        snprintf(e->kind, sizeof(e->kind), "%s", f[2]);
        e->mode = mode_from_name(f[3]);
        e->tin = atoi(f[4]);
        e->tout = atoi(f[5]);
        e->hash = strtoull(f[6], NULL, 16);
        e->when = atoll(f[7]);
        e->text = strdup(f[8]);
        if (!e->text) {
            break;
        }
        if (e->epoch > l->epoch) {
            l->epoch = e->epoch;
        }
        l->count++;
    }
    free(buf);
}

static int ledger_append(const char *dir, const ledger_t *l, int epoch, const char *kind,
                         cbm_gate_mode_t mode, int tin, int tout, uint64_t hash,
                         const char *text) {
    char path[1200];
    snprintf(path, sizeof(path), "%s/events.tsv", dir);
    char field[GATE_TEXT_FIELD + 1];
    clean_field(text ? text : "", field, sizeof(field));
    char line[GATE_TEXT_FIELD + 256];
    int seq = l->count ? l->ev[l->count - 1].seq + 1 : 1;
    int n = snprintf(line, sizeof(line), "%d\t%d\t%s\t%s\t%d\t%d\t%016llx\t%lld\t%s\n", seq,
                     epoch, kind, cbm_gate_mode_name(mode), tin, tout, (unsigned long long)hash,
                     (long long)time(NULL), field);
    if (n <= 0) {
        return -1;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) {
        return -1;
    }
    ssize_t w = write(fd, line, (size_t)n);
    close(fd);
    return w == n ? seq : -1;
}

/* Last read of path in the current epoch, or NULL. */
static const gate_event_t *last_read(const ledger_t *l, const char *path) {
    for (int i = l->count - 1; i >= 0; i--) {
        const gate_event_t *e = &l->ev[i];
        if (e->epoch != l->epoch) {
            break;
        }
        if (strcmp(e->kind, "read") == 0 && strcmp(e->text, path) == 0) {
            return e;
        }
    }
    return NULL;
}

/* Last read in the current epoch that gave the agent the whole file (FULL or DIFF
 * on top of a whole copy), so a snapshot of that version describes what it holds. */
static const gate_event_t *last_whole(const ledger_t *l, const char *path) {
    for (int i = l->count - 1; i >= 0; i--) {
        const gate_event_t *e = &l->ev[i];
        if (e->epoch != l->epoch) {
            break;
        }
        if (strcmp(e->kind, "read") != 0 || strcmp(e->text, path) != 0) {
            continue;
        }
        if (e->mode == CBM_GATE_FULL || e->mode == CBM_GATE_DIFF) {
            return e;
        }
        if (e->mode == CBM_GATE_STUB) {
            continue; /* a stub confirms the whole copy before it */
        }
        return NULL; /* FOCUS or a ranged PASS: the agent holds only part */
    }
    return NULL;
}

static bool edited_in_epoch(const ledger_t *l, const char *path) {
    for (int i = l->count - 1; i >= 0; i--) {
        const gate_event_t *e = &l->ev[i];
        if (e->epoch != l->epoch) {
            break;
        }
        if (strcmp(e->kind, "edit") == 0 && strcmp(e->text, path) == 0) {
            return true;
        }
    }
    return false;
}

static void snap_path(const char *dir, uint64_t hash, char *out, size_t n) {
    snprintf(out, n, "%s/snap/%016llx", dir, (unsigned long long)hash);
}

static void snap_write(const char *dir, uint64_t hash, const char *content, size_t len) {
    char path[1200];
    snap_path(dir, hash, path, sizeof(path));
    struct stat st;
    if (stat(path, &st) == 0) {
        return;
    }
    char tmp[1300];
    snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return;
    }
    bool ok = fwrite(content, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    if (ok) {
        rename(tmp, path);
    } else {
        unlink(tmp);
    }
}

/* ------------------------------------------------------------------ */
/* Task terms                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    char w[GATE_TERM_LEN];
    double weight;
} term_t;

typedef struct {
    term_t t[GATE_MAX_TERMS];
    int n;
} terms_t;

static bool stopword(const char *w) {
    static const char *const sw[] = {
        "the",   "and",   "for",    "with",   "that",   "this",  "from",   "into",  "are",
        "was",   "were",  "will",   "would",  "should", "could", "can",    "not",   "but",
        "all",   "any",   "you",    "your",   "our",    "use",   "using",  "used",  "make",
        "add",   "fix",   "file",   "files",  "code",   "line",  "lines",  "please", "need",
        "want",  "also",  "then",   "when",   "what",   "which", "where",  "how",   "why",
        "have",  "has",   "had",    "been",   "does",   "did",   "doing",  "its",   "it's",
        "there", "their", "them",   "they",   "these",  "those", "some",   "more",  "most",
        "other", "only",  "just",   "like",   "into",   "onto",  "over",   "under", "about",
        "after", "before", "same",  "new",    "old",    "get",   "set",    "let",   "var",
        "def",   "func",  "function", "return", "class", "self", "true",   "false", "null",
        "none",  "nil",   "import", "const",  "static", "public", "private", "void", "int",
        "string", "src",  "test",   "tests",  "lib",    "okay",  "sure",   "look",  "see",
        "check", "change", "update", "implement", "support", "work", "working", "now", "one",
        "two",   NULL};
    for (int i = 0; sw[i]; i++) {
        if (strcmp(sw[i], w) == 0) {
            return true;
        }
    }
    return false;
}

static void terms_add(terms_t *ts, const char *w, double weight) {
    size_t n = strlen(w);
    if (n < 3 || n >= GATE_TERM_LEN || stopword(w)) {
        return;
    }
    bool digits = true;
    for (size_t i = 0; i < n; i++) {
        if (!isdigit((unsigned char)w[i])) {
            digits = false;
            break;
        }
    }
    if (digits) {
        return;
    }
    for (int i = 0; i < ts->n; i++) {
        if (strcmp(ts->t[i].w, w) == 0) {
            if (weight > ts->t[i].weight) {
                ts->t[i].weight = weight;
            }
            return;
        }
    }
    if (ts->n >= GATE_MAX_TERMS) {
        return;
    }
    snprintf(ts->t[ts->n].w, GATE_TERM_LEN, "%s", w);
    ts->t[ts->n].weight = weight;
    ts->n++;
}

/* Adds the whole identifier (lowercased) and its camelCase / snake_case parts. */
static void terms_add_text(terms_t *ts, const char *text, double weight) {
    if (!text) {
        return;
    }
    char word[GATE_TERM_LEN * 2];
    size_t k = 0;
    for (size_t i = 0;; i++) {
        unsigned char c = (unsigned char)text[i];
        bool idc = c && (isalnum(c) || c == '_');
        if (idc && k + 1 < sizeof(word)) {
            word[k++] = (char)c;
            continue;
        }
        if (k > 0) {
            word[k] = '\0';
            char low[GATE_TERM_LEN * 2];
            for (size_t j = 0; j <= k; j++) {
                low[j] = (char)tolower((unsigned char)word[j]);
            }
            terms_add(ts, low, weight * 1.5);
            /* parts */
            char part[GATE_TERM_LEN * 2];
            size_t pk = 0;
            for (size_t j = 0; j <= k; j++) {
                char ch = word[j];
                bool boundary = ch == '\0' || ch == '_' ||
                                (j > 0 && isupper((unsigned char)ch) &&
                                 islower((unsigned char)word[j - 1]));
                if (boundary && pk > 0) {
                    part[pk] = '\0';
                    if (strcmp(part, low) != 0) {
                        terms_add(ts, part, weight);
                    }
                    pk = 0;
                }
                if (ch && ch != '_' && pk + 1 < sizeof(part)) {
                    part[pk++] = (char)tolower((unsigned char)ch);
                }
            }
            k = 0;
        }
        if (!c) {
            break;
        }
    }
}

static void collect_terms(const ledger_t *l, const char *extra, terms_t *ts) {
    memset(ts, 0, sizeof(*ts));
    terms_add_text(ts, extra, 2.0);
    int prompts = 0;
    int searches = 0;
    int intents = 0;
    for (int i = l->count - 1; i >= 0; i--) {
        const gate_event_t *e = &l->ev[i];
        if (strcmp(e->kind, "intent") == 0 && intents < 4) {
            terms_add_text(ts, e->text, intents < 2 ? 2.0 : 1.0);
            intents++;
        } else if (strcmp(e->kind, "search") == 0 && searches < 30) {
            terms_add_text(ts, e->text, searches < 8 ? 2.0 : 1.2);
            searches++;
        } else if (strcmp(e->kind, "prompt") == 0 && prompts < 3) {
            terms_add_text(ts, e->text, prompts == 0 ? 1.0 : 0.6);
            prompts++;
        }
    }
}

/* Does text contain w as a whole word (case-insensitive, identifier boundaries)? */
static bool has_word(const char *text, const char *w) {
    if (!text || !w[0]) {
        return false;
    }
    size_t wl = strlen(w);
    for (const char *p = text; *p; p++) {
        if (tolower((unsigned char)*p) != w[0]) {
            continue;
        }
        size_t j = 0;
        while (j < wl && p[j] && tolower((unsigned char)p[j]) == w[j]) {
            j++;
        }
        if (j < wl) {
            continue;
        }
        bool left = p == text || !(isalnum((unsigned char)p[-1]));
        bool right = !(isalnum((unsigned char)p[wl]));
        if (left && right) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* FOCUS rendering                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    int s; /* 1-based */
    int e;
    const char *name;
    const char *label;
    const char *doc;
    const char *body_tokens;
    double score;
    bool leaf;
    bool chosen;
    int tokens;
} gdef_t;

static bool def_label_ok(const char *label) {
    if (!label) {
        return false;
    }
    /* Documents (Section) are read for their prose and edited often: whole file. */
    static const char *const skip[] = {"Module", "Variable", "Field",   "File",    "Folder",
                                       "Section", "Import",  "Package", "Project", NULL};
    for (int i = 0; skip[i]; i++) {
        if (strcmp(label, skip[i]) == 0) {
            return false;
        }
    }
    return true;
}

static int cmp_def_start(const void *a, const void *b) {
    const gdef_t *x = a;
    const gdef_t *y = b;
    if (x->s != y->s) {
        return x->s - y->s;
    }
    return y->e - x->e;
}

static int lines_tokens(const lines_t *L, int s, int e) {
    size_t bytes = 0;
    for (int i = s; i <= e && i <= L->count; i++) {
        bytes += (size_t)L->lens[i - 1] + 8;
    }
    return cbm_gate_estimate_tokens(bytes);
}

static double score_def(const gdef_t *d, const terms_t *ts, const int *term_df, int ndefs) {
    if (!d->name) {
        return 0;
    }
    char low[256];
    size_t k = 0;
    for (; d->name[k] && k + 1 < sizeof(low); k++) {
        low[k] = (char)tolower((unsigned char)d->name[k]);
    }
    low[k] = '\0';
    terms_t parts;
    memset(&parts, 0, sizeof(parts));
    terms_add_text(&parts, d->name, 1.0);
    double score = 0;
    for (int i = 0; i < ts->n; i++) {
        const term_t *t = &ts->t[i];
        double idf = 1.0;
        if (ndefs >= 4 && term_df[i] * 2 > ndefs) {
            idf = 0.2;
        }
        if (strcmp(t->w, low) == 0) {
            score += 6.0 * t->weight;
            continue;
        }
        bool part = false;
        for (int j = 0; j < parts.n; j++) {
            if (strcmp(parts.t[j].w, t->w) == 0) {
                part = true;
                break;
            }
        }
        if (part) {
            score += 3.0 * t->weight * idf;
        } else if (has_word(d->doc, t->w) || has_word(d->body_tokens, t->w)) {
            score += 1.0 * t->weight * idf;
        }
    }
    return score;
}

/* One kept-line plan: 0 = hidden, 1 = shown, 2 = hidden with a marker at this line. */
static void render_focus(const lines_t *L, gdef_t *defs, int nd, const char *path, int tin,
                         sbuf_t *out, int *shown_defs, char *names, size_t names_size) {
    int n = L->count;
    unsigned char *keep = calloc((size_t)n + 2, 1);
    int *marker_def = malloc(sizeof(int) * ((size_t)n + 2));
    if (!keep || !marker_def) {
        free(keep);
        free(marker_def);
        out->oom = true;
        return;
    }
    for (int i = 0; i <= n + 1; i++) {
        marker_def[i] = -1;
    }
    /* Lines outside every leaf definition are shown. */
    for (int i = 1; i <= n; i++) {
        keep[i] = 1;
    }
    for (int d = 0; d < nd; d++) {
        if (!defs[d].leaf) {
            continue;
        }
        if (defs[d].chosen) {
            continue;
        }
        int s = defs[d].s;
        int e = defs[d].e < n ? defs[d].e : n;
        /* keep the signature: the first line, plus continuation lines up to a ':' or '{' */
        int sig_end = s;
        for (int i = s; i <= e && i < s + 4; i++) {
            sig_end = i;
            const char *t = L->starts[i - 1];
            int tl = L->lens[i - 1];
            while (tl > 0 && isspace((unsigned char)t[tl - 1])) {
                tl--;
            }
            if (tl > 0 && (t[tl - 1] == ':' || t[tl - 1] == '{' || t[tl - 1] == ';' ||
                           t[tl - 1] == ')')) {
                break;
            }
        }
        for (int i = sig_end + 1; i <= e; i++) {
            keep[i] = 0;
        }
        if (sig_end < e) {
            keep[sig_end + 1] = 2;
            marker_def[sig_end + 1] = d;
        }
    }
    /* Compress long runs of shown lines that are not part of a chosen body. */
    unsigned char *in_chosen = calloc((size_t)n + 2, 1);
    if (in_chosen) {
        for (int d = 0; d < nd; d++) {
            if (defs[d].leaf && defs[d].chosen) {
                for (int i = defs[d].s; i <= defs[d].e && i <= n; i++) {
                    in_chosen[i] = 1;
                }
            }
        }
        int i = 1;
        while (i <= n) {
            if (keep[i] != 1 || in_chosen[i]) {
                i++;
                continue;
            }
            int j = i;
            while (j + 1 <= n && keep[j + 1] == 1 && !in_chosen[j + 1]) {
                j++;
            }
            if (j - i + 1 > GATE_RUN_MAX) {
                for (int x = i + GATE_RUN_KEEP_HEAD; x <= j - GATE_RUN_KEEP_TAIL; x++) {
                    keep[x] = 0;
                }
                keep[i + GATE_RUN_KEEP_HEAD] = 3; /* plain-range marker */
            }
            i = j + 1;
        }
        free(in_chosen);
    }

    int shown = 0;
    size_t nk = 0;
    names[0] = '\0';
    for (int d = 0; d < nd; d++) {
        if (defs[d].leaf && defs[d].chosen) {
            shown++;
            if (defs[d].name && nk + strlen(defs[d].name) + 4 < names_size && shown <= 6) {
                int w = snprintf(names + nk, names_size - nk, "%s%s", nk ? ", " : "",
                                 defs[d].name);
                if (w > 0 && (size_t)w < names_size - nk) {
                    nk += (size_t)w;
                }
            }
        }
    }
    *shown_defs = shown;
    int leaves = 0;
    for (int d = 0; d < nd; d++) {
        leaves += defs[d].leaf ? 1 : 0;
    }

    sb_fmt(out,
           "[context gate] %s: %d lines, about %d tokens. Shown: imports and top-level code, "
           "the full body of %d of %d definitions",
           path, n, tin, shown, leaves);
    if (shown > 0) {
        sb_fmt(out, " (%s%s)", names, shown > 6 ? ", ..." : "");
    }
    sb_str(out, ", and the first line of each other definition with its line range. Line "
                "numbers are the file's own. To see hidden lines, read with offset and limit; "
                "reading the whole file again returns all of it.\n\n");
    for (int i = 1; i <= n; i++) {
        if (keep[i] == 1) {
            sb_line(out, i, L->starts[i - 1], L->lens[i - 1]);
        } else if (keep[i] == 2) {
            int d = marker_def[i];
            int e = defs[d].e < n ? defs[d].e : n;
            sb_fmt(out, "      \t    ... lines %d-%d hidden (%d lines, about %d tokens)\n", i, e,
                   e - i + 1, lines_tokens(L, i, e));
        } else if (keep[i] == 3) {
            int j = i;
            while (j + 1 <= n && keep[j + 1] == 0) {
                j++;
            }
            sb_fmt(out, "      \t... lines %d-%d hidden (%d lines)\n", i, j, j - i + 1);
        }
    }
    free(keep);
    free(marker_def);
}

/* Returns true and fills res when a FOCUS view is worth sending. */
static bool try_focus(const cbm_gate_req_t *req, const ledger_t *l, const lines_t *L, int tin,
                      cbm_gate_res_t *res) {
    CBMLanguage lang = cbm_language_for_filename(req->path);
    if (lang == CBM_LANG_COUNT) {
        const char *dot = strrchr(req->path, '.');
        lang = cbm_language_for_extension(dot ? dot : "");
    }
    if (lang == CBM_LANG_COUNT || lang == CBM_LANG_PDF) {
        snprintf(res->reason, sizeof(res->reason), "no parser for this file type");
        return false;
    }
    const char *slash = strrchr(req->path, '/');
    CBMFileResult *fr = cbm_extract_file(req->content, (int)req->len, lang, "gate",
                                         slash ? slash + 1 : req->path, GATE_PARSE_TIMEOUT_US,
                                         NULL, NULL);
    if (!fr) {
        snprintf(res->reason, sizeof(res->reason), "parse failed");
        return false;
    }
    int cap = fr->defs.count;
    gdef_t *defs = calloc((size_t)(cap > 0 ? cap : 1), sizeof(gdef_t));
    if (!defs) {
        cbm_free_result(fr);
        return false;
    }
    int nd = 0;
    for (int i = 0; i < fr->defs.count; i++) {
        const CBMDefinition *d = &fr->defs.items[i];
        if (!def_label_ok(d->label) || d->start_line == 0 || d->end_line < d->start_line) {
            continue;
        }
        if ((int)d->start_line > L->count) {
            continue;
        }
        defs[nd].s = (int)d->start_line;
        defs[nd].e = (int)d->end_line > L->count ? L->count : (int)d->end_line;
        defs[nd].name = d->name;
        defs[nd].label = d->label;
        defs[nd].doc = d->docstring;
        defs[nd].body_tokens = d->body_tokens;
        nd++;
    }
    qsort(defs, (size_t)nd, sizeof(gdef_t), cmp_def_start);
    /* drop duplicate spans */
    int w = 0;
    for (int i = 0; i < nd; i++) {
        if (w > 0 && defs[w - 1].s == defs[i].s && defs[w - 1].e == defs[i].e) {
            continue;
        }
        defs[w++] = defs[i];
    }
    nd = w;
    for (int i = 0; i < nd; i++) {
        defs[i].leaf = true;
        for (int j = 0; j < nd; j++) {
            if (j != i && defs[j].s >= defs[i].s && defs[j].e <= defs[i].e &&
                (defs[j].s != defs[i].s || defs[j].e != defs[i].e)) {
                defs[i].leaf = false;
                break;
            }
        }
        defs[i].tokens = lines_tokens(L, defs[i].s, defs[i].e);
    }
    int leaves = 0;
    for (int i = 0; i < nd; i++) {
        leaves += defs[i].leaf ? 1 : 0;
    }
    res->defs_total = leaves;
    if (leaves < 2) {
        snprintf(res->reason, sizeof(res->reason), "fewer than two definitions");
        free(defs);
        cbm_free_result(fr);
        return false;
    }

    terms_t ts;
    collect_terms(l, req->extra_terms, &ts);
    int df[GATE_MAX_TERMS] = {0};
    for (int t = 0; t < ts.n; t++) {
        for (int i = 0; i < nd; i++) {
            if (defs[i].leaf && (has_word(defs[i].body_tokens, ts.t[t].w) ||
                                 (defs[i].name && has_word(defs[i].name, ts.t[t].w)))) {
                df[t]++;
            }
        }
    }
    for (int i = 0; i < nd; i++) {
        defs[i].score = defs[i].leaf ? score_def(&defs[i], &ts, df, leaves) : 0;
    }
    double share = req->keep_share > 0 ? req->keep_share : GATE_DEFAULT_KEEP_SHARE;
    int budget = (int)(share * tin);
    if (budget < GATE_MIN_BODY_BUDGET) {
        budget = GATE_MIN_BODY_BUDGET;
    }
    int used = 0;
    int chosen = 0;
    double top_score = -1;
    for (;;) {
        int best = -1;
        for (int i = 0; i < nd; i++) {
            if (!defs[i].leaf || defs[i].chosen || defs[i].score <= 0) {
                continue;
            }
            if (best < 0 || defs[i].score > defs[best].score ||
                (defs[i].score == defs[best].score && defs[i].s < defs[best].s)) {
                best = i;
            }
        }
        if (best < 0) {
            break;
        }
        if (top_score < 0) {
            top_score = defs[best].score;
        }
        if (defs[best].score < GATE_MIN_SCORE || defs[best].score < GATE_REL_FLOOR * top_score) {
            break;
        }
        bool fits = used + defs[best].tokens <= budget;
        bool must = chosen == 0 && defs[best].tokens <= (int)(0.6 * tin);
        if (fits || must) {
            defs[best].chosen = true;
            used += defs[best].tokens;
            chosen++;
        } else {
            defs[best].score = -1; /* skip: does not fit */
        }
    }
    bool doc_only = true;
    for (int i = 0; i < nd; i++) {
        if (defs[i].leaf && (!defs[i].label || strcmp(defs[i].label, "Section") != 0)) {
            doc_only = false;
            break;
        }
    }
    /* A document is read for its prose: an outline alone is only worth sending when
     * a section matches the task. */
    if ((req->require_match || doc_only) && chosen == 0) {
        snprintf(res->reason, sizeof(res->reason), "no definition matches the task terms");
        free(defs);
        cbm_free_result(fr);
        return false;
    }
    sbuf_t out = {0};
    char names[256];
    int shown = 0;
    render_focus(L, defs, nd, req->path, tin, &out, &shown, names, sizeof(names));
    free(defs);
    cbm_free_result(fr);
    if (out.oom || !out.buf) {
        free(out.buf);
        return false;
    }
    int tout = cbm_gate_estimate_tokens(out.len);
    if (tout > (int)(GATE_MAX_FOCUS_SHARE * tin)) {
        snprintf(res->reason, sizeof(res->reason), "focus view would save too little");
        free(out.buf);
        return false;
    }
    res->mode = CBM_GATE_FOCUS;
    res->text = out.buf;
    res->tokens_out = tout;
    res->defs_full = shown;
    snprintf(res->reason, sizeof(res->reason), "first read of a large file: %d of %d bodies",
             shown, leaves);
    return true;
}

/* ------------------------------------------------------------------ */
/* DIFF rendering (Myers, on the part between common prefix/suffix)    */
/* ------------------------------------------------------------------ */

typedef struct {
    char op; /* '=', '-', '+' */
    int a;   /* 1-based old line (for '=' and '-') */
    int b;   /* 1-based new line (for '=' and '+') */
} dop_t;

static bool line_eq(const lines_t *A, int i, const lines_t *B, int j) {
    return A->lens[i] == B->lens[j] && memcmp(A->starts[i], B->starts[j], (size_t)A->lens[i]) == 0;
}

/* Edit script between A[a0..a1) and B[b0..b1); appends to ops. false if too costly. */
static bool myers(const lines_t *A, int a0, int a1, const lines_t *B, int b0, int b1, dop_t **ops,
                  int *nops, int *capops) {
    int N = a1 - a0;
    int M = b1 - b0;
    int MAX = N + M;
    int dmax = MAX;
    long long budget = 30000000LL;
    if ((long long)(2 * MAX + 1) * (dmax + 1) > budget) {
        dmax = (int)(budget / (2 * MAX + 1)) - 1;
    }
    if (dmax < 0) {
        return false;
    }
    int width = 2 * MAX + 1;
    int *v = calloc((size_t)width, sizeof(int));
    int **trace = calloc((size_t)dmax + 1, sizeof(int *));
    if (!v || !trace) {
        free(v);
        free(trace);
        return false;
    }
    int found = -1;
    for (int d = 0; d <= dmax && found < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[k - 1 + MAX] < v[k + 1 + MAX])) {
                x = v[k + 1 + MAX];
            } else {
                x = v[k - 1 + MAX] + 1;
            }
            int y = x - k;
            while (x < N && y < M && line_eq(A, a0 + x, B, b0 + y)) {
                x++;
                y++;
            }
            v[k + MAX] = x;
            if (x >= N && y >= M) {
                found = d;
                break;
            }
        }
        trace[d] = malloc(sizeof(int) * (size_t)width);
        if (!trace[d]) {
            break;
        }
        memcpy(trace[d], v, sizeof(int) * (size_t)width);
    }
    bool ok = found >= 0 && trace[found];
    if (ok) {
        /* backtrack into a reversed list */
        int cnt = 0;
        int cap = N + M + 1;
        dop_t *rev = malloc(sizeof(dop_t) * (size_t)cap);
        if (!rev) {
            ok = false;
        } else {
            int x = N;
            int y = M;
            for (int d = found; d >= 0; d--) {
                int *vd = d > 0 ? trace[d - 1] : NULL;
                int k = x - y;
                int pk;
                if (d == 0) {
                    pk = 0;
                } else if (k == -d || (k != d && vd[k - 1 + MAX] < vd[k + 1 + MAX])) {
                    pk = k + 1;
                } else {
                    pk = k - 1;
                }
                int px = d > 0 ? vd[pk + MAX] : 0;
                int py = px - pk;
                while (x > px && y > py) {
                    rev[cnt++] = (dop_t){'=', a0 + x, b0 + y};
                    x--;
                    y--;
                }
                if (d > 0) {
                    if (x == px) {
                        rev[cnt++] = (dop_t){'+', 0, b0 + y};
                        y--;
                    } else {
                        rev[cnt++] = (dop_t){'-', a0 + x, 0};
                        x--;
                    }
                }
            }
            if (*nops + cnt > *capops) {
                int nc = *capops ? *capops : 256;
                while (nc < *nops + cnt) {
                    nc *= 2;
                }
                dop_t *n2 = realloc(*ops, sizeof(dop_t) * (size_t)nc);
                if (!n2) {
                    ok = false;
                } else {
                    *ops = n2;
                    *capops = nc;
                }
            }
            if (ok) {
                for (int i = cnt - 1; i >= 0; i--) {
                    (*ops)[(*nops)++] = rev[i];
                }
            }
            free(rev);
        }
    }
    for (int d = 0; d <= dmax; d++) {
        free(trace[d]);
    }
    free(trace);
    free(v);
    return ok;
}

static bool render_diff(const lines_t *A, const lines_t *B, const char *path, int seq, int tin,
                        sbuf_t *out, int *changed) {
    int pre = 0;
    while (pre < A->count && pre < B->count && line_eq(A, pre, B, pre)) {
        pre++;
    }
    int suf = 0;
    while (suf < A->count - pre && suf < B->count - pre &&
           line_eq(A, A->count - 1 - suf, B, B->count - 1 - suf)) {
        suf++;
    }
    dop_t *ops = NULL;
    int nops = 0;
    int capops = 0;
    if (!myers(A, pre, A->count - suf, B, pre, B->count - suf, &ops, &nops, &capops)) {
        free(ops);
        return false;
    }
    /* Ops cover the middle; build hunks with context from the surrounding equal lines. */
    int nchg = 0;
    for (int i = 0; i < nops; i++) {
        nchg += ops[i].op != '=' ? 1 : 0;
    }
    *changed = nchg;
    sb_fmt(out,
           "[context gate] %s changed since you last read all of it (read #%d). Only the "
           "changes are shown (whole file: %d lines, about %d tokens). Line numbers are the "
           "current file's. '+' lines are new, '-' lines were removed. Reading the whole file "
           "again returns all of it.\n",
           path, seq, B->count, tin);
    if (nchg == 0) {
        sb_str(out, "\n(only whitespace at the line ends changed)\n");
        free(ops);
        return true;
    }
    /* full op list: prefix '=' + ops + suffix '=' (indices only as needed) */
    int total = pre + nops + suf;
    int i = 0;
    while (i < total) {
        /* find next change */
        int c = i;
        while (c < total) {
            int oi = c - pre;
            if (oi >= 0 && oi < nops && ops[oi].op != '=') {
                break;
            }
            c++;
        }
        if (c >= total) {
            break;
        }
        int hs = c - GATE_DIFF_CONTEXT < i ? i : c - GATE_DIFF_CONTEXT;
        int he = c;
        /* extend hunk while changes are within 2*context */
        for (;;) {
            int nxt = he + 1;
            int gap = 0;
            while (nxt < total) {
                int oi = nxt - pre;
                bool chg = oi >= 0 && oi < nops && ops[oi].op != '=';
                if (chg) {
                    break;
                }
                gap++;
                nxt++;
            }
            if (nxt < total && gap <= 2 * GATE_DIFF_CONTEXT) {
                he = nxt;
            } else {
                break;
            }
        }
        int end = he + GATE_DIFF_CONTEXT;
        if (end >= total) {
            end = total - 1;
        }
        sb_str(out, "\n@@\n");
        for (int x = hs; x <= end; x++) {
            int oi = x - pre;
            if (oi < 0) {
                sb_fmt(out, "%6d\t  ", x + 1);
                sb_add(out, B->starts[x], (size_t)B->lens[x]);
                sb_str(out, "\n");
            } else if (oi >= nops) {
                int bline = B->count - (total - x) + 1;
                sb_fmt(out, "%6d\t  ", bline);
                sb_add(out, B->starts[bline - 1], (size_t)B->lens[bline - 1]);
                sb_str(out, "\n");
            } else {
                dop_t o = ops[oi];
                if (o.op == '-') {
                    sb_str(out, "      \t- ");
                    sb_add(out, A->starts[o.a - 1], (size_t)A->lens[o.a - 1]);
                } else {
                    sb_fmt(out, "%6d\t%c ", o.b, o.op == '+' ? '+' : ' ');
                    sb_add(out, B->starts[o.b - 1], (size_t)B->lens[o.b - 1]);
                }
                sb_str(out, "\n");
            }
        }
        i = end + 1;
    }
    free(ops);
    return !out->oom;
}

/* ------------------------------------------------------------------ */
/* The decision                                                        */
/* ------------------------------------------------------------------ */

void cbm_gate_res_free(cbm_gate_res_t *res) {
    if (res) {
        free(res->text);
        res->text = NULL;
    }
}

static void gate_env_tuning(cbm_gate_req_t *r) {
    const char *v;
    if ((v = getenv("CBM_GATE_MIN_SCORE")) && v[0]) {
        GATE_MIN_SCORE = atof(v);
    }
    if ((v = getenv("CBM_GATE_REL_FLOOR")) && v[0]) {
        GATE_REL_FLOOR = atof(v);
    }
    if ((v = getenv("CBM_GATE_KEEP_SHARE")) && v[0] && r->keep_share <= 0) {
        r->keep_share = atof(v);
    }
    if ((v = getenv("CBM_GATE_MIN_TOKENS")) && v[0] && r->min_tokens <= 0) {
        r->min_tokens = atoi(v);
    }
    if ((v = getenv("CBM_GATE_REQUIRE_MATCH")) && v[0]) {
        r->require_match = v[0] == '1';
    }
}

int cbm_gate_view(const char *dir, const cbm_gate_req_t *req_in, cbm_gate_res_t *res) {
    memset(res, 0, sizeof(*res));
    if (!req_in) {
        return -1;
    }
    cbm_gate_req_t req_copy = *req_in;
    gate_env_tuning(&req_copy);
    const cbm_gate_req_t *req = &req_copy;
    if (!dir || !req || !req->path || !req->content) {
        return -1;
    }
    ledger_t l;
    ledger_load(dir, &l);
    uint64_t hash = cbm_gate_hash(req->content, req->len);
    lines_t L = {0};
    if (!split_lines(req->content, req->len, &L)) {
        ledger_free(&l);
        return -1;
    }
    int file_tokens = lines_tokens(&L, 1, L.count);
    bool ranged = req->limit > 0 || req->offset > 1;
    /* A range from line 1 that covers the whole file is a whole-file read
     * (agents often read a file as sed -n '1,400p'). */
    if (ranged && req->offset <= 1 && req->limit >= L.count) {
        ranged = false;
    }
    res->tokens_in = file_tokens;
    res->tokens_out = file_tokens;
    res->mode = CBM_GATE_FULL;
    int min_tokens = req->min_tokens > 0 ? req->min_tokens : GATE_DEFAULT_MIN_TOKENS;
    const gate_event_t *prev = last_read(&l, req->path);

    char range_key[2300];
    range_key[0] = '\0';
    if (ranged) {
        int s = req->offset > 0 ? req->offset : 1;
        int e = req->limit > 0 ? s + req->limit - 1 : L.count;
        if (e > L.count) {
            e = L.count;
        }
        int t = lines_tokens(&L, s, e);
        res->mode = CBM_GATE_PASS;
        res->tokens_in = t;
        res->tokens_out = t;
        snprintf(res->reason, sizeof(res->reason), "ranged read");
        snprintf(range_key, sizeof(range_key), "%s#L%d-%d", req->path, s, e);
        /* The agent already holds these lines unchanged: the whole file, or this exact
         * range, delivered since the last compaction and not asked again since. */
        const gate_event_t *whole = last_whole(&l, req->path);
        const gate_event_t *same = last_read(&l, range_key);
        int held_seq = 0;
        if (whole && whole->hash == hash) {
            held_seq = whole->seq;
        } else if (same && same->hash == hash && same->mode == CBM_GATE_PASS) {
            held_seq = same->seq;
        }
        bool reasked = same && same->mode == CBM_GATE_STUB && same->hash == hash;
        if (held_seq > 0 && t > 60 && !reasked) {
            sbuf_t b = {0};
            sb_fmt(&b,
                   "[context gate] Lines %d-%d of %s are unchanged since you read them (read "
                   "#%d). That output is still current. If it is no longer in your context, read "
                   "the same lines again and they will be returned.\n",
                   s, e, req->path, held_seq);
            if (!b.oom) {
                res->mode = CBM_GATE_STUB;
                res->text = b.buf;
                res->tokens_out = cbm_gate_estimate_tokens(b.len);
                snprintf(res->reason, sizeof(res->reason), "range unchanged since read #%d",
                         held_seq);
            } else {
                free(b.buf);
            }
        }
    } else if (req->len > GATE_MAX_FILE_BYTES) {
        res->mode = CBM_GATE_PASS;
        snprintf(res->reason, sizeof(res->reason), "file too large to gate");
    } else if (prev && (prev->mode == CBM_GATE_STUB || prev->mode == CBM_GATE_FOCUS) &&
               prev->hash == hash) {
        snprintf(res->reason, sizeof(res->reason), "asked again after a %s view: whole file",
                 cbm_gate_mode_name(prev->mode));
    } else {
        const gate_event_t *whole = last_whole(&l, req->path);
        if (whole && whole->hash == hash) {
            sbuf_t b = {0};
            sb_fmt(&b,
                   "[context gate] %s is unchanged since you read it (read #%d, %d lines). "
                   "That output is still current. If it is no longer in your context, read the "
                   "file again and the whole file will be returned.\n",
                   req->path, whole->seq, L.count);
            if (!b.oom) {
                res->mode = CBM_GATE_STUB;
                res->text = b.buf;
                res->tokens_out = cbm_gate_estimate_tokens(b.len);
                snprintf(res->reason, sizeof(res->reason), "unchanged since read #%d",
                         whole->seq);
            } else {
                free(b.buf);
            }
        } else if (whole) {
            char sp[1200];
            snap_path(dir, whole->hash, sp, sizeof(sp));
            size_t olen = 0;
            char *old = slurp(sp, &olen, GATE_MAX_FILE_BYTES);
            lines_t A = {0};
            if (old && split_lines(old, olen, &A)) {
                sbuf_t b = {0};
                int changed = 0;
                if (render_diff(&A, &L, req->path, whole->seq, file_tokens, &b, &changed)) {
                    int t = cbm_gate_estimate_tokens(b.len);
                    if (t <= (int)(GATE_MAX_DIFF_SHARE * file_tokens) && t + 40 < file_tokens) {
                        res->mode = CBM_GATE_DIFF;
                        res->text = b.buf;
                        res->tokens_out = t;
                        b.buf = NULL;
                        snprintf(res->reason, sizeof(res->reason),
                                 "changed since read #%d: %d changed lines", whole->seq, changed);
                    } else {
                        snprintf(res->reason, sizeof(res->reason), "large change: whole file");
                    }
                }
                free(b.buf);
                free_lines(&A);
            } else {
                snprintf(res->reason, sizeof(res->reason), "changed; no snapshot: whole file");
            }
            free(old);
        } else if (file_tokens < min_tokens) {
            snprintf(res->reason, sizeof(res->reason), "small file");
        } else if (edited_in_epoch(&l, req->path)) {
            snprintf(res->reason, sizeof(res->reason), "edited in this session: whole file");
        } else if (!try_focus(req, &l, &L, file_tokens, res)) {
            res->mode = CBM_GATE_FULL;
            res->tokens_out = file_tokens;
        }
    }

    if (!req->dry_run) {
        cbm_mkdir_p(dir, 0700);
        if (res->mode == CBM_GATE_FULL || res->mode == CBM_GATE_DIFF) {
            char snapdir[1200];
            snprintf(snapdir, sizeof(snapdir), "%s/snap", dir);
            cbm_mkdir_p(snapdir, 0700);
            snap_write(dir, hash, req->content, req->len);
        }
        ledger_append(dir, &l, l.epoch, "read", res->mode, res->tokens_in, res->tokens_out, hash,
                      range_key[0] ? range_key : req->path);
    }
    free_lines(&L);
    ledger_free(&l);
    return 0;
}

int cbm_gate_note(const char *dir, const char *kind, const char *text) {
    if (!dir || !kind) {
        return -1;
    }
    if (strcmp(kind, "prompt") != 0 && strcmp(kind, "search") != 0 &&
        strcmp(kind, "intent") != 0 &&
        strcmp(kind, "edit") != 0 && strcmp(kind, "reset") != 0) {
        return -1;
    }
    if (!cbm_mkdir_p(dir, 0700)) {
        return -1;
    }
    ledger_t l;
    ledger_load(dir, &l);
    int epoch = l.epoch + (strcmp(kind, "reset") == 0 ? 1 : 0);
    int rc = ledger_append(dir, &l, epoch, kind, CBM_GATE_PASS, 0, 0, 0, text) > 0 ? 0 : -1;
    ledger_free(&l);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int reads;
    long long tin;
    long long tout;
    int by_mode[5];
    long long saved_by_mode[5];
    int escalations;
    int edits;
    int prompts;
    int resets;
    long long first;
    long long last;
} gate_totals_t;

static void totals_of(const ledger_t *l, gate_totals_t *t) {
    memset(t, 0, sizeof(*t));
    for (int i = 0; i < l->count; i++) {
        const gate_event_t *e = &l->ev[i];
        if (!t->first || e->when < t->first) {
            t->first = e->when;
        }
        if (e->when > t->last) {
            t->last = e->when;
        }
        if (strcmp(e->kind, "read") == 0) {
            t->reads++;
            t->tin += e->tin;
            t->tout += e->tout;
            t->by_mode[e->mode]++;
            t->saved_by_mode[e->mode] += e->tin - e->tout;
            /* escalation: whole file right after a stub or focus of the same version */
            if (e->mode == CBM_GATE_FULL) {
                for (int j = i - 1; j >= 0; j--) {
                    const gate_event_t *p = &l->ev[j];
                    if (strcmp(p->kind, "read") == 0 && strcmp(p->text, e->text) == 0) {
                        if ((p->mode == CBM_GATE_STUB || p->mode == CBM_GATE_FOCUS) &&
                            p->hash == e->hash && p->epoch == e->epoch) {
                            t->escalations++;
                        }
                        break;
                    }
                }
            }
        } else if (strcmp(e->kind, "edit") == 0) {
            t->edits++;
        } else if (strcmp(e->kind, "prompt") == 0) {
            t->prompts++;
        } else if (strcmp(e->kind, "reset") == 0) {
            t->resets++;
        }
    }
}

static void add_totals(yyjson_mut_doc *d, yyjson_mut_val *o, const gate_totals_t *t) {
    yyjson_mut_obj_add_int(d, o, "reads", t->reads);
    yyjson_mut_obj_add_int(d, o, "tokens_in", t->tin);
    yyjson_mut_obj_add_int(d, o, "tokens_out", t->tout);
    yyjson_mut_obj_add_int(d, o, "tokens_saved", t->tin - t->tout);
    yyjson_mut_obj_add_int(d, o, "escalations", t->escalations);
    yyjson_mut_obj_add_int(d, o, "edits", t->edits);
    yyjson_mut_obj_add_int(d, o, "prompts", t->prompts);
    yyjson_mut_obj_add_int(d, o, "compactions", t->resets);
    yyjson_mut_obj_add_int(d, o, "first_seen", t->first);
    yyjson_mut_obj_add_int(d, o, "last_seen", t->last);
    yyjson_mut_val *m = yyjson_mut_obj(d);
    for (int k = 0; k < 5; k++) {
        yyjson_mut_val *mo = yyjson_mut_obj(d);
        yyjson_mut_obj_add_int(d, mo, "count", t->by_mode[k]);
        yyjson_mut_obj_add_int(d, mo, "tokens_saved", t->saved_by_mode[k]);
        yyjson_mut_obj_add_val(d, m, cbm_gate_mode_name((cbm_gate_mode_t)k), mo);
    }
    yyjson_mut_obj_add_val(d, o, "modes", m);
}

char *cbm_gate_session_json(const char *dir, int max_events) {
    ledger_t l;
    ledger_load(dir, &l);
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        ledger_free(&l);
        return NULL;
    }
    yyjson_mut_val *root = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, root);
    const char *slash = strrchr(dir, '/');
    yyjson_mut_obj_add_strcpy(d, root, "session", slash ? slash + 1 : dir);
    gate_totals_t t;
    totals_of(&l, &t);
    add_totals(d, root, &t);
    yyjson_mut_val *arr = yyjson_mut_arr(d);
    int start = max_events > 0 && l.count > max_events ? l.count - max_events : 0;
    for (int i = l.count - 1; i >= start; i--) {
        const gate_event_t *e = &l.ev[i];
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_int(d, o, "seq", e->seq);
        yyjson_mut_obj_add_int(d, o, "epoch", e->epoch);
        yyjson_mut_obj_add_strcpy(d, o, "kind", e->kind);
        if (strcmp(e->kind, "read") == 0) {
            yyjson_mut_obj_add_strcpy(d, o, "mode", cbm_gate_mode_name(e->mode));
            yyjson_mut_obj_add_int(d, o, "tokens_in", e->tin);
            yyjson_mut_obj_add_int(d, o, "tokens_out", e->tout);
        }
        yyjson_mut_obj_add_int(d, o, "time", e->when);
        char trunc[201];
        clean_field(e->text, trunc, sizeof(trunc));
        yyjson_mut_obj_add_strcpy(d, o, strcmp(e->kind, "read") == 0 ||
                                                strcmp(e->kind, "edit") == 0
                                            ? "path"
                                            : "text",
                                  trunc);
        yyjson_mut_arr_append(arr, o);
    }
    yyjson_mut_obj_add_val(d, root, "events", arr);
    char *json = yyjson_mut_write(d, 0, NULL);
    yyjson_mut_doc_free(d);
    ledger_free(&l);
    return json;
}

typedef struct {
    char name[128];
    long long last;
} sess_ent_t;

static int cmp_sess(const void *a, const void *b) {
    const sess_ent_t *x = a;
    const sess_ent_t *y = b;
    return (y->last > x->last) - (y->last < x->last);
}

char *cbm_gate_sessions_json(int max_sessions) {
    char root[1024];
    if (!cbm_gate_root_dir(root, sizeof(root))) {
        return NULL;
    }
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        return NULL;
    }
    yyjson_mut_val *obj = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, obj);
    yyjson_mut_val *arr = yyjson_mut_arr(d);
    gate_totals_t all;
    memset(&all, 0, sizeof(all));
    DIR *dh = opendir(root);
    sess_ent_t *ents = NULL;
    int n = 0;
    int cap = 0;
    if (dh) {
        struct dirent *de;
        while ((de = readdir(dh)) != NULL) {
            if (de->d_name[0] == '.') {
                continue;
            }
            char p[1400];
            snprintf(p, sizeof(p), "%s/%s/events.tsv", root, de->d_name);
            struct stat st;
            if (stat(p, &st) != 0) {
                continue;
            }
            if (n == cap) {
                cap = cap ? cap * 2 : 32;
                sess_ent_t *ne = realloc(ents, sizeof(*ne) * (size_t)cap);
                if (!ne) {
                    break;
                }
                ents = ne;
            }
            snprintf(ents[n].name, sizeof(ents[n].name), "%s", de->d_name);
            ents[n].last = (long long)st.st_mtime;
            n++;
        }
        closedir(dh);
    }
    if (n > 1) {
        qsort(ents, (size_t)n, sizeof(*ents), cmp_sess);
    }
    for (int i = 0; i < n; i++) {
        char sd[1400];
        snprintf(sd, sizeof(sd), "%s/%s", root, ents[i].name);
        ledger_t l;
        ledger_load(sd, &l);
        gate_totals_t t;
        totals_of(&l, &t);
        ledger_free(&l);
        all.reads += t.reads;
        all.tin += t.tin;
        all.tout += t.tout;
        all.escalations += t.escalations;
        all.edits += t.edits;
        all.prompts += t.prompts;
        all.resets += t.resets;
        for (int k = 0; k < 5; k++) {
            all.by_mode[k] += t.by_mode[k];
            all.saved_by_mode[k] += t.saved_by_mode[k];
        }
        if (t.last > all.last) {
            all.last = t.last;
        }
        if (t.first && (!all.first || t.first < all.first)) {
            all.first = t.first;
        }
        if (max_sessions > 0 && i >= max_sessions) {
            continue;
        }
        yyjson_mut_val *o = yyjson_mut_obj(d);
        yyjson_mut_obj_add_strcpy(d, o, "session", ents[i].name);
        add_totals(d, o, &t);
        yyjson_mut_arr_append(arr, o);
    }
    free(ents);
    yyjson_mut_obj_add_int(d, obj, "session_count", n);
    yyjson_mut_val *tot = yyjson_mut_obj(d);
    add_totals(d, tot, &all);
    yyjson_mut_obj_add_val(d, obj, "totals", tot);
    yyjson_mut_obj_add_val(d, obj, "sessions", arr);
    yyjson_mut_obj_add_strcpy(d, obj, "ledger_dir", root);
    char *json = yyjson_mut_write(d, 0, NULL);
    yyjson_mut_doc_free(d);
    return json;
}

/* ------------------------------------------------------------------ */
/* Hook adapter                                                        */
/* ------------------------------------------------------------------ */

static const char *jstr(yyjson_val *o, const char *k) {
    yyjson_val *v = yyjson_obj_get(o, k);
    return yyjson_is_str(v) ? yyjson_get_str(v) : NULL;
}

static int jint(yyjson_val *o, const char *k) {
    yyjson_val *v = yyjson_obj_get(o, k);
    if (yyjson_is_int(v)) {
        return (int)yyjson_get_int(v);
    }
    if (yyjson_is_real(v)) {
        return (int)yyjson_get_real(v);
    }
    if (yyjson_is_str(v)) {
        return atoi(yyjson_get_str(v));
    }
    return 0;
}

/* Resolve a path the agent named against cwd. */
static void abs_path(const char *cwd, const char *p, char *out, size_t n) {
    if (p[0] == '/' || !cwd || !cwd[0]) {
        snprintf(out, n, "%s", p);
    } else {
        snprintf(out, n, "%s/%s", cwd, p);
    }
}

/* Shell quoting with single quotes. */
static void sh_quote(const char *s, sbuf_t *b) {
    sb_str(b, "'");
    for (const char *p = s; *p; p++) {
        if (*p == '\'') {
            sb_str(b, "'\\''");
        } else {
            sb_add(b, p, 1);
        }
    }
    sb_str(b, "'");
}

/* `cat FILE` with exactly one plain path argument: returns the path (static) or NULL. */
static const char *plain_cat_target(const char *cmd, char *out, size_t n) {
    while (*cmd == ' ') {
        cmd++;
    }
    if (strncmp(cmd, "cat ", 4) != 0) {
        return NULL;
    }
    const char *p = cmd + 4;
    while (*p == ' ') {
        p++;
    }
    size_t k = 0;
    char quote = 0;
    if (*p == '\'' || *p == '"') {
        quote = *p++;
    }
    for (; *p; p++) {
        if (quote && *p == quote) {
            p++;
            break;
        }
        if (!quote && *p == ' ') {
            break;
        }
        if (strchr("|&;<>()$`*?[]{}\\\n", *p) || (*p == '-' && k == 0)) {
            return NULL;
        }
        if (k + 1 >= n) {
            return NULL;
        }
        out[k++] = *p;
    }
    out[k] = '\0';
    while (*p == ' ') {
        p++;
    }
    if (*p || k == 0) {
        return NULL;
    }
    return out;
}

/* `sed -n 'A,Bp' FILE` (one range, one plain path): fills the range, returns the path. */
static const char *sed_range_target(const char *cmd, char *out, size_t n, int *offset,
                                    int *limit) {
    while (*cmd == ' ') {
        cmd++;
    }
    if (strncmp(cmd, "sed -n ", 7) != 0) {
        return NULL;
    }
    const char *p = cmd + 7;
    while (*p == ' ') {
        p++;
    }
    char q = 0;
    if (*p == '\'' || *p == '"') {
        q = *p++;
    }
    int a = 0;
    int b = 0;
    while (isdigit((unsigned char)*p)) {
        a = a * 10 + (*p++ - '0');
    }
    if (*p++ != ',') {
        return NULL;
    }
    while (isdigit((unsigned char)*p)) {
        b = b * 10 + (*p++ - '0');
    }
    if (*p++ != 'p') {
        return NULL;
    }
    if (q && *p++ != q) {
        return NULL;
    }
    if (a <= 0 || b < a || *p != ' ') {
        return NULL;
    }
    char fake[2300];
    snprintf(fake, sizeof(fake), "cat %s", p + 1);
    if (!plain_cat_target(fake, out, n)) {
        return NULL;
    }
    *offset = a;
    *limit = b - a + 1;
    return out;
}

static char *shell_rewrite_one(const char *cmd, const char *self, const char *session);

/* Rewrite a shell command whose top-level segments (split on && and ; outside quotes)
 * include plain file reads: each read segment becomes a gate view, every other segment
 * stays byte-identical. Heap string or NULL when nothing is rewritten. */
static char *shell_rewrite(const char *cmd, const char *self, const char *session) {
    if (!cmd || !self || strchr(cmd, '\n') || strstr(cmd, "<<")) {
        return NULL;
    }
    sbuf_t out = {0};
    bool changed = false;
    const char *seg = cmd;
    const char *p = cmd;
    char q = 0;
    for (;; p++) {
        char c = *p;
        bool end = c == '\0';
        int sep = 0;
        if (!end && q) {
            if (c == q) {
                q = 0;
            } else if (c == '\\' && q == '"' && p[1]) {
                p++;
            }
            continue;
        }
        if (!end && (c == '\'' || c == '"')) {
            q = c;
            continue;
        }
        if (!end && c == '\\' && p[1]) {
            p++;
            continue;
        }
        if (!end && c == '&' && p[1] == '&') {
            sep = 2;
        } else if (!end && c == ';') {
            sep = 1;
        }
        if (!end && !sep) {
            continue;
        }
        /* segment [seg, p) without surrounding spaces */
        const char *a = seg;
        const char *b = p;
        while (a < b && *a == ' ') {
            a++;
        }
        while (b > a && b[-1] == ' ') {
            b--;
        }
        size_t lead = (size_t)(a - seg);
        size_t trail = (size_t)(p - b);
        char piece[4096];
        size_t len = (size_t)(b - a);
        char *r = NULL;
        if (len > 0 && len < sizeof(piece)) {
            memcpy(piece, a, len);
            piece[len] = '\0';
            r = shell_rewrite_one(piece, self, session);
        }
        sb_add(&out, seg, lead);
        if (r) {
            sb_str(&out, r);
            free(r);
            changed = true;
        } else {
            sb_add(&out, a, len);
        }
        sb_add(&out, b, trail);
        if (end) {
            break;
        }
        sb_add(&out, p, (size_t)sep);
        p += sep - 1;
        seg = p + 1;
    }
    if (q || !changed || out.oom) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

/* Rewrite one plain file-reading command into a gate view. Heap string or NULL. */
static char *shell_rewrite_one(const char *cmd, const char *self, const char *session) {
    char target[1024];
    int offset = 0;
    int limit = 0;
    const char *t = plain_cat_target(cmd, target, sizeof(target));
    if (!t) {
        t = sed_range_target(cmd, target, sizeof(target), &offset, &limit);
    }
    if (!t || !self) {
        return NULL;
    }
    sbuf_t nc = {0};
    sh_quote(self, &nc);
    sb_str(&nc, " gate view --session ");
    sh_quote(session && session[0] ? session : "default", &nc);
    if (limit > 0) {
        sb_fmt(&nc, " --offset %d --limit %d", offset, limit);
    }
    sb_str(&nc, " -- ");
    sh_quote(t, &nc);
    if (nc.oom) {
        free(nc.buf);
        return NULL;
    }
    return nc.buf;
}

/* Words of a search command or pattern, for the task terms. */
static void note_search_from_cmd(const char *dir, const char *cmd) {
    const char *tools[] = {"grep ", "rg ", "ag ", "git grep ", NULL};
    for (int i = 0; tools[i]; i++) {
        const char *hit = strstr(cmd, tools[i]);
        if (hit && (hit == cmd || hit[-1] == ' ' || hit[-1] == '|' || hit[-1] == ';')) {
            cbm_gate_note(dir, "search", hit + strlen(tools[i]));
            return;
        }
    }
}

static char *wrap_post_output(yyjson_val *response, const char *text) {
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        return NULL;
    }
    yyjson_mut_val *root = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, root);
    yyjson_mut_val *hso = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, hso, "hookEventName", "PostToolUse");
    /* Keep the Read tool's output shape: {type:"text", file:{filePath, content, numLines,
     * startLine, totalLines}}. */
    yyjson_mut_val *out = yyjson_mut_obj(d);
    yyjson_val *file = yyjson_obj_get(response, "file");
    int nlines = 1;
    for (const char *p = text; *p; p++) {
        nlines += *p == '\n' ? 1 : 0;
    }
    yyjson_mut_obj_add_str(d, out, "type", "text");
    yyjson_mut_val *fo = yyjson_mut_obj(d);
    const char *fp = file ? jstr(file, "filePath") : NULL;
    yyjson_mut_obj_add_strcpy(d, fo, "filePath", fp ? fp : "");
    yyjson_mut_obj_add_strcpy(d, fo, "content", text);
    yyjson_mut_obj_add_int(d, fo, "numLines", nlines);
    yyjson_mut_obj_add_int(d, fo, "startLine", 1);
    yyjson_mut_obj_add_int(d, fo, "totalLines", file ? jint(file, "totalLines") : nlines);
    yyjson_mut_obj_add_val(d, out, "file", fo);
    yyjson_mut_obj_add_val(d, hso, "updatedToolOutput", out);
    yyjson_mut_obj_add_val(d, root, "hookSpecificOutput", hso);
    char *json = yyjson_mut_write(d, 0, NULL);
    yyjson_mut_doc_free(d);
    return json;
}

static bool is_shell_tool(const char *name) {
    return name && (strcmp(name, "Bash") == 0 || strcmp(name, "shell") == 0 ||
                    strcmp(name, "exec_command") == 0 || strcmp(name, "local_shell") == 0 ||
                    strcmp(name, "container.exec") == 0);
}

static const char *shell_command(yyjson_val *input, char *buf, size_t n) {
    const char *c = jstr(input, "command");
    if (c) {
        return c;
    }
    yyjson_val *arr = yyjson_obj_get(input, "command");
    if (yyjson_is_arr(arr)) {
        /* ["bash","-lc","cat x"] -> last element */
        size_t cnt = yyjson_arr_size(arr);
        yyjson_val *last = yyjson_arr_get(arr, cnt ? cnt - 1 : 0);
        if (yyjson_is_str(last)) {
            snprintf(buf, n, "%s", yyjson_get_str(last));
            return buf;
        }
    }
    return NULL;
}

char *cbm_gate_hook(const char *input, const char *dialect, const char *self) {
    if (!input) {
        return NULL;
    }
    (void)dialect;
    yyjson_doc *doc = yyjson_read(input, strlen(input), 0);
    if (!doc) {
        return NULL;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    const char *event = jstr(root, "hook_event_name");
    const char *session = jstr(root, "session_id");
    const char *cwd = jstr(root, "cwd");
    const char *tool = jstr(root, "tool_name");
    yyjson_val *tin = yyjson_obj_get(root, "tool_input");
    char dir[1200];
    char *result = NULL;
    if (!event || !cbm_gate_session_dir(session, dir, sizeof(dir), true)) {
        yyjson_doc_free(doc);
        return NULL;
    }
    if (strcmp(event, "UserPromptSubmit") == 0) {
        const char *prompt = jstr(root, "prompt");
        if (prompt) {
            cbm_gate_note(dir, "prompt", prompt);
        }
    } else if (strcmp(event, "PreCompact") == 0 || strcmp(event, "PostCompact") == 0) {
        cbm_gate_note(dir, "reset", "compaction");
    } else if (strcmp(event, "SessionStart") == 0) {
        const char *src = jstr(root, "source");
        if (src && (strcmp(src, "compact") == 0 || strcmp(src, "clear") == 0)) {
            cbm_gate_note(dir, "reset", src);
        }
    } else if (strcmp(event, "PostToolUse") == 0 && tool) {
        if (strcmp(tool, "Read") == 0 && tin) {
            const char *fp = jstr(tin, "file_path");
            yyjson_val *resp = yyjson_obj_get(root, "tool_response");
            const char *rtype = resp ? jstr(resp, "type") : NULL;
            if (fp && (!rtype || strcmp(rtype, "text") == 0)) {
                char path[2048];
                abs_path(cwd, fp, path, sizeof(path));
                size_t len = 0;
                char *content = slurp(path, &len, GATE_MAX_FILE_BYTES);
                if (content) {
                    cbm_gate_req_t req = {.path = path,
                                          .content = content,
                                          .len = len,
                                          .offset = jint(tin, "offset"),
                                          .limit = jint(tin, "limit")};
                    const char *rm = getenv("CBM_GATE_REQUIRE_MATCH");
                    req.require_match = rm && rm[0] == '1';
                    cbm_gate_res_t res;
                    if (cbm_gate_view(dir, &req, &res) == 0 && res.text &&
                        (res.mode == CBM_GATE_STUB || res.mode == CBM_GATE_DIFF ||
                         res.mode == CBM_GATE_FOCUS)) {
                        result = wrap_post_output(resp, res.text);
                    }
                    cbm_gate_res_free(&res);
                    free(content);
                }
            }
        } else if ((strcmp(tool, "Edit") == 0 || strcmp(tool, "Write") == 0 ||
                    strcmp(tool, "MultiEdit") == 0 || strcmp(tool, "NotebookEdit") == 0) &&
                   tin) {
            const char *fp = jstr(tin, "file_path");
            if (!fp) {
                fp = jstr(tin, "notebook_path");
            }
            if (fp) {
                char path[2048];
                abs_path(cwd, fp, path, sizeof(path));
                cbm_gate_note(dir, "edit", path);
            }
        } else if ((strcmp(tool, "Grep") == 0 || strcmp(tool, "Glob") == 0) && tin) {
            const char *pat = jstr(tin, "pattern");
            if (pat) {
                cbm_gate_note(dir, "search", pat);
            }
        } else if (strcmp(tool, "apply_patch") == 0 && tin) {
            /* Codex: "*** Update File: path" lines */
            const char *patch = jstr(tin, "input");
            if (!patch) {
                patch = jstr(tin, "patch");
            }
            for (const char *p = patch; p && (p = strstr(p, "*** ")) != NULL; p += 4) {
                const char *tags[] = {"*** Update File: ", "*** Add File: ", NULL};
                for (int i = 0; tags[i]; i++) {
                    if (strncmp(p, tags[i], strlen(tags[i])) == 0) {
                        const char *s = p + strlen(tags[i]);
                        const char *e = strchr(s, '\n');
                        char rel[1024];
                        size_t len = e ? (size_t)(e - s) : strlen(s);
                        if (len < sizeof(rel)) {
                            memcpy(rel, s, len);
                            rel[len] = '\0';
                            char path[2048];
                            abs_path(cwd, rel, path, sizeof(path));
                            cbm_gate_note(dir, "edit", path);
                        }
                    }
                }
            }
        }
    } else if (strcmp(event, "PreToolUse") == 0 && is_shell_tool(tool) && tin) {
        char cbuf[4096];
        const char *cmd = shell_command(tin, cbuf, sizeof(cbuf));
        char target[1024];
        if (cmd) {
            note_search_from_cmd(dir, cmd);
        }
        char *rewritten = cmd ? shell_rewrite(cmd, self, session) : NULL;
        (void)target;
        if (rewritten) {
            {
                yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
                yyjson_mut_val *r = yyjson_mut_obj(d);
                yyjson_mut_doc_set_root(d, r);
                yyjson_mut_val *h = yyjson_mut_obj(d);
                yyjson_mut_obj_add_str(d, h, "hookEventName", "PreToolUse");
                yyjson_mut_obj_add_str(d, h, "permissionDecision", "allow");
                yyjson_mut_obj_add_str(d, h, "permissionDecisionReason",
                                       "read-only file view through the context gate");
                yyjson_mut_val *ui = yyjson_val_mut_copy(d, tin);
                yyjson_mut_obj_remove_key(ui, "command");
                yyjson_mut_obj_add_strcpy(d, ui, "command", rewritten);
                yyjson_mut_obj_add_val(d, h, "updatedInput", ui);
                yyjson_mut_obj_add_val(d, r, "hookSpecificOutput", h);
                result = yyjson_mut_write(d, 0, NULL);
                yyjson_mut_doc_free(d);
            }
            free(rewritten);
        }
    }
    yyjson_doc_free(doc);
    return result;
}

/* ------------------------------------------------------------------ */
/* Command line                                                        */
/* ------------------------------------------------------------------ */

static char *read_all_stdin(void) {
    sbuf_t b = {0};
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), stdin)) > 0) {
        sb_add(&b, tmp, n);
        if (b.oom || b.len > 64u * 1024u * 1024u) {
            free(b.buf);
            return NULL;
        }
    }
    if (!b.buf) {
        b.buf = strdup("");
    }
    return b.buf;
}

static void gate_usage(void) {
    fputs("Usage: codebase-memory-mcp gate <command> [options]\n"
          "\n"
          "Write-time context gate for coding agents: shrinks file reads as they enter\n"
          "the agent's context (focus view, unchanged stub, diff) and never rewrites history.\n"
          "\n"
          "  hook [--client=claude|codex]          read a hook event on stdin, print the reply\n"
          "  view [--session S] [--terms T] [--dry-run] [--json] [--offset N --limit N] FILE\n"
          "  note --session S --kind prompt|search|edit|reset [--text T]\n"
          "  stats [--session S]                   JSON totals (all sessions or one)\n"
          "  install [--client=auto|claude|codex|opencode] [--project DIR]  (auto: every agent\n"
          "                                        found under $HOME)\n"
          "  uninstall --client=claude|codex|opencode [--project DIR]\n"
          "\n"
          "Ledger: $CBM_GATE_DIR or <cache>/gate. Set CBM_GATE=off to disable the hook.\n",
          stderr);
}

static const char *opt_val(int argc, char **argv, int *i, const char *name) {
    size_t n = strlen(name);
    if (strncmp(argv[*i], name, n) == 0 && argv[*i][n] == '=') {
        return argv[*i] + n + 1;
    }
    if (strcmp(argv[*i], name) == 0 && *i + 1 < argc) {
        (*i)++;
        return argv[*i];
    }
    return NULL;
}

static int gate_install(const char *client, const char *project, bool remove);

int cbm_cmd_gate(int argc, char **argv) {
    if (argc < 1) {
        gate_usage();
        return 2;
    }
    const char *cmd = argv[0];
    const char *session = getenv("CBM_GATE_SESSION");
    const char *terms = NULL;
    const char *client = "claude";
    bool client_given = false;
    const char *kind = NULL;
    const char *text = NULL;
    const char *project = NULL;
    const char *file = NULL;
    const char *content_file = NULL;
    bool dry = false;
    bool json = false;
    int offset = 0;
    int limit = 0;
    for (int i = 1; i < argc; i++) {
        const char *v;
        if ((v = opt_val(argc, argv, &i, "--session")) != NULL) {
            session = v;
        } else if ((v = opt_val(argc, argv, &i, "--terms")) != NULL) {
            terms = v;
        } else if ((v = opt_val(argc, argv, &i, "--client")) != NULL) {
            client = v;
            client_given = true;
        } else if ((v = opt_val(argc, argv, &i, "--kind")) != NULL) {
            kind = v;
        } else if ((v = opt_val(argc, argv, &i, "--text")) != NULL) {
            text = v;
        } else if ((v = opt_val(argc, argv, &i, "--project")) != NULL) {
            project = v;
        } else if ((v = opt_val(argc, argv, &i, "--content-file")) != NULL) {
            content_file = v;
        } else if ((v = opt_val(argc, argv, &i, "--offset")) != NULL) {
            offset = atoi(v);
        } else if ((v = opt_val(argc, argv, &i, "--limit")) != NULL) {
            limit = atoi(v);
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry = true;
        } else if (strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                file = argv[i + 1];
            }
            break;
        } else if (argv[i][0] != '-') {
            file = argv[i];
        }
    }

    if (strcmp(cmd, "hook") == 0) {
        const char *off = getenv("CBM_GATE");
        char *in = read_all_stdin();
        if (!in) {
            return 0;
        }
        if (off && strcmp(off, "off") == 0) {
            free(in);
            return 0;
        }
        char self[2048] = "codebase-memory-mcp";
        const char *env_self = getenv("CBM_GATE_SELF");
        if (env_self && env_self[0]) {
            snprintf(self, sizeof(self), "%s", env_self);
        } else if (cbm_self_exe_path(self, sizeof(self)) != 0) {
            snprintf(self, sizeof(self), "codebase-memory-mcp");
        }
        char *out = cbm_gate_hook(in, client, self);
        free(in);
        if (out) {
            fputs(out, stdout);
            fputc('\n', stdout);
            free(out);
        }
        return 0; /* fail open: never block the agent */
    }
    if (strcmp(cmd, "view") == 0) {
        if (!file) {
            gate_usage();
            return 2;
        }
        char path[2048];
        char cwd[1024];
        abs_path(getcwd(cwd, sizeof(cwd)) ? cwd : NULL, file, path, sizeof(path));
        size_t len = 0;
        char *content = slurp(content_file ? content_file : path, &len, 64u * 1024u * 1024u);
        if (!content) {
            fprintf(stderr, "cat: %s: %s\n", file, strerror(errno ? errno : ENOENT));
            return 1;
        }
        char dir[1200];
        if (!cbm_gate_session_dir(session, dir, sizeof(dir), !dry)) {
            fwrite(content, 1, len, stdout);
            free(content);
            return 0;
        }
        cbm_gate_req_t req = {.path = path,
                              .content = content,
                              .len = len,
                              .offset = offset,
                              .limit = limit,
                              .extra_terms = terms,
                              .dry_run = dry};
        const char *rm = getenv("CBM_GATE_REQUIRE_MATCH");
        req.require_match = rm && rm[0] == '1';
        cbm_gate_res_t res;
        int rc = cbm_gate_view(dir, &req, &res);
        if (json) {
            yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
            yyjson_mut_val *o = yyjson_mut_obj(d);
            yyjson_mut_doc_set_root(d, o);
            yyjson_mut_obj_add_strcpy(d, o, "path", path);
            yyjson_mut_obj_add_str(d, o, "mode", cbm_gate_mode_name(res.mode));
            yyjson_mut_obj_add_int(d, o, "tokens_in", res.tokens_in);
            yyjson_mut_obj_add_int(d, o, "tokens_out", res.tokens_out);
            yyjson_mut_obj_add_int(d, o, "defs_total", res.defs_total);
            yyjson_mut_obj_add_int(d, o, "defs_full", res.defs_full);
            yyjson_mut_obj_add_strcpy(d, o, "reason", res.reason);
            if (res.text) {
                yyjson_mut_obj_add_strcpy(d, o, "text", res.text);
            } else {
                yyjson_mut_obj_add_strncpy(d, o, "text", content, len);
            }
            char *s = yyjson_mut_write(d, 0, NULL);
            if (s) {
                puts(s);
                free(s);
            }
            yyjson_mut_doc_free(d);
        } else if (rc == 0 && res.text) {
            fputs(res.text, stdout);
        } else if (offset > 1 || limit > 0) {
            /* ranged pass-through prints the raw lines, like sed -n 'a,bp' */
            int line = 1;
            int first = offset > 0 ? offset : 1;
            int last = limit > 0 ? first + limit - 1 : 1 << 30;
            size_t b = 0;
            for (size_t i = 0; i < len; i++) {
                if (content[i] == '\n') {
                    if (line >= first && line <= last) {
                        fwrite(content + b, 1, i - b + 1, stdout);
                    }
                    line++;
                    b = i + 1;
                }
            }
            if (b < len && line >= first && line <= last) {
                fwrite(content + b, 1, len - b, stdout);
            }
        } else {
            fwrite(content, 1, len, stdout);
        }
        cbm_gate_res_free(&res);
        free(content);
        return 0;
    }
    if (strcmp(cmd, "rewrite") == 0) {
        /* Prints the gate command for a plain file-reading shell command, else nothing. */
        char self[2048];
        if (cbm_self_exe_path(self, sizeof(self)) != 0) {
            snprintf(self, sizeof(self), "codebase-memory-mcp");
        }
        char *r = file ? shell_rewrite(file, self, session) : NULL;
        if (r) {
            fputs(r, stdout);
            free(r);
        }
        return 0;
    }
    if (strcmp(cmd, "note") == 0) {
        char dir[1200];
        if (!kind || !cbm_gate_session_dir(session, dir, sizeof(dir), true)) {
            gate_usage();
            return 2;
        }
        return cbm_gate_note(dir, kind, text ? text : "") == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "stats") == 0) {
        char *s = NULL;
        if (session) {
            char dir[1200];
            if (cbm_gate_session_dir(session, dir, sizeof(dir), false)) {
                s = cbm_gate_session_json(dir, 200);
            }
        } else {
            s = cbm_gate_sessions_json(50);
        }
        if (!s) {
            return 1;
        }
        puts(s);
        free(s);
        return 0;
    }
    if (strcmp(cmd, "install") == 0 || strcmp(cmd, "uninstall") == 0) {
        bool remove = strcmp(cmd, "uninstall") == 0;
        if (!client_given || strcmp(client, "auto") == 0) {
            /* Every supported agent found on this machine. */
            const char *home = getenv("HOME");
            char probe[2048];
            int rc = 0;
            int found = 0;
            static const char *const clients[] = {"claude", "codex", "opencode"};
            static const char *const homes[] = {".claude", ".codex", ".config/opencode"};
            for (int c = 0; c < 3; c++) {
                snprintf(probe, sizeof(probe), "%s/%s", home ? home : ".", homes[c]);
                struct stat st;
                if (stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) {
                    found++;
                    rc |= gate_install(clients[c], project, remove);
                }
            }
            if (found == 0) {
                fputs("no supported agent found; pass --client=claude|codex|opencode\n", stderr);
                return 1;
            }
            return rc;
        }
        return gate_install(client, project, remove);
    }
    gate_usage();
    return 2;
}

/* ------------------------------------------------------------------ */
/* Install: project-local hook files                                   */
/* ------------------------------------------------------------------ */

static const char *const GATE_MARK = "gate hook";

static bool write_file(const char *path, const char *text) {
    char tmp[2200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        return false;
    }
    bool ok = fputs(text, f) >= 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

/* Remove our entries from hooks.<event>[] and optionally add one. */
static void hooks_set(yyjson_mut_doc *d, yyjson_mut_val *hooks, const char *event,
                      const char *matcher, const char *command, bool add) {
    yyjson_mut_val *arr = yyjson_mut_obj_get(hooks, event);
    if (!yyjson_mut_is_arr(arr)) {
        if (!add) {
            return;
        }
        arr = yyjson_mut_arr(d);
        yyjson_mut_obj_add_val(d, hooks, event, arr);
    }
    size_t idx, max;
    yyjson_mut_val *entry;
    for (idx = yyjson_mut_arr_size(arr); idx > 0; idx--) {
        entry = yyjson_mut_arr_get(arr, idx - 1);
        yyjson_mut_val *hs = yyjson_mut_obj_get(entry, "hooks");
        bool ours = false;
        yyjson_mut_val *h;
        size_t j, jm;
        yyjson_mut_arr_foreach(hs, j, jm, h) {
            const char *c = yyjson_mut_get_str(yyjson_mut_obj_get(h, "command"));
            if (c && strstr(c, GATE_MARK)) {
                ours = true;
            }
        }
        if (ours) {
            yyjson_mut_arr_remove(arr, idx - 1);
        }
    }
    (void)max;
    if (add) {
        yyjson_mut_val *e = yyjson_mut_obj(d);
        if (matcher) {
            yyjson_mut_obj_add_strcpy(d, e, "matcher", matcher);
        }
        yyjson_mut_val *hs = yyjson_mut_arr(d);
        yyjson_mut_val *h = yyjson_mut_obj(d);
        yyjson_mut_obj_add_str(d, h, "type", "command");
        yyjson_mut_obj_add_strcpy(d, h, "command", command);
        yyjson_mut_obj_add_int(d, h, "timeout", 10);
        yyjson_mut_arr_append(hs, h);
        yyjson_mut_obj_add_val(d, e, "hooks", hs);
        yyjson_mut_arr_append(arr, e);
    } else if (yyjson_mut_arr_size(arr) == 0) {
        yyjson_mut_obj_remove_key(hooks, event);
    }
}

static const char *OPENCODE_PLUGIN =
    "// Installed by codebase-memory-mcp: context gate for OpenCode.\n"
    "// Replaces the output of whole-file reads with the gate's view (focus, unchanged\n"
    "// stub or diff) and records edits, searches and prompts in the gate ledger.\n"
    "// Fails open: any error keeps the original output.\n"
    "import { execFileSync } from \"node:child_process\";\n"
    "const BIN = %s;\n"
    "const args = new Map();\n"
    "const run = (a, cwd) => execFileSync(BIN, a, { cwd, encoding: \"utf8\", timeout: 8000 });\n"
    "export const CbmGate = async ({ directory }) => ({\n"
    "  \"tool.execute.before\": async (input, output) => {\n"
    "    args.set(input.callID, { ...(output.args || {}) });\n"
    "    try {\n"
    "      if (process.env.CBM_GATE === \"off\" || input.tool !== \"bash\") return;\n"
    "      const c = String((output.args || {}).command || \"\");\n"
    "      const m = c.match(/\\b(?:grep|rg|ag)\\b(.*)/);\n"
    "      if (m) run([\"gate\", \"note\", \"--session\", input.sessionID || \"opencode\", \"--kind\", \"search\", \"--text\", m[1].slice(0, 500)], directory);\n"
    "      const r = run([\"gate\", \"rewrite\", \"--session\", input.sessionID || \"opencode\", \"--\", c], directory).trim();\n"
    "      if (r) output.args.command = r;\n"
    "    } catch (e) { /* fail open */ }\n"
    "  },\n"
    "  \"tool.execute.after\": async (input, output) => {\n"
    "    try {\n"
    "      if (process.env.CBM_GATE === \"off\") return;\n"
    "      const sid = input.sessionID || \"opencode\";\n"
    "      const a = args.get(input.callID) || input.args || {};\n"
    "      args.delete(input.callID);\n"
    "      const file = a.filePath || a.file_path || a.path;\n"
    "      if (input.tool === \"read\") {\n"
    "        if (!file) return;\n"
    "        const v = [\"gate\", \"view\", \"--json\", \"--session\", sid];\n"
    "        if (a.offset || a.limit) v.push(\"--offset\", String((a.offset || 0) + 1), \"--limit\", String(a.limit || 2000));\n"
    "        const r = JSON.parse(run([...v, \"--\", file], directory));\n"
    "        if ([\"focus\", \"unchanged\", \"diff\"].includes(r.mode)) output.output = r.text;\n"
    "      } else if ([\"edit\", \"write\", \"patch\", \"multiedit\"].includes(input.tool)) {\n"
    "        if (file) run([\"gate\", \"note\", \"--session\", sid, \"--kind\", \"edit\", \"--text\", file], directory);\n"
    "      } else if ([\"grep\", \"glob\"].includes(input.tool)) {\n"
    "        if (a.pattern) run([\"gate\", \"note\", \"--session\", sid, \"--kind\", \"search\", \"--text\", String(a.pattern)], directory);\n"
    "      }\n"
    "    } catch (e) { /* fail open */ }\n"
    "  },\n"
    "  \"chat.message\": async (input, output) => {\n"
    "    try {\n"
    "      const text = (output.parts || []).map((p) => p.text || \"\").join(\" \").slice(0, 2000);\n"
    "      if (text) run([\"gate\", \"note\", \"--session\", input.sessionID || \"opencode\", \"--kind\", \"prompt\", \"--text\", text], directory);\n"
    "    } catch (e) { /* fail open */ }\n"
    "  },\n"
    "});\n";

static int gate_install(const char *client, const char *project, bool remove) {
    char cwd[1024];
    const char *base = project ? project : (getcwd(cwd, sizeof(cwd)) ? cwd : ".");
    char self[2048];
    if (cbm_self_exe_path(self, sizeof(self)) != 0) {
        snprintf(self, sizeof(self), "codebase-memory-mcp");
    }
    sbuf_t qself = {0};
    sh_quote(self, &qself);
    if (qself.oom) {
        return 1;
    }
    if (strcmp(client, "opencode") == 0) {
        char dirp[2048];
        snprintf(dirp, sizeof(dirp), "%s/.opencode/plugins", base);
        char path[2200];
        snprintf(path, sizeof(path), "%s/cbm-gate.js", dirp);
        if (remove) {
            unlink(path);
            printf("removed %s\n", path);
            free(qself.buf);
            return 0;
        }
        if (!cbm_mkdir_p(dirp, 0755)) {
            free(qself.buf);
            return 1;
        }
        yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *s = yyjson_mut_strcpy(d, self);
        yyjson_mut_doc_set_root(d, s);
        char *js = yyjson_mut_write(d, 0, NULL);
        yyjson_mut_doc_free(d);
        sbuf_t b = {0};
        sb_fmt(&b, OPENCODE_PLUGIN, js ? js : "\"codebase-memory-mcp\"");
        free(js);
        bool ok = !b.oom && write_file(path, b.buf);
        free(b.buf);
        free(qself.buf);
        printf("%s %s\n", ok ? "wrote" : "failed to write", path);
        return ok ? 0 : 1;
    }
    bool codex = strcmp(client, "codex") == 0;
    char dirp[2048];
    snprintf(dirp, sizeof(dirp), "%s/%s", base, codex ? ".codex" : ".claude");
    char path[2200];
    snprintf(path, sizeof(path), "%s/%s", dirp, codex ? "hooks.json" : "settings.json");
    if (!cbm_mkdir_p(dirp, 0755)) {
        free(qself.buf);
        return 1;
    }
    size_t len = 0;
    char *old = slurp(path, &len, 8u * 1024u * 1024u);
    yyjson_doc *idoc = old ? yyjson_read(old, len, 0) : NULL;
    free(old);
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = idoc ? yyjson_val_mut_copy(d, yyjson_doc_get_root(idoc)) : NULL;
    if (idoc) {
        yyjson_doc_free(idoc);
    }
    if (!root || !yyjson_mut_is_obj(root)) {
        root = yyjson_mut_obj(d);
    }
    yyjson_mut_doc_set_root(d, root);
    yyjson_mut_val *hooks = yyjson_mut_obj_get(root, "hooks");
    if (!yyjson_mut_is_obj(hooks)) {
        hooks = yyjson_mut_obj(d);
        yyjson_mut_obj_remove_key(root, "hooks");
        yyjson_mut_obj_add_val(d, root, "hooks", hooks);
    }
    char command[2400];
    snprintf(command, sizeof(command), "%s gate hook --client=%s", qself.buf,
             codex ? "codex" : "claude");
    bool add = !remove;
    if (codex) {
        hooks_set(d, hooks, "PreToolUse", "Bash|shell|exec_command", command, add);
        hooks_set(d, hooks, "PostToolUse", "apply_patch|Edit|Write", command, add);
        hooks_set(d, hooks, "UserPromptSubmit", NULL, command, add);
        hooks_set(d, hooks, "PreCompact", NULL, command, add);
        hooks_set(d, hooks, "SessionStart", NULL, command, add);
    } else {
        hooks_set(d, hooks, "PostToolUse", "Read|Edit|Write|MultiEdit|NotebookEdit|Grep|Glob",
                  command, add);
        hooks_set(d, hooks, "PreToolUse", "Bash", command, add);
        hooks_set(d, hooks, "UserPromptSubmit", NULL, command, add);
        hooks_set(d, hooks, "PreCompact", NULL, command, add);
        hooks_set(d, hooks, "SessionStart", NULL, command, add);
    }
    if (yyjson_mut_obj_size(hooks) == 0) {
        yyjson_mut_obj_remove_key(root, "hooks");
    }
    char *json = yyjson_mut_write(d, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(d);
    bool ok = json && write_file(path, json);
    free(json);
    free(qself.buf);
    printf("%s %s\n", ok ? (remove ? "updated" : "wrote") : "failed to write", path);
    return ok ? 0 : 1;
}
