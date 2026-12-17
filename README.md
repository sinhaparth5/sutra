# sutra

A workflow and cron automation engine in one binary. Build workflows in a visual editor, trigger them by schedule or webhook, and run them on a C++23 core with SQLite. There's no Node, Python, Redis or Postgres to run beside it.

- **One file to deploy:** a ~20 MiB Linux binary (glibc is its only dependency) or a distroless image under 25 MiB. State is one SQLite database in WAL mode.
- **Editor inside:** the React editor is compiled into the binary, with live execution progress over WebSocket.
- **Triggers:** manual, cron (5 or 6 fields, with time zones and DST handled) and webhooks (header or HMAC auth, respond from any node).
- **Nodes:** If, Switch, Merge, Set fields, HTTP request (with retries), JavaScript in a QuickJS sandbox, shell commands, plus [20 integrations](docs/integrations.md) declared as JSON manifests you can extend.
- **Secrets:** an AES-256-GCM credential vault with OAuth2 refresh.

![The sutra workflow editor](docs/img/editor.png)

## Quick start

Download the binary from the [latest release](https://github.com/sinhaparth5/sutra/releases/latest), on Linux x86-64 or arm64. Then start the server:

```sh
curl -fsSL -o sutra https://github.com/sinhaparth5/sutra/releases/latest/download/sutra-linux-$(uname -m | sed 's/x86_64/amd64/;s/aarch64/arm64/')
chmod +x sutra
./sutra serve        # editor at http://127.0.0.1:8080, data in ./sutra-data
```

On first start, `serve` logs a one-time setup code. Open http://127.0.0.1:8080/setup, enter it, and create your admin account (username, email, password). Until then the API answers nothing else. For the `curl` calls below, create a token with `./sutra token create` and add `-H "Authorization: Bearer $token"`.

Then, in a second terminal, add a cron workflow, activate it and look at its runs. This step needs `jq`:

```sh
curl -fsSLO https://raw.githubusercontent.com/sinhaparth5/sutra/master/examples/cron.json
id=$(curl -s localhost:8080/api/v1/workflows -H 'content-type: application/json' \
       -d "{\"definition\": $(cat cron.json)}" | jq -r .id)
curl -s -X POST localhost:8080/api/v1/workflows/$id/activate > /dev/null
sleep 20; curl -s "localhost:8080/api/v1/executions?workflowId=$id" | jq '.items[] | {status, startedAt}'
```

The workflow fires every 10 seconds. You can also watch it in the editor under **Executions**, or build workflows there without the API.

**Run it once, without a server:**

```sh
./sutra run cron.json --no-persist
```

**Docker:**

```sh
docker run -p 8080:8080 -v sutra:/data -e SUTRA_ADMIN_PASSWORD=change-me-please ghcr.io/sinhaparth5/sutra
```

`SUTRA_ADMIN_PASSWORD` creates the account as `admin` without the setup page; leave it out to use `/setup` with the code from `docker logs`. The `executeCommand` node is off in the image; see [security](docs/security.md).

**Kubernetes:**

```sh
kubectl apply -k deploy/k8s
```

This creates a StatefulSet, a 1 GiB PVC at `/data`, a Service and an ingress-nginx Ingress. Set the host in `ingress.yaml`. Before applying, fill in `deploy/k8s/secret.example.yaml` (admin password, optional encryption key) and apply it.

Keep the StatefulSet at `replicas: 1`. All state is one SQLite database with a single writer, so a second replica would either fail to mount the RWO volume or corrupt the database. See [design doc §7](docs/design/sutra.md#7-weakest-point).

## CLI

| Command | What it does |
|---|---|
| `sutra serve [--host --port --data]` | Start the HTTP server, scheduler and editor (default `127.0.0.1:8080`, `./sutra-data`). |
| `sutra run <file> [--input --output --node --timeout]` | Run a workflow file once and print the result. Exit codes: 0 ok, 1 failed, 2 invalid. |
| `sutra validate <file>` / `--manifest <file>` | Check a workflow or a node manifest. |
| `sutra export --all` / `--workflow <id>` | Back up workflows; `--include-credentials --passphrase-file <f>` adds encrypted credentials. |
| `sutra import <file> [--overwrite \| --skip-existing]` | Restore an export. |
| `sutra keygen` | Print a new master key for `SUTRA_ENCRYPTION_KEY`. |
| `sutra token create [--name n]` / `list` / `revoke <id>` | API tokens for scripts: `Authorization: Bearer <token>`. |
| `sutra node-types` | Every node type's ports and parameter schema, as JSON. |

`sutra --help` lists every option. Environment variables:

| Variable | Default | Effect |
|---|---|---|
| `SUTRA_ADMIN_PASSWORD` | unset | Creates the admin account (as `admin`) or resets its password. Without it, the first start logs a setup code for the `/setup` page. |
| `SUTRA_ENCRYPTION_KEY` | `<data>/encryption.key` | Master key for the credential vault. Back it up. |
| `SUTRA_DISABLE_EXECUTE_COMMAND` | unset (`1` in Docker) | Turn off the `executeCommand` node. |
| `SUTRA_EXPR_ENV_ALLOWLIST` | empty | Variables that expressions can read through `$env`. |
| `SUTRA_EXECUTIONS_MAX_AGE_DAYS`, `SUTRA_EXECUTIONS_MAX_COUNT` | 14, 10000 | Finished executions past either limit are deleted hourly. |
| `SUTRA_MAX_RUN_DATA_BYTES` | 4 MiB | Most data stored per node run. |

## Architecture

```
            ┌──────────────── sutra (one process) ─────────────────┐
 HTTP/WS ──▶│ Boost.Beast server ─┬─ /api/v1 REST ─┐               │
            │                     ├─ /api/v1/ws ◀──┼── telemetry bus│
            │                     ├─ /webhook* ─▶ radix router      │
            │                     └─ /* embedded UI (gzip, ETag)    │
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

Decisions, failure modes and the scaling ceiling are in the [design doc](docs/design/sutra.md).

## Benchmarks

sutra and n8n ran on the same machine, with the same CPU and memory limits and the same workflow. Results: [benchmarks/RESULTS.md](benchmarks/RESULTS.md). Reproduce them with `make -C benchmarks all`, which needs Docker Compose and [hey](https://github.com/rakyll/hey).

## Docs

- [Workflow format](docs/workflow-format.md): nodes, edges, ports, [expressions](docs/workflow-format.md#expressions) and [authoring manifest nodes](docs/workflow-format.md#manifest-nodes).
- [Node reference](docs/nodes.md), generated from the registry, and [integrations](docs/integrations.md).
- [Security model](docs/security.md): the vault, key backup, the sandbox and `executeCommand`.
- [REST API](docs/api/openapi.yaml) and [WebSocket](docs/api/websocket.md).

## Build from source

Requires GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Node 24 with pnpm, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```sh
cmake --preset dev            # the first run builds C++ deps through vcpkg (slow once)
cmake --build --preset dev    # builds the UI (pnpm) and embeds it in the binary
ctest --preset dev
./build/dev/sutra serve
```

For an engine-only loop, configure with `cmake --preset dev -DSUTRA_SKIP_UI=ON`. For the UI dev server, run `pnpm -C ui dev`, which proxies `/api` and `/webhook*` to :8080. The release build is `--preset release`.

Roadmap: [Sutra project](https://github.com/users/sinhaparth5/projects/10).
