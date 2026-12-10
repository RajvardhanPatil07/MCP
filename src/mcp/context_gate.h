/*
 * context_gate.h — write-time, cache-safe gating of file reads for coding agents.
 *
 * Coding agents pay for every tool result on every later model call, because
 * the conversation is re-sent each turn. Most of that is whole-file reads.
 * The gate changes a file read at the moment it enters the context and never
 * touches earlier messages, so prompt-cache prefixes stay valid.
 *
 * For each whole-file read the gate chooses one delivery mode from a
 * per-session ledger of what the agent already holds:
 *
 *   PASS   ranged read, small file, unknown language: original output kept
 *   FULL   the whole file (first read of an edited file, escalation, or no gain)
 *   STUB   the file is unchanged since the agent last received all of it
 *   DIFF   the file changed since the agent last received all of it: hunks only
 *   FOCUS  first read of a large file: imports and top-level lines, the full
 *          bodies of definitions relevant to the session's task terms, and
 *          one line plus a line range for every other definition
 *
 * Escalation rule: asking again for a file that was delivered as STUB or FOCUS
 * returns FULL, so a wrong decision costs one extra call and never blocks the
 * agent. A compaction resets the ledger epoch, so nothing delivered before it
 * counts as held.
 *
 * Ledger layout under <dir> (one directory per agent session):
 *   events.tsv   seq, epoch, kind, mode, tokens_in, tokens_out, hash, time, path|text
 *   snap/<hash>  content of files delivered FULL or DIFF, for later diffs
 */
#ifndef CBM_MCP_CONTEXT_GATE_H
#define CBM_MCP_CONTEXT_GATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CBM_GATE_PASS = 0,
    CBM_GATE_FULL,
    CBM_GATE_STUB,
    CBM_GATE_DIFF,
    CBM_GATE_FOCUS,
} cbm_gate_mode_t;

typedef struct {
    const char *path;    /* file path as the agent named it (ledger key) */
    const char *content; /* current file content */
    size_t len;
    int offset;          /* 1-based first line of a ranged read, 0 = whole file */
    int limit;           /* line count of a ranged read, 0 = whole file */
    const char *extra_terms; /* optional task words in addition to the ledger's */
    bool dry_run;        /* preview: decide and render, record nothing */
    int min_tokens;      /* files below this pass through (0 = default 800) */
    double keep_share;   /* body budget as a share of the file (0 = default 0.2) */
    bool require_match;  /* FOCUS only when some definition matches a task term */
} cbm_gate_req_t;

typedef struct {
    cbm_gate_mode_t mode;
    char *text;          /* replacement text; NULL for PASS and FULL */
    int tokens_in;       /* estimated tokens of the original output */
    int tokens_out;      /* estimated tokens of what the agent receives */
    int defs_total;
    int defs_full;       /* definitions shown with their whole body (FOCUS) */
    char reason[192];
} cbm_gate_res_t;

const char *cbm_gate_mode_name(cbm_gate_mode_t mode);

/* <cache>/gate/<sanitized session>; created when create is true. */
bool cbm_gate_session_dir(const char *session, char *out, size_t out_size, bool create);
/* <cache>/gate */
bool cbm_gate_root_dir(char *out, size_t out_size);

/* Decide, render and (unless dry_run) record one read. Returns 0 on success.
 * res->text is heap memory released by cbm_gate_res_free. */
int cbm_gate_view(const char *dir, const cbm_gate_req_t *req, cbm_gate_res_t *res);
void cbm_gate_res_free(cbm_gate_res_t *res);

/* Record a non-read event. kind: "prompt" or "search" (text = words), "edit"
 * (text = path), "reset" (compaction; text ignored). Returns 0 on success. */
int cbm_gate_note(const char *dir, const char *kind, const char *text);

/* JSON summary of one session directory (events, totals, per-mode counts,
 * escalations). Heap string, free(). NULL on error. */
char *cbm_gate_session_json(const char *dir, int max_events);
/* JSON list of all sessions under the gate root with totals, newest first. */
char *cbm_gate_sessions_json(int max_sessions);

/* Exposed for tests and the replay harness. */
int cbm_gate_estimate_tokens(size_t bytes);
uint64_t cbm_gate_hash(const char *data, size_t len);

/* Agent hook adapter. input = the hook JSON an agent writes to stdin.
 * dialect: "claude" (PostToolUse Read/Edit/Write/MultiEdit/Grep, PreToolUse Bash,
 * UserPromptSubmit, PreCompact, SessionStart) or "codex" (same JSON format;
 * file reads arrive as shell commands, rewritten through `gate view`).
 * self = path of this binary (used in rewritten shell commands).
 * Returns the JSON to print (heap, free()), or NULL to print nothing. */
char *cbm_gate_hook(const char *input, const char *dialect, const char *self);

/* `codebase-memory-mcp gate ...` command line entry. */
int cbm_cmd_gate(int argc, char **argv);

#endif /* CBM_MCP_CONTEXT_GATE_H */
