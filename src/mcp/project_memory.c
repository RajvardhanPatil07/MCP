/*
 * project_memory.c — project_brief and task_state (see project_memory.h).
 */
#include "mcp/project_memory.h"

#include "foundation/compat_fs.h"
#include "git/git_context.h"

#include <sqlite3.h>
#include <yyjson/yyjson.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum {
    PM_MAX_FILE_READ = 256 * 1024,
    PM_MAX_LIST = 50,
    PM_MAX_ITEM_CHARS = 400,
    PM_MAX_NOTES = 30,
    PM_CHANGED_FILES = 20,
    PM_SYMBOLS_PER_FILE = 8,
};

/* ── string builder ─────────────────────────────────────────────────── */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} pm_sb_t;

static void sb_putn(pm_sb_t *sb, const char *s, size_t n) {
    if (sb->oom) {
        return;
    }
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap : 2048;
        while (ncap < sb->len + n + 1) {
            ncap *= 2;
        }
        char *nb = realloc(sb->buf, ncap);
        if (!nb) {
            sb->oom = true;
            return;
        }
        sb->buf = nb;
        sb->cap = ncap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_puts(pm_sb_t *sb, const char *s) {
    sb_putn(sb, s, strlen(s));
}

static void sb_printf(pm_sb_t *sb, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_printf(pm_sb_t *sb, const char *fmt, ...) {
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    sb_putn(sb, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1);
}

static char *sb_take(pm_sb_t *sb) {
    if (sb->oom) {
        free(sb->buf);
        return NULL;
    }
    if (!sb->buf) {
        sb_puts(sb, "");
    }
    return sb->buf;
}

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) {
        snprintf(err, n, "%s", msg);
    }
}

/* ── files ──────────────────────────────────────────────────────────── */

