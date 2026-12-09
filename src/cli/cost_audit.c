/*
 * cost_audit.c — see cost_audit.h.
 */
#include "cli/cost_audit.h"

#include "foundation/compat_fs.h"
#include "foundation/platform.h"

#include <yyjson/yyjson.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const double W_IN = 1.0;
static const double W_WRITE = 1.25;
static const double W_READ = 0.1;
static const double W_OUT = 5.0;

enum {
    CA_MISS_MIN_WRITE = 20000,
    CA_IDLE_SECONDS = 300,
    CA_MAX_LINE = 64 * 1024 * 1024,
    CA_SEEN_IDS = 4096,
    CA_MAX_DEPTH = 8,
};

/* Seconds since the epoch from an ISO-8601 UTC timestamp ("2026-01-02T03:04:05.678Z"). */
static double iso_seconds(const char *ts) {
    if (!ts) {
        return -1.0;
    }
    int y, mo, d, h, mi;
    double s;
    if (sscanf(ts, "%d-%d-%dT%d:%d:%lf", &y, &mo, &d, &h, &mi, &s) != 6) {
        return -1.0;
    }
    /* Days from civil (Howard Hinnant), valid for the proleptic Gregorian calendar. */
    y -= mo <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = era * 146097 + doe - 719468;
    return (double)days * 86400.0 + h * 3600.0 + mi * 60.0 + s;
}

static int64_t num(yyjson_val *o, const char *k) {
    yyjson_val *v = yyjson_obj_get(o, k);
    if (v && yyjson_is_int(v)) {
        return yyjson_get_sint(v);
    }
    if (v && yyjson_is_real(v)) {
        return (int64_t)yyjson_get_real(v);
    }
    return 0;
}

typedef struct {
    char ids[CA_SEEN_IDS][64];
    int n;
} ca_seen_t;

static bool seen_add(ca_seen_t *s, const char *id) {
    if (!id) {
        return true;
    }
    int lo = s->n > 256 ? s->n - 256 : 0; /* a message repeats within a few lines */
    for (int i = s->n - 1; i >= lo; i--) {
        if (strcmp(s->ids[i % CA_SEEN_IDS], id) == 0) {
            return false;
        }
    }
    snprintf(s->ids[s->n % CA_SEEN_IDS], sizeof(s->ids[0]), "%s", id);
    s->n++;
    return true;
}

bool cbm_cost_audit_file(const char *path, cbm_cost_audit_t *acc) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    ca_seen_t *seen = calloc(1, sizeof(ca_seen_t));
    size_t cap = 1 << 16;
    char *line = malloc(cap);
    if (!seen || !line) {
        free(seen);
        free(line);
        fclose(f);
        return false;
    }
    int64_t prev_ctx = -1;
    double prev_t = -1.0;
    for (;;) {
        size_t len = 0;
        int ch;
        while ((ch = fgetc(f)) != EOF && ch != '\n') {
            if (len + 1 >= cap) {
                if (cap >= CA_MAX_LINE) {
                    continue; /* skip the rest of an absurd line */
                }
                char *n = realloc(line, cap * 2);
                if (!n) {
                    break;
                }
                line = n;
                cap *= 2;
            }
            line[len++] = (char)ch;
        }
        if (len == 0 && ch == EOF) {
            break;
        }
        line[len] = '\0';
        yyjson_doc *doc = yyjson_read(line, len, 0);
        yyjson_val *root = doc ? yyjson_doc_get_root(doc) : NULL;
        const char *type = root ? yyjson_get_str(yyjson_obj_get(root, "type")) : NULL;
        yyjson_val *msg = root ? yyjson_obj_get(root, "message") : NULL;
        yyjson_val *usage = msg && yyjson_is_obj(msg) ? yyjson_obj_get(msg, "usage") : NULL;
        if (type && strcmp(type, "assistant") == 0 && usage && yyjson_is_obj(usage) &&
            seen_add(seen, yyjson_get_str(yyjson_obj_get(msg, "id")))) {
            int64_t in = num(usage, "input_tokens");
            int64_t write = num(usage, "cache_creation_input_tokens");
            int64_t read = num(usage, "cache_read_input_tokens");
            int64_t out = num(usage, "output_tokens");
            int64_t ctx = in + write + read;
            double t = iso_seconds(yyjson_get_str(yyjson_obj_get(root, "timestamp")));
            int64_t fresh = write;
            if (prev_ctx >= 0) {
                int64_t grown = ctx > prev_ctx ? ctx - prev_ctx : 0;
                fresh = write < grown ? write : grown;
                int64_t resent = write - fresh;
                if (resent > 0) {
                    if (ctx < prev_ctx) {
                        acc->resent_after_compaction += resent;
                    } else if (t >= 0 && prev_t >= 0 && t - prev_t > CA_IDLE_SECONDS) {
                        acc->resent_after_idle += resent;
                    } else {
                        acc->resent_prefix_change += resent;
                    }
                }
                acc->write_resent += resent;
                if (read == 0 && write > CA_MISS_MIN_WRITE) {
                    acc->full_misses++;
                }
            }
            acc->calls++;
            acc->uncached_input += in;
            acc->write_new += fresh;
            acc->cache_read += read;
            acc->output += out;
            prev_ctx = ctx;
            prev_t = t;
        }
        yyjson_doc_free(doc);
        if (ch == EOF) {
            break;
        }
    }
    free(line);
    free(seen);
    fclose(f);
    acc->files++;
    return true;
}

