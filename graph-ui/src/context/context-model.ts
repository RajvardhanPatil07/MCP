/**
 * Data model of the Context workspace: what context_pack, project_brief and
 * task_state return, parsed defensively. A field the server did not send stays
 * absent instead of being invented, so the surface can say "not reported".
 */

export type Verdict = 'likely_complete' | 'partial' | 'unreliable';
export type ItemLevel = 'body' | 'signature' | 'seen';

export interface PackItem {
    qn: string;
    name: string;
    label: string;
    file: string;
    startLine: number;
    endLine: number;
    level: ItemLevel;
    rel: number;
}

export interface PackRisk { kind: string; at?: string; detail?: string }
export interface PackRange { file: string; startLine: number; endLine: number; why: string }

export interface Certificate {
    completeness: number;
    verdict: Verdict;
    risks: PackRisk[];
    escalate: PackRange[];
    expand: string[];
}

export interface ContextPack {
    task: string;
    tokenBudget: number;
    items: PackItem[];
    certificate: Certificate;
}

export interface PackResult {
    /** The exact text an agent receives; this is what Copy hands out. */
    text: string;
    /** Tokens estimated by the server for that text (upper bound). */
    estimatedTokens?: number;
    pack: ContextPack;
}

export interface TaskStateChange { path: string; untracked: boolean; symbols: string[] }
export interface TaskState {
    revision: number;
    goal: string;
    open: string[];
    decisions: string[];
    done: string[];
    notes: string[];
    worktreeAvailable: boolean;
    changedTotal: number;
    changes: TaskStateChange[];
}

export const BUDGET_CHOICES = [1000, 1500, 2000, 4000, 8000] as const;
export const DEFAULT_BUDGET = 1500;

const asRecord = (value: unknown): Record<string, unknown> | undefined =>
    value !== null && typeof value === 'object' && !Array.isArray(value) ? value as Record<string, unknown> : undefined;
const asString = (value: unknown): string => typeof value === 'string' ? value : '';
const asNumber = (value: unknown, fallback = 0): number => typeof value === 'number' && Number.isFinite(value) ? value : fallback;
const asStrings = (value: unknown): string[] => Array.isArray(value) ? value.filter((entry): entry is string => typeof entry === 'string') : [];

function asVerdict(value: unknown): Verdict {
    return value === 'likely_complete' || value === 'partial' ? value : 'unreliable';
}

function asLevel(value: unknown): ItemLevel {
    return value === 'body' || value === 'seen' ? value : 'signature';
}

export function parseCertificate(value: unknown): Certificate {
    const record = asRecord(value) ?? {};
    const risks = Array.isArray(record['risks']) ? record['risks'] : [];
    const escalate = Array.isArray(record['escalate']) ? record['escalate'] : [];
    return {
        completeness: Math.min(1, Math.max(0, asNumber(record['completeness']))),
        verdict: asVerdict(record['verdict']),
        risks: risks.map(asRecord).filter((risk): risk is Record<string, unknown> => !!risk).map(risk => ({
            kind: asString(risk['kind']),
            ...(typeof risk['at'] === 'string' ? { at: risk['at'] } : {}),
            ...(typeof risk['detail'] === 'string' ? { detail: risk['detail'] } : {}),
        })),
        escalate: escalate.map(asRecord).filter((range): range is Record<string, unknown> => !!range).map(range => {
            const lines = Array.isArray(range['lines']) ? range['lines'] : [];
            const startLine = asNumber(lines[0], 1);
            return { file: asString(range['file']), startLine, endLine: asNumber(lines[1], startLine), why: asString(range['why']) };
        }).filter(range => range.file !== ''),
        expand: asStrings(record['expand']),
    };
}

export function parsePack(json: string): ContextPack {
    const record = asRecord(JSON.parse(json)) ?? {};
    const items = Array.isArray(record['items']) ? record['items'] : [];
    return {
        task: asString(record['task']),
        tokenBudget: asNumber(record['token_budget']),
        items: items.map(asRecord).filter((item): item is Record<string, unknown> => !!item).map(item => ({
            qn: asString(item['qn']),
            name: asString(item['name']),
            label: asString(item['label']),
            file: asString(item['file']),
            startLine: asNumber(item['start_line'], 1),
            endLine: asNumber(item['end_line'], asNumber(item['start_line'], 1)),
            level: asLevel(item['level']),
            rel: asNumber(item['rel']),
        })),
        certificate: parseCertificate(record['certificate']),
    };
}

/** Reads `est_tokens=000812/1500` from the header line of the text form. */
export function estimatedTokens(text: string): number | undefined {
    const match = /est_tokens=(\d+)\/(\d+)/.exec(text);
    return match ? Number(match[1]) : undefined;
}

export interface FileGroup { file: string; items: PackItem[] }

/** Items grouped by file in the order the server rendered them (file, then line). */
export function groupByFile(items: PackItem[]): FileGroup[] {
    const groups: FileGroup[] = [];
    const index = new Map<string, FileGroup>();
    for (const item of [...items].sort((a, b) => a.file.localeCompare(b.file) || a.startLine - b.startLine)) {
        let group = index.get(item.file);
        if (!group) {
            group = { file: item.file, items: [] };
            index.set(item.file, group);
            groups.push(group);
        }
        group.items.push(item);
    }
    return groups;
}

export function levelCounts(items: PackItem[]): Record<ItemLevel, number> {
    const counts: Record<ItemLevel, number> = { body: 0, signature: 0, seen: 0 };
    for (const item of items) counts[item.level] += 1;
    return counts;
}

/** The next budget up, offered when the verdict says the pack may be incomplete. */
export function nextBudget(budget: number): number | undefined {
    return BUDGET_CHOICES.find(choice => choice > budget);
}

export function parseTaskState(json: string): TaskState {
    const record = asRecord(JSON.parse(json)) ?? {};
    const changes = Array.isArray(record['changes']) ? record['changes'] : [];
    return {
        revision: asNumber(record['revision']),
        goal: asString(record['goal']),
        open: asStrings(record['open']),
        decisions: asStrings(record['decisions']),
        done: asStrings(record['done']),
        notes: asStrings(record['notes']),
        worktreeAvailable: record['worktree_available'] === true,
        changedTotal: asNumber(record['changed_total']),
        changes: changes.map(asRecord).filter((change): change is Record<string, unknown> => !!change).map(change => ({
            path: asString(change['path']),
            untracked: change['untracked'] === true,
            symbols: asStrings(change['symbols']),
        })),
    };
}