static char *read_text(const char *root, const char *rel, size_t *len_out) {
    if (len_out) {
        *len_out = 0;
    }
    if (!root || !rel) {
        return NULL;
    }
    char path[4096];
    int w = snprintf(path, sizeof(path), "%s/%s", root, rel);
    if (w < 0 || (size_t)w >= sizeof(path)) {
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    char *buf = malloc(PM_MAX_FILE_READ + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, PM_MAX_FILE_READ, f);
    fclose(f);
    buf[n] = '\0';
    if (len_out) {
        *len_out = n;
    }
    return buf;
}

static bool exists(const char *root, const char *rel) {
    if (!root) {
        return false;
    }
    char path[4096];
    int w = snprintf(path, sizeof(path), "%s/%s", root, rel);
    if (w < 0 || (size_t)w >= sizeof(path)) {
        return false;
    }
    struct stat st;
    return stat(path, &st) == 0;
}

/* ── project_brief: commands ────────────────────────────────────────── */

typedef struct {
    char cmd[160];
    char src[64];
} pm_cmd_t;

typedef struct {
    pm_cmd_t items[24];
    int n;
} pm_cmds_t;

static void add_cmd(pm_cmds_t *c, const char *cmd, const char *src) {
    if (c->n >= (int)(sizeof(c->items) / sizeof(c->items[0]))) {
        return;
    }
    for (int i = 0; i < c->n; i++) {
        if (strcmp(c->items[i].cmd, cmd) == 0) {
            return;
        }
    }
    snprintf(c->items[c->n].cmd, sizeof(c->items[0].cmd), "%s", cmd);
    snprintf(c->items[c->n].src, sizeof(c->items[0].src), "%s", src);
    c->n++;
}

static void npm_scripts(const char *root, pm_cmds_t *c) {
    size_t len = 0;
    char *text = read_text(root, "package.json", &len);
    if (!text) {
        return;
    }
    yyjson_doc *doc = yyjson_read(text, len, 0);
    free(text);
    yyjson_val *scripts = doc ? yyjson_obj_get(yyjson_doc_get_root(doc), "scripts") : NULL;
    if (scripts && yyjson_is_obj(scripts)) {
        static const char *const preferred[] = {"build", "test", "lint", "typecheck", "check",
                                                "format", "dev", "start"};
        bool runner_yarn = exists(root, "yarn.lock");
        bool runner_pnpm = exists(root, "pnpm-lock.yaml");
        const char *runner = runner_pnpm ? "pnpm" : runner_yarn ? "yarn" : "npm run";
        for (size_t i = 0; i < sizeof(preferred) / sizeof(preferred[0]); i++) {
            if (yyjson_obj_get(scripts, preferred[i])) {
                char cmd[160];
                snprintf(cmd, sizeof(cmd), "%s %s", runner, preferred[i]);
                add_cmd(c, cmd, "package.json");
            }
        }
    }
    yyjson_doc_free(doc);
}

static void make_targets(const char *root, const char *file, pm_cmds_t *c) {
    size_t len = 0;
    char *text = read_text(root, file, &len);
    if (!text) {
        return;
    }
    static const char *const known[] = {"all",   "build", "test", "check", "lint",
                                        "fmt",   "format", "install", "run", "dev"};
    bool found[sizeof(known) / sizeof(known[0])] = {false};
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) {
            *nl = '\0';
        }
        if (isalpha((unsigned char)line[0])) {
            char *colon = strchr(line, ':');
            if (colon && colon[1] != '=' && colon > line) {
                size_t n = (size_t)(colon - line);
                for (size_t k = 0; k < sizeof(known) / sizeof(known[0]); k++) {
                    if (strlen(known[k]) == n && strncmp(line, known[k], n) == 0) {
                        found[k] = true;
                    }
                }
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    free(text);
    for (size_t k = 0; k < sizeof(known) / sizeof(known[0]); k++) {
        if (found[k]) {
            char cmd[160];
            if (strcmp(file, "Makefile") == 0 || strcmp(file, "makefile") == 0) {
                snprintf(cmd, sizeof(cmd), "make %s", known[k]);
            } else {
                snprintf(cmd, sizeof(cmd), "make -f %s %s", file, known[k]);
            }
            add_cmd(c, cmd, file);
        }
    }
}

static bool file_contains(const char *root, const char *rel, const char *needle) {
    char *t = read_text(root, rel, NULL);
    bool hit = t && strstr(t, needle);
    free(t);
    return hit;
}

static void detect_commands(const char *root, pm_cmds_t *c) {
    npm_scripts(root, c);
    if (exists(root, "Makefile")) {
        make_targets(root, "Makefile", c);
    } else if (exists(root, "makefile")) {
        make_targets(root, "makefile", c);
    }
    if (exists(root, "go.mod")) {
        add_cmd(c, "go build ./...", "go.mod");
        add_cmd(c, "go test ./...", "go.mod");
    }
    if (exists(root, "Cargo.toml")) {
        add_cmd(c, "cargo build", "Cargo.toml");
        add_cmd(c, "cargo test", "Cargo.toml");
    }
    bool py = exists(root, "pyproject.toml") || exists(root, "setup.py") || exists(root, "setup.cfg");
    if (py) {
        const char *src = exists(root, "pyproject.toml") ? "pyproject.toml" : "setup files";
        if (file_contains(root, "pyproject.toml", "[tool.pytest") || exists(root, "pytest.ini") ||
            exists(root, "tests") || exists(root, "conftest.py")) {
            add_cmd(c, "pytest", src);
        }
        if (file_contains(root, "pyproject.toml", "[tool.ruff")) {
            add_cmd(c, "ruff check .", "pyproject.toml");
        }
        if (file_contains(root, "pyproject.toml", "[tool.mypy")) {
            add_cmd(c, "mypy .", "pyproject.toml");
        }
    }
    if (exists(root, "tox.ini")) {
        add_cmd(c, "tox", "tox.ini");
    }
    if (exists(root, "noxfile.py")) {
        add_cmd(c, "nox", "noxfile.py");
    }
    if (exists(root, "pom.xml")) {
        add_cmd(c, exists(root, "mvnw") ? "./mvnw -q test" : "mvn -q test", "pom.xml");
    }
    if (exists(root, "build.gradle") || exists(root, "build.gradle.kts")) {
        add_cmd(c, exists(root, "gradlew") ? "./gradlew test" : "gradle test", "build.gradle");
    }
    if (exists(root, "justfile") || exists(root, "Justfile")) {
        add_cmd(c, "just --list", "justfile");
    }
}

/* ── project_brief: graph facts ─────────────────────────────────────── */

typedef struct {
    char key[160];
    long long n;
} pm_count_t;

static int cmp_count_desc(const void *a, const void *b) {
    const pm_count_t *x = a, *y = b;
    if (x->n != y->n) {
        return x->n < y->n ? 1 : -1;
    }
    return strcmp(x->key, y->key);
}

static int count_add(pm_count_t *arr, int n, int cap, const char *key, long long by) {
    for (int i = 0; i < n; i++) {
        if (strcmp(arr[i].key, key) == 0) {
            arr[i].n += by;
            return n;
        }
    }
    if (n >= cap) {
        return n;
    }
    snprintf(arr[n].key, sizeof(arr[n].key), "%s", key);
    arr[n].n = by;
    return n + 1;
}

static bool is_test_path(const char *p) {
    return strstr(p, "test") != NULL || strstr(p, "spec") != NULL;
}

static const char *ext_of(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    return dot && dot != base ? dot : "";
}

static void module_of(const char *path, char *out, size_t outsz) {
    /* Two segments under conventional source roots, otherwise one. */
    const char *a = strchr(path, '/');
    if (!a) {
        snprintf(out, outsz, "(root)");
        return;
    }
    size_t first = (size_t)(a - path);
    static const char *const roots[] = {"src", "lib", "pkg", "internal", "app", "packages",
                                        "cmd", "source"};
    bool deep = false;
    for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        if (strlen(roots[i]) == first && strncmp(path, roots[i], first) == 0) {
            deep = true;
        }
    }
    const char *b = deep ? strchr(a + 1, '/') : NULL;
    size_t n = b ? (size_t)(b - path) : first;
    if (n >= outsz) {
        n = outsz - 1;
    }
    memcpy(out, path, n);
    out[n] = '\0';
}

static void brief_languages(sqlite3 *db, const char *project, pm_sb_t *sb, yyjson_mut_doc *jd,
                            yyjson_mut_val *jroot, long long *files_out, long long *tests_out) {
    pm_count_t exts[64];
    int n = 0;
    long long files = 0, tests = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT rel_path FROM file_hashes WHERE project=?1", -1, &st,
                           NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *p = (const char *)sqlite3_column_text(st, 0);
            if (!p || p[0] == '.' || strstr(p, "/.")) {
                continue;
            }
            const char *e = ext_of(p);
            if (!e[0]) {
                continue;
            }
            files++;
            if (is_test_path(p)) {
                tests++;
            }
            n = count_add(exts, n, 64, e, 1);
        }
    }
    sqlite3_finalize(st);
    qsort(exts, (size_t)n, sizeof(pm_count_t), cmp_count_desc);
    *files_out = files;
    *tests_out = tests;
    if (sb) {
        sb_printf(sb, "## Languages (%lld indexed files, %lld test-like paths)\n", files, tests);
        for (int i = 0; i < n && i < 6; i++) {
            sb_printf(sb, "%s %s: %lld", i ? "," : "-", exts[i].key, exts[i].n);
        }
        sb_puts(sb, "\n\n");
    }
    if (jd) {
        yyjson_mut_val *arr = yyjson_mut_arr(jd);
        for (int i = 0; i < n && i < 6; i++) {
            yyjson_mut_val *o = yyjson_mut_obj(jd);
            yyjson_mut_obj_add_strcpy(jd, o, "ext", exts[i].key);
            yyjson_mut_obj_add_int(jd, o, "files", exts[i].n);
            yyjson_mut_arr_add_val(arr, o);
        }
        yyjson_mut_obj_add_val(jd, jroot, "languages", arr);
        yyjson_mut_obj_add_int(jd, jroot, "files", files);
        yyjson_mut_obj_add_int(jd, jroot, "test_paths", tests);
    }
}