double cbm_cost_audit_units(const cbm_cost_audit_t *a) {
    return W_IN * (double)a->uncached_input + W_WRITE * (double)(a->write_new + a->write_resent) +
           W_READ * (double)a->cache_read + W_OUT * (double)a->output;
}

double cbm_cost_audit_units_if_cached(const cbm_cost_audit_t *a) {
    return W_IN * (double)a->uncached_input + W_WRITE * (double)a->write_new +
           W_READ * (double)(a->cache_read + a->write_resent) + W_OUT * (double)a->output;
}

static bool has_suffix(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && strcmp(s + n - m, suf) == 0;
}

static void walk(const char *path, int depth, cbm_cost_audit_t *acc) {
    cbm_path_info_t info;
    if (cbm_path_info_utf8(path, &info) != CBM_PATH_INFO_OK || info.is_symlink) {
        return;
    }
    if (info.is_regular) {
        if (has_suffix(path, ".jsonl")) {
            (void)cbm_cost_audit_file(path, acc);
        }
        return;
    }
    if (!info.is_directory || depth > CA_MAX_DEPTH) {
        return;
    }
    cbm_dir_t *d = cbm_opendir(path);
    if (!d) {
        return;
    }
    cbm_dirent_t *e;
    while ((e = cbm_readdir(d)) != NULL) {
        if (strcmp(e->name, ".") == 0 || strcmp(e->name, "..") == 0) {
            continue;
        }
        char child[4096];
        int w = snprintf(child, sizeof(child), "%s/%s", path, e->name);
        if (w > 0 && (size_t)w < sizeof(child)) {
            walk(child, depth + 1, acc);
        }
    }
    cbm_closedir(d);
}

static double pct(double a, double b) {
    return b > 0 ? 100.0 * a / b : 0.0;
}

static void usage(void) {
    printf("usage: codebase-memory-mcp cost-audit [--json] [--usd-per-mtok=N] [PATH ...]\n"
           "  Reads coding-agent transcripts (Claude Code JSONL; default ~/.claude/projects)\n"
           "  and reports where the token bill goes. Only usage counters are read.\n");
}

