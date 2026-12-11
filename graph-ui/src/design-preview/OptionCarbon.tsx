import { useState } from 'react';
import { AlertTriangle, ArrowUpRight, Copy, FileCode2, Gauge, Coins, Files, Search, ScanSearch, Sparkles } from 'lucide-react';
import { Badge } from '@/components/ui/badge';
import { Button } from '@/components/ui/button';
import { Card } from '@/components/ui/card';
import GlowBorderCard from '@/components/ui/glow-border-card';
import { Kbd, KbdGroup } from '@/components/ui/kbd';
import { PerspectiveGrid } from '@/components/ui/perspective-grid';
import { Progress } from '@/components/ui/progress';
import { Select, SelectContent, SelectItem, SelectTrigger, SelectValue } from '@/components/ui/select';
import StatsCounter from '@/components/ui/stats-counter';
import { Tabs, TabsList, TabsTrigger } from '@/components/ui/tabs';
import { Textarea } from '@/components/ui/textarea';
import { cn } from '@/lib/utils';
import { budgets, pack, projects, tabs, task, workspaces } from './data';

const ember = ['#ff6b35', '#ff7a45', '#ff8f5a', '#ffb38a', '#ffd2b8', '#3a3a3a', '#1f1f1f', '#3a3a3a', '#ff8f5a', '#ff6b35'];

function Tile({ icon: Icon, label, children, className }: { icon: typeof Gauge; label: string; children: React.ReactNode; className?: string }) {
    return <Card className={cn('gap-3 p-5', className)}>
        <p className="flex items-center gap-2 text-xs text-muted-foreground"><Icon className="size-3.5" />{label}</p>
        {children}
    </Card>;
}

