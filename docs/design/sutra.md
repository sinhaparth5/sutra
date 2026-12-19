# sutra — System Design

Single-binary, zero-external-dependency workflow & cron automation engine.
C++20 execution core · SQLite (WAL) storage · embedded QuickJS · React editor compiled into the binary.

## 1. Requirements

### Functional
- Define workflows as a DAG of nodes; edges carry ordered lists of JSON items over named ports (`main`, `true`, `false`, `case_N`, `error`).
- Trigger workflows manually, by cron (5/6-field + timezone), or by HTTP webhook (`/webhook/...`, `/webhook-test/...`).
- `{{ }}` expressions and a `Code` node evaluated in a sandboxed QuickJS VM.
- Persist workflows, executions, and per-node runs (inputs/outputs) for inspection and data pinning.
- Encrypted credential vault with OAuth2 refresh.
- Declarative JSON node manifests for REST integrations (built-in pack + `./sutra-data/custom-nodes/`).
- Visual editor (React + TanStack + shadcn/ui) served from the binary, with live execution telemetry over WebSocket.
- CLI: `serve`, `run`, `validate`, `keygen`, `export`.

### Non-functional
| Constraint | Target |
|---|---|
| Deployment | One static-ish binary; no Node/Python/Redis/Postgres at runtime |
| Idle RSS | < 30 MB |
| Cold start → `/readyz` | < 15 ms |
| Image size | < 25 MB (distroless/cc) |
| Webhook load | 2000 req @ 50 concurrency, zero drops, zero `SQLITE_BUSY` |
| Sandbox | 32 MB heap, 5 s wall clock per JS evaluation, no fs/net/os |
| Secrets | AES-256-GCM at rest, never returned to the UI |

