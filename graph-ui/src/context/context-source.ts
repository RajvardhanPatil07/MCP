import { callToolText } from '../provider/rpc-transport';
import { estimatedTokens, parsePack, parseTaskState } from './context-model';
import type { PackResult, TaskState } from './context-model';

/** What the Context workspace needs from the server. Tests pass a fake. */
export interface ContextSource {
    pack(project: string, task: string, budget: number): Promise<PackResult>;
    brief(project: string): Promise<string>;
    taskState(project: string): Promise<TaskState>;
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
};
