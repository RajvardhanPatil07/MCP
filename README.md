# MCP: token-efficient code context for coding agents

[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)
[![CodeQL](https://github.com/RajvardhanPatil07/MCP/actions/workflows/codeql.yml/badge.svg?branch=main)](https://github.com/RajvardhanPatil07/MCP/actions/workflows/codeql.yml)
[![MCP tools](https://img.shields.io/badge/MCP_tools-22-blue)](#mcp-tools)
[![Languages](https://img.shields.io/badge/languages-165-orange)](#language-support)
[![Agents](https://img.shields.io/badge/agent_surfaces-46-purple)](#supported-agents)

This repository is a fork of [codebase-memory-mcp](https://github.com/DeusData/codebase-memory-mcp) v0.12.1 by DeusData (MIT). The upstream project is an MCP server written in C. It indexes a repository into a local knowledge graph of functions, classes, calls, routes, documents and infrastructure, and answers structural questions about it.

This fork adds features that reduce how much code a coding agent pulls into its context over a long session:

- **`context_pack`**: one call returns the code a task needs, sized to a token budget, with a verdict on whether the pack is likely complete.
- **`project_brief` and `task_state`**: a stable project overview and a persistent task memory, so a new or compacted session can restart cheaply.
- **Context gate**: a hook that shrinks file reads as they enter the agent's context, without rewriting earlier messages, so the prompt cache stays valid.
- **`cost-audit`**: a command that reads Claude Code transcripts and shows where the token bill goes.
- **Lean and focus tool profiles**: smaller tool lists for long sessions.
- **MCP Drift**: the browser UI (upstream "CBM Lens"), renamed and restyled, with a new Context workspace for the features above.

Everything runs locally. Indexing and queries need no hosted service and no API key.

## Contents

- [Build](#build)
- [Connect an agent](#connect-an-agent)
- [What this fork adds](#what-this-fork-adds)
- [Measured results](#measured-results)
- [MCP tools](#mcp-tools)
- [CLI](#cli)
- [MCP Drift](#mcp-drift)
- [Supported agents](#supported-agents)
- [Language support](#language-support)
- [Tests](#tests)
- [Security](#security)
- [Credits and license](#credits-and-license)

## Build

This fork publishes no release binaries. The upstream install scripts, package managers and `codebase-memory-mcp update` install the **upstream** binary, which does not contain the features below. Build from source instead.

Requirements:

| Requirement | Notes |
|---|---|
| C and C++ compiler (gcc or clang) | macOS: `xcode-select --install`. Debian/Ubuntu: `apt install build-essential` |
| zlib | Included on macOS. Debian/Ubuntu: `apt install zlib1g-dev` |
| Node.js 22+ and npm | Only for the build with the UI |

```bash
git clone https://github.com/RajvardhanPatil07/MCP.git
cd MCP
scripts/build.sh --with-ui    # server with MCP Drift embedded
scripts/build.sh              # server only
```

The binary is `build/c/codebase-memory-mcp` (`.exe` on Windows). It needs no Node.js at runtime.

The Lean grammar's generated `parser.c` is stored with leading and trailing whitespace removed per line, to stay under GitHub's 100 MB file limit. It compiles to the same object file as the original.

## Connect an agent

The `install` command writes the MCP configuration, a skill and, where the client supports them, agent profiles and hooks for every agent it detects:

```bash
build/c/codebase-memory-mcp install
```

To configure a client by hand, add the server to its MCP configuration. For Claude Code, that is `~/.claude.json` or a project `.mcp.json`:

```json
{
  "mcpServers": {
    "codebase-memory-mcp": {
      "command": "/absolute/path/to/build/c/codebase-memory-mcp",
      "args": ["--tool-profile=lean"]
    }
  }
}
```

Leave out `args` to expose all 22 tools. Then ask the agent to index the repository, or run:

```bash
build/c/codebase-memory-mcp cli index_repository --repo-path /path/to/repo
```

## What this fork adds

### context_pack

`context_pack(task, token_budget)` takes a task in plain words and returns the code most likely to matter for it, ranked and cut to the token budget.

- Ranking combines symbol names, docstrings, the source text and the call graph, with IDF weighting and file-level relevance.
- Each pack carries a certificate: a verdict (`likely_complete`, `partial` or `unreliable`), the reasons, and the line ranges to read before trusting the pack.
- Identical requests return identical bytes, so repeated packs share a cached prompt prefix.
- Code already sent in the same session comes back as a short `[seen]` reference.

### project_brief and task_state

- `project_brief` returns build and test commands, languages, a module map, entry points, hotspots and index gaps. The output stays byte-identical until the index changes, so it caches well at the start of a session.
- `task_state` stores the goal, decisions, open and done items and notes, and reports the files changed in the working tree with their indexed symbols. After a compaction, one call restores the task.

### Context gate

Agents re-send every earlier tool result on each model call. The gate changes a file read at the moment it enters the context and never edits earlier messages. A per-session ledger records what the agent already holds. For each read it picks one mode:

| Mode | When | What the agent receives |
|---|---|---|
| `unchanged` | The agent already holds this exact content | One line that points to the earlier read |
| `diff` | The file changed since the agent last read all of it | Only the changed lines, with current line numbers |
| `focus` | First whole read of a large file (800 tokens or more) that the agent has not edited | Imports, top-level code, full bodies of definitions that match the task words, and one line with a line range for every other definition |
| `full` | Small or edited files, documents, or no useful saving | The whole file |
| `pass` | Line-range reads and files over 2 MB | The original output |

If the agent asks again for a file it received as `focus` or `unchanged`, it gets the whole file, so a wrong decision costs one extra tool call. Task words come from the user's prompts and the agent's searches. A decision takes about 10 ms and needs no index.

| Agent | How the gate hooks in |
|---|---|
| Claude Code | `PostToolUse` on Read, `PreToolUse` rewrite of `cat` and `sed -n` reads, prompt, compaction and session hooks |
| Codex CLI | `PreToolUse` rewrite of shell reads; `apply_patch` edits are recorded |
| OpenCode 1.x | Plugin that replaces `read` output and rewrites shell reads |
| Other MCP clients | The `gate_read` MCP tool |

```bash
build/c/codebase-memory-mcp gate install                  # every supported agent found under $HOME
build/c/codebase-memory-mcp gate install --client=claude  # or codex, opencode
build/c/codebase-memory-mcp gate stats                    # JSON totals
```

Hooks are written to the project's own configuration files. Every adapter fails open: on an error the agent receives the original output. Set `CBM_GATE=off` to turn the gate off.

### cost-audit

```bash
build/c/codebase-memory-mcp cost-audit --usd-per-mtok=4         # reads ~/.claude/projects
build/c/codebase-memory-mcp cost-audit --json path/to/sessions
```

The command reads only the usage counters in Claude Code JSONL transcripts. It reports where the tokens went, how much context was re-sent after prompt-cache misses, and what the same work would have cost with cache hits.

### Tool profiles

| Profile | Tools | Use |
|---|---|---|
| default | All 22 | General use |
| `--tool-profile=lean` | `context_pack`, `project_brief`, `task_state`, `trace_path`, `get_code_snippet`, `index_repository`, `list_projects` | Long sessions. About 1,666 tokens of tool list per turn, against about 5,250 for the full set |
| `--tool-profile=focus` | `context_pack`, `trace_path`, `get_code_snippet`, `index_repository`, `list_projects` | Single short tasks, without the session-memory tools |
| `--tool-profile=scout`, `analysis` | Read-only subsets | Inherited from upstream for subagents |

## Measured results

These numbers come from the research harness kept outside this repository. They were measured on 188 real commits from 12 open-source repositories in Python, Go, JavaScript and Java. The tools compared were codegraph 1.6.7, code-review-graph 2.4.0 (FTS mode) and graphify 0.9.129 (code extraction without an LLM).

**First call in a small budget.** With every tool's output cut at 1,000 tokens, `context_pack` showed 31% of the functions that the commit changed in full, against 22% for codegraph `context`, 19% for code-review-graph and 16% for grep windows (p ≤ 0.004 for every difference). The claims were written down before testing on 6 held-out repositories, and all four held.

**Long sessions.** Each tool worked through 210 tasks in order, one session per repository, with a 4,000-token budget. `context_pack` had all the code to change in context for 51.6% of tasks against 53.2% for codegraph `explore` (no significant difference). It added 3,001 tokens per task against 3,740, which is 20% fewer. The modeled cache-priced cost per solved task was 0.86 times codegraph's.

**Verdict.** On the held-out repositories, packs marked `likely_complete` contained everything needed 85% of the time, against 31% for `unreliable` (p = 0.0002).

**Context gate replay.** Replaying 10 real Claude Code sessions through the gate cut re-sent tool-result tokens by 13.4% overall and by 19.9% on the 4 held-out sessions. This includes a penalty for every edit the gate could have hidden.

**Limits.** These results do not show a lower real bill:

- In a pre-registered study with Codex CLI, the study stopped after 84 of 264 runs because the account reached its usage limit. Runs with `context_pack` did not cost less than Codex alone or Codex with codegraph.
- In a second Codex study, gated runs cost 35% more than Codex alone. Codex reads files by line range, which the gate passes through, so only 1.2% of read tokens were kept out.
- Agents that read whole files, such as Claude Code, were not tested live.

## MCP tools

| Tool | Purpose |
|---|---|
| `context_pack` | Code for a plain-words task, sized to a token budget, with a completeness verdict. *Added in this fork.* |
| `project_brief` | Stable project overview for the start of a session. *Added in this fork.* |
| `task_state` | Persistent task memory plus changed files and their symbols. *Added in this fork.* |
| `gate_read` | Read a file through the context gate, for clients without read hooks. *Added in this fork.* |
| `gate_stats` | Context gate totals per session. *Added in this fork.* |
| `index_repository` | Index a repository. Pass `async: true` for large repositories and poll with `status: true`. |
| `index_status` | Indexing status of a project. |
| `list_projects` | Indexed projects. `detail: "stats"` adds node and edge counts. |
| `delete_project` | Remove a project and its graph data. |
| `check_index_coverage` | Check whether paths or a scope are indexed and fresh. |
| `search_graph` | Structural, BM25 and semantic search over symbols. |
| `search_code` | Text search within indexed files. |
| `trace_path` | Callers, callees, data flow, cross-service, deployment and runtime paths. |
| `detect_changes` | Map a git diff to affected symbols and tests, with risk classification. |
| `query_graph` | Read-only openCypher queries. |
| `get_graph_schema` | Node and edge counts and property definitions. |
| `get_code_snippet` | Source of a symbol by qualified name. |
| `get_file_outline` | Declarations of one file in source order. |
| `get_architecture` | Languages, packages, routes, hotspots, clusters and decision records. |
| `compare_graphs` | Differences between two indexed snapshots. |
| `manage_adr` | Read and edit architecture decision records. |
| `ingest_traces` | Store observed runtime call paths. |

## CLI

Every MCP tool also runs as a one-shot command. `cli <tool> --help` lists the flags generated from the tool's input schema.

```bash
build/c/codebase-memory-mcp cli list_projects
build/c/codebase-memory-mcp cli context_pack --project my-project --task "fix the retry limit in the HTTP client"
build/c/codebase-memory-mcp cli trace_path --project my-project --function-name Search --direction both
build/c/codebase-memory-mcp cli query_graph --project my-project --query 'MATCH (f:Function) RETURN f.name LIMIT 5'
```

Use the `name` returned by `list_projects` as the project value. Read tools print a compact tree; add `--format json` for JSON.

## MCP Drift

MCP Drift is the browser UI. It is served on loopback by the daemon:

```bash
build/c/codebase-memory-mcp daemon start --open --port=9749
```

It inherits the upstream views: a source reader with Monaco, architecture maps, the 3D Galaxy graph, coverage diagnostics, decision records and an optional local browser model for code chat. The model is downloaded only after you turn it on, and inference stays on your machine.

This fork adds:

- a new visual theme built with Tailwind CSS v4 and shadcn/ui components;
- a **Context** workspace with four tabs: Task context (build a pack, see its verdict, budget use, code and ranges to check, copy it for an agent), Project brief, Task state (read-only), and Read gate (gate savings, per-session reads, a dry-run preview of any file, setup commands);
- a design preview page (`graph-ui/design-preview.html`) with the Carbon, Graphite and Mono theme options.

To work on the UI:

```bash
cd graph-ui
npm ci
npm run test:unit
npm run dev        # port 5173, proxies /api and /rpc to a backend on port 9749
```

## Supported agents

`install` configures **46 supported automatic/conditional client surfaces**. "Detected" clients are configured when the installer finds them. "Conditional" clients are configured only when their platform or an existing configuration path shows they are in use. The installer never turns on experimental flags, plugins or permission bypasses.

| Agent | Activation |
|---|---|
| Claude Code | Detected |
| Codex CLI | Detected |
| Gemini CLI | Detected |
| Zed | Detected |
| OpenCode | Detected |
| Antigravity | Detected |
| Aider | Detected |
| KiloCode | Detected |
| VS Code | Detected |
| Cursor | Detected |
| Windsurf | Detected |
| Augment / Auggie | Detected |
| OpenClaw | Detected |
| Kiro | Detected |
| Junie | Detected |
| Hermes | Detected |
| OpenHands | Detected |
| Cline | Detected |
| Warp | Detected, skill only |
| Qwen Code | Detected |
| GitHub Copilot CLI | Detected |
| Factory Droid | Detected |
| Crush | Detected |
| Goose | Detected |
| Mistral Vibe | Detected |
| Grok Build | Detected |
| Qoder CLI | Detected |
| Kimi Code CLI | Detected |
| GitLab Duo CLI | Detected |
| Rovo Dev CLI | Detected |
| Amp | Detected |
| Devin CLI / Local | Detected |
| Tabnine | Detected |
| Continue / cn | Conditional |
| Visual Studio | Conditional, Windows |
| TRAE | Conditional |
| Roo Code | Conditional |
| Amazon Q Developer IDE | Detected |
| CodeBuddy Code CLI | Detected |
| IBM Bob Shell | Detected by `bob` |
| Pochi | Detected |
| Pi | Detected |
| IBM Bob IDE | Conditional |
| Oh My Pi (omp) | Detected |
| agentty | Detected |
| Sourcegraph Cody | Explicit opt-in |

For each client's configuration paths, skills, agent profiles and hooks, see the [upstream integration table](https://github.com/DeusData/codebase-memory-mcp#multi-agent-support).

## Language support

The index parses 165 languages and file formats with vendored tree-sitter grammars, listed in [the parser manifest](internal/cbm/vendored/grammars/MANIFEST.md). Hybrid LSP type resolution adds more precise call edges for supported languages. Besides source code, the index covers Markdown and PDF text, Docker, Kubernetes, Helm, Kustomize, Terraform, Ansible, Make and CI configuration.

## Tests

```bash
scripts/test.sh                       # full native suite with sanitizers
scripts/test.sh --suites context_pack # one suite
build/c/test-runner --list-suites     # list suites
cd graph-ui && npm run test:unit      # frontend unit tests
```

The fork adds the native suites `context_pack`, `project_memory` and `context_gate`, and frontend tests under `graph-ui/src/context/`. `scripts/test.sh` needs `zip`, `python3` and `curl`.

## Security

Indexing, queries and the context gate run on your machine. The server does not upload source code, paths, indexes or telemetry. Its one network request is an update check against the upstream releases API after MCP `initialize`; it sends no project data and is ignored when offline.

Upstream releases are scanned on VirusTotal under a policy with a single Microsoft `!ml` tolerance, described in [SECURITY.md](SECURITY.md#our-release-policy), and ship with SLSA provenance, Sigstore signatures and checksums. This fork publishes no releases, so those guarantees apply only to upstream binaries. To report a problem in code added by this fork, see [SECURITY.md](SECURITY.md).

## Credits and license

- [codebase-memory-mcp](https://github.com/DeusData/codebase-memory-mcp) by DeusData and its contributors is the base of this repository.
- The UI builds on [CodeAtlasWeb](graph-ui/README.md) by [Bernhard Jackiewicz](https://github.com/BernhardJackiewicz).
- Vendored components and their licenses are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

Released under the [MIT License](LICENSE), the same as upstream.