static void brief_modules(sqlite3 *db, const char *project, pm_sb_t *sb, yyjson_mut_doc *jd,
                          yyjson_mut_val *jroot) {
    pm_count_t mods[256];
    int n = 0;
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT file_path, COUNT(*) FROM nodes WHERE project=?1 AND label IN "
                      "('Function','Method','Class','Interface','Struct','Type','Trait','Enum') "
                      "GROUP BY file_path";
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *p = (const char *)sqlite3_column_text(st, 0);
            if (!p || !p[0] || is_test_path(p)) {
                continue;
            }
            char m[160];
            module_of(p, m, sizeof(m));
            n = count_add(mods, n, 256, m, sqlite3_column_int64(st, 1));
        }
    }
    sqlite3_finalize(st);
    qsort(mods, (size_t)n, sizeof(pm_count_t), cmp_count_desc);
    if (sb) {
        sb_puts(sb, "## Module map (symbols per module, tests excluded)\n");
        for (int i = 0; i < n && i < 10; i++) {
            sb_printf(sb, "- %s: %lld\n", mods[i].key, mods[i].n);
        }
        if (n > 10) {
            sb_printf(sb, "- ... %d more modules\n", n - 10);
        }
        sb_puts(sb, "\n");
    }
    if (jd) {
        yyjson_mut_val *arr = yyjson_mut_arr(jd);
        for (int i = 0; i < n && i < 10; i++) {
            yyjson_mut_val *o = yyjson_mut_obj(jd);
            yyjson_mut_obj_add_strcpy(jd, o, "module", mods[i].key);
            yyjson_mut_obj_add_int(jd, o, "symbols", mods[i].n);
            yyjson_mut_arr_add_val(arr, o);
        }
        yyjson_mut_obj_add_val(jd, jroot, "modules", arr);
    }
}

static const char *short_qn(const char *project, const char *qn) {
    size_t pl = strlen(project);
    if (qn && strncmp(qn, project, pl) == 0 && qn[pl] == '.') {
        return qn + pl + 1;
    }
    return qn ? qn : "";
}

