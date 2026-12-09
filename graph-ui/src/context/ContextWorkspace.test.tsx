// @vitest-environment jsdom
import { act } from 'react';
import { createRoot, type Root } from 'react-dom/client';
import { afterEach, beforeEach, expect, it, vi } from 'vitest';
import ContextWorkspace from './ContextWorkspace';
import { parsePack } from './context-model';
import type { PackResult, TaskState } from './context-model';
import type { ContextSource } from './context-source';

let host: HTMLDivElement;
let root: Root;

beforeEach(() => {
    (globalThis as unknown as Record<string, unknown>).IS_REACT_ACT_ENVIRONMENT = true;
    host = document.createElement('div'); document.body.append(host); root = createRoot(host);
});
afterEach(async () => {
    await act(async () => root.unmount()); host.remove();
    vi.restoreAllMocks();
});

function packResult(verdict: string, budget: number): PackResult {
    const json = JSON.stringify({
        task: 'fix it', token_budget: budget,
        items: [{ qn: 'p.app.run', name: 'run', label: 'Method', file: 'src/app.py', start_line: 40, end_line: 60, level: 'body', rel: 1 }],
        certificate: { completeness: verdict === 'likely_complete' ? 0.9 : 0.5, verdict,
            risks: verdict === 'likely_complete' ? [] : [{ kind: 'parse_partial', at: 'app.run', detail: 'lines 44-44' }],
            escalate: verdict === 'likely_complete' ? [] : [{ file: 'src/app.py', lines: [41, 47], why: 'parse_partial' }] },
    });
    return { text: `context_pack items=1 (body 1, signature 0, seen 0) est_tokens=000420/${budget}\n## src/app.py\n`, estimatedTokens: 420, pack: parsePack(json) };
}

const state: TaskState = { revision: 2, goal: 'Fix IPv6 parsing', open: ['add test'], decisions: ['keep API'], done: [], notes: [],
    worktreeAvailable: true, changedTotal: 1, changes: [{ path: 'src/app.py', untracked: false, symbols: ['run'] }] };

function fakeSource(verdict = 'partial'): ContextSource & { pack: ReturnType<typeof vi.fn> } {
    return {
        pack: vi.fn(async (_project: string, _task: string, budget: number) => packResult(verdict, budget)),
        brief: vi.fn(async () => '# Project brief: demo\n\n## Build and test commands\n- `pytest`'),
        taskState: vi.fn(async () => state),
    } as ContextSource & { pack: ReturnType<typeof vi.fn> };
}

function button(name: string): HTMLButtonElement {
    const found = [...host.querySelectorAll('button')].find(candidate => candidate.textContent === name);
    if (!found) throw new Error(`Missing button: ${name}`);
    return found;
}
async function typeTask(text: string) {
    await act(async () => {
        const input = host.querySelector('textarea')!;
        Object.getOwnPropertyDescriptor(HTMLTextAreaElement.prototype, 'value')!.set!.call(input, text);
        input.dispatchEvent(new Event('input', { bubbles: true }));
    });
}

it('builds a pack and shows verdict, budget use, code and ranges to read', async () => {
    const source = fakeSource('partial');
    const navigate = vi.fn();
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} onNavigate={navigate} />));
    expect(button('Build context').disabled).toBe(true);
    await typeTask('fix IPv6 server name parsing');
    await act(async () => button('Build context').click());
    expect(source.pack).toHaveBeenCalledWith('demo', 'fix IPv6 server name parsing', 1500);
    expect(host.textContent).toContain('Partly complete');
    expect(host.textContent).toContain('Completeness 50%');
    expect(host.textContent).toContain('420 of 1,500 tokens');
    expect(host.textContent).toContain('Partly parsed code');
    await act(async () => button('run').click());
    expect(navigate).toHaveBeenCalledWith('src/app.py', 40);
});

it('offers a larger budget when the pack may be incomplete', async () => {
    const source = fakeSource('unreliable');
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} />));
    await typeTask('something vague');
    await act(async () => button('Build context').click());
    await act(async () => button('Try 2,000 tokens').click());
    expect(source.pack).toHaveBeenLastCalledWith('demo', 'something vague', 2000);
});

it('does not offer a larger budget when the pack is likely complete', async () => {
    const source = fakeSource('likely_complete');
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} />));
    await typeTask('exact task');
    await act(async () => button('Build context').click());
    expect(host.textContent).toContain('Likely complete');
    expect([...host.querySelectorAll('button')].some(candidate => candidate.textContent?.startsWith('Try '))).toBe(false);
});

it('copies the exact agent text', async () => {
    const writeText = vi.fn(async () => {});
    Object.defineProperty(globalThis.navigator, 'clipboard', { value: { writeText }, configurable: true });
    const source = fakeSource();
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} />));
    await typeTask('task');
    await act(async () => button('Build context').click());
    await act(async () => button('Copy for agent').click());
    expect(writeText).toHaveBeenCalledWith(expect.stringContaining('est_tokens=000420/1500'));
    expect(host.textContent).toContain('Copied');
});

it('loads the brief and the task state only when their tab opens', async () => {
    const source = fakeSource();
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} />));
    expect(source.brief).not.toHaveBeenCalled();
    await act(async () => button('Project brief').click());
    expect(source.brief).toHaveBeenCalledTimes(1);
    expect(host.textContent).toContain('pytest');
    await act(async () => button('Task state').click());
    expect(source.taskState).toHaveBeenCalledTimes(1);
    expect(host.textContent).toContain('Fix IPv6 parsing');
    expect(host.textContent).toContain('keep API');
    expect(host.textContent).toContain('Working tree: 1 changed or new file');
});

it('reports a failed pack and lets the user retry', async () => {
    const source = fakeSource();
    source.pack.mockRejectedValueOnce(new Error('down'));
    await act(async () => root.render(<ContextWorkspace project="demo" active source={source} />));
    await typeTask('task');
    await act(async () => button('Build context').click());
    expect(host.querySelector('[role="alert"]')?.textContent).toContain('could not be built');
    await act(async () => button('Try again').click());
    expect(host.textContent).toContain('Partly complete');
});

it('says so when no project is open', async () => {
    await act(async () => root.render(<ContextWorkspace project="" active source={fakeSource()} />));
    expect(host.textContent).toContain('Open a project');
});
