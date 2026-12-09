import { useEffect, useRef, useState } from 'react';
import type { JSX } from 'react';
import ChatMarkdown from '../browser-ai/ChatMarkdown';
import { BUDGET_CHOICES, DEFAULT_BUDGET, groupByFile, levelCounts, nextBudget } from './context-model';
import type { PackResult, TaskState } from './context-model';
import type { ContextSource } from './context-source';
import { contextStrings as s } from './context-strings';
import './context.css';

export interface ContextWorkspaceProps {
    project: string;
    active: boolean;
    source: ContextSource;
    /** Opens a file in the source reader, at a line when one is known. */
    onNavigate?: (file: string, line?: number) => void;
}

type Tab = 'pack' | 'brief' | 'state';
type Phase = 'idle' | 'loading' | 'ready' | 'error';

function PackView({ project, source, onNavigate }: Omit<ContextWorkspaceProps, 'active'>): JSX.Element {
    const [task, setTask] = useState('');
    const [budget, setBudget] = useState<number>(DEFAULT_BUDGET);
    const [phase, setPhase] = useState<Phase>('idle');
    const [result, setResult] = useState<PackResult>();
    const [copyNote, setCopyNote] = useState('');
    const ticket = useRef(0);
    const mounted = useRef(true);
    useEffect(() => { mounted.current = true; return () => { mounted.current = false; ticket.current += 1; }; }, []);

    const build = (nextBudgetValue = budget): void => {
        const text = task.trim();
        if (!text) return;
        const mine = ++ticket.current;
        setBudget(nextBudgetValue);
        setPhase('loading');
        setCopyNote('');
        source.pack(project, text, nextBudgetValue).then(value => {
            if (!mounted.current || mine !== ticket.current) return;
            setResult(value);
            setPhase('ready');
        }, () => {
            if (mounted.current && mine === ticket.current) setPhase('error');
        });
    };
    const copy = (): void => {
        if (!result) return;
        const clipboard = globalThis.navigator?.clipboard;
        if (!clipboard) { setCopyNote(s.copyFailed); return; }
        clipboard.writeText(result.text).then(() => { if (mounted.current) setCopyNote(s.copied); },
            () => { if (mounted.current) setCopyNote(s.copyFailed); });
    };

    const pack = result?.pack;
    const cert = pack?.certificate;
    const counts = pack ? levelCounts(pack.items) : undefined;
    const larger = cert && cert.verdict !== 'likely_complete' ? nextBudget(budget) : undefined;
    const used = result?.estimatedTokens;
    const share = used !== undefined && budget > 0 ? Math.min(100, Math.round((used / budget) * 100)) : 0;

    return <div className="ctx-pack">
        <form className="ctx-form" onSubmit={event => { event.preventDefault(); build(); }}>
            <label className="ctx-field ctx-task">
                <span>{s.taskLabel}</span>
                <textarea value={task} rows={2} placeholder={s.taskPlaceholder} aria-label={s.taskLabel}
                    onChange={event => setTask(event.target.value)}
                    onKeyDown={event => { if (event.key === 'Enter' && (event.metaKey || event.ctrlKey)) { event.preventDefault(); build(); } }} />
            </label>
            <label className="ctx-field">
                <span>{s.budgetLabel}</span>
                <select value={budget} aria-label={s.budgetLabel} onChange={event => setBudget(Number(event.target.value))}>
                    {BUDGET_CHOICES.map(choice => <option key={choice} value={choice}>{s.budgetOption(choice)}</option>)}
                </select>
            </label>
            <button type="submit" className="ctx-primary" disabled={!task.trim() || phase === 'loading'}>
                {phase === 'loading' ? s.building : s.build}
            </button>
        </form>

        {phase === 'error' && <div className="ctx-notice" role="alert"><span>{s.failed}</span>
            <button type="button" onClick={() => build()}>{s.retry}</button></div>}
        {phase === 'idle' && !result && <p className="ctx-empty">{s.empty}</p>}

        {pack && cert && counts && <div className="ctx-result" aria-busy={phase === 'loading'}>
            <section className="ctx-summary" data-verdict={cert.verdict} aria-label={s.verdicts[cert.verdict]}>
                <div className="ctx-verdict">
                    <strong>{s.verdicts[cert.verdict]}</strong>
                    <span>{s.completeness(cert.completeness)}</span>
                </div>
                <p>{s.verdictHelp[cert.verdict]}</p>
                <div className="ctx-meter" role="meter" aria-valuemin={0} aria-valuemax={budget}
                    aria-valuenow={used ?? 0} aria-label={s.tokens(used, budget)}>
                    <span style={{ width: `${share}%` }} />
                </div>
                <div className="ctx-summary-row">
                    <span>{s.tokens(used, budget)}</span>
                    <span>{s.counts(counts.body, counts.signature, counts.seen)}</span>
                </div>
                <div className="ctx-actions">
                    <button type="button" className="ctx-primary" onClick={copy}>{s.copy}</button>
                    {larger && <button type="button" onClick={() => build(larger)}>{s.larger(larger)}</button>}
                    {copyNote && <span role="status">{copyNote}</span>}
                </div>
            </section>

            <div className="ctx-columns">
                <section className="ctx-files" aria-label={s.filesHeading}>
                    <h3>{s.filesHeading}</h3>
                    {pack.items.length === 0 && <p className="ctx-muted">{s.nothingFound}</p>}
                    {groupByFile(pack.items).map(group => <div key={group.file} className="ctx-file">
                        <button type="button" className="ctx-link ctx-file-name" onClick={() => onNavigate?.(group.file)}>{group.file}</button>
                        <ul>{group.items.map(item => <li key={`${item.qn}:${item.startLine}`} data-level={item.level}>
                            <button type="button" className="ctx-link" title={s.open(item.file, item.startLine)}
                                onClick={() => onNavigate?.(item.file, item.startLine)}>{item.name || item.qn}</button>
                            <span className="ctx-muted">{item.label} · {s.lines(item.startLine, item.endLine)}</span>
                            <span className="ctx-level">{s.levels[item.level]}</span>
                        </li>)}</ul>
                    </div>)}
                </section>
                <aside className="ctx-side">
                    <section aria-label={s.readHeading}>
                        <h3>{s.readHeading}</h3>
                        {cert.escalate.length === 0 ? <p className="ctx-muted">{s.readNone}</p> : <ul>
                            {cert.escalate.map(range => <li key={`${range.file}:${range.startLine}`}>
                                <button type="button" className="ctx-link" onClick={() => onNavigate?.(range.file, range.startLine)}>
                                    {range.file}</button>
                                <span className="ctx-muted">{s.lines(range.startLine, range.endLine)} · {s.riskKinds[range.why] ?? range.why}</span>
                            </li>)}
                        </ul>}
                    </section>
                    <section aria-label={s.risksHeading}>
                        <h3>{s.risksHeading}</h3>
                        {cert.risks.length === 0 ? <p className="ctx-muted">{s.risksNone}</p> : <ul>
                            {cert.risks.map((risk, index) => <li key={`${risk.kind}:${index}`}>
                                <strong>{s.riskKinds[risk.kind] ?? risk.kind}</strong>
                                {(risk.at || risk.detail) && <span className="ctx-muted">{[risk.at, risk.detail].filter(Boolean).join(' · ')}</span>}
                            </li>)}
                        </ul>}
                    </section>
                    {cert.expand.length > 0 && <section aria-label={s.expandHeading}>
                        <h3>{s.expandHeading}</h3>
                        <ul>{cert.expand.map(name => <li key={name}><code>{name}</code></li>)}</ul>
                    </section>}
                </aside>
            </div>
            <details className="ctx-raw">
                <summary>{s.rawHeading}</summary>
                <pre>{result.text}</pre>
            </details>
        </div>}
    </div>;
}