/** Option 3: Carbon. Raycast-like command centre: underline tabs, a hero composer, the certificate as a bento grid. */
export default function OptionCarbon() {
    const [active, setActive] = useState('context');
    return <div className="opt-carbon min-h-full bg-background text-foreground">
        <header className="border-b border-border">
            <div className="flex h-12 items-center gap-6 px-6">
                <div className="flex items-center gap-2">
                    <div className="grid size-6 place-items-center rounded-md bg-primary text-[12px] font-black text-primary-foreground">C</div>
                    <span className="whitespace-nowrap text-sm font-semibold tracking-tight">MCP Drift</span>
                </div>
                <Select defaultValue="flask">
                    <SelectTrigger size="sm" className="h-7 w-[150px] rounded-full bg-secondary text-xs"><SelectValue /></SelectTrigger>
                    <SelectContent>{projects.map(p => <SelectItem key={p} value={p}>{p}</SelectItem>)}</SelectContent>
                </Select>
                <span className="ml-auto flex items-center gap-1.5 text-xs text-muted-foreground"><span className="size-1.5 animate-pulse rounded-full bg-primary" />Indexed 2m ago</span>
                <Button variant="ghost" size="sm" className="h-7 gap-2 text-xs text-muted-foreground"><Search className="size-3.5" />Search<KbdGroup><Kbd>⌘</Kbd><Kbd>K</Kbd></KbdGroup></Button>
            </div>
            <nav className="flex gap-1 px-4">
                {workspaces.filter(w => w.id !== 'agents').map(w => <button key={w.id} onClick={() => setActive(w.id)}
                    className={cn('relative flex items-center gap-2 px-3 pb-2.5 pt-1 text-[13px] transition-colors',
                        active === w.id ? 'text-foreground after:absolute after:inset-x-2 after:-bottom-px after:h-0.5 after:rounded-full after:bg-primary' : 'text-muted-foreground hover:text-foreground')}>
                    <w.icon className={cn('size-3.5', active === w.id && 'text-primary')} />{w.label}</button>)}
            </nav>
        </header>

        <section className="relative overflow-hidden border-b border-border">
            <div className="absolute inset-0 opacity-40"><PerspectiveGrid gridSize={28} className="bg-transparent dark:bg-transparent [--fade-stop:#050505] dark:[--fade-stop:#050505]" /></div>
            <div className="relative mx-auto max-w-3xl px-6 py-14 text-center">
                <Badge variant="outline" className="rounded-full border-primary/30 bg-primary/10 text-primary">Context pack</Badge>
                <h1 className="mt-4 text-4xl font-semibold tracking-tight">What are you working on?</h1>
                <p className="mt-2 text-sm text-muted-foreground">Describe the change. MCP Drift picks the code that fits your budget and tells you how far to trust it.</p>
                <div className="mt-7 rounded-2xl border border-border bg-card/90 p-2 text-left shadow-[0_20px_80px_-30px_#ff6b3566] backdrop-blur">
                    <Textarea defaultValue={task} className="min-h-16 resize-none border-0 bg-transparent font-mono text-[13px] shadow-none focus-visible:ring-0" />
                    <div className="flex items-center justify-between gap-2 px-1 pt-1">
                        <Tabs defaultValue="pack"><TabsList className="h-8 bg-secondary">
                            {tabs.map(t => <TabsTrigger key={t.id} value={t.id} className="h-7 px-2.5 text-xs data-[state=active]:bg-background"><t.icon />{t.label}</TabsTrigger>)}
                        </TabsList></Tabs>
                        <div className="flex gap-2">
                            <Select defaultValue="1500">
                                <SelectTrigger size="sm" className="h-8 w-[145px] rounded-lg"><SelectValue /></SelectTrigger>
                                <SelectContent>{budgets.map(b => <SelectItem key={b} value={String(b)}>{b.toLocaleString('en-US')} tokens</SelectItem>)}</SelectContent>
                            </Select>
                            <Button size="sm" className="h-8 rounded-lg"><Sparkles />Build context</Button>
                        </div>
                    </div>
                </div>
            </div>
        </section>

        <main className="mx-auto max-w-[1240px] px-6 py-8">
            <div className="grid auto-rows-min gap-4 md:grid-cols-4">
                <GlowBorderCard width="100%" height="100%" aspectRatio="auto" borderRadius="0.875rem" gradientColors={ember} borderWidth="2px" blurAmount="6px" inset="0" animationDuration={6}
                    className="md:col-span-2 md:row-span-2 place-content-stretch border border-border bg-card dark:bg-card [&>div:last-child]:items-stretch [&>div:last-child]:justify-start [&>div:last-child]:p-6">
                    <div className="flex h-full w-full flex-col justify-between gap-6 p-2 text-left">
                        <div>
                            <p className="flex items-center gap-2 text-xs text-muted-foreground"><AlertTriangle className="size-3.5 text-warn" />Verdict</p>
                            <p className="mt-3 text-3xl font-semibold tracking-tight">{pack.verdict}</p>
                            <p className="mt-2 max-w-sm text-sm text-muted-foreground">{pack.help}</p>
                        </div>
                        <div className="flex gap-2">
                            <Button><Copy />Copy for agent</Button>
                            <Button variant="outline"><ArrowUpRight />Try 2,000 tokens</Button>
                        </div>
                    </div>
                </GlowBorderCard>
                <Tile icon={Gauge} label="Completeness"><p className="text-4xl font-semibold tracking-tight"><StatsCounter value={pack.completeness} suffix="%" /></p>
                    <Progress value={pack.completeness} className="h-1 bg-white/[0.06] [&>[data-slot=progress-indicator]]:bg-warn" /></Tile>
                <Tile icon={Coins} label="Tokens"><p className="text-4xl font-semibold tracking-tight"><StatsCounter value={pack.used} /></p>
                    <p className="text-xs text-muted-foreground">of 1,500 budget, 99% used</p></Tile>
                <Tile icon={Files} label="Code in the pack"><p className="text-4xl font-semibold tracking-tight"><StatsCounter value={5} /></p>
                    <p className="text-xs text-muted-foreground">{pack.counts}</p></Tile>
                <Tile icon={ScanSearch} label="Read before trusting"><p className="text-4xl font-semibold tracking-tight text-warn"><StatsCounter value={1} /></p>
                    <p className="font-mono text-xs text-muted-foreground">src/flask/app.py 600-640</p></Tile>
            </div>

            <div className="mt-8 grid gap-4 lg:grid-cols-[2fr_1fr]">
                <div className="grid gap-3 sm:grid-cols-2">
                    {pack.files.map(f => <Card key={f.file} className="gap-2 p-4 transition-colors hover:border-primary/40">
                        <p className="flex items-center gap-2 font-mono text-xs text-muted-foreground"><FileCode2 className="size-3.5 text-primary" />{f.file}</p>
                        {f.items.map(item => <div key={item.name} className="flex items-center justify-between gap-2">
                            <span className="truncate font-mono text-[13px]">{item.name}</span>
                            <span className="shrink-0 text-[11px] text-muted-foreground">{item.lines} · {item.level}</span>
                        </div>)}
                    </Card>)}
                </div>
                <Card className="gap-3 p-5">
                    <h3 className="text-sm font-medium">Why</h3>
                    {pack.risks.map(r => <div key={r.title} className="rounded-lg bg-secondary px-3 py-2.5"><p className="text-sm">{r.title}</p><p className="text-xs text-muted-foreground">{r.detail}</p></div>)}
                    <h3 className="mt-2 text-sm font-medium">Strong candidates left out</h3>
                    {pack.expand.map(e => <code key={e} className="truncate font-mono text-xs text-muted-foreground">{e}</code>)}
                </Card>
            </div>
        </main>
    </div>;
}
