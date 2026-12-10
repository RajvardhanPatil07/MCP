import { useEffect, useRef, useState } from 'react';
import type { JSX, ReactNode } from 'react';
import { Check, Copy, Eye, FileCode2, Loader2, RefreshCw, RotateCcw, ShieldAlert, Terminal } from 'lucide-react';
import { Badge } from '@/components/ui/badge';
import { Button } from '@/components/ui/button';
import { Card } from '@/components/ui/card';
import { Input } from '@/components/ui/input';
import { Progress } from '@/components/ui/progress';
import { Separator } from '@/components/ui/separator';
import { cn } from '@/lib/utils';
import { GATE_MODES, age, savedShare, splitPath } from './gate-model';
import type { GateMode, GateOverview, GatePreview, GateSessionDetail } from './gate-model';
import { gateStrings as g } from './gate-strings';

/** What the Read gate view needs from the server. Tests pass a fake. */
export interface GateSource {
    overview(): Promise<GateOverview>;
    session(id: string): Promise<GateSessionDetail>;
    preview(project: string, path: string, task: string): Promise<GatePreview | undefined>;
}

type Phase = 'idle' | 'loading' | 'ready' | 'error';

const MODE_TONE: Record<GateMode, string> = {
    focus: 'bg-white',
    unchanged: 'bg-white/70',
    diff: 'bg-white/45',
    full: 'bg-white/20',
    pass: 'bg-white/10',
};
const MODE_BADGE: Record<GateMode, string> = {
    focus: 'border-white/30 text-foreground',
    unchanged: 'border-white/25 text-foreground',
    diff: 'border-white/20 text-foreground',
    full: 'border-white/10 text-muted-foreground',
    pass: 'border-dashed border-white/10 text-muted-foreground',
};
const BARE = 'cursor-pointer border-0 bg-transparent p-0 text-left font-[inherit] text-inherit';

function Panel({ title, aside, children, className }: { title: string; aside?: ReactNode; children: ReactNode; className?: string }): JSX.Element {
    return <Card className={cn('gap-3 p-5', className)} aria-label={title}>
        <div className="flex items-center justify-between gap-3"><h3 className="m-0 text-sm font-medium">{title}</h3>{aside}</div>
        {children}
    </Card>;
}

function Stat({ label, value, help }: { label: string; value: ReactNode; help?: string }): JSX.Element {
    return <div title={help}>
        <p className="m-0 text-xs text-muted-foreground">{label}</p>
        <p className="m-0 text-3xl font-semibold tracking-tight tabular-nums">{value}</p>
    </div>;
}

function CopyLine({ command }: { command: string }): JSX.Element {
    const [done, setDone] = useState(false);
    const copy = (): void => {
        const clipboard = globalThis.navigator?.clipboard;
        if (!clipboard) return;
        clipboard.writeText(command).then(() => { setDone(true); setTimeout(() => setDone(false), 1500); }, () => undefined);
    };
    return <div className="flex items-center gap-2 rounded-md border bg-black px-3 py-2">
        <Terminal aria-hidden="true" className="size-3.5 shrink-0 text-muted-foreground" />
        <code className="min-w-0 flex-1 truncate font-mono text-[12px]">{command}</code>
        <Button type="button" variant="ghost" size="sm" className="h-6 px-2" onClick={copy} aria-label={`${g.copy} ${command}`}>
            {done ? <Check aria-hidden="true" /> : <Copy aria-hidden="true" />}{done ? g.copied : g.copy}</Button>
    </div>;
}