### Out of scope (v1)
- Multi-node / HA clustering (single replica `StatefulSet`; SQLite is the ceiling).
- Multi-tenant auth / RBAC (single-user or reverse-proxy auth).
- npm packages inside `Code` nodes.
- Loops over the graph (DAG only; see the Kahn's sort row in §4), human-in-the-loop waits.

### Assumptions
- Self-hosted, one machine; write load is bounded by webhook rate (~hundreds/s), well inside one SQLite writer.
- Payloads are mostly < 1 MB per item; larger bodies get truncated in stored runs.

## 2. Scale estimate (back-of-envelope)

- Target webhook throughput: ~1–2k req/s on 4 cores. Each execution ≈ 1 `executions` insert + N `node_runs` inserts + 1 update → ~5–8 writes/exec → ~10k row writes/s peak.
- SQLite WAL with one writer and batched transactions (5–10 ms windows) handles 50k+ simple inserts/s; batching is what makes this work, not more writers.
- Storage: 10k executions/day × 6 nodes × ~4 KB JSON → ~240 MB/day raw, ~60 MB/day with zstd level 3. Needs a retention job (default 14 days / max N executions per workflow).

## 3. High-level design

```
            ┌──────────────── sutra (one process) ─────────────────┐
 HTTP/WS ──▶│ Boost.Beast server ─┬─ /api/v1 REST ─┐               │
            │                     ├─ /api/v1/ws ◀──┼── telemetry bus│
            │                     ├─ /webhook* ─▶ radix router      │
            │                     └─ /* embedded UI (zstd, ETag)    │
            │                                       │               │
            │  cron scheduler (jthread, min-heap) ──┤               │
            │                                       ▼               │
            │                         execution queue (bounded)     │
            │                                       │               │
            │              DAG executor (Kahn) on jthread pool      │
            │         nodes ─ QuickJS (rt/worker) ─ libcurl ─ exec  │
            │                                       │               │
            │            writer queue (MPSC) ──▶ 1 writer conn      │
            │            read pool (N conns) ◀── API queries        │
            │                         SQLite WAL  ./sutra-data      │
            └───────────────────────────────────────────────────────┘
```

### Data model (core tables)
- `workflows(id TEXT PK, name, active INT, definition_json, version INT, created_at, updated_at)`
- `executions(id TEXT PK, workflow_id FK, workflow_version, mode TEXT /*manual|cron|webhook|test|cli*/, status TEXT /*QUEUED|RUNNING|SUCCESS|FAILED|CANCELED|INTERRUPTED*/, started_at, finished_at, error)` — index `(workflow_id, started_at DESC)`, `(status)`
- `node_runs(id INTEGER PK, execution_id FK, node_id, status, started_at, duration_ms, item_count, input_zst BLOB, output_zst BLOB, error)` — index `(execution_id)`
- `pinned_data(workflow_id, node_id, data_zst, PK(workflow_id,node_id))`
- `credentials(id TEXT PK, name, type, ciphertext BLOB, iv BLOB, tag BLOB, created_at, updated_at)`
- `schema_migrations(version INT PK, applied_at)`

IDs are UUIDv7 (time-ordered → good B-tree locality, sortable in the UI).

### Execution semantics (decided here, easy to get wrong)
- Kahn's algorithm with in-degree counting; a node becomes ready when **all** incoming edges have resolved — *resolved* means either items were delivered **or the edge was marked skipped**.
- If an upstream branch emits zero items on a port (e.g. `If` sends everything to `true`), that edge is marked **skipped**; a node whose inputs are all skipped is itself skipped and propagates skip. Without this, `Merge (wait-for-all)` deadlocks.
- `Merge` modes: `append`, `inner-join by key`, `wait-for-all` (default passes when ≥1 input non-skipped, configurable).
- Node failure: if the node has an `error` port connected, failed items route there; otherwise the execution fails and remaining nodes are canceled via `std::stop_token`.

## 4. Decisions

| Decision | Solves | Worsens | Change it when… |
|---|---|---|---|
| SQLite WAL, 1 writer thread + read pool | Zero ops, zero `SQLITE_BUSY`, single-file backup | Hard ceiling on write throughput; no horizontal scale | Sustained > ~20k row writes/s, or a 2nd replica is required → Postgres backend behind a `Storage` interface |
| Batched commits (5–10 ms) | 10–50× insert throughput | Up to 10 ms durability lag; crash can lose last batch (`synchronous=NORMAL`) | A user needs strict per-execution durability → per-mode `synchronous=FULL` flag |
| zstd level 3 on `node_runs` blobs | ~75% less disk | CPU on every write/read; blobs not queryable in SQL | Users need to search run data → store a small JSON summary column alongside |
| Kahn's sort + `std::jthread` pool | Parallel branches, cooperative cancel | No loops/cycles; cross-node state passed via `$node` only. Looping over items is `executeWorkflow` with `batchSize` (one sub-run per batch, `examples/loop.json`), not a back edge (#81) | A loop needs state carried between iterations that a sub-run's input can't carry → allow back edges into one loop node only, with one `node_runs` row per iteration |
| QuickJS-ng, runtime per worker, context per eval | No Node dependency, hard mem/time limits | ~5–20× slower than V8; ES2023 only | Code nodes dominate CPU (profile > 50% in JS) → cache compiled bytecode per expression |
| Boost.Beast (Asio) for HTTP + WS | One library for REST, WS, webhooks; mature | Verbose; Boost compile time | Throughput target misses by > 2× → uWebSockets |
| croncpp + C++20 `<chrono>` tzdb | Timezones without a tz library | libstdc++ tzdb needs GCC 14+ and tzdata in the image | Target platform lacks tzdb → `date/tz.h` (Howard Hinnant) |
| Radix router under `std::shared_mutex` | Concurrent lookups, live (un)register | Writer starvation possible on heavy toggling | Toggles > 100/s (won't happen) → RCU-style atomic `shared_ptr` swap |
| AES-256-GCM via OpenSSL, HKDF from master key | Standard AEAD, tamper-evident | Key loss = all credentials lost | Need key rotation → store `key_id` per row and re-encrypt job |
| UI embedded as zstd-19 byte arrays, served as-is to `zstd` clients; others get gzip made once per asset and cached | True single binary; the UI costs ~2.7 MB, not ~4 MB as gzip-9 | UI change = rebuild; the first plain-HTTP load pays a one-off gzip per asset | Dev loop pain → `--ui-dir` flag to serve from disk in dev |
| Release size budget: 24 MiB hard cap (raised from 20 MiB in 0.4.0) (`scripts/check-release.sh`); aim for about 2 MiB under it, a target rather than a gate (#85). Monaco ships JS/JSON only (`trimMonaco` in `ui/vite.config.ts`); vcpkg deps get per-function sections (`triplets/`) so `--gc-sections` reaches them | Room for new native nodes (MySQL, IMAP, MQTT…) without breaking the release check | Every native dependency now has to justify its bytes | Headroom drops under 1 MiB → `-Os` for cold deps (curl, lexbor, pugixml, libpq) in the triplet, then OpenSSL `no-*` options |
| Frontend: React 19 + TanStack Router/Query/Table + shadcn/ui + Tailwind v4 | Typed routing, server-state cache, accessible primitives we own | More deps than plain React | — |
| Static link except glibc (distroless/cc ships glibc) | Avoids static-glibc `getaddrinfo`/NSS breakage in libcurl | Image is distroless/cc, not scratch | Need scratch image → musl toolchain + static OpenSSL/curl |

## 5. Failure modes

| Failure | Behavior |
|---|---|
| Process crash mid-execution | Boot recovery marks `RUNNING` → `INTERRUPTED`, or re-enqueues if workflow `retryOnCrash` |
| Writer queue full (burst) | Bounded MPSC; producers block up to 1 s then fail the execution with `STORAGE_BACKPRESSURE`; `/readyz` goes red while saturated |
| Infinite loop / memory bomb in JS | Interrupt handler (5 s) / `JS_SetMemoryLimit` (32 MB) → node fails with typed error, worker runtime reset |
| External HTTP slow/down | Per-node timeout + exponential backoff with jitter (max attempts configurable); never retry non-idempotent methods unless opted in |
| Webhook flood | Execution queue bounded; on full return `503 Retry-After` instead of unbounded memory growth |
| Disk full | Writer errors → executions fail, `/readyz` red, retention job is the mitigation |
| Master key lost | Credentials unrecoverable by design; `keygen` docs warn to back the key up |
| `SIGINT`/`SIGTERM` | Stop accepting, request stop on all jthreads, drain writer queue, checkpoint WAL, exit 0 |

## 6. Frontend

Stack: **TypeScript, React 19, Vite, TanStack Router (file-based), TanStack Query, TanStack Table, shadcn/ui (Radix), Tailwind CSS v4, @xyflow/react, Monaco, lucide-react.**

Visual language comes from `designs/` (two reference shots):
- Warm neutral canvas (off-white/beige background, white raised panels, 1px hairline borders, soft radius ~10–12px).
- Left sidebar: workspace switcher at top, `⌘K` search, grouped nav sections with small uppercase monospace headings, count badges, user card at the bottom.
- Top bar: breadcrumb, live clock pill (`● MON, OCT 5 · 1:38 PM`), icon buttons, solid black primary CTA (`+ New workflow`).
- Monospace for data/metadata (times, IDs, counts, legend labels); sans for titles.
- Status legend chips: map *Confirmed / In progress / Completed / Missed / At risk* → *Queued / Running / Success / Failed / Retrying*.
- KPI stat cards (icon tile, big number, caption, "View details →").
- Segmented view toggles (Kanban/Timeline/Spreadsheet/Calendar) → Workflows list as Cards / Table, Executions as Table / Timeline.
- Schedule timeline (rows × hours, now-line, blocks with popover detail) → **Schedules page**: rows = cron workflows, blocks = past/upcoming runs, popover with status, duration, "Open execution".
- Light theme default (matches designs), dark theme as a token swap.

Routes: `/` overview · `/workflows` · `/workflows/$id` (editor) · `/executions` · `/executions/$id` · `/schedules` · `/credentials` · `/settings`.

## 7. Weakest point

The single SQLite writer. It is the right call for one box and is what makes the < 30 MB / single-binary story possible, but it is the first thing to break if `sutra` ever needs two replicas or sustained > ~20k row writes/s. Mitigation path: keep all persistence behind one `Storage` interface from Phase 1 so a Postgres backend is an addition, not a rewrite.
