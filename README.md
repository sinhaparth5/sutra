<div align="center">

<img src="ui/public/favicon.svg" width="72" height="72" alt="sutra logo">

# sutra

**Workflow automation in a single binary.**

Build workflows in a visual editor and trigger them on a schedule or by webhook. They run on a C++23 engine backed by SQLite, with no Node, Python, Redis or Postgres to run alongside it.

[![CI](https://github.com/sinhaparth5/sutra/actions/workflows/ci.yml/badge.svg)](https://github.com/sinhaparth5/sutra/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/sinhaparth5/sutra?sort=semver)](https://github.com/sinhaparth5/sutra/releases/latest)
[![License: GPL v3](https://img.shields.io/badge/license-GPLv3-blue.svg)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](#build-from-source)

[Quick start](#quick-start) · [Deploy](#deploy) · [Configuration](#configuration) · [Benchmarks](#benchmarks) · [Docs](#documentation)

<img src="docs/img/editor.png" alt="The sutra workflow editor" width="900">

</div>

## Why sutra

- **One process, one file.** sutra ships as a ~21 MiB Linux binary whose only dependency is glibc, or as a distroless container image under 25 MiB. All state lives in one SQLite database in WAL mode.
- **The editor is built in.** The React editor is compiled into the binary and streams execution progress live over WebSocket.
- **Triggers:** manual runs, cron (5 or 6 fields, with time zones and DST), and webhooks (header or HMAC auth; any node can send the response).
- **Nodes:** If, Switch, Merge, Set fields, HTTP request with retries, JavaScript in a QuickJS sandbox, and shell commands. There are also [20 integration actions](docs/integrations.md) for Anthropic, Cloudflare, Discord, GitHub, GitLab, Jira, Linear, Notion, OpenAI, Resend, Slack, Stripe and Telegram. Each one is a JSON manifest, so you can add your own.
- **Secrets:** credentials are kept in an AES-256-GCM vault, and OAuth2 tokens refresh automatically.

On the same hardware and workflow, sutra starts about 45× faster than n8n, idles on about a tenth of the memory, and serves about 10× the webhook throughput. See [Benchmarks](#benchmarks).

## Quick start

Download the binary for Linux (x86-64 or arm64) and start the server:

```sh
curl -fsSL -o sutra https://github.com/sinhaparth5/sutra/releases/latest/download/sutra-linux-$(uname -m | sed 's/x86_64/amd64/;s/aarch64/arm64/')
chmod +x sutra
./sutra serve        # editor at http://127.0.0.1:8080, data in ./sutra-data
```

On first start, `serve` logs a one-time setup code. Open <http://127.0.0.1:8080/setup>, enter the code and create the admin account (username, email, password). The API rejects every other request until setup is done.

### Your first workflow

You can build workflows in the editor, or create one through the REST API. The commands below need `jq` and an API token from `./sutra token create`:

```sh
token=...   # from ./sutra token create
auth="Authorization: Bearer $token"

curl -fsSLO https://raw.githubusercontent.com/sinhaparth5/sutra/master/examples/cron.json
id=$(curl -s localhost:8080/api/v1/workflows -H "$auth" -H 'content-type: application/json' \
       -d "{\"definition\": $(cat cron.json)}" | jq -r .id)
curl -s -X POST -H "$auth" localhost:8080/api/v1/workflows/$id/activate > /dev/null
sleep 20; curl -s -H "$auth" "localhost:8080/api/v1/executions?workflowId=$id" | jq '.items[] | {status, startedAt}'
```

The workflow fires every 10 seconds. Its runs also appear in the editor under **Executions**.

To run a workflow file once without a server or database:

```sh
./sutra run cron.json --no-persist
```

### Build with the assistant

The editor's **Assistant** turns a description ("every weekday at 9, fetch new GitHub issues and post a summary to Slack") into a workflow on the canvas, and keeps changing it as you chat.

1. Pick a provider. For Anthropic or OpenAI, add an API key under **Credentials** (type Anthropic API key or OpenAI API key). For Ollama, run `ollama serve` and pull a model that supports tools, such as `llama3.2`; no key is needed.
2. In **Settings → Assistant**, choose the key ("Ollama (no key)" for Ollama), type a model name, and save. Base URL can stay empty, unless you use a remote Ollama or another OpenAI-compatible server.
3. In a workflow, click **Assistant**, press Ctrl+K and choose *Ask the assistant*, or on an empty canvas click *Describe what to build*.

sutra calls the provider itself, so your key never reaches the browser. The model sees the node catalog, your credentials' names and ids (never their secrets) and the current canvas. Each answer is checked by the workflow validator, and an invalid one goes back to the model to fix, up to three tries. A proposal shows what it adds, removes and changes, and marks Code, Command and HTTP nodes for review. Nothing changes until you click **Apply**. Ctrl+Z undoes an applied proposal, and nothing is saved until you save. The chat is kept only in this browser tab.

## Deploy

### Docker

```sh
docker run -p 8080:8080 -v sutra:/data \
  -e SUTRA_ADMIN_PASSWORD=change-me-please \
  ghcr.io/sinhaparth5/sutra
```

`SUTRA_ADMIN_PASSWORD` creates an account named `admin` and skips the setup page. Leave it out to use `/setup` with the code printed by `docker logs`. The `executeCommand` node is disabled in the image; see the [security model](docs/security.md).

To let workflows watch and write files, mount a folder and point `SUTRA_FILES_ROOT` at it; workflows see it at that path inside the container:

```sh
docker run -p 8080:8080 -v sutra:/data -v ~/inbox:/files -e SUTRA_FILES_ROOT=/files \
  ghcr.io/sinhaparth5/sutra
```

### Kubernetes

```sh
# fill in the admin password (and optionally the encryption key) first
kubectl apply -f deploy/k8s/secret.example.yaml
kubectl apply -k deploy/k8s
```

This creates a StatefulSet, a 1 GiB PersistentVolumeClaim mounted at `/data`, a Service and an ingress-nginx Ingress. Set your host in `deploy/k8s/ingress.yaml`.

> [!IMPORTANT]
> Keep the StatefulSet at `replicas: 1`. sutra stores all state in one SQLite database with a single writer, so a second replica would either fail to mount the ReadWriteOnce volume or corrupt the database. The [design doc](docs/design/sutra.md#7-weakest-point) explains this limit.

## Configuration

| Variable | Default | Effect |
|---|---|---|
| `SUTRA_ADMIN_PASSWORD` | unset | Creates the `admin` account, or resets its password. Without it, the first start logs a setup code for `/setup`. |
| `SUTRA_ENCRYPTION_KEY` | `<data>/encryption.key` | Master key for the credential vault. Back it up: without it, stored credentials cannot be decrypted. |
| `SUTRA_DISABLE_EXECUTE_COMMAND` | unset (`1` in Docker) | Disables the `executeCommand` node. |
| `SUTRA_FILES_ROOT` | unset | The only folder `fileTrigger` and `readWriteFile` may use; unset, both are off. |
| `SUTRA_EXPR_ENV_ALLOWLIST` | empty | Environment variables that expressions may read through `$env`. |
| `SUTRA_EXECUTIONS_MAX_AGE_DAYS` | `14` | Finished executions older than this are deleted hourly. |
| `SUTRA_WORKFLOW_VERSIONS` | `50` | Saved versions kept per workflow for History; versions an execution ran are kept too. |
| `SUTRA_EXECUTIONS_MAX_COUNT` | `10000` | Finished executions beyond this count are deleted hourly. |
| `SUTRA_PUBLIC_URL` | (unset) | Public address of this server. `githubTrigger` and `telegramTrigger` register `<url>/webhook/...` with the service when their workflow is activated. |
| `SUTRA_MAX_RUN_DATA_BYTES` | 4 MiB | Maximum data stored per node run. |

### CLI

| Command | Description |
|---|---|
| `sutra serve [--host --port --data]` | Start the HTTP server, scheduler and editor. Defaults to `127.0.0.1:8080` and `./sutra-data`. |
| `sutra run <file> [--input --output --node --timeout]` | Run a workflow file once and print the result. Exits 0 on success, 1 on failure, 2 if the workflow is invalid. |
| `sutra validate <file>` / `--manifest <file>` | Validate a workflow or a node manifest. |
| `sutra export --all` / `--workflow <id>` | Back up workflows. Add `--include-credentials --passphrase-file <f>` to include encrypted credentials. |
| `sutra import <file> [--overwrite \| --skip-existing]` | Restore an export. |
| `sutra user reset-password [--data <dir>]` | Set a new admin password, read from stdin. |
| `sutra keygen` | Print a new master key for `SUTRA_ENCRYPTION_KEY`. |
| `sutra token create [--name <n>]` / `list` / `revoke <id>` | Manage API tokens, sent as `Authorization: Bearer <token>`. |
| `sutra node-types` | Print every node type's ports and parameter schema as JSON. |

Run `sutra --help` for the full list of options.

## Benchmarks

The same workflow ran on sutra 0.1.0 and n8n 2.50.14 on one machine, each in a container limited to 2 CPUs and 1 GiB of memory. The workflow was Webhook → Set fields → If → Respond. The figures are the median of 5 interleaved runs.

| | sutra | n8n |
|---|---:|---:|
| Cold start to ready | 304 ms | 14,082 ms |
| Idle memory | 51 MiB | 524 MiB |
| Webhook throughput | 345 req/s | 35 req/s |
| Webhook latency p50 / p99 | 99 / 305 ms | 1,370 / 2,725 ms |
| Image size (uncompressed) | 63 MiB | 1,945 MiB |

[benchmarks/RESULTS.md](benchmarks/RESULTS.md) has the hardware, the min–max ranges and notes on fairness. To reproduce the results, run `make -C benchmarks all`, which needs Docker Compose and [hey](https://github.com/rakyll/hey).

## Documentation

| Topic | Link |
|---|---|
| Workflow format: nodes, edges, ports, expressions | [docs/workflow-format.md](docs/workflow-format.md) |
| Writing manifest nodes | [docs/workflow-format.md#manifest-nodes](docs/workflow-format.md#manifest-nodes) |
| Node reference (generated from the registry) | [docs/nodes.md](docs/nodes.md) |
| Integrations | [docs/integrations.md](docs/integrations.md) |
| Security model: vault, key backup, sandbox, `executeCommand` | [docs/security.md](docs/security.md) |
| REST API (OpenAPI) | [docs/api/openapi.yaml](docs/api/openapi.yaml) |
| WebSocket protocol | [docs/api/websocket.md](docs/api/websocket.md) |
| Design and trade-offs | [docs/design/sutra.md](docs/design/sutra.md) |

## Build from source

**Requirements:** GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Node 24 with pnpm, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```sh
cmake --preset dev            # the first run builds C++ dependencies through vcpkg, which is slow once
cmake --build --preset dev    # also builds the UI with pnpm and embeds it in the binary
ctest --preset dev
./build/dev/sutra serve
```

| Task | Command |
|---|---|
| Build the engine only | `cmake --preset dev -DSUTRA_SKIP_UI=ON` |
| Run the UI dev server (proxies `/api` and `/webhook*` to :8080) | `pnpm -C ui dev` |
| Make an optimized release build | `cmake --preset release && cmake --build --preset release` |
| Run the UI end-to-end tests | `pnpm -C ui e2e` |

## Contributing

Issues and pull requests are welcome. Planned work is tracked on the [project board](https://github.com/users/sinhaparth5/projects/10). Before opening a pull request, make sure `ctest --preset dev` passes, and run `pnpm -C ui lint` if you changed the UI.

## License

sutra is licensed under the [GNU General Public License v3.0](LICENSE).