function ModeBar({ overview }: { overview: GateOverview }): JSX.Element {
    const total = Math.max(1, GATE_MODES.reduce((sum, mode) => sum + overview.totals.modes[mode].count, 0));
    return <div className="flex flex-col gap-4">
        <div className="flex h-2 w-full overflow-hidden rounded-full bg-white/5" role="img" aria-label={g.modesHeading}>
            {GATE_MODES.map(mode => {
                const share = (overview.totals.modes[mode].count / total) * 100;
                return share > 0 ? <span key={mode} className={MODE_TONE[mode]} style={{ width: `${share}%` }} /> : null;
            })}
        </div>
        <ul className="m-0 grid list-none gap-3 p-0 sm:grid-cols-2 xl:grid-cols-3">
            {GATE_MODES.map(mode => <li key={mode} className="flex gap-2.5" data-mode={mode}>
                <span aria-hidden="true" className={cn('mt-1.5 size-2 shrink-0 rounded-full', MODE_TONE[mode])} />
                <div className="min-w-0">
                    <p className="m-0 text-sm">{g.modes[mode]} <span className="text-xs text-muted-foreground">{g.modeCount(overview.totals.modes[mode].count, overview.totals.modes[mode].saved)}</span></p>
                    <p className="m-0 text-xs text-muted-foreground">{g.modeHelp[mode]}</p>
                </div>
            </li>)}
        </ul>
    </div>;
}

function Events({ detail }: { detail: GateSessionDetail }): JSX.Element {
    return <ul className="m-0 flex max-h-[460px] list-none flex-col overflow-auto p-0">
        {detail.events.map(event => {
            const p = event.path ? splitPath(event.path) : undefined;
            return <li key={event.seq} className="flex items-center gap-3 border-b py-2 text-sm last:border-b-0" data-kind={event.kind}>
                <span className="w-8 shrink-0 text-right font-mono text-xs text-muted-foreground tabular-nums">#{event.seq}</span>
                {event.kind === 'read' && event.mode
                    ? <Badge variant="outline" className={cn('w-24 shrink-0 justify-center rounded-full text-[10.5px]', MODE_BADGE[event.mode])}>{g.modes[event.mode]}</Badge>
                    : <Badge variant="outline" className="w-24 shrink-0 justify-center rounded-full border-transparent text-[10.5px] text-muted-foreground">{g.eventKinds[event.kind] ?? event.kind}</Badge>}
                <span className="min-w-0 flex-1 truncate font-mono text-[12.5px]" title={event.path ?? event.text}>
                    {p ? <><span className="text-muted-foreground">{p.dir}</span>{p.name}{p.range && <span className="text-muted-foreground"> {g.lineRange(p.range)}</span>}</>
                        : <span className="text-muted-foreground">{event.text}</span>}
                </span>
                {event.kind === 'read' && <span className="shrink-0 text-xs text-muted-foreground tabular-nums">{g.tokensArrow(event.tokensIn, event.tokensOut)}</span>}
            </li>;
        })}
    </ul>;
}

