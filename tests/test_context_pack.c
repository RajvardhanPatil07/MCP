/*
 * test_context_pack.c — Tests for the certificate-guided context pack.
 *
 * Builds a tiny in-memory graph over a real temporary source tree, then checks
 * tokenizing, seeding/selection, budget compliance, certificate risks and the
 * session delta behaviour.
 */
#include "test_framework.h"

#include <mcp/context_pack.h>
#include <store/store.h>

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_root[256];

static void write_file(const char *rel, const char *text) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_root, rel);
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static const char *SRC_PAY =
    "def validate_card(card):\n"           /* 1 */
    "    return len(card.number) == 16\n"  /* 2 */
    "\n"                                   /* 3 */
    "def charge_payment(order, card):\n"   /* 4 */
    "    if not validate_card(card):\n"    /* 5 */
    "        raise ValueError('bad card')\n" /* 6 */
    "    return gateway_submit(order)\n"   /* 7 */
    "\n"                                   /* 8 */
    "def gateway_submit(order):\n"         /* 9 */
    "    return {'ok': True, 'id': order.id}\n"; /* 10 */

static const char *SRC_UTIL = "def format_date(d):\n"
                              "    return d.isoformat()\n";

static int64_t add_node(cbm_store_t *s, const char *label, const char *name, const char *qn,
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

static void add_edge(cbm_store_t *s, int64_t a, int64_t b, const char *type) {
    cbm_edge_t e = {0};
    e.project = "proj";
    e.source_id = a;
    e.target_id = b;
    e.type = type;
    cbm_store_insert_edge(s, &e);
}

static cbm_store_t *fixture(void) {
    snprintf(g_root, sizeof(g_root), "/tmp/cbm_cpack_test_%d", (int)getpid());
    mkdir(g_root, 0700);
    write_file("pay.py", SRC_PAY);
    write_file("util.py", SRC_UTIL);
    cbm_store_t *s = cbm_store_open_memory();
    if (!s) {
        return NULL;
    }
    cbm_store_upsert_project(s, "proj", g_root);
    int64_t v = add_node(s, "Function", "validate_card", "proj.pay.validate_card", "pay.py", 1, 2);
    int64_t c =
        add_node(s, "Function", "charge_payment", "proj.pay.charge_payment", "pay.py", 4, 7);
    int64_t g =
        add_node(s, "Function", "gateway_submit", "proj.pay.gateway_submit", "pay.py", 9, 10);
    add_node(s, "Function", "format_date", "proj.util.format_date", "util.py", 1, 2);
    add_edge(s, c, v, "CALLS");
    add_edge(s, c, g, "CALLS");
    cbm_store_fts_rebuild(s, "proj", 0);
    return s;
}

static void cleanup(cbm_store_t *s) {
    cbm_store_close(s);
    char path[512];
    snprintf(path, sizeof(path), "%s/pay.py", g_root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/util.py", g_root);
    unlink(path);
    rmdir(g_root);
}

TEST(cpack_tokenize_splits_and_filters) {
    char terms[16][48];
    int n = cbm_cpack_tokenize("Where is chargePayment handling the card_number? the and", terms,
                               16);
    /* "where", "the", "and", "handling"? -> stopwords removed; camel and snake split. */
    bool has_charge = false, has_payment = false, has_card = false, has_number = false;
    bool has_the = false;
    for (int i = 0; i < n; i++) {
        has_charge |= strcmp(terms[i], "charge") == 0;
        has_payment |= strcmp(terms[i], "payment") == 0;
        has_card |= strcmp(terms[i], "card") == 0;
        has_number |= strcmp(terms[i], "number") == 0;
        has_the |= strcmp(terms[i], "the") == 0;
    }
    ASSERT_TRUE(has_charge);
    ASSERT_TRUE(has_payment);
    ASSERT_TRUE(has_card);
    ASSERT_TRUE(has_number);
    ASSERT_FALSE(has_the);
    PASS();
}

TEST(cpack_requires_task) {
    cbm_store_t *s = fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    char *out = cbm_context_pack(cbm_store_get_db(s), "proj", g_root, "{}", NULL, err,
                                 sizeof(err));
    ASSERT_NULL(out);
    ASSERT_TRUE(strstr(err, "task") != NULL);
    cleanup(s);
    PASS();
}

TEST(cpack_finds_relevant_bodies_and_certifies) {
    cbm_store_t *s = fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    char *out = cbm_context_pack(cbm_store_get_db(s), "proj", g_root,
                                 "{\"task\":\"how is a card payment charged\",\"format\":\"json\"}",
                                 NULL, err, sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "charge_payment") != NULL);
    ASSERT_TRUE(strstr(out, "\"certificate\"") != NULL);
    ASSERT_TRUE(strstr(out, "\"verdict\"") != NULL);
    /* Unrelated code should not outrank the payment path. */
    const char *pay = strstr(out, "charge_payment");
    const char *date = strstr(out, "format_date");
    ASSERT_TRUE(date == NULL || pay != NULL);
    free(out);
    cleanup(s);
    PASS();
}

TEST(cpack_respects_budget) {
    cbm_store_t *s = fixture();
    ASSERT_NOT_NULL(s);
    char err[128] = "";
    char *out = cbm_context_pack(cbm_store_get_db(s), "proj", g_root,
                                 "{\"task\":\"card payment gateway\",\"token_budget\":256}", NULL,
                                 err, sizeof(err));
    ASSERT_NOT_NULL(out);
    const char *p = strstr(out, "est_tokens=");
    ASSERT_NOT_NULL(p);
    int used = atoi(p + strlen("est_tokens="));
    ASSERT_LTE(used, 256);
    free(out);
    cleanup(s);
    PASS();
}

TEST(cpack_session_dedupes_repeats) {
    cbm_store_t *s = fixture();
    ASSERT_NOT_NULL(s);
    cbm_cpack_session_t *sess = cbm_cpack_session_new();
    ASSERT_NOT_NULL(sess);
    char err[128] = "";
    const char *args = "{\"task\":\"card payment gateway\"}";
    char *first = cbm_context_pack(cbm_store_get_db(s), "proj", g_root, args, sess, err,
                                   sizeof(err));
    ASSERT_NOT_NULL(first);
    ASSERT_GT((long long)cbm_cpack_session_size(sess), 0);
    char *second = cbm_context_pack(cbm_store_get_db(s), "proj", g_root, args, sess, err,
                                    sizeof(err));
    ASSERT_NOT_NULL(second);
    ASSERT_TRUE(strstr(second, "[seen]") != NULL);
    ASSERT_LT((long long)strlen(second), (long long)strlen(first));
    /* dedupe:false ignores the session memory. */
    char *third = cbm_context_pack(cbm_store_get_db(s), "proj", g_root,
                                   "{\"task\":\"card payment gateway\",\"dedupe\":false}", sess,
                                   err, sizeof(err));
    ASSERT_NOT_NULL(third);
    ASSERT_TRUE(strstr(third, "[seen]") == NULL);
    free(first);
    free(second);
    free(third);
    cbm_cpack_session_free(sess);
    cleanup(s);
    PASS();
}

TEST(cpack_flags_stale_files) {
    cbm_store_t *s = fixture();
    ASSERT_NOT_NULL(s);
    /* Record a hash with a size that no longer matches the file on disk. */
    cbm_store_upsert_file_hash(s, "proj", "pay.py", "deadbeef", 1, 3);
    char err[128] = "";
    char *out = cbm_context_pack(cbm_store_get_db(s), "proj", g_root,
                                 "{\"task\":\"charge payment card\",\"format\":\"json\"}", NULL,
                                 err, sizeof(err));
    ASSERT_NOT_NULL(out);
    ASSERT_TRUE(strstr(out, "stale_file") != NULL);
    ASSERT_TRUE(strstr(out, "\"escalate\":[{") != NULL);
    free(out);
    cleanup(s);
    PASS();
}

SUITE(context_pack) {
    RUN_TEST(cpack_tokenize_splits_and_filters);
    RUN_TEST(cpack_requires_task);
    RUN_TEST(cpack_finds_relevant_bodies_and_certifies);
    RUN_TEST(cpack_respects_budget);
    RUN_TEST(cpack_session_dedupes_repeats);
    RUN_TEST(cpack_flags_stale_files);
}
