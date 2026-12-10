// @vitest-environment jsdom
import { act } from 'react';
import { createRoot, type Root } from 'react-dom/client';
import { afterEach, beforeEach, expect, it, vi } from 'vitest';
import GateView from './GateView';
import type { GateSource } from './GateView';
import { parseOverview, parseSession } from './gate-model';

let host: HTMLDivElement;
let root: Root;
beforeEach(() => {
    (globalThis as unknown as Record<string, unknown>).IS_REACT_ACT_ENVIRONMENT = true;
    host = document.createElement('div'); document.body.append(host); root = createRoot(host);
});
afterEach(async () => { await act(async () => root.unmount()); host.remove(); vi.restoreAllMocks(); });

const overview = parseOverview(JSON.stringify({
    session_count: 1,
    totals: { reads: 3, tokens_in: 10000, tokens_out: 4000, tokens_saved: 6000, escalations: 1,
        modes: { focus: { count: 1, tokens_saved: 5000 }, unchanged: { count: 1, tokens_saved: 1000 }, full: { count: 1, tokens_saved: 0 } } },
    sessions: [{ session: 'agent-123', reads: 3, tokens_in: 10000, tokens_out: 4000, tokens_saved: 6000, last_seen: 0 }],
}));
const detail = parseSession(JSON.stringify({ session: 'agent-123', reads: 3, tokens_in: 10000, tokens_saved: 6000, events: [
    { seq: 3, kind: 'read', mode: 'unchanged', tokens_in: 1000, tokens_out: 30, path: '/r/src/app.py' },
    { seq: 2, kind: 'read', mode: 'focus', tokens_in: 8000, tokens_out: 3000, path: '/r/src/app.py' },
    { seq: 1, kind: 'prompt', text: 'fix the dev server' }] }));

function fake(): GateSource & { preview: ReturnType<typeof vi.fn> } {
    return {
        overview: vi.fn(async () => overview),
        session: vi.fn(async () => detail),
        preview: vi.fn(async () => ({ path: 'src/app.py', mode: 'focus' as const, tokensIn: 8000, tokensOut: 3000, defsTotal: 20, defsFull: 2, reason: 'first read', text: '[context gate] src/app.py' })),
    } as GateSource & { preview: ReturnType<typeof vi.fn> };
}

it('shows savings, modes, sessions and the reads of the selected session', async () => {
    const source = fake();
    await act(async () => root.render(<GateView project="demo" source={source} active />));
    await act(async () => undefined);
    const text = host.textContent ?? '';
    expect(text).toContain('60%');
    expect(text).toContain('6,000 of 10,000 read tokens');
    expect(text).toContain('Focus view');
    expect(text).toContain('agent-123');
    expect(host.querySelectorAll('[data-kind="read"]').length).toBe(2);
    expect(text).toContain('8,000 → 3,000 tok');
    expect(text).toContain('codebase-memory-mcp gate install --client=codex');
});

it('previews a read without recording it', async () => {
    const source = fake();
    await act(async () => root.render(<GateView project="demo" source={source} active />));
    const input = host.querySelector('input[aria-label="File path, relative to the project"]') as HTMLInputElement;
    await act(async () => {
        Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value')!.set!.call(input, 'src/app.py');
        input.dispatchEvent(new Event('input', { bubbles: true }));
    });
    const button = [...host.querySelectorAll('button')].find(b => b.textContent === 'Preview')!;
    await act(async () => { button.click(); });
    expect(source.preview).toHaveBeenCalledWith('demo', 'src/app.py', '');
    expect(host.querySelector('[data-preview-mode="focus"]')).not.toBeNull();
    expect(host.textContent).toContain('2 of 20 definitions shown in full');
});

it('does not load while inactive', async () => {
    const source = fake();
    await act(async () => root.render(<GateView project="demo" source={source} active={false} />));
    expect(source.overview).not.toHaveBeenCalled();
});
