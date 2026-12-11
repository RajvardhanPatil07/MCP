# Contributing

This repository is a fork of [codebase-memory-mcp](https://github.com/DeusData/codebase-memory-mcp). Fixes to code inherited from upstream are usually better sent upstream. Changes to the features added here (`context_pack`, `project_brief`, `task_state`, the context gate, `cost-audit`, the lean and focus profiles, and MCP Drift) belong in this repository.

## Build

Requirements: a C and C++ compiler (gcc or clang), make, zlib and Git. Node.js 22+ is needed only for the UI.

```bash
git clone https://github.com/RajvardhanPatil07/MCP.git
cd MCP
scripts/install-git-hooks.sh   # rejects unsigned commits locally
scripts/build.sh               # server only
scripts/build.sh --with-ui     # server with MCP Drift embedded
```

The binary is `build/c/codebase-memory-mcp`.

- macOS: `xcode-select --install` provides clang.
- Debian/Ubuntu: `sudo apt install build-essential zlib1g-dev`.
- Fedora: `sudo dnf install gcc gcc-c++ zlib-devel`.

## Test

```bash
scripts/test.sh                        # full native suite, ASan + UBSan
scripts/test.sh --suites context_gate  # one suite, incremental
build/c/test-runner --list-suites      # list suites
```

`scripts/test.sh` also needs `zip`, `python3` and `curl`.

Frontend:

```bash
cd graph-ui
npm ci
npm run test:unit
npx tsc --noEmit -p .
```

Where the fork's tests live:

| Area | Tests |
|---|---|
| `context_pack` | `tests/test_context_pack.c` |
| `project_brief`, `task_state` | `tests/test_project_memory.c` |
| Context gate | `tests/test_context_gate.c` |
| Tool profiles and tool contracts | `tests/test_mcp.c` |
| Context workspace in MCP Drift | `graph-ui/src/context/*.test.ts(x)` |

## Lint and security checks

```bash
scripts/lint.sh                    # cppcheck, clang-format, clang-tidy
scripts/lint.sh --ci               # what CI runs (skips clang-tidy)
make -f Makefile.cbm security      # static allow-list, vendored integrity, network egress and more
```

A new `system()`, `popen()`, `fork()` or network call must be justified and added to `scripts/security-allowlist.txt`.

Vendored files are pinned in `scripts/vendored-checksums.txt`, and `scripts/security-vendored.sh` checks them. If you change a vendored file on purpose, update its checksum in the same commit and say why in the commit message.

## Project layout

```
src/
  mcp/              MCP server and tools, including context_pack.c, project_memory.c, context_gate.c
  cli/              install, update, cost-audit and other subcommands
  pipeline/         Indexing passes
  store/            SQLite graph store
  cypher/           Cypher to SQL translation
  ui/               HTTP server for MCP Drift
  foundation/       Allocators, hash tables, platform code
internal/cbm/       Language registry, AST extraction and vendored grammars
vendored/           sqlite3, yyjson, mimalloc, xxhash, tre, nomic
graph-ui/           MCP Drift (React, Three.js)
scripts/            Build, test, lint and CI scripts
tests/              C tests
```

## Commits

Use conventional commit subjects: `type(scope): description`, for example `fix(gate): keep ranged reads in pass mode`. Common types are `feat`, `fix`, `test`, `refactor`, `perf`, `docs` and `chore`.

Every commit needs a `Signed-off-by` trailer that matches the commit author. It certifies the [Developer Certificate of Origin 1.1](DCO). CI rejects pushes and pull requests with unsigned commits (`scripts/check-dco.sh`).

```bash
git commit -s                  # sign one commit
git rebase --signoff <base>    # sign a whole branch
```

## Pull requests

- Keep each pull request to one change, with tests for new behavior.
- Run `scripts/test.sh` and the frontend checks before you open it.
- State what you measured and how, if the change claims a speed or token saving.
- If an AI tool wrote part of the change, say so in the description. The person who signs off is responsible for the change.

## License

Contributions are licensed under the [MIT License](LICENSE), the same license as the project.
