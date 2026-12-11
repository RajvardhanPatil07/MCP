import { useState } from 'react';
import { AlertTriangle, ArrowUpRight, ChevronsUpDown, Copy, FileCode2, Search, Settings, Sparkles } from 'lucide-react';
import { Badge } from '@/components/ui/badge';
import { Button } from '@/components/ui/button';
import { Card } from '@/components/ui/card';
import { DotPattern } from '@/components/ui/dot-pattern';
import { Kbd } from '@/components/ui/kbd';
import { Progress } from '@/components/ui/progress';
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '@/components/ui/select';
import { Tabs, TabsList, TabsTrigger } from '@/components/ui/tabs';
import { Textarea } from '@/components/ui/textarea';
import { cn } from '@/lib/utils';
import { budgets, pack, tabs, task, workspaces } from './data';

/** Completeness ring used in the side panel. */
function Ring({ value }: { value: number }) {
    const r = 34, c = 2 * Math.PI * r;
    return <div className="relative grid size-28 shrink-0 place-items-center">
        <svg viewBox="0 0 80 80" className="absolute inset-0 -rotate-90">
            <circle cx="40" cy="40" r={r} fill="none" stroke="currentColor" strokeWidth="6" className="text-white/[0.06]" />
            <circle cx="40" cy="40" r={r} fill="none" stroke="var(--warn)" strokeWidth="6" strokeLinecap="round" strokeDasharray={c} strokeDashoffset={c * (1 - value / 100)} />
        </svg>
        <div className="text-center"><p className="text-lg font-semibold leading-none">{value}%</p><p className="mt-1 text-[10px] text-muted-foreground">complete</p></div>
    </div>;
}

