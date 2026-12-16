# Security model

sutra is a single-user, self-hosted engine. It trusts whoever can reach its API: anyone who can edit a workflow can make the server send HTTP requests and, unless turned off, run programs. Put it behind a reverse proxy with authentication before exposing it.

## Who can reach what

| Surface | Default | Protection |
|---|---|---|
| `/api/v1/*`, `/api/v1/ws` | open | Set `SUTRA_API_TOKEN`; every request then needs `Authorization: Bearer <token>` (WebSocket from a browser: `?token=<token>`). |
| `/webhook/*`, `/webhook-test/*` | open | Public by design. Per trigger: `headerAuth` (shared header) or `hmac` (HMAC-SHA256 of the body); see [workflow-format.md](workflow-format.md#webhooktrigger-parameters). |
| `/healthz`, `/readyz`, `/metrics` | open | No secrets; block `/metrics` at the proxy if you mind. |
| Editor UI (`/`) | open | Static files; the data it shows comes from the API above. |

`sutra serve` binds `127.0.0.1` unless given `--host`. The Docker image binds `0.0.0.0`; publish its port only behind the proxy.

## Credential vault

- Credentials are encrypted with AES-256-GCM. The credential's id and type are bound in as associated data, so a ciphertext copied onto another row does not decrypt.
- The API never returns secret fields: they come back masked. To change a credential, send the new value; a masked or omitted field keeps the stored one. Nodes get the data at run time, and expressions can't see it. Only manifest requests see it, through `$credential`.
- The master key comes from `SUTRA_ENCRYPTION_KEY` (make one with `sutra keygen`). Without that variable, sutra uses `<data>/encryption.key`, which it creates with mode 0600 on the first start. sutra refuses to start if that file is readable by the group or others.
- Each credential records which key encrypted it. At start, a key that doesn't match the stored credentials stops the server instead of failing later at run time.
- OAuth2 tokens are refreshed when they're due, with one refresh per credential at a time. The new tokens are re-encrypted and stored.

### Back up the key

Without the key, credentials cannot be recovered. Keep a copy of `SUTRA_ENCRYPTION_KEY`, or of `<data>/encryption.key`, somewhere other than the data volume. A database backup without the key holds workflows but no usable credentials.

`sutra export --all --include-credentials --passphrase-file <f>` writes a portable backup. Its credentials are re-encrypted with scrypt(passphrase) + AES-256-GCM, so the backup doesn't depend on the master key. Without `--include-credentials`, credentials are stripped.

## Code that workflows run

- **Expressions and the `code` node** run in a QuickJS sandbox with no filesystem, network or process access. Each run gets 32 MiB of memory and a wall-clock limit (5 s for an expression, up to 60 s for `code`). Bindings are read-only.
- `$env` exposes only the variables listed in `SUTRA_EXPR_ENV_ALLOWLIST`, which is empty by default.
- **`executeCommand` runs any program as the sutra user.** Whoever can edit a workflow can run code on the host. Set `SUTRA_DISABLE_EXECUTE_COMMAND=1` to turn the node off. The Docker image sets it already; unset it there only if you need the node.
- **`httpRequest`** allows `http` and `https` only, redirects included. It does not block private addresses, so a workflow editor can reach anything the server can (SSRF). Restrict egress at the network level if that matters.

## Stored data

- Execution data, including node inputs and outputs, is stored unencrypted in SQLite. Anything a workflow fetches lands on disk, so protect the data directory.
- Each node run stores at most `SUTRA_MAX_RUN_DATA_BYTES` (4 MiB) of data. Finished executions are pruned after `SUTRA_EXECUTIONS_MAX_AGE_DAYS` (14) days or past `SUTRA_EXECUTIONS_MAX_COUNT` (10000) executions.
- `saveSuccessfulExecutions: "errorsOnly"` or `"none"` on a workflow keeps less: see [workflow-format.md](workflow-format.md#top-level).