function PreviewPanel({ project, source }: { project: string; source: GateSource }): JSX.Element {
    const [path, setPath] = useState('');
    const [task, setTask] = useState('');
    const [phase, setPhase] = useState<Phase>('idle');
    const [result, setResult] = useState<GatePreview>();
    const run = (): void => {
        if (!path.trim()) return;
        setPhase('loading');
        source.preview(project, path.trim(), task.trim()).then(value => {
            setResult(value);
            setPhase(value ? 'ready' : 'error');
        }, () => setPhase('error'));
    };
    const saved = result ? savedShare({ tokensIn: result.tokensIn, tokensSaved: result.tokensIn - result.tokensOut }) : 0;
    return <Panel title={g.previewHeading}>
        <p className="m-0 text-sm text-muted-foreground">{g.previewIntro}</p>
        <form className="grid gap-2 md:grid-cols-[1fr_1fr_auto]" onSubmit={event => { event.preventDefault(); run(); }}>
            <Input value={path} aria-label={g.previewPath} placeholder={g.previewPathPlaceholder} className="font-mono text-[13px]"
                onChange={event => setPath(event.target.value)} />
            <Input value={task} aria-label={g.previewTask} placeholder={g.previewTaskPlaceholder}
                onChange={event => setTask(event.target.value)} />
            <Button type="submit" size="sm" className="h-9" disabled={!path.trim() || phase === 'loading'}>
                {phase === 'loading' ? <Loader2 aria-hidden="true" className="animate-spin" /> : <Eye aria-hidden="true" />}
                {phase === 'loading' ? g.previewRunning : g.previewRun}</Button>
        </form>
        {phase === 'error' && <p className="m-0 flex items-center gap-2 text-sm" role="alert"><ShieldAlert aria-hidden="true" className="size-4 text-danger" />{g.previewFailed}</p>}
        {result && phase === 'ready' && <div className="flex flex-col gap-3" data-preview-mode={result.mode}>
            <div className="flex flex-wrap items-center gap-3">
                <Badge variant="outline" className={cn('rounded-full', MODE_BADGE[result.mode])}>{g.modes[result.mode]}</Badge>
                <span className="text-sm tabular-nums">{g.previewResult(g.modes[result.mode], result.tokensIn, result.tokensOut)}</span>
                {result.defsTotal > 0 && <span className="text-xs text-muted-foreground">{g.previewDefs(result.defsFull, result.defsTotal)}</span>}
            </div>
            <Progress value={100 - saved} aria-label={g.previewResult(g.modes[result.mode], result.tokensIn, result.tokensOut)} className="h-1 bg-white/10" />
            <p className="m-0 text-xs text-muted-foreground"><span className="text-foreground">{g.reasonLabel}:</span> {result.reason}</p>
            {result.text
                ? <pre className="m-0 max-h-[420px] overflow-auto rounded-md border bg-black p-4 font-mono text-xs leading-relaxed text-muted-foreground">{result.text}</pre>
                : <p className="m-0 text-sm text-muted-foreground">{g.previewUnchangedOutput}</p>}
        </div>}
    </Panel>;
}