function useLoad<T>(active: boolean, load: () => Promise<T>, deps: unknown[]): { phase: Phase; value?: T; reload: () => void } {
    const [phase, setPhase] = useState<Phase>('idle');
    const [value, setValue] = useState<T>();
    const [revision, setRevision] = useState(0);
    const loaded = useRef(-1);
    useEffect(() => {
        if (!active || loaded.current === revision) return;
        let alive = true;
        loaded.current = revision;
        setPhase('loading');
        load().then(next => { if (alive) { setValue(next); setPhase('ready'); } }, () => { if (alive) setPhase('error'); });
        return () => { alive = false; };
        // eslint-disable-next-line react-hooks/exhaustive-deps
    }, [active, revision, ...deps]);
    return { phase, value, reload: () => setRevision(current => current + 1) };
}

function BriefView({ project, source, active }: { project: string; source: ContextSource; active: boolean }): JSX.Element {
    const { phase, value, reload } = useLoad(active, () => source.brief(project), [project, source]);
    return <div className="ctx-doc">
        <div className="ctx-doc-head"><p className="ctx-muted">{s.briefIntro}</p>
            <button type="button" onClick={reload}>{s.refresh}</button></div>
        {phase === 'loading' && !value && <p className="ctx-empty" role="status">{s.briefLoading}</p>}
        {phase === 'error' && <div className="ctx-notice" role="alert"><span>{s.briefFailed}</span>
            <button type="button" onClick={reload}>{s.retry}</button></div>}
        {value !== undefined && <article className="ctx-markdown"><ChatMarkdown text={value} /></article>}
    </div>;
}