static void brief_entry_points(sqlite3 *db, const char *project, pm_sb_t *sb, yyjson_mut_doc *jd,
                               yyjson_mut_val *jroot) {
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT qualified_name, file_path, start_line FROM nodes WHERE project=?1 "
                      "AND label IN ('Function','Method') AND (name IN ('main','Main') OR "
                      "file_path LIKE '%__main__.py') ORDER BY file_path, start_line LIMIT 8";
    yyjson_mut_val *arr = jd ? yyjson_mut_arr(jd) : NULL;
    int n = 0;
    if (sb) {
        sb_puts(sb, "## Entry points\n");
    }
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *qn = short_qn(project, (const char *)sqlite3_column_text(st, 0));
            const char *f = (const char *)sqlite3_column_text(st, 1);
            int line = sqlite3_column_int(st, 2);
            if (sb) {
                sb_printf(sb, "- %s (%s:%d)\n", qn, f ? f : "", line);
            }
            if (arr) {
                yyjson_mut_val *o = yyjson_mut_obj(jd);
                yyjson_mut_obj_add_strcpy(jd, o, "qn", qn);
                yyjson_mut_obj_add_strcpy(jd, o, "file", f ? f : "");
                yyjson_mut_obj_add_int(jd, o, "line", line);
                yyjson_mut_arr_add_val(arr, o);
            }
            n++;
        }
    }
    sqlite3_finalize(st);
    long long routes = 0;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM nodes WHERE project=?1 AND label='Route'", -1,
                           &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            routes = sqlite3_column_int64(st, 0);
        }
    }
    sqlite3_finalize(st);
    if (sb) {
        if (n == 0) {
            sb_puts(sb, "- no main functions indexed (library or framework project)\n");
        }
        if (routes > 0) {
            sb_printf(sb, "- %lld HTTP routes indexed (get_architecture aspects=[\"routes\"])\n",
                      routes);
        }
        sb_puts(sb, "\n");
    }
    if (jd) {
        yyjson_mut_obj_add_val(jd, jroot, "entry_points", arr);
        yyjson_mut_obj_add_int(jd, jroot, "routes", routes);
    }
}

static void brief_hotspots(sqlite3 *db, const char *project, pm_sb_t *sb, yyjson_mut_doc *jd,
                           yyjson_mut_val *jroot) {
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT n.qualified_name, n.file_path, COUNT(*) AS c FROM edges e "
                      "JOIN nodes n ON n.id = e.target_id WHERE e.project=?1 AND e.type='CALLS' "
                      "AND n.label IN ('Function','Method') AND n.file_path NOT LIKE '<%' "
                      "GROUP BY n.id "
                      "ORDER BY c DESC, n.qualified_name LIMIT 8";
    yyjson_mut_val *arr = jd ? yyjson_mut_arr(jd) : NULL;
    if (sb) {
        sb_puts(sb, "## Hotspots (most-called functions; changes here ripple)\n");
    }
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *qn = short_qn(project, (const char *)sqlite3_column_text(st, 0));
            const char *f = (const char *)sqlite3_column_text(st, 1);
            long long c = sqlite3_column_int64(st, 2);
            if (sb) {
                sb_printf(sb, "- %s (%s) <- %lld callers\n", qn, f ? f : "", c);
            }
            if (arr) {
                yyjson_mut_val *o = yyjson_mut_obj(jd);
                yyjson_mut_obj_add_strcpy(jd, o, "qn", qn);
                yyjson_mut_obj_add_strcpy(jd, o, "file", f ? f : "");
                yyjson_mut_obj_add_int(jd, o, "callers", c);
                yyjson_mut_arr_add_val(arr, o);
            }
        }
    }
    sqlite3_finalize(st);
    if (sb) {
        sb_puts(sb, "\n");
    }
    if (jd) {
        yyjson_mut_obj_add_val(jd, jroot, "hotspots", arr);
    }
}

static void brief_gaps(sqlite3 *db, const char *project, pm_sb_t *sb, yyjson_mut_doc *jd,
                       yyjson_mut_val *jroot) {
    sqlite3_stmt *st = NULL;
    long long partial = 0, unusable = 0, skipped = 0, unresolved = 0;
    if (sqlite3_prepare_v2(db, "SELECT kind, COUNT(*) FROM index_coverage WHERE project=?1 "
                               "GROUP BY kind",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *k = (const char *)sqlite3_column_text(st, 0);
            long long c = sqlite3_column_int64(st, 1);
            if (!k) {
                continue;
            }
            if (strcmp(k, "parse_partial") == 0) {
                partial += c;
            } else if (strcmp(k, "parse_unusable") == 0) {
                unusable += c;
            } else if (strcmp(k, "unresolved_calls") == 0) {
                unresolved += c;
            } else {
                skipped += c;
            }
        }
    }
    sqlite3_finalize(st);
    if (sb) {
        sb_printf(sb, "## Index gaps\n- files partly parsed: %lld, unusable: %lld, not indexed: "
                      "%lld, with unresolved calls: %lld\n",
                  partial, unusable, skipped, unresolved);
        sb_puts(sb, "- context_pack certificates name the gaps that affect a given task\n\n");
    }
    if (jd) {
        yyjson_mut_val *o = yyjson_mut_obj(jd);
        yyjson_mut_obj_add_int(jd, o, "parse_partial", partial);
        yyjson_mut_obj_add_int(jd, o, "parse_unusable", unusable);
        yyjson_mut_obj_add_int(jd, o, "not_indexed", skipped);
        yyjson_mut_obj_add_int(jd, o, "unresolved_calls", unresolved);
        yyjson_mut_obj_add_val(jd, jroot, "gaps", o);
    }
}

