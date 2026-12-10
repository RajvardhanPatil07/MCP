/*
 * test_context_gate.c — the write-time context gate: decisions, escalation, ledger,
 * hook adapter and shell rewrite.
 */
#include "test_framework.h"

#include <mcp/context_gate.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_gate_dir[256];

static void gate_reset_dir(void) {
    snprintf(g_gate_dir, sizeof(g_gate_dir), "/tmp/cbm_gate_test_%d", (int)getpid());
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_gate_dir);
    (void)system(cmd);
    mkdir(g_gate_dir, 0700);
}

/* A Python module with many functions: large enough to gate. */
static char *make_module(int nfuncs, const char *special) {
    size_t cap = 256 + (size_t)nfuncs * 600;
    char *buf = malloc(cap);
    size_t k = 0;
    k += (size_t)snprintf(buf + k, cap - k, "import os\nimport sys\n\nCONSTANT = 3\n\n");
    for (int i = 0; i < nfuncs; i++) {
        const char *name = (i == nfuncs / 2 && special) ? special : NULL;
        char nm[64];
        if (name) {
            snprintf(nm, sizeof(nm), "%s", name);
        } else {
            snprintf(nm, sizeof(nm), "helper_%d", i);
        }
        k += (size_t)snprintf(buf + k, cap - k,
                              "def %s(value, other):\n"
                              "    \"\"\"Compute something for item %d.\"\"\"\n"
                              "    total = value + other + %d\n"
                              "    for step in range(10):\n"
                              "        total = total * 2 + step\n"
                              "    if total > 1000:\n"
                              "        total = total %% 97\n"
                              "    result = [total, value, other]\n"
                              "    return result\n\n",
                              nm, i, i);
    }
    buf[k] = '\0';
    return buf;
}

static cbm_gate_req_t req_for(const char *path, const char *content) {
    cbm_gate_req_t r;
    memset(&r, 0, sizeof(r));
    r.path = path;
    r.content = content;
    r.len = strlen(content);
    return r;
}

TEST(gate_small_file_passes_whole) {
    gate_reset_dir();
    const char *src = "def a():\n    return 1\n";
    cbm_gate_req_t r = req_for("/x/small.py", src);
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FULL);
    ASSERT_NULL(res.text);
    cbm_gate_res_free(&res);
    PASS();
}

TEST(gate_focus_shows_matching_body_and_hides_others) {
    gate_reset_dir();
    char *src = make_module(40, "parse_server_name");
    ASSERT_EQ(cbm_gate_note(g_gate_dir, "prompt", "Fix the server name parsing"), 0);
    cbm_gate_req_t r = req_for("/x/app.py", src);
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FOCUS);
    ASSERT_NOT_NULL(res.text);
    ASSERT(strstr(res.text, "[context gate]") != NULL);
    ASSERT(strstr(res.text, "def parse_server_name(value, other):") != NULL);
    /* the matching body is shown whole */
    ASSERT(strstr(res.text, "Compute something for item 20.") != NULL);
    /* another body is hidden, its signature kept */
    ASSERT(strstr(res.text, "def helper_3(value, other):") != NULL);
    ASSERT(strstr(res.text, "Compute something for item 3.") == NULL);
    ASSERT(strstr(res.text, "hidden") != NULL);
    ASSERT_LT(res.tokens_out, res.tokens_in / 2);
    ASSERT_GTE(res.defs_full, 1);
    cbm_gate_res_free(&res);
    free(src);
    PASS();
}

TEST(gate_asking_again_after_focus_returns_whole_file) {
    gate_reset_dir();
    char *src = make_module(40, "parse_server_name");
    cbm_gate_note(g_gate_dir, "prompt", "server name parsing");
    cbm_gate_req_t r = req_for("/x/app.py", src);
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FOCUS);
    cbm_gate_res_free(&res);
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FULL);
    cbm_gate_res_free(&res);
    /* the agent now holds the whole file: a third read is a stub */
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_STUB);
    ASSERT(strstr(res.text, "unchanged") != NULL);
    ASSERT_LT(res.tokens_out, 120);
    cbm_gate_res_free(&res);
    /* asking again after a stub returns the whole file */
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FULL);
    cbm_gate_res_free(&res);
    free(src);
    PASS();
}

