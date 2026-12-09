/*
 * cost_audit.h — `codebase-memory-mcp cost-audit`: where an agent's token bill goes.
 *
 * Reads coding-agent session transcripts (Claude Code JSONL format) and uses only
 * the per-call usage counters and event types; message text is never read into
 * the report. Cost is expressed in uncached-input-token units with the published
 * Anthropic multipliers (cache write 1.25x, cache read 0.1x, output 5x).
 *
 * The key figure is "re-sent context": cache writes larger than what was appended
 * since the previous call of the same conversation, i.e. context that had already
 * been paid for and had to be cached again because the prompt prefix changed, the
 * cache expired, or the history was compacted.
 */
#ifndef CBM_CLI_COST_AUDIT_H
#define CBM_CLI_COST_AUDIT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int64_t calls;
    int64_t full_misses;    /* calls with no cache read and a large cache write */
    int64_t uncached_input;
    int64_t write_new;      /* cache writes explained by appended context */
    int64_t write_resent;   /* cache writes of context already sent once */
    int64_t cache_read;
    int64_t output;
    int64_t resent_after_idle;       /* gap > 5 minutes: cache TTL expiry */
    int64_t resent_after_compaction; /* context shrank: history was compacted */
    int64_t resent_prefix_change;    /* everything else: something early in the prompt changed */
    int64_t files;
} cbm_cost_audit_t;

/* Accumulate one transcript into *acc. Returns false if the file cannot be read. */
bool cbm_cost_audit_file(const char *path, cbm_cost_audit_t *acc);

/* Cost in uncached-input-token units. */
double cbm_cost_audit_units(const cbm_cost_audit_t *a);

/* Cost if every re-sent cache write had been a cache read instead. */
double cbm_cost_audit_units_if_cached(const cbm_cost_audit_t *a);

int cbm_cmd_cost_audit(int argc, char **argv);

#endif /* CBM_CLI_COST_AUDIT_H */