char *cbm_project_brief(sqlite3 *db, const char *project, const char *root_path,
                        const char *generation, bool has_adr, const char *args_json, char *err,
                        size_t err_size) {
    if (!db || !project) {
        set_err(err, err_size, "project_brief: project store unavailable");
        return NULL;
    }
    bool as_json = false;
    if (args_json) {
        yyjson_doc *a = yyjson_read(args_json, strlen(args_json), 0);
        const char *fmt = a ? yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(a), "format"))
                            : NULL;
        as_json = fmt && strcmp(fmt, "json") == 0;
        yyjson_doc_free(a);
    }
    pm_cmds_t cmds;
    memset(&cmds, 0, sizeof(cmds));
    detect_commands(root_path, &cmds);
    long long files = 0, tests = 0;

    if (as_json) {
        yyjson_mut_doc *jd = yyjson_mut_doc_new(NULL);
        if (!jd) {
            set_err(err, err_size, "project_brief: out of memory");
            return NULL;
        }
        yyjson_mut_val *root = yyjson_mut_obj(jd);
        yyjson_mut_doc_set_root(jd, root);
        yyjson_mut_obj_add_strcpy(jd, root, "project", project);
        yyjson_mut_obj_add_strcpy(jd, root, "generation", generation ? generation : "");
        yyjson_mut_val *carr = yyjson_mut_arr(jd);
        for (int i = 0; i < cmds.n; i++) {
            yyjson_mut_val *o = yyjson_mut_obj(jd);
            yyjson_mut_obj_add_strcpy(jd, o, "command", cmds.items[i].cmd);
            yyjson_mut_obj_add_strcpy(jd, o, "source", cmds.items[i].src);
            yyjson_mut_arr_add_val(carr, o);
        }
        yyjson_mut_obj_add_val(jd, root, "commands", carr);
        brief_languages(db, project, NULL, jd, root, &files, &tests);
        brief_modules(db, project, NULL, jd, root);
        brief_entry_points(db, project, NULL, jd, root);
        brief_hotspots(db, project, NULL, jd, root);
        brief_gaps(db, project, NULL, jd, root);
        yyjson_mut_obj_add_bool(jd, root, "adr", has_adr);
        char *out = yyjson_mut_write(jd, 0, NULL);
        yyjson_mut_doc_free(jd);
        if (!out) {
            set_err(err, err_size, "project_brief: out of memory");
        }
        return out;
    }

    pm_sb_t sb = {0};
    sb_printf(&sb, "# Project brief: %s\n", project);
    sb_printf(&sb, "index generation %s. Stable until the index changes: safe to keep in a "
                   "cached prompt prefix.\n\n",
              generation && generation[0] ? generation : "unknown");
    sb_puts(&sb, "## Build and test commands (detected, verify before relying on them)\n");
    if (cmds.n == 0) {
        sb_puts(&sb, "- none detected from package.json, Makefile, go.mod, Cargo.toml, "
                     "pyproject.toml, pom.xml or build.gradle\n");
    }
    for (int i = 0; i < cmds.n; i++) {
        sb_printf(&sb, "- `%s` (%s)\n", cmds.items[i].cmd, cmds.items[i].src);
    }
    sb_puts(&sb, "\n");
    brief_languages(db, project, &sb, NULL, NULL, &files, &tests);
    brief_modules(db, project, &sb, NULL, NULL);
    brief_entry_points(db, project, &sb, NULL, NULL);
    brief_hotspots(db, project, &sb, NULL, NULL);
    brief_gaps(db, project, &sb, NULL, NULL);
    sb_printf(&sb, "## Decisions\n- %s\n\n",
              has_adr ? "architecture decision record present: manage_adr(mode=\"get\")"
                      : "no architecture decision record yet");
    sb_puts(&sb, "## Working method\n- context_pack(task) for the code a task needs; read the "
                 "escalate ranges only when the verdict is not likely_complete\n"
                 "- task_state() at the start of a fresh context; task_state(mode=\"update\") "
                 "after each decision\n");
    char *out = sb_take(&sb);
    if (!out) {
        set_err(err, err_size, "project_brief: out of memory");
    }
    return out;
}

/* ── task_state ─────────────────────────────────────────────────────── */

typedef struct {
    char *items[PM_MAX_LIST];
    int n;
} pm_list_t;

typedef struct {
    char *goal;
    pm_list_t decisions;
    pm_list_t open;
    pm_list_t done;
    pm_list_t notes;
    long long revision;
} pm_state_t;

static void list_free(pm_list_t *l) {
    for (int i = 0; i < l->n; i++) {
        free(l->items[i]);
    }
    l->n = 0;
}

static void state_free(pm_state_t *s) {
    free(s->goal);
    s->goal = NULL;
    list_free(&s->decisions);
    list_free(&s->open);
    list_free(&s->done);
    list_free(&s->notes);
}

