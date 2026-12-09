import { describe, expect, it } from 'vitest';
import { estimatedTokens, groupByFile, levelCounts, nextBudget, parsePack, parseTaskState } from './context-model';

const packJson = JSON.stringify({
    task: 'fix parsing',
    token_budget: 1500,
    items: [
        { qn: 'p.b.two', name: 'two', label: 'Function', file: 'b.py', start_line: 9, end_line: 12, level: 'body', rel: 0.7 },
        { qn: 'p.a.one', name: 'one', label: 'Method', file: 'a.py', start_line: 3, end_line: 4, level: 'signature', rel: 0.9 },
        { qn: 'p.b.zero', name: 'zero', label: 'Function', file: 'b.py', start_line: 1, end_line: 2, level: 'seen', rel: 0.2 },
    ],
    certificate: {
        completeness: 0.62, verdict: 'partial',
        risks: [{ kind: 'stale_file', at: 'b.py', detail: 'changed since indexing' }, 'junk'],
        escalate: [{ file: 'b.py', lines: [9, 12], why: 'stale_file' }, { lines: [1, 2] }],
        expand: ['p.c.three'],
    },
});

describe('context model', () => {
    it('parses a pack and its certificate without inventing fields', () => {
        const pack = parsePack(packJson);
        expect(pack.tokenBudget).toBe(1500);
        expect(pack.items).toHaveLength(3);
        expect(pack.certificate.verdict).toBe('partial');
        expect(pack.certificate.completeness).toBeCloseTo(0.62);
        expect(pack.certificate.risks).toEqual([{ kind: 'stale_file', at: 'b.py', detail: 'changed since indexing' }]);
        expect(pack.certificate.escalate).toEqual([{ file: 'b.py', startLine: 9, endLine: 12, why: 'stale_file' }]);
        expect(pack.certificate.expand).toEqual(['p.c.three']);
    });

    it('treats an unknown verdict as unreliable and clamps completeness', () => {
        const pack = parsePack(JSON.stringify({ items: [], certificate: { verdict: 'great', completeness: 7 } }));
        expect(pack.certificate.verdict).toBe('unreliable');
        expect(pack.certificate.completeness).toBe(1);
    });

    it('groups items by file in file and line order', () => {
        const groups = groupByFile(parsePack(packJson).items);
        expect(groups.map(group => group.file)).toEqual(['a.py', 'b.py']);
        expect(groups[1].items.map(item => item.name)).toEqual(['zero', 'two']);
        expect(levelCounts(parsePack(packJson).items)).toEqual({ body: 1, signature: 1, seen: 1 });
    });

    it('reads the server estimate from the text header', () => {
        expect(estimatedTokens('context_pack items=4 (body 4, signature 0, seen 0) est_tokens=001234/1500\n')).toBe(1234);
        expect(estimatedTokens('no header')).toBeUndefined();
    });

    it('offers the next larger budget only while one exists', () => {
        expect(nextBudget(1500)).toBe(2000);
        expect(nextBudget(8000)).toBeUndefined();
    });

    it('parses task state', () => {
        const state = parseTaskState(JSON.stringify({ revision: 3, goal: 'ship', open: ['a', 2], decisions: ['d'],
            done: [], notes: [], worktree_available: true, changed_total: 1,
            changes: [{ path: 'x.c', untracked: true, symbols: ['f', 'g'] }] }));
        expect(state).toMatchObject({ revision: 3, goal: 'ship', open: ['a'], worktreeAvailable: true, changedTotal: 1 });
        expect(state.changes[0]).toEqual({ path: 'x.c', untracked: true, symbols: ['f', 'g'] });
    });
});
