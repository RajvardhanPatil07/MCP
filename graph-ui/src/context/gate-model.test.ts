import { expect, it } from 'vitest';
import { age, parseOverview, parsePreview, parseSession, savedShare, splitPath } from './gate-model';

const overviewJson = JSON.stringify({
    session_count: 2, ledger_dir: '/c/gate',
    totals: { reads: 10, tokens_in: 20000, tokens_out: 12000, tokens_saved: 8000, escalations: 1, edits: 2, prompts: 3, compactions: 0, last_seen: 100,
        modes: { focus: { count: 4, tokens_saved: 7000 }, unchanged: { count: 1, tokens_saved: 1000 }, full: { count: 3, tokens_saved: 0 }, pass: { count: 2, tokens_saved: 0 } } },
    sessions: [{ session: 's1', reads: 6, tokens_in: 12000, tokens_out: 6000, tokens_saved: 6000 }, { reads: 1 }],
});

it('parses the overview and drops sessions without a name', () => {
    const o = parseOverview(overviewJson);
    expect(o.sessionCount).toBe(2);
    expect(o.totals.tokensSaved).toBe(8000);
    expect(o.totals.modes.focus).toEqual({ count: 4, saved: 7000 });
    expect(o.totals.modes.diff).toEqual({ count: 0, saved: 0 });
    expect(o.sessions.map(s => s.session)).toEqual(['s1']);
    expect(savedShare(o.totals)).toBe(40);
});

it('is defensive about bad input', () => {
    expect(parseOverview('not json').sessions).toEqual([]);
    expect(parseSession('{}').events).toEqual([]);
    expect(parsePreview('{"mode":"weird"}')).toBeUndefined();
    expect(savedShare({ tokensIn: 0, tokensSaved: 5 })).toBe(0);
});

it('parses session events and previews', () => {
    const d = parseSession(JSON.stringify({ session: 's1', reads: 1, events: [
        { seq: 2, kind: 'read', mode: 'focus', tokens_in: 4000, tokens_out: 900, time: 5, path: '/r/a.py' },
        { seq: 1, kind: 'prompt', time: 4, text: 'fix it' }] }));
    expect(d.events[0]).toMatchObject({ seq: 2, mode: 'focus', tokensIn: 4000, path: '/r/a.py' });
    expect(d.events[1].mode).toBeUndefined();
    const p = parsePreview(JSON.stringify({ path: 'a.py', mode: 'focus', tokens_in: 100, tokens_out: 40, defs_total: 9, defs_full: 2, reason: 'r', text: 'x' }));
    expect(p).toMatchObject({ mode: 'focus', defsFull: 2, text: 'x' });
});

it('splits ranged paths and formats ages', () => {
    expect(splitPath('/r/src/a.py#L10-40')).toEqual({ dir: '/r/src/', name: 'a.py', range: '10-40' });
    expect(splitPath('a.py')).toEqual({ dir: '', name: 'a.py', range: '' });
    expect(age(1000, 1030 * 1000)).toBe('30s ago');
    expect(age(1000, (1000 + 7200) * 1000)).toBe('2 h ago');
    expect(age(0)).toBe('');
});