static char *clip_dup(const char *s) {
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s);
    if (n > PM_MAX_ITEM_CHARS) {
        n = PM_MAX_ITEM_CHARS;
    }
    char *d = malloc(n + 1);
    if (!d) {
        return NULL;
    }
    memcpy(d, s, n);
    d[n] = '\0';
    for (char *p = d; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '\t') {
            *p = ' ';
        }
    }
    return d;
}

static void list_push(pm_list_t *l, const char *s, int cap) {
    char *d = clip_dup(s);
    if (!d || !d[0]) {
        free(d);
        return;
    }
    for (int i = 0; i < l->n; i++) {
        if (strcmp(l->items[i], d) == 0) {
            free(d);
            return;
        }
    }
    if (l->n >= cap) {
        free(l->items[0]);
        memmove(&l->items[0], &l->items[1], sizeof(char *) * (size_t)(l->n - 1));
        l->n--;
    }
    l->items[l->n++] = d;
}

static void list_from_json(pm_list_t *l, yyjson_val *arr, int cap) {
    size_t i, max;
    yyjson_val *v;
    if (!arr || !yyjson_is_arr(arr)) {
        return;
    }
    yyjson_arr_foreach(arr, i, max, v) {
        if (yyjson_is_str(v)) {
            list_push(l, yyjson_get_str(v), cap);
        }
    }
}

static void state_path(const char *dir, const char *project, char *out, size_t n) {
    char safe[256];
    size_t j = 0;
    for (const char *p = project; *p && j + 1 < sizeof(safe); p++) {
        unsigned char ch = (unsigned char)*p;
        safe[j++] = (isalnum(ch) || ch == '-' || ch == '_' || ch == '.') ? (char)ch : '_';
    }
    safe[j] = '\0';
    snprintf(out, n, "%s/%s.json", dir, safe);
}

static void state_load(const char *path, pm_state_t *s) {
    memset(s, 0, sizeof(*s));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return;
    }
    char *buf = malloc(PM_MAX_FILE_READ + 1);
    size_t n = buf ? fread(buf, 1, PM_MAX_FILE_READ, f) : 0;
    fclose(f);
    if (!buf) {
        return;
    }
    buf[n] = '\0';
    yyjson_doc *doc = yyjson_read(buf, n, 0);
    free(buf);
    yyjson_val *r = doc ? yyjson_doc_get_root(doc) : NULL;
    if (r && yyjson_is_obj(r)) {
        const char *g = yyjson_get_str(yyjson_obj_get(r, "goal"));
        s->goal = g && g[0] ? clip_dup(g) : NULL;
        list_from_json(&s->decisions, yyjson_obj_get(r, "decisions"), PM_MAX_LIST);
        list_from_json(&s->open, yyjson_obj_get(r, "open"), PM_MAX_LIST);
        list_from_json(&s->done, yyjson_obj_get(r, "done"), PM_MAX_LIST);
        list_from_json(&s->notes, yyjson_obj_get(r, "notes"), PM_MAX_NOTES);
        yyjson_val *rev = yyjson_obj_get(r, "revision");
        s->revision = rev && yyjson_is_int(rev) ? yyjson_get_sint(rev) : 0;
    }
    yyjson_doc_free(doc);
}

static yyjson_mut_val *list_json(yyjson_mut_doc *d, const pm_list_t *l) {
    yyjson_mut_val *arr = yyjson_mut_arr(d);
    for (int i = 0; i < l->n; i++) {
        yyjson_mut_arr_add_strcpy(d, arr, l->items[i]);
    }
    return arr;
}

static bool state_save(const char *dir, const char *path, const pm_state_t *s) {
    if (!cbm_mkdir_p(dir, 0700)) {
        return false;
    }
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d) {
        return false;
    }
    yyjson_mut_val *r = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, r);
    yyjson_mut_obj_add_int(d, r, "version", 1);
    yyjson_mut_obj_add_int(d, r, "revision", s->revision);
    yyjson_mut_obj_add_strcpy(d, r, "goal", s->goal ? s->goal : "");
    yyjson_mut_obj_add_val(d, r, "decisions", list_json(d, &s->decisions));
    yyjson_mut_obj_add_val(d, r, "open", list_json(d, &s->open));
    yyjson_mut_obj_add_val(d, r, "done", list_json(d, &s->done));
    yyjson_mut_obj_add_val(d, r, "notes", list_json(d, &s->notes));
    size_t len = 0;
    char *text = yyjson_mut_write(d, YYJSON_WRITE_PRETTY, &len);
    yyjson_mut_doc_free(d);
    if (!text) {
        return false;
    }
    char tmp[4200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(text, 1, len, f) == len;
    if (f) {
        ok = fclose(f) == 0 && ok;
    }
    free(text);
    if (ok) {
        ok = cbm_rename_replace(tmp, path) == 0;
    }
    if (!ok) {
        remove(tmp);
    }
    return ok;
}

