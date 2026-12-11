import { useEffect, useRef, useState } from 'react';
import type { JSX, ReactNode } from 'react';
import {
    AlertTriangle, ArrowUpRight, BookOpenText, Check, CheckCircle2, ChevronDown, ChevronRight, Copy,
    FileCode2, FolderGit2, Gauge, Layers, ListChecks, Loader2, RefreshCw, ShieldAlert, Sparkles, XCircle,
} from 'lucide-react';
import type { LucideIcon } from 'lucide-react';
import { Badge } from '@/components/ui/badge';
import { BorderBeam } from '@/components/ui/border-beam';
import { Button } from '@/components/ui/button';
import { Card } from '@/components/ui/card';
import { Kbd, KbdGroup } from '@/components/ui/kbd';
import { Progress } from '@/components/ui/progress';
import { Separator } from '@/components/ui/separator';
import { Textarea } from '@/components/ui/textarea';
import { cn } from '@/lib/utils';
import ChatMarkdown from '../browser-ai/ChatMarkdown';
import { BUDGET_CHOICES, DEFAULT_BUDGET, groupByFile, levelCounts, nextBudget } from './context-model';
import type { PackResult, TaskState, Verdict } from './context-model';
import type { ContextSource } from './context-source';
import { contextStrings as s } from './context-strings';
import GateView from './GateView';
import { gateStrings } from './gate-strings';
import './context.css';

export interface ContextWorkspaceProps {
    project: string;
    active: boolean;
    source: ContextSource;
    /** Opens a file in the source reader, at a line when one is known. */
    onNavigate?: (file: string, line?: number) => void;
}

type Tab = 'pack' | 'brief' | 'state' | 'gate';
type Phase = 'idle' | 'loading' | 'ready' | 'error';

const TAB_ICONS: Record<Tab, LucideIcon> = { pack: Layers, brief: BookOpenText, state: ListChecks, gate: Gauge };
const TAB_TITLES: Record<Tab, string> = { ...s.tabs, gate: gateStrings.tab };
const TAB_INTROS: Record<Tab, string> = { ...s.intros, gate: gateStrings.intro };
const VERDICT_ICONS: Record<Verdict, LucideIcon> = { likely_complete: CheckCircle2, partial: AlertTriangle, unreliable: XCircle };
const VERDICT_TONE: Record<Verdict, string> = { likely_complete: 'text-success', partial: 'text-warning', unreliable: 'text-danger' };
const VERDICT_BADGE: Record<Verdict, string> = {
    likely_complete: 'border-success/30 bg-success/10 text-success',
    partial: 'border-warning/30 bg-warning/10 text-warning',
    unreliable: 'border-danger/30 bg-danger/10 text-danger',
};
const LEVEL_TONE: Record<string, string> = {
    body: 'border-white/15 text-foreground',
    signature: 'border-white/10 text-muted-foreground',
    seen: 'border-dashed border-white/15 text-muted-foreground',
};

/** A bare button reset for links and rows; Tailwind runs without preflight here. */
const BARE = 'cursor-pointer border-0 bg-transparent p-0 text-left font-[inherit] text-inherit';

function Panel({ title, aside, children, className }: { title: string; aside?: ReactNode; children: ReactNode; className?: string }): JSX.Element {
    return <Card className={cn('gap-3 p-5', className)} aria-label={title}>
        <div className="flex items-center justify-between gap-3">
            <h3 className="m-0 text-sm font-medium">{title}</h3>{aside}
        </div>
        {children}
    </Card>;
}

function Notice({ children, onRetry }: { children: ReactNode; onRetry: () => void }): JSX.Element {
    return <div className="flex items-center justify-between gap-4 rounded-lg border border-danger/30 bg-danger/5 px-4 py-3" role="alert">
        <span className="flex items-center gap-2 text-sm"><ShieldAlert aria-hidden="true" className="size-4 text-danger" />{children}</span>
        <Button type="button" variant="outline" size="sm" onClick={onRetry}><RefreshCw aria-hidden="true" />{s.retry}</Button>
    </div>;
}

