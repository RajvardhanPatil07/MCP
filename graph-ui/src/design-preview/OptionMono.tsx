import { useState } from 'react';
import { AlertTriangle, ArrowUpRight, Bell, ChevronRight, Copy, FileCode2, PanelRight, Search, Sparkles } from 'lucide-react';
import { BorderBeam } from '@/components/ui/border-beam';
import { Badge } from '@/components/ui/badge';
import { Button } from '@/components/ui/button';
import { Card } from '@/components/ui/card';
import { Kbd, KbdGroup } from '@/components/ui/kbd';
import { Progress } from '@/components/ui/progress';
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '@/components/ui/select';
import { Separator } from '@/components/ui/separator';
import { SpotlightNavbar } from '@/components/ui/spotlight-navbar';
import StatsCounter from '@/components/ui/stats-counter';
import { Tabs, TabsList, TabsTrigger } from '@/components/ui/tabs';
import { Textarea } from '@/components/ui/textarea';
import { Tooltip, TooltipContent, TooltipTrigger } from '@/components/ui/tooltip';
import { cn } from '@/lib/utils';
import { budgets, pack, projects, tabs, task, workspaces } from './data';
import type { Level } from './data';

const levelTone: Record<Level, string> = {
    body: 'border-white/15 text-foreground',
    signature: 'border-white/10 text-muted-foreground',
    'already sent': 'border-dashed border-white/15 text-muted-foreground',
};

