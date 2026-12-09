/*
 * context_pack.h — Certificate-guided, budgeted context packs.
 *
 * One call turns a plain-language task into answer-shaped context:
 *   1. seed     BM25 over the node FTS index + identifier/name matches
 *   2. expand   one graph hop from the strongest seeds, then personalized
 *               PageRank over the induced subgraph
 *   3. select   budgeted greedy selection with two render levels per node
 *               (signature or body), per-file diminishing returns and a
 *               marginal-gain stop rule
 *   4. certify  an evidence certificate built from parse coverage, unresolved
 *               calls, possible missing callers, dispatch ambiguity, staleness,
 *               budget truncation and task-term coverage, with exact source
 *               ranges to read when the graph alone is not enough
 *   5. dedupe   optional per-session memory of what the client already
 *               received, replacing repeats with short references
 *
 * The module only reads the project store through SQLite and the indexed
 * source files under the project root; it never writes.
 */
#ifndef CBM_MCP_CONTEXT_PACK_H
#define CBM_MCP_CONTEXT_PACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sqlite3;

/* Per-session memory of delivered context (C4: session delta context). */
typedef struct cbm_cpack_session cbm_cpack_session_t;

cbm_cpack_session_t *cbm_cpack_session_new(void);
void cbm_cpack_session_free(cbm_cpack_session_t *session);
void cbm_cpack_session_reset(cbm_cpack_session_t *session);
size_t cbm_cpack_session_size(const cbm_cpack_session_t *session);

/* Build a context pack.
 *
 * args_json keys:
 *   task          string, required: the question or change request in plain words
 *   token_budget  int, default 1500, clamped to [256, 32000]; the text form is
 *                 guaranteed not to exceed it (conservative estimate)
 *   max_items     int, default 40, clamped to [1, 120]
 *   dedupe        bool, default true: use the session memory when one is given
 *   format        "text" (default, compact for agents) or "json" (harness)
 *   features      bool, default false: include raw certificate features (json)
 *
 * Returns a heap string the caller frees with free(). On invalid input or a
 * store error, returns NULL and writes a short message to err (if non-NULL). */
char *cbm_context_pack(struct sqlite3 *db, const char *project, const char *root_path,
                       const char *args_json, cbm_cpack_session_t *session, char *err,
                       size_t err_size);

/* Exposed for unit tests. */
int cbm_cpack_tokenize(const char *task, char terms[][48], int max_terms);
int cbm_cpack_estimate_tokens(size_t bytes);
int cbm_cpack_upper_tokens(size_t bytes);

#endif /* CBM_MCP_CONTEXT_PACK_H */