export default function GateView({ project, source, active }: { project: string; source: GateSource; active: boolean }): JSX.Element {
    const [phase, setPhase] = useState<Phase>('idle');
    const [overview, setOverview] = useState<GateOverview>();
    const [selected, setSelected] = useState<string>();
    const [detail, setDetail] = useState<GateSessionDetail>();
    const [revision, setRevision] = useState(0);
    const loaded = useRef(-1);

    useEffect(() => {
        if (!active || loaded.current === revision) return;
        loaded.current = revision;
        let alive = true;
        setPhase('loading');
        source.overview().then(value => {
            if (!alive) return;
            setOverview(value);
            setPhase('ready');
            setSelected(current => current ?? value.sessions[0]?.session);
        }, () => { if (alive) setPhase('error'); });
        return () => { alive = false; };
    }, [active, revision, source]);

    useEffect(() => {
        if (!selected) { setDetail(undefined); return; }
        let alive = true;
        source.session(selected).then(value => { if (alive) setDetail(value); }, () => { if (alive) setDetail(undefined); });
        return () => { alive = false; };
    }, [selected, source, revision]);

    const totals = overview?.totals;
    const share = totals ? savedShare(totals) : 0;
    return <div className="flex flex-col gap-6">
        <div className="flex justify-end">
            <Button type="button" variant="outline" size="sm" onClick={() => setRevision(value => value + 1)}>
                <RefreshCw aria-hidden="true" className={cn(phase === 'loading' && 'animate-spin')} />{g.refresh}</Button>
        </div>
        {phase === 'loading' && !overview && <p className="m-0 flex items-center gap-2 text-sm text-muted-foreground" role="status">
            <Loader2 aria-hidden="true" className="size-4 animate-spin" />{g.loading}</p>}
        {phase === 'error' && <div className="flex items-center justify-between gap-4 rounded-lg border border-danger/30 bg-danger/5 px-4 py-3" role="alert">
            <span className="flex items-center gap-2 text-sm"><ShieldAlert aria-hidden="true" className="size-4 text-danger" />{g.failed}</span>
            <Button type="button" variant="outline" size="sm" onClick={() => setRevision(value => value + 1)}><RotateCcw aria-hidden="true" />{g.refresh}</Button>
        </div>}

        {overview && totals && <>
            <Card className="gap-0 overflow-hidden p-0" aria-label={g.savedLabel}>
                <div className="grid gap-6 p-6 md:grid-cols-[1.3fr_repeat(3,auto)] md:items-end">
                    <div>
                        <p className="m-0 text-xs text-muted-foreground">{g.savedLabel}</p>
                        <p className="m-0 text-4xl font-semibold tracking-tight tabular-nums">{share}%</p>
                        <p className="m-0 mt-1 text-sm text-muted-foreground">{g.savedOf(totals.tokensSaved, totals.tokensIn)}</p>
                    </div>
                    <Stat label={g.readsLabel} value={totals.reads.toLocaleString('en-US')} />
                    <Stat label={g.sessionsLabel} value={overview.sessionCount.toLocaleString('en-US')} />
                    <Stat label={g.escalationsLabel} value={totals.escalations.toLocaleString('en-US')} help={g.escalationsHelp} />
                </div>
                <div className="px-6"><Progress value={share} aria-label={g.savedOf(totals.tokensSaved, totals.tokensIn)} className="h-1 bg-white/10" /></div>
                <p className="m-0 px-6 py-4 text-xs text-muted-foreground">{g.perReadNote}</p>
            </Card>

            <Panel title={g.modesHeading}><ModeBar overview={overview} /></Panel>

            <div className="grid items-start gap-6 lg:grid-cols-[minmax(0,1fr)_minmax(0,1.6fr)]">
                <Panel title={g.sessionsHeading} aside={<span className="text-xs text-muted-foreground">{overview.sessionCount}</span>}>
                    {overview.sessions.length === 0 ? <p className="m-0 text-sm text-muted-foreground">{g.sessionsEmpty}</p>
                        : <ul className="m-0 flex list-none flex-col gap-1 p-0">{overview.sessions.map(item => <li key={item.session}>
                            <button type="button" aria-pressed={selected === item.session} onClick={() => setSelected(item.session)}
                                className={cn(BARE, 'flex w-full flex-col rounded-md px-3 py-2 hover:bg-accent', selected === item.session && 'bg-accent')}>
                                <span className="truncate font-mono text-[12.5px]">{item.session}</span>
                                <span className="text-xs text-muted-foreground">{g.sessionReads(item.reads, savedShare(item))} · {age(item.lastSeen)}</span>
                            </button></li>)}</ul>}
                </Panel>
                <Card className="min-w-0 gap-0 overflow-hidden p-0" aria-label={detail ? g.eventsHeading(detail.session) : g.eventsEmpty}>
                    <div className="flex items-center justify-between px-5 py-3.5">
                        <h3 className="m-0 flex items-center gap-2 text-sm font-medium"><FileCode2 aria-hidden="true" className="size-4" />
                            {detail ? g.eventsHeading(detail.session) : g.eventsEmpty}</h3>
                        {detail && <span className="text-xs text-muted-foreground tabular-nums">{g.savedOf(detail.tokensSaved, detail.tokensIn)}</span>}
                    </div>
                    <Separator />
                    <div className="px-5 py-2">{detail ? <Events detail={detail} /> : <p className="m-0 py-3 text-sm text-muted-foreground">{g.eventsEmpty}</p>}</div>
                </Card>
            </div>
        </>}

        <PreviewPanel project={project} source={source} />

        <Panel title={g.setupHeading}>
            <p className="m-0 text-sm text-muted-foreground">{g.setupIntro}</p>
            <div className="grid gap-4 md:grid-cols-2">
                {g.setupAgents.map(agent => <div key={agent.name} className="flex flex-col gap-2">
                    <p className="m-0 text-sm font-medium">{agent.name}</p>
                    <p className="m-0 text-xs text-muted-foreground">{agent.how}</p>
                    <CopyLine command={agent.command} />
                </div>)}
            </div>
        </Panel>
    </div>;
}
