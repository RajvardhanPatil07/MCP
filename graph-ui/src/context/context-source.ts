import { callToolText } from '../provider/rpc-transport';
import { estimatedTokens, parsePack, parseTaskState } from './context-model';
import type { PackResult, TaskState } from './context-model';
import { parseOverview, parsePreview, parseSession } from './gate-model';
import type { GateSource } from './GateView';

/** What the Context workspace needs from the server. Tests pass a fake. */
export interface ContextSource {
    pack(project: string, task: string, budget: number): Promise<PackResult>;
    brief(project: string): Promise<string>;
    taskState(project: string): Promise<TaskState>;
    /** The context gate ledger and preview (gate_stats). Absent in older servers. */
    gate?: GateSource;
}

/**
 * The live source over /rpc. The text and the JSON form are asked for
 * separately with dedupe off: the browser must not consume the session memory
 * that an agent's [seen] references depend on, and both forms describe the same
 * budget-fitted selection.
 */
export const rpcContextSource: ContextSource = {
    async pack(project, task, budget) {
        const args = { project, task, token_budget: budget, dedupe: false };
        const [text, json] = await Promise.all([
            callToolText('context_pack', args),
            callToolText('context_pack', { ...args, format: 'json' }),
        ]);
        return { text, estimatedTokens: estimatedTokens(text), pack: parsePack(json) };
    },
    async brief(project) {
        return callToolText('project_brief', { project });
    },
    async taskState(project) {
        return parseTaskState(await callToolText('task_state', { project, mode: 'get', format: 'json' }));
    },
    gate: {
        async overview() {
            return parseOverview(await callToolText('gate_stats', {}));
        },
        async session(id) {
            return parseSession(await callToolText('gate_stats', { session: id }));
        },
        async preview(project, path, task) {
            return parsePreview(await callToolText('gate_stats', { project, preview_path: path, ...(task ? { task } : {}) }));
        },
    },
};
