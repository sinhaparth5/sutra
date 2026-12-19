# Security model

sutra is a single-user, self-hosted engine. Anyone who can edit a workflow can make the server send HTTP requests and, unless turned off, run programs. So once it listens beyond loopback, the API needs a login.

## Who can reach what

| Surface | Default | Protection |
|---|---|---|
| `/api/v1/*`, `/api/v1/ws` | login (before setup: nothing but `/auth/status` and `/auth/setup`) | A session cookie from the login page, or `Authorization: Bearer <token>` from `sutra token create`. See [Login](#login). |
| `/webhook/*`, `/webhook-test/*` | open | Public by design. Per trigger: `headerAuth` (shared header) or `hmac` (HMAC-SHA256 of the body); see [workflow-format.md](workflow-format.md#webhooktrigger-parameters). |
| `/mcp` | token | Only an MCP token from Settings → MCP server (never a cookie or an API token, and MCP tokens do not work on `/api/v1`). Runs only workflows with **Expose via MCP**. See [sutra as an MCP server](integrations.md#sutra-as-an-mcp-server). |
| `/healthz`, `/readyz`, `/metrics` | open | No secrets; block `/metrics` at the proxy if you mind. |
| Editor UI (`/`, `/login`) | open | Static files; the data it shows comes from the API above. |
| `/oauth2/callback` | open | The single-use random `state` is the proof. |

## Login

- **First-run setup.** With no account, `serve` logs a one-time code (`XXXX-XXXX`, 40 bits) and the API refuses everything except `/auth/status` and `/auth/setup`. The `/setup` page creates the account (username, email, password) only with that code, so whoever reaches the port first cannot claim the instance; wrong codes count toward the same per-IP rate limit as logins. A restart before setup prints a new code.
- **Admin password.** At least 8 characters; only an argon2id hash is stored (19 MiB, 2 passes). Log in with the username or the email. `SUTRA_ADMIN_PASSWORD` creates the account as `admin` without the setup page (Docker, Kubernetes), and setting a different value later replaces the password and logs out every session, which is also how to reset a forgotten one. Settings → Account changes the username, email or password; it asks for the current password (rate limited like login), and a new password logs out every other session.
- **Forgot password.** Once Settings → Email has a sender, the login page's "Forgot password?" emails a reset link. The sender is an SMTP server (Gmail with an app password, Outlook, Brevo, Amazon SES, Mailgun…), or a Google account connected through the instance's own Google Cloud OAuth client ([Connect with Google](integrations/google.md)). Its secrets sit in the credential vault. The link holds a 256-bit token; only its SHA-256 is stored, it works once, expires after 30 minutes, and using it logs out every session. `POST /auth/forgot` answers the same whether or not the address matches, is rate limited per client IP, and sends at most a few emails per address. Links start with the base URL saved with the sender, never the request's Host header, so a forged Host cannot point a link at another site. Without email, reset on the server: `sutra user reset-password [--data <dir>]` reads the new password from stdin (or set `SUTRA_ADMIN_PASSWORD`).
- **Sessions.** `POST /api/v1/auth/login` sets `sutra_session`, an `HttpOnly; SameSite=Strict` cookie, plus `Secure` when the page is served over https. Sessions last 7 days from last use. Logging out, or changing the password, ends them at once. Only a SHA-256 of the session id is stored.
- **API tokens.** `sutra token create --name ci` prints a token once; send it as `Authorization: Bearer <token>`. `sutra token list` and `sutra token revoke <id>` work on the data directory directly, so a revoke takes effect on the server's next request. Only a SHA-256 of each token is stored.
- **CSRF.** A POST, PUT, PATCH or DELETE authenticated by cookie, and every WebSocket upgrade authenticated by cookie, must carry an `Origin` that matches `Host`. If your proxy rewrites `Host`, keep the original (nginx: `proxy_set_header Host $host`).
- **Brute force.** Logins are rate limited per client IP. After 5 failures within 15 minutes, further attempts are refused for 1 minute without checking the password. The wait doubles with each further failure, up to about an hour. The count is in memory, per process.
- **Reverse-proxy auth.** Behind an auth proxy (oauth2-proxy, Authelia and the like), `serve --trust-proxy-auth X-Forwarded-User --trusted-proxy 10.0.0.0/8` accepts any request from those addresses that carries the header, without a login. Headers from other addresses are ignored. From a trusted proxy, `X-Forwarded-For`'s last hop is used as the client IP for rate limiting. No admin password is needed in this mode.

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
- **`fileTrigger` and `readWriteFile`** are off unless `SUTRA_FILES_ROOT` names a folder, and then reach only inside it: a path is resolved, symlinks included, and refused if it leaves the root. Anything in that folder can be read, overwritten or watched by whoever edits workflows, so don't point it at the data directory or a folder holding secrets. The check happens before the file is opened, so someone who can create symlinks inside the root at the same moment could race it.
- **`httpRequest`** allows `http` and `https` only, redirects included. It does not block private addresses, so a workflow editor can reach anything the server can (SSRF). Restrict egress at the network level if that matters.

## Stored data

- Execution data, including node inputs and outputs, is stored unencrypted in SQLite. Anything a workflow fetches lands on disk, so protect the data directory.
- Each node run stores at most `SUTRA_MAX_RUN_DATA_BYTES` (4 MiB) of data. Finished executions are pruned after `SUTRA_EXECUTIONS_MAX_AGE_DAYS` (14) days or past `SUTRA_EXECUTIONS_MAX_COUNT` (10000) executions.
- `saveSuccessfulExecutions: "errorsOnly"` or `"none"` on a workflow keeps less: see [workflow-format.md](workflow-format.md#top-level).

