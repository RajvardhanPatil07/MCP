import { useEffect, useRef } from 'react';
import type { JSX } from 'react';
import { Bot, Boxes, ChevronRight, Compass, FileText, Layers, Orbit, Radar, ShieldCheck, Sparkles } from 'lucide-react';
import type { LucideIcon } from 'lucide-react';
import { Button } from '@/components/ui/button';
import { MatrixRain } from '@/components/ui/matrix-rain';
import { cn } from '@/lib/utils';
import type { Workspace } from './workspace-strings';
import { availableWorkspaces, workspaceStrings as s } from './workspace-strings';

const ICONS: Record<Workspace, LucideIcon> = {
    explore: Compass, context: Layers, galaxy: Orbit, architecture: Boxes,
    adr: FileText, agents: Bot, coverage: Radar, system: ShieldCheck,
};

interface Props {
    workspace: Workspace;
    experimentalAgents?: boolean;
    onWorkspace: (workspace: Workspace) => void;
    onContinue: () => void; onLocalAi: () => void;
}
export default function WelcomePanel(props: Props): JSX.Element {
    const panelRef = useRef<HTMLElement>(null);
    useEffect(() => {
        const previous = document.activeElement as HTMLElement | null;
        panelRef.current?.querySelector<HTMLButtonElement>('.cbm-primary')?.focus();
        return () => previous?.focus();
    }, []);
    return <div className="cbm-welcome-backdrop">
        <div className="pointer-events-none absolute inset-0 opacity-[.14] [mask-image:radial-gradient(ellipse_at_center,transparent_25%,black_75%)]">
            <MatrixRain color="#ffffff" fade={0.08} />
        </div>
        <section ref={panelRef} className="cbm-welcome" role="dialog" aria-modal="true" aria-labelledby="cbm-welcome-title"
            onKeyDown={(event) => {
                if (event.key === 'Escape') { event.stopPropagation(); props.onContinue(); }
                if (event.key !== 'Tab') return;
                const controls = Array.from(event.currentTarget.querySelectorAll<HTMLElement>('button, select'));
                const first = controls[0], last = controls[controls.length - 1];
                if (event.shiftKey && document.activeElement === first) { event.preventDefault(); last?.focus(); }
                if (!event.shiftKey && document.activeElement === last) { event.preventDefault(); first?.focus(); }
            }}>
            <p className="cbm-welcome-eyebrow"><span className="cbm-welcome-pulse" aria-hidden="true" />{s.welcomeEyebrow}</p>
            <h2 id="cbm-welcome-title">{s.welcomeTitle}</h2><p className="cbm-welcome-lede">{s.welcomeDescription}</p>
            <div className="cbm-welcome-choices" role="group" aria-label={s.navigation}>
                {availableWorkspaces(props.experimentalAgents).map((item) => {
                    const Icon = ICONS[item.id];
                    const selected = props.workspace === item.id;
                    return <button type="button" key={item.id} aria-pressed={selected} onClick={() => props.onWorkspace(item.id)}>
                        <span className={cn('cbm-welcome-icon', selected && 'is-selected')} aria-hidden="true"><Icon size={16} strokeWidth={1.75} /></span>
                        <span className="cbm-welcome-choice-text"><strong>{item.label}</strong><span>{s.descriptions[item.id]}</span></span>
                    </button>;
                })}
            </div>
            <p className="cbm-welcome-note">{s.changeLater}</p>
            <footer>
                <Button type="button" variant="outline" onClick={props.onLocalAi}><Sparkles aria-hidden="true" />{s.localAi}</Button>
                <Button type="button" className="cbm-primary" autoFocus onClick={props.onContinue}>{s.start}<ChevronRight aria-hidden="true" /></Button>
            </footer>
            <p className="cbm-welcome-note">{s.aiOptional}</p>
        </section>
    </div>;
}