TEST(gate_changed_file_returns_diff_against_what_the_agent_holds) {
    gate_reset_dir();
    char *src = make_module(30, NULL);
    cbm_gate_note(g_gate_dir, "edit", "/x/m.py"); /* edited: first read is whole */
    cbm_gate_req_t r = req_for("/x/m.py", src);
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FULL);
    cbm_gate_res_free(&res);
    /* change one line */
    char *changed = strdup(src);
    char *hit = strstr(changed, "total = value + other + 7\n");
    ASSERT_NOT_NULL(hit);
    memcpy(hit, "total = value - other + 7\n", strlen("total = value - other + 7\n"));
    cbm_gate_req_t r2 = req_for("/x/m.py", changed);
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r2, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_DIFF);
    ASSERT(strstr(res.text, "- ") != NULL);
    ASSERT(strstr(res.text, "+ ") != NULL);
    ASSERT(strstr(res.text, "total = value - other + 7") != NULL);
    ASSERT_LT(res.tokens_out, res.tokens_in / 4);
    cbm_gate_res_free(&res);
    free(changed);
    free(src);
    PASS();
}

TEST(gate_compaction_resets_what_the_agent_holds) {
    gate_reset_dir();
    char *src = make_module(30, NULL);
    cbm_gate_note(g_gate_dir, "edit", "/x/m.py");
    cbm_gate_req_t r = req_for("/x/m.py", src);
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_FULL);
    cbm_gate_res_free(&res);
    ASSERT_EQ(cbm_gate_note(g_gate_dir, "reset", "compaction"), 0);
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_NEQ(res.mode, CBM_GATE_STUB); /* nothing held after compaction */
    cbm_gate_res_free(&res);
    free(src);
    PASS();
}

TEST(gate_range_stub_and_escalation) {
    gate_reset_dir();
    char *src = make_module(30, NULL);
    cbm_gate_req_t r = req_for("/x/m.py", src);
    r.offset = 10;
    r.limit = 60;
    cbm_gate_res_t res;
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_PASS);
    cbm_gate_res_free(&res);
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_STUB);
    cbm_gate_res_free(&res);
    ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
    ASSERT_EQ(res.mode, CBM_GATE_PASS);
    cbm_gate_res_free(&res);
    free(src);
    PASS();
}

TEST(gate_dry_run_records_nothing) {
    gate_reset_dir();
    char *src = make_module(30, NULL);
    cbm_gate_req_t r = req_for("/x/m.py", src);
    r.dry_run = true;
    cbm_gate_res_t res;
    for (int i = 0; i < 3; i++) {
        ASSERT_EQ(cbm_gate_view(g_gate_dir, &r, &res), 0);
        ASSERT_NEQ(res.mode, CBM_GATE_STUB);
        cbm_gate_res_free(&res);
    }
    char *json = cbm_gate_session_json(g_gate_dir, 10);
    ASSERT_NOT_NULL(json);
    ASSERT(strstr(json, "\"reads\":0") != NULL);
    free(json);
    free(src);
    PASS();
}

TEST(gate_session_json_counts_modes_and_escalations) {
    gate_reset_dir();
    char *src = make_module(40, "parse_server_name");
    cbm_gate_note(g_gate_dir, "prompt", "server name parsing");
    cbm_gate_req_t r = req_for("/x/app.py", src);
    cbm_gate_res_t res;
    cbm_gate_view(g_gate_dir, &r, &res); /* focus */
    cbm_gate_res_free(&res);
    cbm_gate_view(g_gate_dir, &r, &res); /* full: escalation */
    cbm_gate_res_free(&res);
    char *json = cbm_gate_session_json(g_gate_dir, 10);
    ASSERT_NOT_NULL(json);
    ASSERT(strstr(json, "\"reads\":2") != NULL);
    ASSERT(strstr(json, "\"escalations\":1") != NULL);
    ASSERT(strstr(json, "\"focus\":{\"count\":1") != NULL);
    free(json);
    free(src);
    PASS();
}

