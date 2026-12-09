/*
 * test_project_memory.c — project_brief, task_state, cost-audit, and the
 * cache-stability guarantees of context_pack.
 */
#include "test_framework.h"

#include <cli/cost_audit.h>
#include <mcp/context_pack.h>
#include <mcp/project_memory.h>
#include <store/store.h>

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_pm_root[256];

static void pm_write(const char *rel, const char *text) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_pm_root, rel);
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void pm_unlink(const char *rel) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_pm_root, rel);
    unlink(path);
}

static int64_t pm_node(cbm_store_t *s, const char *label, const char *name, const char *qn,
                       const char *file, int sl, int el) {
    cbm_node_t n = {0};
    n.project = "proj";
    n.label = label;
    n.name = name;
    n.qualified_name = qn;
    n.file_path = file;
    n.start_line = sl;
    n.end_line = el;
    return cbm_store_upsert_node(s, &n);
}

static cbm_store_t *pm_fixture(void) {
    snprintf(g_pm_root, sizeof(g_pm_root), "/tmp/cbm_pm_test_%d", (int)getpid());
    mkdir(g_pm_root, 0700);
    pm_write("package.json", "{\"name\":\"x\",\"scripts\":{\"test\":\"vitest\",\"build\":\"tsc\"}}");
    pm_write("Makefile", "all: build\nbuild:\n\tcc main.c\ntest: build\n\t./run\nX := 1\n");
    pm_write("main.c", "int helper(void) { return 1; }\nint main(void) { return helper(); }\n");
    cbm_store_t *s = cbm_store_open_memory();
    if (!s) {
        return NULL;
    }
    cbm_store_upsert_project(s, "proj", g_pm_root);
    int64_t h = pm_node(s, "Function", "helper", "proj.main.helper", "main.c", 1, 1);
    int64_t m = pm_node(s, "Function", "main", "proj.main.main", "main.c", 2, 2);
    cbm_edge_t e = {0};
    e.project = "proj";
    e.source_id = m;
    e.target_id = h;
    e.type = "CALLS";
    cbm_store_insert_edge(s, &e);
    cbm_store_upsert_file_hash(s, "proj", "main.c", "abc", 0, 0);
    cbm_store_fts_rebuild(s, "proj", 0);
    return s;
}

static void pm_cleanup(cbm_store_t *s) {
    cbm_store_close(s);
    pm_unlink("package.json");
    pm_unlink("Makefile");
    pm_unlink("main.c");
    rmdir(g_pm_root);
}

TEST(brief_detects_commands_entry_points_and_hotspots) {
    cbm_store_t *s = pm_fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    char *b = cbm_project_brief(cbm_store_get_db(s), "proj", g_pm_root, "g1", false, "{}", err,
                                sizeof(err));
    ASSERT_NOT_NULL(b);
    ASSERT_TRUE(strstr(b, "`npm run test` (package.json)") != NULL);
    ASSERT_TRUE(strstr(b, "`npm run build` (package.json)") != NULL);
    ASSERT_TRUE(strstr(b, "`make test` (Makefile)") != NULL);
    ASSERT_TRUE(strstr(b, "main.main") != NULL);           /* entry point */
    ASSERT_TRUE(strstr(b, "main.helper (main.c) <- 1") != NULL); /* hotspot */
    ASSERT_TRUE(strstr(b, "index generation g1") != NULL);
    free(b);
    pm_cleanup(s);
    PASS();
}

TEST(brief_is_byte_identical_for_unchanged_index) {
    cbm_store_t *s = pm_fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    char *a = cbm_project_brief(cbm_store_get_db(s), "proj", g_pm_root, "g1", true, "{}", err,
                                sizeof(err));
    char *b = cbm_project_brief(cbm_store_get_db(s), "proj", g_pm_root, "g1", true, "{}", err,
                                sizeof(err));
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(b);
    ASSERT_STR_EQ(a, b);
    char *j = cbm_project_brief(cbm_store_get_db(s), "proj", g_pm_root, "g1", true,
                                "{\"format\":\"json\"}", err, sizeof(err));
    ASSERT_NOT_NULL(j);
    ASSERT_TRUE(strstr(j, "\"commands\":[") != NULL);
    ASSERT_TRUE(strstr(j, "\"adr\":true") != NULL);
    free(a);
    free(b);
    free(j);
    pm_cleanup(s);
    PASS();
}

TEST(task_state_update_close_and_clear) {
    cbm_store_t *s = pm_fixture();
    ASSERT_NOT_NULL(s);
    char dir[300];
    snprintf(dir, sizeof(dir), "%s/state", g_pm_root);
    char err[128] = "";
    char *out = cbm_task_state(cbm_store_get_db(s), "proj", g_pm_root, dir,
                               "{\"mode\":\"update\",\"goal\":\"ship it\","
                               "\"add_open\":[\"write tests\",\"update docs\"],"
                               "\"add_decisions\":[\"keep the C API\"]}",
                               err, sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "ship it") != NULL);
    ASSERT_TRUE(strstr(out, "1. write tests") != NULL);
    ASSERT_TRUE(strstr(out, "revision 1") != NULL);
    free(out);
    /* Persisted: a fresh call (new context) sees the same state. */
    out = cbm_task_state(cbm_store_get_db(s), "proj", g_pm_root, dir, "{}", err, sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "keep the C API") != NULL);
    free(out);
    out = cbm_task_state(cbm_store_get_db(s), "proj", g_pm_root, dir,
                         "{\"mode\":\"update\",\"close\":[1]}", err, sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "## Done (1)") != NULL);
    ASSERT_TRUE(strstr(out, "1. update docs") != NULL);
    free(out);
    out = cbm_task_state(cbm_store_get_db(s), "proj", g_pm_root, dir, "{\"mode\":\"clear\"}", err,
                         sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "not set") != NULL);
    free(out);
    out = cbm_task_state(cbm_store_get_db(s), "proj", g_pm_root, dir, "{\"mode\":\"bogus\"}",
                         err, sizeof(err));
    ASSERT_NULL(out);
    ASSERT_TRUE(strstr(err, "mode") != NULL);
    rmdir(dir);
    pm_cleanup(s);
    PASS();
}