/** Option 2: Graphite. Linear-like: left sidebar, breadcrumb bar, a table of code with an inspector on the right. */
export default function OptionGraphite() {
    const [active, setActive] = useState('context');
    const rows = pack.files.flatMap(f => f.items.map(item => ({ ...item, file: f.file })));
    return <div className="opt-graphite flex h-full min-h-[900px] bg-background text-foreground">
        <aside className="flex w-60 shrink-0 flex-col border-r border-border bg-card/60">
            <div className="flex h-14 items-center gap-2.5 px-4">
                <div className="grid size-7 place-items-center rounded-lg bg-gradient-to-br from-primary to-[#5b5cf0] text-[13px] font-bold text-primary-foreground">C</div>
                <span className="whitespace-nowrap text-sm font-semibold tracking-tight">MCP Drift</span>
            </div>
            <div className="px-3">
                <button className="flex w-full items-center justify-between rounded-lg border border-border bg-background px-2.5 py-2 text-left hover:bg-accent">
                    <span><span className="block text-[10px] uppercase tracking-wider text-muted-foreground">Project</span><span className="text-sm font-medium">flask</span></span>
                    <ChevronsUpDown className="size-4 text-muted-foreground" />
                </button>
                <button className="mt-2 flex w-full items-center gap-2 rounded-lg px-2.5 py-1.5 text-sm text-muted-foreground hover:bg-accent hover:text-foreground">
                    <Search className="size-4" />Search<Kbd className="ml-auto">⌘K</Kbd>
                </button>
            </div>
            <nav className="mt-4 flex flex-col gap-0.5 px-3">
                <p className="px-2.5 pb-1.5 text-[10px] font-medium uppercase tracking-wider text-muted-foreground/70">Workspaces</p>
                {workspaces.map(w => <button key={w.id} onClick={() => setActive(w.id)}
                    className={cn('flex items-center gap-2.5 rounded-lg px-2.5 py-1.5 text-sm transition-colors',
                        active === w.id ? 'bg-accent text-foreground shadow-[inset_0_0_0_1px_var(--border)]' : 'text-muted-foreground hover:bg-white/[0.03] hover:text-foreground')}>
                    <w.icon className={cn('size-4', active === w.id && 'text-primary')} />{w.label}
                    {w.id === 'agents' && <Badge variant="outline" className="ml-auto h-4 rounded px-1 text-[9px] text-muted-foreground">exp</Badge>}
                </button>)}
            </nav>
            <div className="mt-auto p-3">
                <div className="rounded-lg border border-border bg-background p-3">
                    <p className="flex items-center gap-2 text-xs font-medium"><span className="size-1.5 rounded-full bg-primary shadow-[0_0_8px_var(--primary)]" />Daemon ready</p>
                    <p className="mt-1 text-[11px] text-muted-foreground">1,594 nodes · 4,915 edges · indexed 2m ago</p>
                </div>
                <button className="mt-2 flex w-full items-center gap-2 rounded-lg px-2.5 py-1.5 text-sm text-muted-foreground hover:bg-accent"><Settings className="size-4" />Settings</button>
            </div>
        </aside>

        <div className="flex min-w-0 flex-1 flex-col">
            <header className="flex h-14 items-center justify-between border-b border-border px-6">
                <p className="text-sm text-muted-foreground">flask <span className="mx-1.5 text-muted-foreground/40">/</span> <span className="text-foreground">Context</span></p>
                <Tabs defaultValue="pack"><TabsList className="h-8 bg-muted">
                    {tabs.map(t => <TabsTrigger key={t.id} value={t.id} className="h-7 px-2.5 text-xs data-[state=active]:bg-card"><t.icon />{t.label}</TabsTrigger>)}
                </TabsList></Tabs>
            </header>

            <div className="relative border-b border-border px-6 py-6">
                <DotPattern width={18} height={18} className="text-white/[0.07] [mask-image:linear-gradient(to_bottom,white,transparent)]" />
                <div className="relative flex gap-3">
                    <Textarea defaultValue={task} className="min-h-12 flex-1 resize-none bg-card font-mono text-[13px]" />
                    <Select defaultValue="1500">
                        <SelectTrigger className="h-auto w-[150px] bg-card"><SelectValue /></SelectTrigger>
                        <SelectContent>{budgets.map(b => <SelectItem key={b} value={String(b)}>{b.toLocaleString('en-US')} tokens</SelectItem>)}</SelectContent>
                    </Select>
                    <Button className="h-auto px-5 shadow-[0_0_24px_-6px_var(--primary)]"><Sparkles />Build</Button>
                </div>
            </div>

            <div className="flex min-h-0 flex-1">
                <section className="min-w-0 flex-1 p-6">
                    <div className="mb-3 flex items-center justify-between"><h3 className="text-sm font-medium">Code in the pack</h3>
                        <span className="text-xs text-muted-foreground">{pack.counts}</span></div>
                    <div className="overflow-hidden rounded-xl border border-border">
                        <table className="w-full text-sm">
                            <thead className="bg-muted/60 text-left text-[11px] uppercase tracking-wider text-muted-foreground">
                                <tr><th className="px-4 py-2.5 font-medium">Symbol</th><th className="px-4 py-2.5 font-medium">File</th><th className="px-4 py-2.5 font-medium">Lines</th><th className="px-4 py-2.5 text-right font-medium">Level</th></tr>
                            </thead>
                            <tbody>{rows.map(r => <tr key={r.name} className="border-t border-border hover:bg-accent/60">
                                <td className="px-4 py-2.5"><span className="font-mono text-[13px] text-primary">{r.name}</span><span className="ml-2 text-xs text-muted-foreground">{r.kind}</span></td>
                                <td className="px-4 py-2.5"><span className="flex items-center gap-1.5 font-mono text-xs text-muted-foreground"><FileCode2 className="size-3.5" />{r.file}</span></td>
                                <td className="whitespace-nowrap px-4 py-2.5 font-mono text-xs text-muted-foreground">{r.lines}</td>
                                <td className="px-4 py-2.5 text-right"><Badge variant="outline" className={cn('rounded-md text-[10.5px]', r.level === 'body' ? 'border-primary/30 bg-primary/10 text-primary' : 'text-muted-foreground')}>{r.level}</Badge></td>
                            </tr>)}</tbody>
                        </table>
                    </div>
                    <div className="mt-6 grid gap-4 md:grid-cols-2">
                        <Card className="gap-2 p-4"><h3 className="text-sm font-medium">Why</h3>
                            {pack.risks.map(r => <div key={r.title} className="border-l-2 border-warn/50 pl-3"><p className="text-sm">{r.title}</p><p className="text-xs text-muted-foreground">{r.detail}</p></div>)}</Card>
                        <Card className="gap-2 p-4"><h3 className="text-sm font-medium">Strong candidates left out</h3>
                            {pack.expand.map(e => <code key={e} className="truncate font-mono text-xs text-muted-foreground">{e}</code>)}</Card>
                    </div>
                </section>

                <aside className="w-[320px] shrink-0 border-l border-border bg-card/40 p-5">
                    <p className="text-[11px] font-medium uppercase tracking-wider text-muted-foreground">Certificate</p>
                    <div className="mt-4 flex items-center gap-4">
                        <Ring value={pack.completeness} />
                        <div><p className="flex items-center gap-1.5 font-semibold text-warn"><AlertTriangle className="size-4" />{pack.verdict}</p>
                            <p className="mt-1 text-xs leading-relaxed text-muted-foreground">{pack.help}</p></div>
                    </div>
                    <div className="mt-6"><div className="mb-1.5 flex justify-between text-xs"><span className="text-muted-foreground">Token budget</span><span className="font-mono">1,490 / 1,500</span></div>
                        <Progress value={99} className="h-1.5 bg-white/[0.06]" /></div>
                    <div className="mt-6 flex flex-col gap-2">
                        <Button className="w-full"><Copy />Copy for agent</Button>
                        <Button variant="outline" className="w-full"><ArrowUpRight />Try 2,000 tokens</Button>
                    </div>
                    <div className="mt-6">
                        <p className="mb-2 text-[11px] font-medium uppercase tracking-wider text-muted-foreground">Read before trusting</p>
                        {pack.read.map(r => <button key={r.file} className="w-full rounded-lg border border-warn/25 bg-warn/[0.06] p-3 text-left hover:bg-warn/10">
                            <p className="font-mono text-xs">{r.file}</p><p className="mt-0.5 text-xs text-muted-foreground">lines {r.lines} · {r.why}</p></button>)}
                    </div>
                </aside>
            </div>
        </div>
    </div>;
}
