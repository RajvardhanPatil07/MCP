import { StrictMode, useState } from 'react';
import { createRoot } from 'react-dom/client';
import { TooltipProvider } from '@/components/ui/tooltip';
import { cn } from '@/lib/utils';
import OptionCarbon from './OptionCarbon';
import OptionGraphite from './OptionGraphite';
import OptionMono from './OptionMono';
import './preview.css';

/* Design preview: three directions for MCP Drift on the same sample data. Open /design-preview.html?option=1|2|3. */
const options = [
    { id: 1, name: 'Mono', note: 'Pure black, white accent, top navigation', view: OptionMono },
    { id: 2, name: 'Graphite', note: 'Sidebar, table and inspector, indigo accent', view: OptionGraphite },
    { id: 3, name: 'Carbon', note: 'Hero composer and bento certificate, ember accent', view: OptionCarbon },
];

function Preview() {
    const initial = Number(new URLSearchParams(location.search).get('option')) || 1;
    const [id, setId] = useState(initial);
    const hideSwitcher = new URLSearchParams(location.search).has('shot');
    const View = (options.find(o => o.id === id) ?? options[0]!).view;
    return <TooltipProvider>
        <View />
        {!hideSwitcher && <div className="fixed bottom-5 left-1/2 z-50 flex -translate-x-1/2 gap-1 rounded-full border border-white/10 bg-black/80 p-1 shadow-2xl backdrop-blur-xl">
            {options.map(o => <button key={o.id} title={o.note} onClick={() => { setId(o.id); history.replaceState(null, '', `?option=${o.id}`); }}
                className={cn('rounded-full px-4 py-1.5 text-xs font-medium transition-colors', o.id === id ? 'bg-white text-black' : 'text-neutral-400 hover:text-white')}>
                {o.id}. {o.name}</button>)}
        </div>}
    </TooltipProvider>;
}

createRoot(document.getElementById('root')!).render(<StrictMode><Preview /></StrictMode>);