function Loading({ children }: { children: ReactNode }): JSX.Element {
    return <p className="m-0 flex items-center gap-2 text-sm text-muted-foreground" role="status"><Loader2 aria-hidden="true" className="size-4 animate-spin" />{children}</p>;
}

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
    const groups = pack ? groupByFile(pack.items) : [];
    const loading = phase === 'loading';
    const VerdictIcon = cert ? VERDICT_ICONS[cert.verdict] : CheckCircle2;

    return <div className="flex flex-col gap-6">
        <Card className="ctx-composer gap-0 overflow-hidden p-0">
            <form onSubmit={event => { event.preventDefault(); build(); }}>
                <Textarea value={task} rows={3} placeholder={s.taskPlaceholder} aria-label={s.taskLabel}
                    className="ctx-textarea min-h-24 resize-none rounded-none border-0 bg-transparent px-5 pt-4 font-mono text-[13px] shadow-none focus-visible:ring-0 dark:bg-transparent"
                    onChange={event => setTask(event.target.value)}
                    onKeyDown={event => { if (event.key === 'Enter' && (event.metaKey || event.ctrlKey)) { event.preventDefault(); build(); } }} />
                <div className="flex flex-wrap items-center justify-between gap-3 border-t bg-muted/40 px-3 py-2.5">
                    <span className="flex items-center gap-2 pl-2 text-xs text-muted-foreground">
                        <KbdGroup><Kbd>⌘</Kbd><Kbd>↵</Kbd></KbdGroup>{s.toBuild}</span>
                    <div className="flex items-center gap-2">
                        <span className="ctx-select">
                            <select value={budget} aria-label={s.budgetLabel} onChange={event => setBudget(Number(event.target.value))}>
                                {BUDGET_CHOICES.map(choice => <option key={choice} value={choice}>{s.budgetOption(choice)}</option>)}
                            </select>
                            <ChevronDown aria-hidden="true" className="size-4" />
                        </span>
                        <Button type="submit" size="sm" className="h-8" disabled={!task.trim() || loading}>
                            {loading ? <Loader2 aria-hidden="true" className="animate-spin" /> : <Sparkles aria-hidden="true" />}
                            {loading ? s.building : s.build}
                        </Button>
                    </div>
                </div>
            </form>
        </Card>

        {phase === 'error' && <Notice onRetry={() => build()}>{s.failed}</Notice>}
        {phase === 'idle' && !result && <div className="flex gap-4 rounded-xl border border-dashed p-6">
            <span className="grid size-10 shrink-0 place-items-center rounded-lg border bg-card" aria-hidden="true"><Layers className="size-5" /></span>
            <div>
                <h3 className="m-0 text-sm font-medium">{s.emptyTitle}</h3>
                <p className="mt-1 mb-0 text-sm text-muted-foreground">{s.empty}</p>
                <ol className="m-0 mt-4 flex list-none flex-wrap gap-x-6 gap-y-2 p-0 text-xs">
                    {s.emptySteps.map((step, index) => <li key={step} className="flex items-center gap-2">
                        <span aria-hidden="true" className="grid size-5 place-items-center rounded-full border bg-card font-mono text-[10px]">{index + 1}</span>{step}</li>)}
                </ol>
            </div>
        </div>}

        {pack && cert && counts && <div className={cn('flex flex-col gap-6 transition-opacity', loading && 'opacity-50')} aria-busy={loading}>
            <Card className="relative gap-0 overflow-hidden p-0" data-verdict={cert.verdict} aria-label={s.verdicts[cert.verdict]}>
                <BorderBeam size={260} duration={10} colorFrom="#ffffff" colorTo="#5a5a5a" />
                <div className="grid gap-6 p-6 md:grid-cols-[1fr_auto] md:items-center">
                    <div>
                        <div className="flex flex-wrap items-center gap-2.5">
                            <VerdictIcon aria-hidden="true" className={cn('size-4', VERDICT_TONE[cert.verdict])} />
                            <h2 className="m-0 text-lg font-semibold tracking-tight">{s.verdicts[cert.verdict]}</h2>
                            {cert.escalate.length > 0 && <Badge variant="outline" className={cn('rounded-full', VERDICT_BADGE[cert.verdict])}>{s.readFirst(cert.escalate.length)}</Badge>}
                        </div>
                        <p className="mt-1.5 mb-0 text-sm text-muted-foreground">{s.verdictHelp[cert.verdict]}</p>
                    </div>
                    <div className="flex items-end gap-8">
                        <div>
                            <p className="m-0 text-xs text-muted-foreground">{s.completenessLabel}</p>
                            <p className="m-0 text-3xl font-semibold tracking-tight tabular-nums">{Math.round(cert.completeness * 100)}%</p>
                        </div>
                        <div>
                            <p className="m-0 text-xs text-muted-foreground">{s.tokensUsedLabel}</p>
                            <p className="m-0 text-3xl font-semibold tracking-tight tabular-nums">{(used ?? 0).toLocaleString('en-US')}
                                <span className="text-base font-normal text-muted-foreground"> {s.ofBudget(budget)}</span></p>
                        </div>
                    </div>
                </div>
                <div className="px-6"><Progress value={share} aria-label={s.tokens(used, budget)} className="h-1 bg-white/10" /></div>
                <div className="flex flex-wrap items-center justify-between gap-3 px-6 py-4">
                    <span className="flex flex-wrap gap-x-4 text-xs text-muted-foreground">
                        <span>{s.tokens(used, budget)}</span>
                        <span>{s.counts(counts.body, counts.signature, counts.seen)}</span>
                        <span className="sr-only">{s.completeness(cert.completeness)}</span>
                        {copyNote && <span role="status" className="text-foreground">{copyNote}</span>}
                    </span>
                    <div className="flex gap-2">
                        {larger && <Button type="button" variant="outline" size="sm" onClick={() => build(larger)}><ArrowUpRight aria-hidden="true" />{s.larger(larger)}</Button>}
                        <Button type="button" size="sm" onClick={copy}>{copyNote === s.copied ? <Check aria-hidden="true" /> : <Copy aria-hidden="true" />}{s.copy}</Button>
                    </div>
                </div>
            </Card>

            <div className="grid items-start gap-6 lg:grid-cols-[1.6fr_1fr]">
                <Card className="gap-0 p-0" aria-label={s.filesHeading}>
                    <div className="flex items-center justify-between px-5 py-3.5">
                        <h3 className="m-0 text-sm font-medium">{s.filesHeading}</h3>
                        <span className="text-xs text-muted-foreground">{s.symbolsCount(groups.length, pack.items.length)}</span>
                    </div>
                    <Separator />
                    {pack.items.length === 0 && <p className="m-0 px-5 py-4 text-sm text-muted-foreground">{s.nothingFound}</p>}
                    {groups.map((group, index) => <div key={group.file} className={cn('px-5 py-3', index > 0 && 'border-t')}>
                        <button type="button" className={cn(BARE, 'flex items-center gap-2 font-mono text-[12.5px] text-muted-foreground hover:text-foreground')}
                            onClick={() => onNavigate?.(group.file)}><FileCode2 aria-hidden="true" className="size-3.5" />{group.file}</button>
                        <ul className="m-0 mt-1 list-none p-0">{group.items.map(item => <li key={`${item.qn}:${item.startLine}`} data-level={item.level}
                            className="group -mx-2 flex items-center gap-3 rounded-md px-2 py-1.5 hover:bg-accent">
                            <button type="button" className={cn(BARE, 'min-w-0 truncate font-mono text-[13px] text-foreground group-hover:underline')} title={s.open(item.file, item.startLine)}
                                onClick={() => onNavigate?.(item.file, item.startLine)}>{item.name || item.qn}</button>
                            <span className="shrink-0 text-xs text-muted-foreground">{item.label} · {s.lines(item.startLine, item.endLine)}</span>
                            <Badge variant="outline" className={cn('ml-auto rounded-full text-[10.5px]', LEVEL_TONE[item.level])}>{s.levels[item.level]}</Badge>
                        </li>)}</ul>
                    </div>)}
                </Card>
                <aside className="flex min-w-0 flex-col gap-6">
                    <Panel title={s.readHeading}>
                        {cert.escalate.length === 0
                            ? <p className="m-0 flex items-center gap-2 text-sm text-muted-foreground"><Check aria-hidden="true" className="size-4 text-success" />{s.readNone}</p>
                            : cert.escalate.map(range => <button type="button" key={`${range.file}:${range.startLine}`}
                                className={cn(BARE, 'block w-full rounded-md border border-warning/20 bg-warning/5 px-3 py-2.5 hover:bg-warning/10')}
                                onClick={() => onNavigate?.(range.file, range.startLine)}>
                                <span className="block font-mono text-[12.5px]">{range.file}</span>
                                <span className="block text-xs text-muted-foreground">{s.lines(range.startLine, range.endLine)} · {s.riskKinds[range.why] ?? range.why}</span>
                            </button>)}
                    </Panel>
                    <Panel title={s.risksHeading}>
                        {cert.risks.length === 0 ? <p className="m-0 text-sm text-muted-foreground">{s.risksNone}</p>
                            : cert.risks.map((risk, index) => <div key={`${risk.kind}:${index}`}>
                                <p className="m-0 text-sm">{s.riskKinds[risk.kind] ?? risk.kind}</p>
                                {(risk.at || risk.detail) && <p className="m-0 text-xs text-muted-foreground">{[risk.at, risk.detail].filter(Boolean).join(' · ')}</p>}
                            </div>)}
                    </Panel>
                    {cert.expand.length > 0 && <Panel title={s.expandHeading} aside={<span className="text-xs text-muted-foreground">{cert.expand.length}</span>}>
                        {cert.expand.map(name => <code key={name} className="block truncate font-mono text-xs text-muted-foreground">{name}</code>)}
                    </Panel>}
                </aside>
            </div>
            <details className="ctx-raw rounded-xl border bg-card">
                <summary className="flex cursor-pointer list-none items-center gap-2 px-5 py-3.5 text-sm text-muted-foreground hover:text-foreground">
                    <ChevronRight aria-hidden="true" className="ctx-raw-chevron size-4" />{s.rawHeading}</summary>
                <pre className="m-0 max-h-[420px] overflow-auto border-t bg-black p-5 font-mono text-xs leading-relaxed text-muted-foreground">{result.text}</pre>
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

function RefreshBar({ loading, onRefresh }: { loading: boolean; onRefresh: () => void }): JSX.Element {
    return <div className="flex justify-end">
        <Button type="button" variant="outline" size="sm" onClick={onRefresh}>
            <RefreshCw aria-hidden="true" className={cn(loading && 'animate-spin')} />{s.refresh}</Button>
    </div>;
}

function BriefView({ project, source, active }: { project: string; source: ContextSource; active: boolean }): JSX.Element {
    const { phase, value, reload } = useLoad(active, () => source.brief(project), [project, source]);
    return <div className="flex flex-col gap-4">
        <RefreshBar loading={phase === 'loading'} onRefresh={reload} />
        {phase === 'loading' && !value && <Loading>{s.briefLoading}</Loading>}
        {phase === 'error' && <Notice onRetry={reload}>{s.briefFailed}</Notice>}
        {value !== undefined && <Card className="px-8 py-7"><article className="ctx-markdown"><ChatMarkdown text={value} /></article></Card>}
    </div>;
}

function List({ title, items }: { title: string; items: string[] }): JSX.Element {
    return <Panel title={title} aside={<span className="text-xs text-muted-foreground">{items.length}</span>}>
        {items.length === 0 ? <p className="m-0 text-sm text-muted-foreground">{s.none}</p>
            : <ul className="m-0 flex list-none flex-col p-0">{items.map(item => <li key={item} className="border-b py-2 text-sm last:border-b-0">{item}</li>)}</ul>}
    </Panel>;
}

function StateView({ project, source, active, onNavigate }: { project: string; source: ContextSource; active: boolean;
    onNavigate?: (file: string, line?: number) => void }): JSX.Element {
    const { phase, value, reload } = useLoad<TaskState>(active, () => source.taskState(project), [project, source]);
    return <div className="flex flex-col gap-4">
        <RefreshBar loading={phase === 'loading'} onRefresh={reload} />
        {phase === 'loading' && !value && <Loading>{s.stateLoading}</Loading>}
        {phase === 'error' && <Notice onRetry={reload}>{s.stateFailed}</Notice>}
        {value && <div className="flex flex-col gap-6">
            <Panel title={s.goal} aside={<Badge variant="outline" className="rounded-full text-muted-foreground">{s.revision(value.revision)}</Badge>}>
                <p className="m-0 text-base font-medium">{value.goal || s.goalUnset}</p>
            </Panel>
            <div className="grid gap-6 md:grid-cols-2 xl:grid-cols-3">
                <List title={s.openItems} items={value.open} />
                <List title={s.decisions} items={value.decisions} />
                {value.done.length > 0 && <List title={s.done} items={value.done} />}
                {value.notes.length > 0 && <List title={s.notes} items={value.notes} />}
            </div>
            <Panel title={value.worktreeAvailable ? s.changes(value.changedTotal) : s.changesUnavailable}>
                <ul className="m-0 flex list-none flex-col p-0">{value.changes.map(change => <li key={change.path} className="flex items-center gap-3 border-b py-2 last:border-b-0">
                    <button type="button" className={cn(BARE, 'font-mono text-[13px] hover:underline')} onClick={() => onNavigate?.(change.path)}>{change.path}</button>
                    {change.symbols.length > 0 && <span className="text-xs text-muted-foreground">{change.symbols.join(', ')}</span>}
                    {change.untracked && <Badge variant="outline" className="ml-auto rounded-full">{s.newFile}</Badge>}
                </li>)}</ul>
            </Panel>
        </div>}
    </div>;
}

export default function ContextWorkspace({ project, active, source, onNavigate }: ContextWorkspaceProps): JSX.Element {
    const [tab, setTab] = useState<Tab>('pack');
    if (!project) {
        return <section className="ctx-workspace tw-scope" aria-label={s.label}>
            <div className="m-auto flex flex-col items-center gap-3 text-center">
                <span className="grid size-10 place-items-center rounded-lg border bg-card" aria-hidden="true"><FolderGit2 className="size-5" /></span>
                <p className="m-0 text-sm text-muted-foreground">{s.noProject}</p>
            </div>
        </section>;
    }
    return <section className="ctx-workspace tw-scope" aria-label={s.label}>
        <div className="ctx-body">
            <div className="mx-auto w-full max-w-[1180px] px-6 py-10">
                <header className="mb-8 flex flex-wrap items-end justify-between gap-6">
                    <div className="min-w-0">
                        <p className="m-0 mb-2 flex items-center gap-1.5 text-xs text-muted-foreground">
                            <span className="truncate" title={project}>{project}</span><ChevronRight aria-hidden="true" className="size-3 shrink-0" />{s.label}</p>
                        <h1 className="m-0 text-3xl font-semibold tracking-tight">{TAB_TITLES[tab]}</h1>
                        <p className="mt-2 mb-0 max-w-xl text-sm text-muted-foreground">{TAB_INTROS[tab]}</p>
                    </div>
                    <nav className="ctx-tabs inline-flex h-9 items-center rounded-lg bg-muted p-[3px]" aria-label={s.label}>
                        {(source.gate ? ['pack', 'brief', 'state', 'gate'] as const : ['pack', 'brief', 'state'] as const).map(id => {
                            const Icon = TAB_ICONS[id];
                            return <button key={id} type="button" aria-pressed={tab === id} onClick={() => setTab(id)}
                                className={cn(BARE, 'inline-flex h-full items-center gap-1.5 rounded-md px-3 text-sm font-medium transition-colors',
                                    tab === id ? 'bg-background text-foreground shadow-sm' : 'text-muted-foreground hover:text-foreground')}>
                                <Icon aria-hidden="true" className="size-4" />{TAB_TITLES[id]}</button>;
                        })}
                    </nav>
                </header>
                <div hidden={tab !== 'pack'}><PackView key={project} project={project} source={source} onNavigate={onNavigate} /></div>
                <div hidden={tab !== 'brief'}><BriefView key={project} project={project} source={source} active={active && tab === 'brief'} /></div>
                <div hidden={tab !== 'state'}><StateView key={project} project={project} source={source} active={active && tab === 'state'} onNavigate={onNavigate} /></div>
                {source.gate && <div hidden={tab !== 'gate'}><GateView key={project} project={project} source={source.gate} active={active && tab === 'gate'} /></div>}
            </div>
        </div>
    </section>;
}