TEST(task_state_read_only_gate) {
    ASSERT_TRUE(cbm_task_state_args_read_only("{}"));
    ASSERT_TRUE(cbm_task_state_args_read_only("{\"mode\":\"get\"}"));
    ASSERT_FALSE(cbm_task_state_args_read_only("{\"mode\":\"update\"}"));
    ASSERT_FALSE(cbm_task_state_args_read_only("{\"mode\":\"clear\"}"));
    ASSERT_FALSE(cbm_task_state_args_read_only("not json"));
    PASS();
}

TEST(context_pack_is_deterministic_and_within_budget) {
    cbm_store_t *s = pm_fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    const char *args = "{\"task\":\"helper main\",\"token_budget\":256,\"dedupe\":false}";
    char *a = cbm_context_pack(cbm_store_get_db(s), "proj", g_pm_root, args, NULL, err,
                               sizeof(err));
    char *b = cbm_context_pack(cbm_store_get_db(s), "proj", g_pm_root, args, NULL, err,
                               sizeof(err));
    ASSERT_NOT_NULL(a);
    ASSERT_NOT_NULL(b);
    ASSERT_STR_EQ(a, b); /* identical requests give identical bytes: prefix-cache safe */
    ASSERT_LTE(cbm_cpack_upper_tokens(strlen(a)), 256);
    free(a);
    free(b);
    pm_cleanup(s);
    PASS();
}

TEST(cost_audit_splits_resent_context) {
    char path[256];
    snprintf(path, sizeof(path), "/tmp/cbm_cost_audit_%d.jsonl", (int)getpid());
    FILE *f = fopen(path, "wb");
    ASSERT_NOT_NULL(f);
    /* call 1: 1000 new; call 2: +200 appended, hit; call 3: full miss 1300 re-cached
     * 20 s later; duplicate id line must be ignored. */
    fputs("{\"type\":\"assistant\",\"timestamp\":\"2026-01-01T10:00:00Z\",\"message\":{\"id\":\"a\","
          "\"usage\":{\"input_tokens\":0,\"cache_creation_input_tokens\":1000,"
          "\"cache_read_input_tokens\":0,\"output_tokens\":10}}}\n",
          f);
    fputs("{\"type\":\"assistant\",\"timestamp\":\"2026-01-01T10:00:10Z\",\"message\":{\"id\":\"b\","
          "\"usage\":{\"input_tokens\":0,\"cache_creation_input_tokens\":200,"
          "\"cache_read_input_tokens\":1000,\"output_tokens\":10}}}\n",
          f);
    fputs("{\"type\":\"assistant\",\"timestamp\":\"2026-01-01T10:00:10Z\",\"message\":{\"id\":\"b\","
          "\"usage\":{\"input_tokens\":0,\"cache_creation_input_tokens\":200,"
          "\"cache_read_input_tokens\":1000,\"output_tokens\":10}}}\n",
          f);
    fputs("{\"type\":\"user\",\"message\":{\"content\":\"not counted\"}}\n", f);
    fputs("{\"type\":\"assistant\",\"timestamp\":\"2026-01-01T10:00:30Z\",\"message\":{\"id\":\"c\","
          "\"usage\":{\"input_tokens\":0,\"cache_creation_input_tokens\":25000,"
          "\"cache_read_input_tokens\":0,\"output_tokens\":10}}}\n",
          f);
    fclose(f);
    cbm_cost_audit_t a;
    memset(&a, 0, sizeof(a));
    ASSERT_TRUE(cbm_cost_audit_file(path, &a));
    unlink(path);
    ASSERT_EQ(a.calls, 3);
    ASSERT_EQ(a.full_misses, 1);
    ASSERT_EQ(a.write_new, 1000 + 200 + (25000 - 1200));
    ASSERT_EQ(a.write_resent, 1200);
    ASSERT_EQ(a.resent_prefix_change, 1200);
    ASSERT_EQ(a.cache_read, 1000);
    ASSERT_TRUE(cbm_cost_audit_units_if_cached(&a) < cbm_cost_audit_units(&a));
    PASS();
}

SUITE(project_memory) {
    RUN_TEST(brief_detects_commands_entry_points_and_hotspots);
    RUN_TEST(brief_is_byte_identical_for_unchanged_index);
    RUN_TEST(task_state_update_close_and_clear);
    RUN_TEST(task_state_read_only_gate);
    RUN_TEST(context_pack_is_deterministic_and_within_budget);
    RUN_TEST(cost_audit_splits_resent_context);
}
