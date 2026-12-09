/*
 * project_memory.h — Long-horizon project memory for coding agents.
 *
 * project_brief: a compact, deterministic project overview (build/test commands,
 *   languages, module map, entry points, hotspots, index gaps). Identical for an
 *   unchanged index, so it can sit in the cached part of an agent's prompt and be
 *   paid for once per session instead of rediscovered on every task.
 *
 * task_state: mechanical, persistent task memory. The agent records its goal,
 *   decisions and open items; the server adds the live working-tree changes and
 *   the indexed symbols in changed files. A fresh context restores the task in
 *   one call, without an LLM-written summary.
 */
#ifndef CBM_MCP_PROJECT_MEMORY_H
#define CBM_MCP_PROJECT_MEMORY_H

#include <stdbool.h>
#include <stddef.h>

struct sqlite3;

/* Returns a heap string (caller frees) or NULL with a message in err. */
char *cbm_project_brief(struct sqlite3 *db, const char *project, const char *root_path,
                        const char *generation, bool has_adr, const char *args_json, char *err,
                        size_t err_size);

/* mode: "get" (default), "update", "clear". state_dir: directory for the sidecar
 * files (created if missing). Returns a heap string or NULL with err set. */
char *cbm_task_state(struct sqlite3 *db, const char *project, const char *root_path,
                     const char *state_dir, const char *args_json, char *err, size_t err_size);

/* True when args select a read-only task_state mode (used by the UI /rpc gate). */
bool cbm_task_state_args_read_only(const char *args_json);

#endif /* CBM_MCP_PROJECT_MEMORY_H */