/** Option 1: Mono. Vercel-like: pure black, white accent, spotlight top navigation, one centred column. */
export default function OptionMono() {
    const [active, setActive] = useState(1);
    return <div className="opt-mono min-h-full bg-background text-foreground">
        <header className="sticky top-0 z-20 border-b border-border bg-background/80 backdrop-blur-xl">
            <div className="mx-auto flex h-14 max-w-[1400px] items-center gap-4 px-6">
                <div className="flex items-center gap-2.5">
                    <div className="grid size-7 place-items-center rounded-md bg-white text-black"><span className="text-[13px] font-black tracking-tighter">C</span></div>
                    <span className="whitespace-nowrap text-sm font-semibold tracking-tight">MCP Drift</span>
                    <Badge variant="outline" className="h-5 rounded-full border-white/15 px-1.5 text-[10px] font-medium text-muted-foreground">Beta</Badge>
                </div>
                <span className="text-muted-foreground/50">/</span>
                <Select defaultValue="flask">
                    <SelectTrigger size="sm" className="h-8 w-[170px] border-transparent bg-transparent font-medium shadow-none hover:bg-accent"><SelectValue /></SelectTrigger>
                    <SelectContent>{projects.map(p => <SelectItem key={p} value={p}>{p}</SelectItem>)}</SelectContent>
                </Select>
                <div className="flex flex-1 justify-center">
                    <SpotlightNavbar activeIndex={active} onItemClick={(_, index) => setActive(index)}
                        items={workspaces.filter(w => w.id !== 'agents').map(w => ({ label: w.label, href: `#${w.id}` }))} />
                </div>
                <Button variant="outline" size="sm" className="h-8 w-56 justify-between border-border bg-card px-2.5 font-normal text-muted-foreground">
                    <span className="flex items-center gap-2"><Search className="size-3.5" />Search symbols</span>
                    <KbdGroup><Kbd>⌘</Kbd><Kbd>K</Kbd></KbdGroup>
                </Button>
                <Tooltip><TooltipTrigger asChild>
                    <span className="flex items-center gap-1.5 text-xs text-muted-foreground"><span className="size-1.5 rounded-full bg-white shadow-[0_0_8px_white]" />Ready</span>
                </TooltipTrigger><TooltipContent>Daemon running, index fresh</TooltipContent></Tooltip>
                <Button variant="ghost" size="icon-sm"><Bell /></Button>
                <Button variant="ghost" size="icon-sm"><PanelRight /></Button>
            </div>
        </header>

        <main className="mx-auto max-w-[1180px] px-6 py-10">
            <div className="flex flex-wrap items-end justify-between gap-6">
                <div>
                    <p className="mb-2 flex items-center gap-1.5 text-xs text-muted-foreground">flask <ChevronRight className="size-3" /> Context</p>
                    <h1 className="text-3xl font-semibold tracking-tight">Task context</h1>
                    <p className="mt-2 max-w-xl text-sm text-muted-foreground">Budgeted, trust-rated context for an agent. The pack is sized to your budget and says how far to trust it.</p>
                </div>
                <Tabs defaultValue="pack">
                    <TabsList className="h-9 bg-muted">
                        {tabs.map(t => <TabsTrigger key={t.id} value={t.id} className="px-3 data-[state=active]:bg-background"><t.icon />{t.label}</TabsTrigger>)}
                    </TabsList>
                </Tabs>
            </div>

            <Card className="mt-8 gap-0 overflow-hidden p-0">
                <Textarea defaultValue={task} className="min-h-24 resize-none rounded-none border-0 bg-transparent px-5 pt-4 font-mono text-[13px] shadow-none focus-visible:ring-0" />
                <div className="flex items-center justify-between gap-3 border-t border-border bg-muted/40 px-3 py-2.5">
                    <span className="flex items-center gap-2 pl-2 text-xs text-muted-foreground"><KbdGroup><Kbd>⌘</Kbd><Kbd>↵</Kbd></KbdGroup> to build</span>
                    <div className="flex items-center gap-2">
                        <Select defaultValue="1500">
                            <SelectTrigger size="sm" className="h-8 w-[140px]"><SelectValue /></SelectTrigger>
                            <SelectContent>{budgets.map(b => <SelectItem key={b} value={String(b)}>{b.toLocaleString('en-US')} tokens</SelectItem>)}</SelectContent>
                        </Select>
                        <Button size="sm" className="h-8"><Sparkles />Build context</Button>
                    </div>
                </div>
            </Card>

            <Card className="relative mt-6 gap-0 overflow-hidden p-0">
                <BorderBeam size={260} duration={10} colorFrom="#ffffff" colorTo="#5a5a5a" />
                <div className="grid gap-6 p-6 md:grid-cols-[1fr_auto] md:items-center">
                    <div>
                        <div className="flex items-center gap-2.5">
                            <AlertTriangle className="size-4 text-warn" />
                            <h2 className="text-lg font-semibold tracking-tight">{pack.verdict}</h2>
                            <Badge variant="outline" className="rounded-full border-warn/30 bg-warn/10 text-warn">Read 1 range first</Badge>
                        </div>
                        <p className="mt-1.5 text-sm text-muted-foreground">{pack.help}</p>
                    </div>
                    <div className="flex items-end gap-8">
                        <div><p className="text-xs text-muted-foreground">Completeness</p><p className="text-3xl font-semibold tracking-tight"><StatsCounter value={pack.completeness} suffix="%" /></p></div>
                        <div><p className="text-xs text-muted-foreground">Tokens used</p><p className="text-3xl font-semibold tracking-tight"><StatsCounter value={pack.used} /><span className="text-base text-muted-foreground"> / 1,500</span></p></div>
                    </div>
                </div>
                <div className="px-6"><Progress value={99} className="h-1 bg-white/10 [&>[data-slot=progress-indicator]]:bg-white" /></div>
                <div className="flex flex-wrap items-center justify-between gap-3 px-6 py-4">
                    <span className="text-xs text-muted-foreground">{pack.counts}</span>
                    <div className="flex gap-2">
                        <Button variant="outline" size="sm"><ArrowUpRight />Try 2,000 tokens</Button>
                        <Button size="sm"><Copy />Copy for agent</Button>
                    </div>
                </div>
            </Card>

            <div className="mt-6 grid gap-6 lg:grid-cols-[1.6fr_1fr]">
                <Card className="gap-0 p-0">
                    <div className="flex items-center justify-between px-5 py-3.5"><h3 className="text-sm font-medium">Code in the pack</h3><span className="text-xs text-muted-foreground">4 files, 5 symbols</span></div>
                    <Separator />
                    {pack.files.map((f, i) => <div key={f.file} className={cn('px-5 py-3', i > 0 && 'border-t border-border')}>
                        <p className="flex items-center gap-2 font-mono text-[12.5px] text-muted-foreground"><FileCode2 className="size-3.5" />{f.file}</p>
                        {f.items.map(item => <div key={item.name} className="group mt-1.5 flex items-center gap-3 rounded-md px-2 py-1.5 -mx-2 hover:bg-accent">
                            <span className="font-mono text-[13px] text-foreground group-hover:underline">{item.name}</span>
                            <span className="text-xs text-muted-foreground">{item.kind} · lines {item.lines}</span>
                            <Badge variant="outline" className={cn('ml-auto rounded-full text-[10.5px]', levelTone[item.level as Level])}>{item.level}</Badge>
                        </div>)}
                    </div>)}
                </Card>
                <div className="flex flex-col gap-6">
                    <Card className="gap-3 p-5">
                        <h3 className="text-sm font-medium">Read before trusting</h3>
                        {pack.read.map(r => <div key={r.file} className="rounded-md border border-warn/20 bg-warn/5 px-3 py-2.5">
                            <p className="font-mono text-[12.5px]">{r.file}</p><p className="text-xs text-muted-foreground">lines {r.lines} · {r.why}</p></div>)}
                    </Card>
                    <Card className="gap-3 p-5">
                        <h3 className="text-sm font-medium">Why</h3>
                        {pack.risks.map(r => <div key={r.title}><p className="text-sm">{r.title}</p><p className="text-xs text-muted-foreground">{r.detail}</p></div>)}
                    </Card>
                    <Card className="gap-2 p-5">
                        <h3 className="text-sm font-medium">Strong candidates left out</h3>
                        {pack.expand.map(e => <code key={e} className="truncate font-mono text-xs text-muted-foreground">{e}</code>)}
                    </Card>
                </div>
            </div>
        </main>
    </div>;
}
