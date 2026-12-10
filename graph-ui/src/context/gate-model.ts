/**
 * Context gate data as the gate_stats tool returns it (src/mcp/context_gate.c), parsed
 * into plain values the Read gate view renders. Parsing is defensive: a missing field
 * becomes 0 or an empty list, never an exception.
 */

export type GateMode = 'pass' | 'full' | 'unchanged' | 'diff' | 'focus';
export const GATE_MODES: GateMode[] = ['focus', 'unchanged', 'diff', 'full', 'pass'];

export interface GateTotals {
    reads: number;
    tokensIn: number;
    tokensOut: number;
    tokensSaved: number;
    escalations: number;
    edits: number;
    prompts: number;
    compactions: number;
    lastSeen: number;
    modes: Record<GateMode, { count: number; saved: number }>;
}

export interface GateSessionSummary extends GateTotals { session: string }

export interface GateOverview {
    sessionCount: number;
    ledgerDir: string;
    totals: GateTotals;
    sessions: GateSessionSummary[];
}

export interface GateEvent {
    seq: number;
    kind: string;
    mode?: GateMode;
    tokensIn: number;
    tokensOut: number;
    time: number;
    path?: string;
    text?: string;
}

export interface GateSessionDetail extends GateTotals { session: string; events: GateEvent[] }

export interface GatePreview {
    path: string;
    mode: GateMode;
    tokensIn: number;
    tokensOut: number;
    defsTotal: number;
    defsFull: number;
    reason: string;
    text?: string;
}

type Json = Record<string, unknown>;
const num = (value: unknown): number => (typeof value === 'number' && Number.isFinite(value) ? value : 0);
const str = (value: unknown): string => (typeof value === 'string' ? value : '');
const obj = (value: unknown): Json => (value && typeof value === 'object' && !Array.isArray(value) ? value as Json : {});
const isMode = (value: unknown): value is GateMode => typeof value === 'string' && (GATE_MODES as string[]).includes(value);

function parseTotals(raw: Json): GateTotals {
    const modes = obj(raw.modes);
    const byMode = {} as Record<GateMode, { count: number; saved: number }>;
    for (const mode of GATE_MODES) {
        const m = obj(modes[mode]);
        byMode[mode] = { count: num(m.count), saved: num(m.tokens_saved) };
    }
    return {
        reads: num(raw.reads), tokensIn: num(raw.tokens_in), tokensOut: num(raw.tokens_out),
        tokensSaved: num(raw.tokens_saved), escalations: num(raw.escalations), edits: num(raw.edits),
        prompts: num(raw.prompts), compactions: num(raw.compactions), lastSeen: num(raw.last_seen), modes: byMode,
    };
}

function parseJson(text: string): Json {
    try { return obj(JSON.parse(text)); } catch { return {}; }
}

export function parseOverview(text: string): GateOverview {
    const raw = parseJson(text);
    const sessions = Array.isArray(raw.sessions) ? raw.sessions : [];
    return {
        sessionCount: num(raw.session_count),
        ledgerDir: str(raw.ledger_dir),
        totals: parseTotals(obj(raw.totals)),
        sessions: sessions.map(item => ({ session: str(obj(item).session), ...parseTotals(obj(item)) })).filter(item => item.session),
    };
}

export function parseSession(text: string): GateSessionDetail {
    const raw = parseJson(text);
    const events = Array.isArray(raw.events) ? raw.events : [];
    return {
        session: str(raw.session),
        ...parseTotals(raw),
        events: events.map(item => {
            const e = obj(item);
            return {
                seq: num(e.seq), kind: str(e.kind), mode: isMode(e.mode) ? e.mode : undefined,
                tokensIn: num(e.tokens_in), tokensOut: num(e.tokens_out), time: num(e.time),
                path: typeof e.path === 'string' ? e.path : undefined, text: typeof e.text === 'string' ? e.text : undefined,
            };
        }),
    };
}

export function parsePreview(text: string): GatePreview | undefined {
    const raw = parseJson(text);
    if (!isMode(raw.mode)) return undefined;
    return {
        path: str(raw.path), mode: raw.mode, tokensIn: num(raw.tokens_in), tokensOut: num(raw.tokens_out),
        defsTotal: num(raw.defs_total), defsFull: num(raw.defs_full), reason: str(raw.reason),
        text: typeof raw.text === 'string' ? raw.text : undefined,
    };
}

/** Share of read tokens the gate kept out of the context, 0..100. */
export function savedShare(totals: Pick<GateTotals, 'tokensIn' | 'tokensSaved'>): number {
    return totals.tokensIn > 0 ? Math.max(0, Math.min(100, Math.round((totals.tokensSaved / totals.tokensIn) * 100))) : 0;
}

/** A read path split for display: the file name and the rest, with a range suffix kept. */
export function splitPath(path: string): { dir: string; name: string; range: string } {
    const hash = path.lastIndexOf('#L');
    const base = hash >= 0 ? path.slice(0, hash) : path;
    const range = hash >= 0 ? path.slice(hash + 2) : '';
    const slash = base.lastIndexOf('/');
    return { dir: slash >= 0 ? base.slice(0, slash + 1) : '', name: slash >= 0 ? base.slice(slash + 1) : base, range };
}

/** "3 min ago" style age from a unix time in seconds. */
export function age(unixSeconds: number, nowMs = Date.now()): string {
    if (!unixSeconds) return '';
    const s = Math.max(0, Math.round(nowMs / 1000 - unixSeconds));
    if (s < 60) return `${s}s ago`;
    if (s < 3600) return `${Math.round(s / 60)} min ago`;
    if (s < 86400) return `${Math.round(s / 3600)} h ago`;
    return `${Math.round(s / 86400)} d ago`;
}