/* Close open items matched by exact text or by 1-based number. */
static void close_items(pm_state_t *s, yyjson_val *arr) {
    size_t i, max;
    yyjson_val *v;
    if (!arr || !yyjson_is_arr(arr)) {
        return;
    }
    bool remove_mask[PM_MAX_LIST] = {false};
    yyjson_arr_foreach(arr, i, max, v) {
        for (int k = 0; k < s->open.n; k++) {
            bool hit = (yyjson_is_str(v) && strcmp(s->open.items[k], yyjson_get_str(v)) == 0) ||
                       (yyjson_is_int(v) && yyjson_get_sint(v) == k + 1);
            if (hit) {
                remove_mask[k] = true;
            }
        }
    }
    int w = 0;
    for (int k = 0; k < s->open.n; k++) {
        if (remove_mask[k]) {
            list_push(&s->done, s->open.items[k], PM_MAX_LIST);
            free(s->open.items[k]);
        } else {
            s->open.items[w++] = s->open.items[k];
        }
    }
    s->open.n = w;
}

typedef struct {
    char path[512];
    bool untracked;
} pm_change_t;

static int live_changes(const char *root, pm_change_t *out, int cap, int *total, bool *available) {
    *total = 0;
    *available = false;
    if (!root || !root[0]) {
        return 0;
    }
    cbm_worktree_status_t st;
    memset(&st, 0, sizeof(st));
    if (cbm_git_worktree_status(root, cap, &st) != 0 || !st.available) {
        cbm_git_worktree_status_free(&st);
        return 0;
    }
    *available = true;
    *total = st.tracked_count + st.untracked_count;
    int n = 0;
    for (int i = 0; i < st.tracked_sample_count && n < cap; i++, n++) {
        snprintf(out[n].path, sizeof(out[n].path), "%s", st.tracked_paths[i]);
        out[n].untracked = false;
    }
    for (int i = 0; i < st.untracked_sample_count && n < cap; i++, n++) {
        snprintf(out[n].path, sizeof(out[n].path), "%s", st.untracked_paths[i]);
        out[n].untracked = true;
    }
    cbm_git_worktree_status_free(&st);
    return n;
}

static void render_list_text(pm_sb_t *sb, const char *title, const pm_list_t *l, bool numbered) {
    sb_printf(sb, "## %s (%d)\n", title, l->n);
    if (l->n == 0) {
        sb_puts(sb, "- none\n");
    }
    for (int i = 0; i < l->n; i++) {
        if (numbered) {
            sb_printf(sb, "%d. %s\n", i + 1, l->items[i]);
        } else {
            sb_printf(sb, "- %s\n", l->items[i]);
        }
    }
    sb_puts(sb, "\n");
}

static char *render_state(sqlite3 *db, const char *project, const char *root,
                          const pm_state_t *s, bool as_json) {
    pm_change_t changes[PM_CHANGED_FILES];
    int total = 0;
    bool available = false;
    int nch = live_changes(root, changes, PM_CHANGED_FILES, &total, &available);
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT name, label, start_line FROM nodes WHERE project=?1 AND "
                      "file_path=?2 AND label IN ('Function','Method','Class','Interface',"
                      "'Struct','Type','Trait','Enum') ORDER BY start_line, name LIMIT ?3";
    if (db) {
        if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) {
            sqlite3_finalize(st);
            st = NULL;
        }
    }
    char *out = NULL;
    if (as_json) {
        yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
        if (!d) {
            sqlite3_finalize(st);
            return NULL;
        }
        yyjson_mut_val *r = yyjson_mut_obj(d);
        yyjson_mut_doc_set_root(d, r);
        yyjson_mut_obj_add_strcpy(d, r, "project", project);
        yyjson_mut_obj_add_int(d, r, "revision", s->revision);
        yyjson_mut_obj_add_strcpy(d, r, "goal", s->goal ? s->goal : "");
        yyjson_mut_obj_add_val(d, r, "decisions", list_json(d, &s->decisions));
        yyjson_mut_obj_add_val(d, r, "open", list_json(d, &s->open));
        yyjson_mut_obj_add_val(d, r, "done", list_json(d, &s->done));
        yyjson_mut_obj_add_val(d, r, "notes", list_json(d, &s->notes));
        yyjson_mut_obj_add_bool(d, r, "worktree_available", available);
        yyjson_mut_obj_add_int(d, r, "changed_total", total);
        yyjson_mut_val *arr = yyjson_mut_arr(d);
        for (int i = 0; i < nch; i++) {
            yyjson_mut_val *o = yyjson_mut_obj(d);
            yyjson_mut_obj_add_strcpy(d, o, "path", changes[i].path);
            yyjson_mut_obj_add_bool(d, o, "untracked", changes[i].untracked);
            yyjson_mut_val *syms = yyjson_mut_arr(d);
            if (st) {
                sqlite3_reset(st);
                sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, changes[i].path, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 3, PM_SYMBOLS_PER_FILE);
                while (sqlite3_step(st) == SQLITE_ROW) {
                    yyjson_mut_arr_add_strcpy(d, syms, (const char *)sqlite3_column_text(st, 0));
                }
            }
            yyjson_mut_obj_add_val(d, o, "symbols", syms);
            yyjson_mut_arr_add_val(arr, o);
        }
        yyjson_mut_obj_add_val(d, r, "changes", arr);
        out = yyjson_mut_write(d, 0, NULL);
        yyjson_mut_doc_free(d);
        sqlite3_finalize(st);
        return out;
    }
    pm_sb_t sb = {0};
    sb_printf(&sb, "# Task state (revision %lld)\n\n## Goal\n%s\n\n", s->revision,
              s->goal ? s->goal : "not set: task_state(mode=\"update\", goal=\"...\")");
    render_list_text(&sb, "Open items", &s->open, true);
    render_list_text(&sb, "Decisions", &s->decisions, false);
    if (s->done.n > 0) {
        render_list_text(&sb, "Done", &s->done, false);
    }
    if (s->notes.n > 0) {
        render_list_text(&sb, "Notes", &s->notes, false);
    }
    if (!available) {
        sb_puts(&sb, "## Working tree\n- status unavailable (not a git checkout, or git failed)\n");
    } else {
        sb_printf(&sb, "## Working tree (%d changed or new files)\n", total);
        if (total == 0) {
            sb_puts(&sb, "- clean\n");
        }
        for (int i = 0; i < nch; i++) {
            sb_printf(&sb, "- %s%s", changes[i].path, changes[i].untracked ? " (new)" : "");
            int k = 0;
            if (st) {
                sqlite3_reset(st);
                sqlite3_bind_text(st, 1, project, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, changes[i].path, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 3, PM_SYMBOLS_PER_FILE);
                while (sqlite3_step(st) == SQLITE_ROW) {
                    sb_printf(&sb, "%s%s", k++ ? ", " : ": ",
                              (const char *)sqlite3_column_text(st, 0));
                }
            }
            sb_puts(&sb, "\n");
        }
        if (total > nch) {
            sb_printf(&sb, "- ... %d more\n", total - nch);
        }
    }
    sqlite3_finalize(st);
    return sb_take(&sb);
}

