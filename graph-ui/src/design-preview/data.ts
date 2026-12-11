import { BookOpenText, Bot, Boxes, Compass, FileText, Layers, ListChecks, Orbit, Radar, ShieldCheck } from 'lucide-react';

export const workspaces = [
    { id: 'explore', label: 'Explore', icon: Compass },
    { id: 'context', label: 'Context', icon: Layers },
    { id: 'galaxy', label: 'Galaxy', icon: Orbit },
    { id: 'architecture', label: 'Architecture', icon: Boxes },
    { id: 'adr', label: 'ADR', icon: FileText },
    { id: 'agents', label: 'Agents', icon: Bot },
    { id: 'coverage', label: 'Coverage', icon: Radar },
    { id: 'system', label: 'System', icon: ShieldCheck },
] as const;

export const tabs = [
    { id: 'pack', label: 'Task context', icon: Layers },
    { id: 'brief', label: 'Project brief', icon: BookOpenText },
    { id: 'state', label: 'Task state', icon: ListChecks },
] as const;

export const projects = ['flask', 'chempath', 'codebase-memory-mcp'];
export const budgets = [800, 1500, 2000, 4000, 8000];

export const task = 'Fix IPv6 server name parsing in app.run';

export const pack = {
    verdict: 'Partly complete',
    help: 'Some evidence may be missing. Read the ranges below before editing.',
    completeness: 62,
    used: 1490,
    budget: 1500,
    counts: '3 full bodies, 1 signature, 1 already sent',
    files: [
        { file: 'src/flask/app.py', items: [
            { name: 'run', kind: 'Method', lines: '540-662', level: 'body' },
            { name: 'url_for', kind: 'Method', lines: '1145-1265', level: 'signature' },
        ] },
        { file: 'src/flask/cli.py', items: [{ name: 'show_server_banner', kind: 'Function', lines: '766-777', level: 'body' }] },
        { file: 'src/flask/sansio/app.py', items: [{ name: 'name', kind: 'Method', lines: '424-438', level: 'body' }] },
        { file: 'tests/test_appctx.py', items: [{ name: 'test_url_generation_requires_server_name', kind: 'Function', lines: '21-24', level: 'already sent' }] },
    ],
    read: [{ file: 'src/flask/app.py', lines: '600-640', why: 'Unresolved call' }],
    risks: [
        { title: 'Budget left code out', detail: '13 strong candidates omitted' },
        { title: 'Unresolved call', detail: 'Flask.run calls run_simple' },
    ],
    expand: ['tests.test_basic.test_server_name_subdomain', 'src.flask.app.Flask.run', 'src.flask.cli.run_command'],
};

export type Level = 'body' | 'signature' | 'already sent';