TEST(gate_hook_replaces_claude_read_output) {
    gate_reset_dir();
    char path[300];
    snprintf(path, sizeof(path), "%s/app.py", g_gate_dir);
    char *src = make_module(40, "parse_server_name");
    FILE *f = fopen(path, "wb");
    ASSERT_NOT_NULL(f);
    fputs(src, f);
    fclose(f);
    setenv("CBM_GATE_DIR", g_gate_dir, 1);
    char in[1200];
    snprintf(in, sizeof(in),
             "{\"session_id\":\"t1\",\"hook_event_name\":\"UserPromptSubmit\","
             "\"prompt\":\"fix server name parsing\"}");
    char *out = cbm_gate_hook(in, "claude", "/bin/cbm");
    ASSERT_NULL(out);
    snprintf(in, sizeof(in),
             "{\"session_id\":\"t1\",\"cwd\":\"/\",\"hook_event_name\":\"PostToolUse\","
             "\"tool_name\":\"Read\",\"tool_input\":{\"file_path\":\"%s\"},"
             "\"tool_response\":{\"type\":\"text\",\"file\":{\"filePath\":\"%s\","
             "\"totalLines\":400}}}",
             path, path);
    out = cbm_gate_hook(in, "claude", "/bin/cbm");
    ASSERT_NOT_NULL(out);
    ASSERT(strstr(out, "\"updatedToolOutput\"") != NULL);
    ASSERT(strstr(out, "\"hookEventName\":\"PostToolUse\"") != NULL);
    ASSERT(strstr(out, "[context gate]") != NULL);
    free(out);
    unsetenv("CBM_GATE_DIR");
    free(src);
    PASS();
}

TEST(gate_hook_rewrites_plain_cat_and_sed_only) {
    gate_reset_dir();
    setenv("CBM_GATE_DIR", g_gate_dir, 1);
    const char *cat_in = "{\"session_id\":\"t2\",\"hook_event_name\":\"PreToolUse\","
                         "\"tool_name\":\"Bash\",\"tool_input\":{\"command\":\"cat src/a.py\"}}";
    char *out = cbm_gate_hook(cat_in, "claude", "/bin/cbm");
    ASSERT_NOT_NULL(out);
    ASSERT(strstr(out, "gate view") != NULL);
    ASSERT(strstr(out, "updatedInput") != NULL);
    free(out);
    const char *sed_in = "{\"session_id\":\"t2\",\"hook_event_name\":\"PreToolUse\","
                         "\"tool_name\":\"Bash\",\"tool_input\":{\"command\":"
                         "\"sed -n '10,40p' src/a.py\"}}";
    out = cbm_gate_hook(sed_in, "codex", "/bin/cbm");
    ASSERT_NOT_NULL(out);
    ASSERT(strstr(out, "--offset 10 --limit 31") != NULL);
    free(out);
    const char *pipe_in = "{\"session_id\":\"t2\",\"hook_event_name\":\"PreToolUse\","
                          "\"tool_name\":\"Bash\",\"tool_input\":{\"command\":"
                          "\"cat src/a.py | grep x\"}}";
    ASSERT_NULL(cbm_gate_hook(pipe_in, "claude", "/bin/cbm"));
    const char *subst = "{\"session_id\":\"t2\",\"hook_event_name\":\"PreToolUse\","
                        "\"tool_name\":\"Bash\",\"tool_input\":{\"command\":"
                        "\"cat $(ls)\"}}";
    ASSERT_NULL(cbm_gate_hook(subst, "claude", "/bin/cbm"));
    unsetenv("CBM_GATE_DIR");
    PASS();
}

TEST(gate_hook_is_fail_open_on_bad_input) {
    ASSERT_NULL(cbm_gate_hook("not json", "claude", "/bin/cbm"));
    ASSERT_NULL(cbm_gate_hook("{}", "claude", "/bin/cbm"));
    ASSERT_NULL(cbm_gate_hook(NULL, "claude", "/bin/cbm"));
    PASS();
}

SUITE(context_gate) {
    RUN_TEST(gate_small_file_passes_whole);
    RUN_TEST(gate_focus_shows_matching_body_and_hides_others);
    RUN_TEST(gate_asking_again_after_focus_returns_whole_file);
    RUN_TEST(gate_changed_file_returns_diff_against_what_the_agent_holds);
    RUN_TEST(gate_compaction_resets_what_the_agent_holds);
    RUN_TEST(gate_range_stub_and_escalation);
    RUN_TEST(gate_dry_run_records_nothing);
    RUN_TEST(gate_session_json_counts_modes_and_escalations);
    RUN_TEST(gate_hook_replaces_claude_read_output);
    RUN_TEST(gate_hook_rewrites_plain_cat_and_sed_only);
    RUN_TEST(gate_hook_is_fail_open_on_bad_input);
}