bool cbm_task_state_args_read_only(const char *args_json) {
    if (!args_json) {
        return true;
    }
    yyjson_doc *a = yyjson_read(args_json, strlen(args_json), 0);
    if (!a) {
        return false;
    }
    yyjson_val *mode = yyjson_obj_get(yyjson_doc_get_root(a), "mode");
    bool ro = !mode || (yyjson_is_str(mode) && strcmp(yyjson_get_str(mode), "get") == 0);
    yyjson_doc_free(a);
    return ro;
}

char *cbm_task_state(sqlite3 *db, const char *project, const char *root_path,
                     const char *state_dir, const char *args_json, char *err, size_t err_size) {
    if (!project || !state_dir) {
        set_err(err, err_size, "task_state: project is required");
        return NULL;
    }
    yyjson_doc *a = args_json ? yyjson_read(args_json, strlen(args_json), 0) : NULL;
    yyjson_val *r = a ? yyjson_doc_get_root(a) : NULL;
    const char *mode = r ? yyjson_get_str(yyjson_obj_get(r, "mode")) : NULL;
    const char *fmt = r ? yyjson_get_str(yyjson_obj_get(r, "format")) : NULL;
    bool as_json = fmt && strcmp(fmt, "json") == 0;
    if (!mode) {
        mode = "get";
    }
    char path[4096];
    state_path(state_dir, project, path, sizeof(path));
    pm_state_t s;
    state_load(path, &s);
    char *out = NULL;
    if (strcmp(mode, "clear") == 0) {
        remove(path);
        state_free(&s);
        memset(&s, 0, sizeof(s));
        out = render_state(db, project, root_path, &s, as_json);
    } else if (strcmp(mode, "update") == 0) {
        const char *goal = yyjson_get_str(yyjson_obj_get(r, "goal"));
        if (goal) {
            free(s.goal);
            s.goal = goal[0] ? clip_dup(goal) : NULL;
        }
        list_from_json(&s.decisions, yyjson_obj_get(r, "add_decisions"), PM_MAX_LIST);
        list_from_json(&s.open, yyjson_obj_get(r, "add_open"), PM_MAX_LIST);
        list_from_json(&s.notes, yyjson_obj_get(r, "add_notes"), PM_MAX_NOTES);
        close_items(&s, yyjson_obj_get(r, "close"));
        s.revision++;
        if (!state_save(state_dir, path, &s)) {
            state_free(&s);
            yyjson_doc_free(a);
            set_err(err, err_size, "task_state: could not write the state file");
            return NULL;
        }
        out = render_state(db, project, root_path, &s, as_json);
    } else if (strcmp(mode, "get") == 0) {
        out = render_state(db, project, root_path, &s, as_json);
    } else {
        state_free(&s);
        yyjson_doc_free(a);
        set_err(err, err_size, "task_state: mode must be get, update or clear");
        return NULL;
    }
    state_free(&s);
    yyjson_doc_free(a);
    if (!out) {
        set_err(err, err_size, "task_state: out of memory");
    }
    return out;
}