int cbm_cmd_cost_audit(int argc, char **argv) {
    bool json = false;
    double usd = 0.0;
    const char *paths[64];
    int npaths = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (strncmp(argv[i], "--usd-per-mtok=", 15) == 0) {
            usd = atof(argv[i] + 15);
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else if (npaths < 64) {
            paths[npaths++] = argv[i];
        }
    }
    char def[4096];
    if (npaths == 0) {
        const char *home = cbm_get_home_dir();
        snprintf(def, sizeof(def), "%s/.claude/projects", home ? home : ".");
        paths[npaths++] = def;
    }
    cbm_cost_audit_t a;
    memset(&a, 0, sizeof(a));
    for (int i = 0; i < npaths; i++) {
        walk(paths[i], 0, &a);
    }
    double units = cbm_cost_audit_units(&a);
    double fixed = cbm_cost_audit_units_if_cached(&a);
    int64_t tokens = a.uncached_input + a.write_new + a.write_resent + a.cache_read + a.output;
    if (json) {
        printf("{\"files\":%lld,\"calls\":%lld,\"full_misses\":%lld,\"tokens\":%lld,"
               "\"uncached_input\":%lld,\"cache_write_new\":%lld,\"cache_write_resent\":%lld,"
               "\"cache_read\":%lld,\"output\":%lld,\"resent_after_idle\":%lld,"
               "\"resent_after_compaction\":%lld,\"resent_prefix_change\":%lld,"
               "\"cost_units\":%.0f,\"cost_units_if_cached\":%.0f}\n",
               (long long)a.files, (long long)a.calls, (long long)a.full_misses,
               (long long)tokens, (long long)a.uncached_input, (long long)a.write_new,
               (long long)a.write_resent, (long long)a.cache_read, (long long)a.output,
               (long long)a.resent_after_idle, (long long)a.resent_after_compaction,
               (long long)a.resent_prefix_change, units, fixed);
        return 0;
    }
    if (a.calls == 0) {
        printf("No model calls with usage counters found under the given paths.\n");
        return 0;
    }
    printf("cost-audit: %lld transcripts, %lld model calls, %lld tokens\n\n", (long long)a.files,
           (long long)a.calls, (long long)tokens);
    printf("%-34s %14s %8s %10s\n", "component", "tokens", "tokens%", "cost%");
    struct {
        const char *name;
        int64_t tok;
        double w;
    } rows[] = {
        {"uncached input", a.uncached_input, W_IN},
        {"cache write: new context", a.write_new, W_WRITE},
        {"cache write: re-sent context", a.write_resent, W_WRITE},
        {"cache read", a.cache_read, W_READ},
        {"output", a.output, W_OUT},
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        printf("%-34s %14lld %7.1f%% %9.1f%%\n", rows[i].name, (long long)rows[i].tok,
               pct((double)rows[i].tok, (double)tokens), pct(rows[i].w * (double)rows[i].tok, units));
    }
    printf("\nfull cache misses: %lld of %lld calls (%.0f%%)\n", (long long)a.full_misses,
           (long long)a.calls, pct((double)a.full_misses, (double)a.calls));
    printf("re-sent context by cause: prompt prefix changed %.0f%%, cache expired after idle "
           "%.0f%%, history compacted %.0f%%\n",
           pct((double)a.resent_prefix_change, (double)a.write_resent),
           pct((double)a.resent_after_idle, (double)a.write_resent),
           pct((double)a.resent_after_compaction, (double)a.write_resent));
    printf("cost if re-sent context had been cache hits: %.0f%% lower\n",
           pct(units - fixed, units));
    if (usd > 0) {
        printf("estimated spend at $%.2f per million input tokens: $%.2f (could be $%.2f)\n", usd,
               units * usd / 1e6, fixed * usd / 1e6);
    }
    printf("\nWhat to do:\n");
    if (pct((double)a.write_resent, (double)tokens) > 5.0) {
        printf("- Keep one model per session and avoid changing tools, settings or early "
               "messages mid-session; each change re-caches the whole conversation.\n");
        printf("- Do side work (searches, reviews) in subagents so the main context's prefix "
               "stays untouched.\n");
    }
    if (a.resent_after_idle > 0) {
        printf("- Pauses over 5 minutes expire the cache; a 1-hour cache costs 2x per write but "
               "pays off for long pauses.\n");
    }
    if (a.resent_after_compaction > 0) {
        printf("- Compaction re-caches the history; start fresh contexts with task_state and "
               "project_brief instead of compacting long sessions.\n");
    }
    printf("- Keep large tool outputs out of long-lived contexts: an output of S tokens kept "
           "for N more calls costs about S x (1.25 + 0.1 N).\n");
    return 0;
}