function List({ title, items }: { title: string; items: string[] }): JSX.Element {
    return <section className="ctx-state-list"><h3>{title}</h3>
        {items.length === 0 ? <p className="ctx-muted">{s.none}</p> : <ul>{items.map(item => <li key={item}>{item}</li>)}</ul>}
    </section>;
}

function StateView({ project, source, active, onNavigate }: { project: string; source: ContextSource; active: boolean;
    onNavigate?: (file: string, line?: number) => void }): JSX.Element {
    const { phase, value, reload } = useLoad<TaskState>(active, () => source.taskState(project), [project, source]);
    return <div className="ctx-doc">
        <div className="ctx-doc-head"><p className="ctx-muted">{s.stateIntro}</p>
            <button type="button" onClick={reload}>{s.refresh}</button></div>
        {phase === 'loading' && !value && <p className="ctx-empty" role="status">{s.stateLoading}</p>}
        {phase === 'error' && <div className="ctx-notice" role="alert"><span>{s.stateFailed}</span>
            <button type="button" onClick={reload}>{s.retry}</button></div>}
        {value && <div className="ctx-state">
            <section className="ctx-state-list"><h3>{s.goal}</h3><p>{value.goal || s.goalUnset}</p>
                <p className="ctx-muted">{s.revision(value.revision)}</p></section>
            <List title={s.openItems} items={value.open} />
            <List title={s.decisions} items={value.decisions} />
            {value.done.length > 0 && <List title={s.done} items={value.done} />}
            {value.notes.length > 0 && <List title={s.notes} items={value.notes} />}
            <section className="ctx-state-list">
                <h3>{value.worktreeAvailable ? s.changes(value.changedTotal) : s.changesUnavailable}</h3>
                <ul>{value.changes.map(change => <li key={change.path}>
                    <button type="button" className="ctx-link" onClick={() => onNavigate?.(change.path)}>{change.path}</button>
                    {change.untracked && <span className="ctx-level">{s.newFile}</span>}
                    {change.symbols.length > 0 && <span className="ctx-muted">{change.symbols.join(', ')}</span>}
                </li>)}</ul>
            </section>
        </div>}
    </div>;
}

export default function ContextWorkspace({ project, active, source, onNavigate }: ContextWorkspaceProps): JSX.Element {
    const [tab, setTab] = useState<Tab>('pack');
    if (!project) {
        return <section className="ctx-workspace" aria-label={s.label}><p className="ctx-empty">{s.noProject}</p></section>;
    }
    return <section className="ctx-workspace" aria-label={s.label}>
        <header className="ctx-toolbar">
            <strong>{project}</strong>
            <nav className="ctx-tabs" aria-label={s.label}>
                {(['pack', 'brief', 'state'] as const).map(id => <button key={id} type="button" aria-pressed={tab === id}
                    onClick={() => setTab(id)}>{s.tabs[id]}</button>)}
            </nav>
        </header>
        <div className="ctx-body">
            <div hidden={tab !== 'pack'}><PackView key={project} project={project} source={source} onNavigate={onNavigate} /></div>
            <div hidden={tab !== 'brief'}><BriefView key={project} project={project} source={source} active={active && tab === 'brief'} /></div>
            <div hidden={tab !== 'state'}><StateView key={project} project={project} source={source} active={active && tab === 'state'} onNavigate={onNavigate} /></div>
        </div>
    </section>;
}
