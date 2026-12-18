# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

sutra is a workflow-automation server shipped as one binary: a C++23 engine (`engine/`) on SQLite WAL, with the React editor (`ui/`) and the integration manifests (`nodes/*.json`) compiled into it.

## Commands

Needs GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Node 24 + pnpm, and vcpkg with `VCPKG_ROOT` set.

```sh
cmake --preset dev                      # Debug + ASan/UBSan; first run builds vcpkg deps (slow, once)
cmake --preset dev -DSUTRA_SKIP_UI=ON   # engine only: embeds whatever is already in ui/dist
cmake --build --preset dev              # also runs pnpm build and embeds the UI
ctest --preset dev                      # all tests
./build/dev/sutra serve                 # 127.0.0.1:8080, data in ./sutra-data
./build/dev/sutra run examples/hello.json --no-persist   # run one workflow file, no server
./build/dev/sutra validate <file>       # or --manifest <nodes/x.json>
```

Other subcommands: `keygen`, `node-types`, `token`, `user reset-password`, `export`, `import` (see `engine/src/main.cpp`).

Single test: `./build/dev/sutra_tests "test case name"` or `./build/dev/sutra_tests "[tag]"` (Catch2). Tags become ctest labels, e.g. `ctest --preset dev -L gate-phase2`.

Other presets: `release` (-O3, LTO, static libstdc++), `ci` (RelWithDebInfo + sanitizers), `ci-tsan`.

UI (`pnpm -C ui ...`): `dev` (proxies `/api` and `/webhook*` to :8080), `lint` (oxlint + prettier check), `format`, `build` (includes `tsc -b`), `e2e` (Playwright, API mocked), `e2e:gate` (real binary from `SUTRA_BIN`, default `../build/dev/sutra`; rebuild it after UI changes). `pnpm -C ui gen:api` regenerates `ui/src/lib/api.gen.ts` from `docs/api/openapi.yaml`. `ui/src/lib/*.check.ts` are standalone assert scripts: `pnpm dlx --allow-build=esbuild tsx src/lib/<x>.check.ts`.

Before a PR: `ctest --preset dev` passes; `pnpm -C ui lint` if the UI changed.

## CI checks that are easy to break

- `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror` on all sutra targets; CI builds with both gcc-14 and clang-19, plus TSan.
- clang-format 21.1.8 (Google style, 100 cols): `find engine -name '*.cpp' -o -name '*.hpp' | xargs clang-format --dry-run --Werror`.
- Every `nodes/*.json` must validate against `nodes/schema.json`.
- `docs/nodes.md` is generated: after changing any node type or manifest, regenerate with `./build/dev/sutra node-types | python3 scripts/gen-node-docs.py > docs/nodes.md`.
- ctest `no_raw_sqlite_outside_storage`: `sqlite3_*` calls are only allowed in `engine/src/storage/`.
- Release binary must stay under 20 MiB with only glibc dynamic (`scripts/check-release.sh`).

## Architecture

Read `docs/design/sutra.md` for the design and its trade-offs, and `docs/workflow-format.md` for the workflow JSON, ports, expressions and manifest format. Header comments in `engine/include/**` document each component's contract; read them before changing behavior.

Execution path: an API call, cron fire (`scheduler/scheduler`, one jthread + min-heap) or webhook (`scheduler/webhooks` router) submits to the bounded `core/queue` (writes a QUEUED row; full queue sheds load as 429/503/MISSED) → `core/executor` runs the DAG with Kahn's algorithm on a shared `WorkerPool` → each node goes through `core/runner` to its implementation. Edges carry `Items` (JSON + binary) over named output ports (`main`, `true`, `false`, `case_N`, `fallback`, `error`); inputs are addressed by index. An edge whose port emitted nothing is *skipped*, and a node whose inputs are all skipped is skipped too (this is what keeps Merge from deadlocking).

Node types (`core/node_types.cpp` is the catalog):
- Native nodes in `engine/src/core/` (`nodes.cpp`, `http.cpp`, `code.cpp`, `command.cpp`, `postgres.cpp`, `google.cpp`, `triggers.cpp`). Polling and service-registered triggers (RSS, Gmail, GitHub, Telegram) live in `triggers.cpp`/`google.cpp`.
- Declarative REST nodes: `nodes/<service>.<action>.json`, embedded at configure time by `CMakeLists.txt` (edit a manifest → CMake reconfigures). `core/manifest` turns one into a registry entry; users can add more in `<data>/custom-nodes/`. Prefer a manifest over native code for a plain REST integration. Each built-in manifest gets a replayed-response fixture in `engine/tests/fixtures/nodes/` and a row in `docs/integrations.md`.

Runtime: `runtime/expr` resolves `{{ }}` in parameters via QuickJS (`runtime/js`, sandboxed: no fs/net/os, memory and time limits). One resolver per node run, on the thread that runs it.

Storage: one `storage::Writer` thread owns the only write connection and commits queued ops in batches; reads lease connections from a pool. Never write from elsewhere. Schema migrations are the append-only `kMigrations` array in `engine/src/storage/db.cpp`. Run data is zstd-compressed (`storage/codec`).

Server (`engine/src/server/`): Boost.Beast HTTP + WebSocket. `api.cpp` plus `api_*.cpp` implement the REST API in `docs/api/openapi.yaml` and are transport-free, so tests call them directly. `telemetry` streams execution progress over WebSocket (`docs/api/websocket.md`). The built UI is embedded via `cmake/EmbedAssets.cmake`.

Security (`engine/src/security/`): AES-256-GCM credential vault keyed by `SUTRA_ENCRYPTION_KEY` or `<data>/encryption.key`, OAuth2 refresh, encrypted export/import.

UI (`ui/`): React 19, TanStack Router (file routes in `ui/src/routes`) + Query, React Flow (`@xyflow/react`) editor, shadcn/ui, Tailwind 4. API types come from the generated `api.gen.ts`; logic sits in `ui/src/lib`.

Tests: Catch2 in `engine/tests/*_test.cpp` (globbed, no registration needed); `gates/phaseN_test.cpp` are milestone acceptance tests; `cli_*_test.sh` drive the binary; `mock_server.hpp` is the in-process HTTP stub; fixtures in `engine/tests/fixtures`.

## Conventions

- Deliberate shortcuts are marked with `// ponytail:` comments naming the ceiling and the upgrade path; keep that style.
- Single-replica by design (one SQLite writer); don't add anything that assumes multiple instances.
