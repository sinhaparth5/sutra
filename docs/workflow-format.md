# Workflow file format (v1)

A workflow is a JSON object: a list of **nodes** and the **edges** that connect them. Every edge carries an ordered list of JSON items from one node's output port to another node's input.

The same format is stored in `workflows.definition_json`, read by `sutra run` / `sutra validate`, sent by the editor, and kept under `workflows[].definition` in a `sutra export` backup.

```json
{
  "edges": [
    { "source": "<node id>", "sourcePort": "main", "target": "<node id>", "targetPort": 0 }
  ],
  "name": "Route orders by total",
  "nodes": [
    {
      "disabled": false,
      "id": "01936f3a-0000-7000-8000-000000000001",
      "maxTries": 3,
      "name": "Start",
      "onError": "stop",
      "parameters": {},
      "position": { "x": 0, "y": 0 },
      "retryOnFail": false,
      "timeoutMs": 0,
      "type": "manualTrigger",
      "typeVersion": 1
    }
  ],
  "version": 1
}
```

Full examples: [`engine/tests/fixtures/`](../engine/tests/fixtures/).

## Top level

| Field | Type | Required | Notes |
|---|---|---|---|
| `version` | integer | yes | Format version. This binary reads `1`; anything else is rejected. |
| `name` | string | yes | Display name. |
| `nodes` | array of [Node](#node) | yes | |
| `edges` | array of [Edge](#edge) | yes | |
| `maxConcurrency` | integer ≥ 0 | no | Runs of this workflow the daemon executes at once; more wait in the queue. `0` (default) = unlimited. Omitted when `0`. |
| `retryOnCrash` | boolean | no | When `sutra serve` restarts after dying mid-run, re-run this workflow's interrupted executions as new ones (same mode, start node and trigger items, `retryOf` set). Executions are always marked `INTERRUPTED` either way. Omitted when `false`. |
| `saveSuccessfulExecutions` | `"all"` \| `"errorsOnly"` \| `"none"` | no | Which `cron` and `webhook` executions are kept once finished: `all` (default), `errorsOnly` (successful ones are deleted with their node data), `none` (every one is deleted). Manual and test runs are always kept. Everything kept is still pruned by `SUTRA_EXECUTIONS_MAX_AGE_DAYS` (default 14) and `SUTRA_EXECUTIONS_MAX_COUNT` (default 10000), checked hourly. Omitted when `all`. |
| `errorWorkflow` | string | no | Id of a workflow to start (at its `errorTrigger`, mode `error`) when a `cron` or `webhook` execution of this one fails. Omitted when empty. |
| `alerts` | boolean | no | `false` keeps this workflow's failures out of the failure alerts set in Settings → Alerts. Omitted when `true`. |
| `notes` | array of [Note](#note) | no | Sticky notes on the editor canvas. Stored and round-tripped, never executed. Omitted when empty. |

## Node

| Field | Type | Default | Notes |
|---|---|---|---|
| `id` | string | required | Unique in the workflow. UUIDv7 when created by sutra. Edges refer to nodes by id. |
| `name` | string | required | Unique in the workflow. Expressions refer to nodes by name: `$node["Name"]`. |
| `type` | string | required | Node type from the registry, e.g. `manualTrigger`, `if`, `httpRequest`. |
| `typeVersion` | integer | `1` | Version of that node type's parameter schema. |
| `parameters` | object | `{}` | Type-specific; checked against the node's schema by the validator, not the parser. |
| `position` | `{x, y}` integers | `{0, 0}` | Editor canvas position. |
| `disabled` | boolean | `false` | Disabled nodes pass their input through untouched. |
| `retryOnFail` | boolean | `false` | Retry the node on failure, up to `maxTries` attempts in total. |
| `maxTries` | integer ≥ 1 | `3` | |
| `timeoutMs` | integer ≥ 0 | `0` | Per-attempt timeout; `0` means none. |
| `notes` | string | `""` | Free text shown in the editor's node settings; the engine ignores it. |
| `onError` | `"stop"` \| `"continue"` \| `"errorPort"` | `"stop"` | `stop` fails the execution; `continue` passes the input on; `errorPort` sends failed items out of the `error` port. |

### `scheduleTrigger` parameters

Fires the workflow while it is active. Give `cron` or `interval`:

| Parameter | Type | Default | Notes |
|---|---|---|---|
| `cron` | string | — | 5 fields (`min hour dom mon dow`) or 6 (seconds first). Names (`MON-FRI`, `JAN`), ranges, lists and `*/n` steps. |
| `timezone` | IANA name | `"UTC"` | Wall-clock zone for `cron`, e.g. `"Asia/Kolkata"`. |
| `interval` | integer ≥ 1 | — | Seconds between runs, counted from activation; wins over `cron`. |
| `missedRuns` | `"skip"` \| `"runOnce"` | `"skip"` | Slots missed while sutra was down: `runOnce` runs once at startup, however many were missed. |

Across DST, a time skipped by the gap (02:30 on spring-forward) fires at the end of the gap; a time repeated by the overlap fires once, the first time, and the repeated hour does not fire again. The trigger emits one item `{"timestamp": "<fire time, UTC ISO-8601>"}`. When the execution queue is full the run is skipped and logged as `MISSED`.

### `webhookTrigger` parameters

Answers HTTP requests at `/webhook/<workflow id>/<path>` while the workflow is active, and at `/webhook-test/<workflow id>/<path>` for 120 s after `POST /api/v1/workflows/{id}/webhook-test` (mode `test`, saved definition, active or not).

| Parameter | Type | Default | Notes |
|---|---|---|---|
| `path` | string | — (required) | Slug segments; `:name` captures one segment into `params`, e.g. `"users/:id"`. A static segment beats a `:param`. |
| `method` | string or list | `"POST"` | `GET`, `POST`, `PUT`, `PATCH`, `DELETE`, `HEAD`, `OPTIONS`. |
| `responseMode` | `"immediately"` \| `"lastNode"` \| `"responseNode"` | `"immediately"` | `immediately`: 200 `{"executionId"}`. `lastNode`: the first item's json of the node that finished last. `responseNode`: what the first `respondToWebhook` to run says, sent as soon as it runs; if none runs, the `lastNode` reply once the execution ends. Waiting replies time out with 504 after 30 s (the execution keeps running); a failed execution is 500 `execution_failed` with its `executionId`. |
| `rawBody` | boolean | `false` | Keep the body as a string instead of parsing JSON / form bodies. |
| `headerAuth` | `{name, value}` | — | The request header `name` must equal `value`, else 401. |
| `hmac` | `{header, secret}` | — | The header must hold the hex HMAC-SHA256 of the raw body (`sha256=` prefix allowed), else 401. |

The trigger emits one item `{headers, params, query, body}`: header names lower-case, `body` parsed when the `Content-Type` is JSON or `application/x-www-form-urlencoded`, otherwise a string (non-UTF-8 bytes become U+FFFD). No matching route is 404; a full execution queue is 503 with `Retry-After`. Two webhookTriggers in one workflow with the same path shape and an overlapping method make activation fail with 409.

### `formTrigger` parameters

A form page at `/form/<workflow id>/<path>` while the workflow is active, and at `/form-test/<workflow id>/<path>` while the editor listens for a test event. It is plain server-rendered HTML with no script, in the editor's colors, dark when the system is. `GET` shows the form; `POST` submits it.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `path` | string | required | Slug after the workflow id, like `webhookTrigger`'s. |
| `title`, `description` | string | `"Form"`, none | Shown above the fields. |
| `fields` | array | required | `{label, name?, type?, required?, placeholder?, options?}`. `type`: `text` (default), `email`, `number`, `textarea`, `select` (needs `options`, a list of strings), `checkbox`, `date`, `file`. The item key is `name`, else `label`; two fields with one key fail activation. |
| `responseMode` | `"onSubmit"` \| `"lastNode"` \| `"responseNode"` | `"onSubmit"` | `onSubmit`: answer at once. `lastNode`: answer when the execution ends (an error page if it failed). `responseNode`: the first `respondToWebhook` answers, as for webhooks. |
| `respondWith` | `"message"` \| `"redirect"` | `"message"` | After a submission: a page with `responseMessage` (default "Thanks, your response was recorded."), or 303 to `redirectUrl` (http or https). |
| `basicAuth` | `{user, password}` | none | The page and submissions need HTTP basic auth. |
| `honeypot` | boolean | `true` | A hidden field people never see; a submission that fills it in gets the thank-you reply and runs nothing. |
| `maxFileSizeMb` | number | `5` | Per uploaded file. The server's request limit (16 MiB) still caps the whole submission. |

A submission is checked on the server too: required fields, email shape, numbers, dates (`YYYY-MM-DD`), select options and file size. A failing one comes back with the messages and the typed values. Each client IP may submit 10 times a minute across all forms (429 after). The trigger emits one item, field key to value: strings, a number (or `null` when empty), `true`/`false` for checkboxes, and for files `{fileName, mimeType, size, data}` with `data` base64 (`null` when none was chosen).

### `chatTrigger` parameters

A chat page at `/chat/<workflow id>/<path>` while the workflow is active, and at `/chat-test/<workflow id>/<path>` while the editor listens (the editor's **Chat** panel uses it). Each message runs the workflow with one item `{sessionId, message}`; `sessionId` is random per browser (kept in `localStorage` with the conversation, until **New chat**), so pass it to an `aiAgent`'s `sessionId` to give each visitor their own memory. The reply is what the first `respondToChat` says as soon as it runs; if none runs, the first item of the node that finished last: its `text` (an `aiAgent`'s answer), `output` or `message`, else the item as JSON. Replies wait up to 120 s; the reply is sent whole, not streamed.

| Key | Type | Default | Meaning |
|---|---|---|---|
| `path` | string | required | Slug after the workflow id, like `webhookTrigger`'s. |
| `title`, `welcomeMessage` | string | `"Chat"`, none | The page heading and the first bubble. |
| `basicAuth` | `{user, password}` | none | The page and messages need HTTP basic auth. |
| `allowedOrigins` | string | none | Space-separated origins (`https://shop.example`) allowed to embed the page in a frame, or `*`; without it only sutra's own pages can. |

To embed it, add `<script src="https://<sutra>/chat/<workflow id>/<path>?widget"></script>` to a page on an allowed origin: a corner button opens the chat in a frame. Messages are `POST` `{"sessionId": "…", "message": "…"}` (JSON, up to 64 KiB) answered with `{"reply": "…"}` or `{"error": {code, message}}`; each client IP may send 30 a minute across all chats (429 after). See [`examples/chat-agent.json`](../examples/chat-agent.json).

### `respondToChat` parameters

`message` (string, usually `{{ $json.text }}`), resolved against the first input item, is the chat's reply `{reply}`. The node passes its input through; only the first `respondToChat` (or `respondToWebhook`) in an execution answers.

### `respondToWebhook` parameters

| Parameter | Type | Default | Notes |
|---|---|---|---|
| `status` | integer | `200` | 100–599. |
| `headers` | object | `{}` | Response headers. |
| `respondWith` | `"firstItem"` \| `"allItems"` \| `"text"` \| `"json"` | `"firstItem"` | `firstItem`: the first input item's json. `allItems`: an array of every input item's json. `text` / `json`: `body`. |
| `body` | any | — | Used by `text` (a non-string is JSON-encoded) and `json`. |
| `contentType` | string | `text/plain; charset=utf-8` for `text`, else `application/json` | |

Resolved against the first input item; the node passes its input through. Only for `responseMode: "responseNode"`: the caller gets the reply as soon as the node runs while the execution continues. Only the first `respondToWebhook` in an execution answers; later ones log a warning and do nothing.

### Expressions

Any string inside `parameters` may contain `{{ … }}` JavaScript, evaluated per input item in a QuickJS sandbox (no I/O, 32 MiB, 5 s per node run), in strict mode. Bindings are read-only and deep-frozen, so writing to them throws a `TypeError`:

| Binding | Value |
| --- | --- |
| `$json`, `$binary`, `$itemIndex` | the current item's JSON, binary metadata (`key`, `mimeType`, `fileName`, `size`) and index |
| `$input.all()` / `.first()` / `.last()` / `.item` | items on input 0 (`{json, binary}`) |
| `$node["Name"].json` / `.binary` / `.all()` / `.first()` / `.last()` | a node that already ran in this execution; `.json` is its first item (all output ports, in port-name order). Naming a node that has not run fails the expression. |
| `$env` | only variables listed in `SUTRA_EXPR_ENV_ALLOWLIST=FOO,BAR` (empty by default) |
| `$now`, `$today` | ISO-8601 UTC strings (now / midnight) with `.toMillis()`, fixed for the node run |
| `$execution.id`, `$execution.mode`, `$workflow.id`, `$workflow.name` | |

- A string that is exactly one `{{ }}` keeps the result's type: `"{{ 1 + 1 }}"` → `2`, `"{{ $json }}"` → the item object, `"{{ null }}"` → `null`.
- Mixed text renders a template: `"n={{ 1 + 1 }}"` → `"n=2"`; strings as-is, `null`/`undefined` as `""`, everything else as JSON.
- An error fails the node with the parameter path and source, e.g. `parameters.url: TypeError: … in {{ $json.a.b }}`.

### Manifest nodes

Types such as `github.createIssue` come from declarative JSON manifests: the ones in `nodes/*.json` are built into the binary, and `<data>/custom-nodes/*.json` are loaded when `sutra serve` or `sutra run` starts (restart to pick up changes). An invalid manifest is logged and skipped; one whose `type` already exists stops the start. Check a file with `sutra validate --manifest file.json`. The format is [`nodes/schema.json`](../nodes/schema.json):

```json
{
  "type": "acme.listUsers", "displayName": "Acme: list users", "category": "Acme", "icon": "users",
  "credentialType": "bearerToken",
  "parameters": [
    { "name": "team", "type": "string", "required": true },
    { "name": "baseUrl", "type": "string", "default": "https://api.acme.dev" }
  ],
  "request": {
    "method": "GET",
    "url": "{{ $parameter.baseUrl }}/teams/{{ encodeURIComponent($parameter.team) }}/users",
    "headers": { "X-Acme-Key": "{{ $credential.token }}" }
  },
  "pagination": { "type": "cursor", "param": "after", "next": "meta.next" },
  "output": "data"
}
```

- `parameters`: the JSON Schema of each parameter (what `/node-types` serves and the editor renders), plus `name`, `required` and `default`. With `credentialType`, the node also takes a required `credential` parameter: the id of a credential of that type.
- `request`: `httpRequest` parameters, resolved per input item. Besides the usual bindings it sees `$parameter` (the node's resolved parameters, with defaults) and `$credential` (the credential's decrypted data; the node's own parameters cannot see it). `null` members of `query`, `headers` and `body` objects are dropped at any depth, so unset optional parameters disappear. `bodyType` defaults to `json` when there is a `body`; `auth` defaults to the credential, applied as in `httpRequest` (OAuth2 refresh and 401 retry included); service tokens set it themselves, e.g. `{"type": "bearer", "token": "{{ $credential.token }}"}`.
- `pagination`: `cursor` puts the value at path `next` of each response into query parameter `param` until it is `null` or `""`; `page` counts `param` up from `start` (1) until a page selects no items; `"in": "body"` puts `param` in the JSON body instead of the query; `linkHeader` follows `Link: <…>; rel="next"`. At most `maxPages` (100) requests per input item.
- `output`: a dot path into the response body (`data.items`, `$.results.0`); an array becomes one item per element, a scalar `{data: …}`. Default: the whole body, one item.
- `errorPath`: for APIs that answer `200` with an error (Slack `error`, GraphQL `errors`): a value there other than `null`, `false` or `[]` fails the node.

The built-in manifests are listed in [integrations.md](integrations.md).

## Note

A sticky note on the canvas: the editor renders `text` as markdown (bold, italics, lists, links, inline code, headings).

| Field | Type | Default | Notes |
|---|---|---|---|
| `id` | string | required | Unique across nodes and notes. |
| `text` | string | `""` | Markdown. |
| `position` | `{x, y}` integers | required | Top-left corner on the canvas. |
| `size` | `{width, height}` integers ≥ 1 | `{240, 160}` | |
| `color` | `"yellow"` \| `"blue"` \| `"green"` \| `"pink"` \| `"purple"` | `"yellow"` | |

## Edge

| Field | Type | Default | Notes |
|---|---|---|---|
| `source` | string | required | Source node id. |
| `sourcePort` | string | `"main"` | Output port, see below. |
| `target` | string | required | Target node id. |
| `targetPort` | integer ≥ 0 | `0` | Input index on the target. `Merge` uses `0`, `1`, … |

### Output ports

| Port | Emitted by |
|---|---|
| `main` | Every node's normal output. |
| `true`, `false` | `if`, `dataTable` (`exists`) |
| `discarded` | `filter` |
| `case_0` … `case_N`, `fallback` | `switch` |
| `error` | Any node with `onError: "errorPort"`. |

A port that emits zero items marks its edges **skipped** (see design doc §3, *Execution semantics*).

`switch` sends each item to the first matching rule's `case_i`, or in `mode: "expression"` to `case_<output>`. An item that matches nothing goes to `fallback` when `parameters.fallback` is `true`; otherwise it is **dropped**.

`merge` runs once every input edge has resolved; if all of them were skipped, the merge is skipped too. A skipped input counts as empty:

| `mode` | Output | With skipped inputs |
|---|---|---|
| `append` (default) | Items from input 0, then 1, … | Only the non-skipped inputs' items. |
| `joinByKey` | One item per pair where input 0's `input1Field` equals input 1's `input2Field` (dot paths), merged with input 1 winning on clashing keys. A missing or null key never matches. `join: "left"` also keeps unmatched input 0 items. | `inner` (default): empty. `left`: input 0 unchanged. |
| `waitForAll` | Input 0 unchanged. | Input 0, or nothing if it was skipped. |

### Flow control nodes

| Node | Parameters | Behaviour |
|---|---|---|
| `filter` | `combine`, `conditions` (as `if`) | Matching items out of `main`, the rest out of `discarded`. |
| `wait` | `amount` (default `1`) + `unit` (`seconds` default, `minutes`, `hours`, `days`), or `until` (ISO date / epoch ms; wins) | Sleeps, then passes its input on. Resolved on the first item. Runs on its own thread, not a pool worker. A wait lives in memory: a restart interrupts it (`retryOnCrash` re-runs the execution). |
| `stopAndError` | `message` | Fails with `message` (resolved on the first item); `onError` applies. |
| `noOp` | | Passes its input on. |
| `executeWorkflow` | `workflowId` (required), `batchSize` (default `0` = all at once), `waitForCompletion` (default `true`) | Runs the stored workflow from its `executeWorkflowTrigger` (else its `manualTrigger`) with the input items as trigger items, one run per `batchSize` items, in order: a loop without cycles (see [`examples/loop.json`](../examples/loop.json)). Outputs the items of the sub-run's last node to finish with output. A failed sub-run fails the node with its error and execution id. Sub-runs are executions with mode `subworkflow`; nesting stops at 10. With `waitForCompletion: false` the runs are only queued (`sutra serve`; a full queue fails the node) and the node passes its input on; a workflow that starts itself this way keeps running until it is deactivated. Under `sutra run`, `workflowId` is a workflow file path relative to the running file. |
| `executeWorkflowTrigger` | `inputSchema` (JSON Schema of an object, optional), `exposeViaMcp` (default `false`), `description` | Trigger that receives `executeWorkflow`'s items. `inputSchema` describes the item it takes; `aiAgent` gives it to the model when this workflow is one of its tools. With `exposeViaMcp` the workflow is also a tool of the server's MCP endpoint, described by `description` ([sutra as an MCP server](integrations.md#sutra-as-an-mcp-server)). |
| `aiAgent` | `provider` (`anthropic` default, `openai` or any OpenAI-compatible server, `ollama`), `credential` (`anthropicApiKey` / `openaiApiKey`; none for Ollama), `model`, `prompt` (both required), `systemPrompt`, `tools` [{`workflowId`, `name`, `description`}], `maxIterations` (default `10`), `maxTokens` (per model call, default `1024`), `maxTotalTokens` (per item, default `100000`), `temperature`, `toolTimeoutMs` (default `60000`), `sessionId`, `memoryTable` (default `agent memory`), `mcpServers` [{`credential` (`mcpServer`), `tools` (names; default all)}], `baseUrl` | Per input item, an LLM answers `prompt`, calling tools in a loop until it replies without one. A tool is a stored workflow: the model sees its `name` (default: the workflow's name), `description` and the `inputSchema` of its `executeWorkflowTrigger`; a call runs it like `executeWorkflow` with the arguments as its one item, and the output items go back as the result. A failed, timed-out or unknown tool goes back to the model as an error result instead of failing the node; running out of `maxIterations` model calls or `maxTotalTokens` fails it. With `sessionId`, the conversation is kept in a Data Table (`sessionId`, `messages`; made on first use), last 50 messages. Outputs `{text, toolCalls: [{iteration, id, name, input, output \| error, durationMs}], iterations, usage: {inputTokens, outputTokens}, sessionId?}`. MCP servers in `mcpServers` add their tools too, as the server describes them ([MCP servers](integrations.md#mcp-servers)). See [`examples/support-agent.json`](../examples/support-agent.json). |
| `mcp` | `credential` (`mcpServer`, required), `operation` (`callTool` default, `listTools`), `tool`, `arguments` (object) | Calls tools on an MCP server over Streamable HTTP ([MCP servers](integrations.md#mcp-servers)). `listTools`: one item per tool `{name, description, inputSchema}`. `callTool`: per input item, one call over one session; outputs `{text, content, structuredContent?}`, and a tool answering `isError` fails the node. |
| `errorTrigger` | | Trigger of an error workflow (top-level `errorWorkflow`). Its one item: `{execution: {id, mode, error, lastNodeExecuted}, workflow: {id, name}}`. |

### Data shaping nodes

Field names are dot paths (`a.b.0`). Unless noted, parameters are resolved on the first item.

| Node | Parameters | Behaviour |
|---|---|---|
| `sort` | `fields` `[{field, order: asc\|desc}]`, or `type: random` | Stable sort; a missing field sorts first. |
| `limit` | `maxItems` (default `1`), `keep` (`first` default, `last`) | Keeps that many items from that end. |
| `removeDuplicates` | `compare` (`allFields` default, `selectedFields` with `fields`) | Keeps the first item of each duplicate set. |
| `aggregate` | `groupBy` (fields, default none = all items), `fields` `[{field, operation, as, separator}]` | One item per group, in first-seen order, with the group values and each result at `as` (default `<operation>_<field>`). `count` counts non-null values (every item without `field`); `sum`, `min`, `max`, `average` use numbers only; `concatenate` joins with `separator` (default `, `); `collect` lists the non-null values. |
| `splitOut` | `field` (required), `destination`, `keepOtherFields` | One item per element of the array at `field` (a single value counts as one; a missing field gives none). Object elements are merged into the item; other values go to `destination` (default: the field's last segment). |
| `dateTime` | `operation`, `value` (ISO date or epoch ms, default now), `outputField` (default `data`) | Per item. `format`: in `timezone` (IANA, default `UTC`) with a [chrono format](https://en.cppreference.com/w/cpp/chrono/zoned_time/formatter) (`format`, default `%FT%T%Ez`, so a bare `timezone` converts). `parse`: the string `value` by `format` (default `%F %T`) in `timezone`. `add` / `subtract`: `amount` `unit` (`milliseconds` to `weeks`, default `days`). `diff`: `endValue - value` in `unit`. Dates come out as UTC ISO strings. |
| `crypto` | `action`, `value`, `outputField` (default `data`) | Per item. `hash` / `hmac` (`secret`) with `algorithm` (`md5`, `sha1`, `sha256` default, `sha512`) in `encoding` (`hex` default, `base64`); `base64Encode`, `base64Decode` (text only); `uuid` (v7); `randomBytes` (`length`, default 16, in `encoding`). |
| `html` | `value` (HTML), `extract`: list of `{key, selector, returnValue, attribute, returnArray}`, `outputField` (default `data`) | Per item. CSS selectors; `returnValue` is `text` (default), `html` (inner) or `attribute`. One match unless `returnArray`; no match gives `null`. |
| `xml` | `mode` (`toJson` default, `toXml`), `value`, `outputField` (default `data`) | Per item. Attributes become `@name`, mixed text `#text`, repeated children arrays; a text-only element is a string. `toXml` takes a one-key object as the root, otherwise wraps in `<root>`. |
| `mqtt` | `credential` (`mqtt`, as `mqttTrigger`), `topic` (no wildcards), `payload` (a string as is, anything else as JSON), `qos` (`0` default, `1`: waits for the broker's PUBACK), `retain` (default false) | Per item, publishes over one connection per run; outputs `{topic, qos, retain, bytes}`. |
| `sendEmail` | `credential` (`smtp`, `google` or Gmail `oauth2`), `from`, `to`, `cc`, `bcc` (comma-separated), `replyTo`, `subject`, `text`, `html`, `attachments`: list of `{fileName, mimeType, content}` with base64 `content` | One email per item; outputs `{messageId, accepted}`. Text and html together send multipart/alternative. A rejected recipient, failed login or message over 25 MB fails the item. |
| `gmailTrigger` | `credential` (`google`), `query` (Gmail search, e.g. `in:inbox from:alice`), `pollMinutes` (default 1) | Trigger. While the workflow is active the server polls when it is activated, edited or the server starts, then every `pollMinutes`, and starts a run with one item per new matching message (Gmail `format=full`). Its cursor (the last Gmail history id) is kept in the `settings` table, so a restart neither replays nor skips mail; the first poll only sets it (at activation, so mail from then on counts). Run by hand it acts as a manual trigger. |
| `imapTrigger` | `credential` (`imap`: `host`, `port`, `security` `tls` (default, port 993) / `starttls` / `none` (port 143), `user`, `password`, or `oauth2Credential` for XOAUTH2), `mailbox` (default `INBOX`), `search` (IMAP SEARCH keys, e.g. `UNSEEN FROM "alice"`), `markAsRead` (default false), `downloadAttachments` (default false), `pollMinutes` (default 1) | Trigger. Polled like `gmailTrigger`, for Fastmail, Outlook, self-hosted mail, Proton Bridge or any other IMAP server; one item per new matching message, oldest first and at most 50 a poll: `{uid, mailbox, messageId, date, from, to, cc, replyTo, subject, text, html, attachments}`, each attachment `{fileName, mimeType, size, contentId?}` plus base64 `content` with `downloadAttachments` (the shape `sendEmail` takes). Its cursor (the mailbox's UIDVALIDITY and the last UID) is kept in `settings`; the first poll, or one after the mailbox was recreated, only sets it. Mail is left unread unless `markAsRead`. |
| `mqttTrigger` | `credential` (`mqtt`: `url` `mqtt://host` (port 1883) or `mqtts://host` (port 8883, verified against the system CAs or `--ca-file`), `clientId`, `user`, `password`), `topic` (a filter: `+` is one level, `#` the rest), `qos` (`0` default, `1`) | Trigger. While the workflow is active the server keeps one connection per credential, shared by every `mqttTrigger` that uses it, and reconnects after a drop (1 s doubling to 60 s). One run per matching message, with one item `{topic, payload, qos, retain}`; `payload` is parsed when it is JSON (`{"temperature": 31}`, `42`) and otherwise the text. Sessions are clean: messages sent while sutra is down are not delivered later. See [`examples/mqtt-alert.json`](../examples/mqtt-alert.json). |
| `rssTrigger` | `url` (RSS 2.0 or Atom feed), `pollMinutes` (default 1) | Trigger. Polled like `gmailTrigger`; one item `{id, title, link, published, summary}` per entry not seen last time, oldest first. Its cursor (the entry ids in the feed) is kept in `settings`; the first poll only sets it. |
| `fileTrigger` | `path` (folder, relative to `SUTRA_FILES_ROOT`), `recursive` (default false), `events` (`created`, `modified`, `deleted`; default all), `glob` (on the file name, e.g. `*.pdf`), `stableMs` (default 1000), `pollSeconds` (default 5) | Trigger. Needs `SUTRA_FILES_ROOT`. Polled like `gmailTrigger` but every `pollSeconds`; one item `{event, path, name, size, modifiedAt}` per file that changed since the last poll (`deleted` has only `event`, `path`, `name`). A file modified within the last `stableMs` waits for a later poll, so a half-written upload or scan fires once, when it is done. Its cursor (each file's mtime and size) is kept in `settings`; the first poll only sets it. |
| `githubTrigger` | `credential` (`githubToken`, needs `admin:repo_hook`), `owner`, `repo`, `events` (default `["push"]`), `baseUrl` (GitHub Enterprise) | Trigger. Activating the workflow creates (or updates) a repo webhook posting to `$SUTRA_PUBLIC_URL/webhook/<workflow id>/github/<node id>` with a secret derived from the encryption key; deactivating, deleting or removing the node deletes it. Requests without a valid `X-Hub-Signature-256` get 401; GitHub's `ping` is answered without a run. The item is `{headers, params, query, body}` like `webhookTrigger`'s; the event name is in `headers.x-github-event`. |
| `telegramTrigger` | `credential` (`telegramBotToken`), `updates` (`allowed_updates`, default all but member and reaction updates), `baseUrl` | Trigger. Activation calls `setWebhook` with `$SUTRA_PUBLIC_URL/webhook/<workflow id>/telegram/<node id>` and a secret token, deactivation `deleteWebhook`. A bot has one webhook, so one active `telegramTrigger` per bot. Requests without the right `X-Telegram-Bot-Api-Secret-Token` get 401. The update is in `body`. |
| `googleSheets.readRows` | `credential` (`google`), `spreadsheetId`, `range` (default `Sheet1`), `headerRow` (default true) | One item per row, keyed by the header row (or `"0"`, `"1"`, ... without one), plus `row_number`. |
| `googleSheets.updateRow` | `credential` (`google`), `spreadsheetId`, `sheet` (default `Sheet1`), `keyColumn`, `values` (object by header name) | Per item: the first row whose `keyColumn` equals `values[keyColumn]` gets the other `values`; outputs the whole row plus `row_number`. No match fails the item. |
| `googleDrive.upload` | `credential` (`google`), `name`, `data` (base64), `mimeType`, `folderId` | Per item; outputs `{id, name, mimeType, size, webViewLink}`. |
| `postgres` | `credential` (`postgres`: host, port, database, user, password, sslMode), `operation` `executeQuery` (default) \| `insert` \| `update`; executeQuery: `query`, `queryParams` (list, bound as `$1`, `$2`, ...); insert/update: `schema` (default `public`), `table`, `values` `{column: value}`, update: `keyColumn` | Per item, on one connection per run. Every row is an item: bool, integer, float and json/jsonb columns as JSON values, NULL as null, `numeric` and every other type as Postgres prints it (timestamps in UTC, ISO). insert and update return the written rows; a statement with no rows yields `{rowCount}`. Values are always bound as parameters, never put into the SQL text. Stopping the execution cancels the running query. |
| `mysql` | `credential` (`mysql`: host, port, database, user, password, sslMode `disable` \| `prefer` (default) \| `require` \| `verify-full`), `operation` `executeQuery` (default) \| `insert` \| `update`; executeQuery: `query`, `queryParams` (list, bound to the `?` placeholders in order); insert/update: `table`, `values` `{column: value}`, update: `keyColumn` | MySQL 8 or MariaDB, over TCP (`localhost` too), per item on one connection per run. Every row is an item: integer and float columns as JSON numbers (BOOL is TINYINT, so `1`/`0`), JSON columns parsed (MariaDB's too), binary columns (BLOB, BINARY, BIT) as base64, NULL as null, DECIMAL and dates as MySQL prints them (session time zone UTC). MySQL has no `RETURNING`, so insert and update yield `{rowCount, insertId}`, as does any statement without rows. Values go through a prepared statement, never into the SQL text. Stopping the execution kills the running query. `verify-full` checks the certificate's CA and host name, except on 127.0.0.1 / ::1; MariaDB 11.4+ self-signed certificates pass it through the server's password-based proof. |
| `dataTable` | `table` (id or name), `operation` `insert` (default) \| `upsert` \| `get` \| `update` \| `delete` \| `exists`; insert/upsert/update: `values` `{column: value}`; get/update/delete/exists: `filterColumn`, `filterValue` (get without them: every row); get: `limit` (default 100) | A Data Table in sutra's own database (Tables page, `/api/v1/data-tables`), per item. Values are checked against their column type (`string`, `number`, `boolean`, `date`, `json`); numeric and `true`/`false` strings are converted. Rows come out as `{id, createdAt, updatedAt, <column>: value}`: the row written, the rows read, updated or deleted. upsert matches on the table's unique column and merges into that row, or inserts. `exists` sends the input item to the `true` or `false` port, for skipping what a workflow has already seen. Writes are serialized, so concurrent runs upserting one key make one row. Limits: `dataTables.maxRows` rows per table (default 100000) and `dataTables.maxBytes` across all tables (default 256 MiB), in the settings table. Not available with `sutra run --no-persist`. |

### `httpRequest` parameters

| Parameter | Default | Notes |
|---|---|---|
| `method` | `GET` | `GET HEAD POST PUT PATCH DELETE OPTIONS`. |
| `url` | required | `http` or `https` only, also for redirects. |
| `query`, `headers` | `{}` | Objects; query values are URL-encoded and appended. |
| `bodyType` | `none` | `json` (sends `body`), `form-urlencoded` / `multipart` (fields of `body`), `raw` (`body` as text, with `contentType`), `binary` (`body` is base64, sent decoded, with `contentType`). |
| `auth` | `{"type": "none"}` | `basic` (`user`, `password`), `bearer` (`token`), `aws` (SigV4: `accessKeyId`, `secretAccessKey`, `region` default `us-east-1`, `service` default `s3`) or `credential` (`credential`: a vault credential id; `bearerToken`, `githubToken`, `oauth2`, `httpBasic`, `httpHeader`; the service types in [integrations.md](integrations.md) are for manifest nodes; an `oauth2` token is refreshed when due and once more after a 401). Needs `sutra serve`. |
| `timeoutMs` | `0` | Whole request; `0` = none. |
| `followRedirects` | `true` | Up to 10 hops. |
| `responseFormat` | `json` | `json`, `text`, `xml` (parsed like the `xml` node: `{root: …}`, attributes as `@name`), or `binary` (base64 in `data`). A non-object body is wrapped as `{"data": …}`. |
| `fullResponse` | `false` | Output `{statusCode, headers, body}` instead. |
| `batch` | `false` | `true`: one request in total, with the first item's values. Default: one per item. |
| `maxResponseBytes` | 50 MB | Larger responses fail the node. |
| `maxTries` | `1` | Retries connect errors, 429 and 5xx with exponential backoff and full jitter (`retryBaseMs`, default 1000, capped at 30 s). 429/503 honour `Retry-After` (capped at 60 s). |
| `retryNonIdempotent` | `false` | Allow retrying `POST` and `PATCH`. |

A status of 400 or above fails the node, after retries.

### `readWriteFile` parameters

Needs `SUTRA_FILES_ROOT`: every `path` is relative to it (or absolute inside it), and a path that leaves it, through `..` or a symlink, fails the node. One operation per input item.

| Parameter | Default | Notes |
|---|---|---|
| `operation` | `read` | `read`, `write`, `append` or `list`. |
| `path` | required | The file, or the folder for `list`. |
| `encoding` | `text` | `read`: `text` (fails on a file that is not UTF-8) or `base64`. `write` / `append`: whether `data` is text or base64. |
| `data` | `""` | What `write` and `append` write; a non-string value is written as JSON. Missing folders are created. |

`read` outputs `{path, name, type, size, modifiedAt, data}`; `write` and `append` the same without `data`; `list` one such item per entry of the folder, without `data`.

### `executeCommand` parameters

> **Security:** this node runs any program as the sutra process's user, so whoever can edit a workflow can run code on the host. Set `SUTRA_DISABLE_EXECUTE_COMMAND=1` to turn it off; the Docker image sets it. See [security.md](security.md).

One run per input item, each output item `{stdout, stderr, exitCode, signal, durationMs, truncated}`. `exitCode` is null when the process was killed by `signal`; a non-zero exit does not fail the node.

| Parameter | Default | Notes |
|---|---|---|
| `command` | required | Program, looked up on `PATH`. Run directly, without a shell. |
| `args` | `[]` | Argument list; non-strings are JSON-encoded. |
| `shell` | `false` | `true`: run `command` with `/bin/sh -c`; `args` become `$1`, `$2`, … |
| `cwd` | inherited | Working directory. |
| `env`, `envMode` | `{}`, `merge` | `merge` adds `env` to sutra's environment (`null` removes a variable); `replace` uses only `env`. |
| `stdin` | none | Text written to the process's stdin, e.g. `"{{ $json.body }}"`. Without it, stdin is `/dev/null`. |
| `maxOutputBytes` | 10 MB | Per stream; output past it is dropped and `truncated` set. |

The node's `timeoutMs` setting, or cancelling the execution, sends `SIGTERM` to the process and everything it started, then `SIGKILL` 2 s later.

### `code` parameters

`code` is the body of a JavaScript function, run in the expression sandbox (strict mode, the same `$` bindings, 32 MiB). The sandbox timeout is the node's `timeoutMs` (default 5 s, at most 60 s). `{{ }}` in `code` is plain JavaScript, not an expression; validation reports its syntax errors instead.

| Parameter | Default | Notes |
|---|---|---|
| `code` | required | Function body; must `return` the output. |
| `mode` | `runOnceForAllItems` | `runOnceForAllItems`: runs once with `items` (a mutable array of `{json, binary}`). `runOnceForEachItem`: runs per input item with `$json` bound (frozen: return `{...$json, x: 1}`); outputs are paired to their item. |

Return `[{json: {...}}, ...]`, `[{...}, ...]` (wrapped as `{json}`) or one object; anything else fails the node. `console.log/info/debug/warn/error` lines are kept on the node run (1 MB in total, then dropped).

## Rules

- **Strict:** unknown fields, wrong types and duplicate node ids or names are rejected. Each error names its JSON path, e.g. `nodes[3].name: duplicate node name "Merge" (also nodes[0])`.
- **Parser vs validator:** the parser only checks structure. Graph checks (cycles, edges pointing at unknown nodes or ports, unknown node types, missing required parameters) are done by `sutra validate`.
- **Canonical form:** sutra always writes every field, sorts object keys (including inside `parameters`), indents with 2 spaces and ends with a newline. A file in canonical form survives a parse → write round-trip byte-for-byte, so exported workflows diff cleanly in git.
