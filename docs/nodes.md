# Node reference

Generated from the node registry by `sutra node-types | python3 scripts/gen-node-docs.py`; do not edit by hand. Integration nodes (GitHub, Slack, …) are in [integrations.md](integrations.md); the common node fields and expressions are in [workflow-format.md](workflow-format.md).

| Node | Trigger | Inputs | Output ports |
|---|---|---|---|
| [`code`](#code) |  | 1 | `main` |
| [`executeCommand`](#executecommand) |  | 1 | `main` |
| [`httpRequest`](#httprequest) |  | 1 | `main` |
| [`if`](#if) |  | 1 | `true`, `false` |
| [`manualTrigger`](#manualtrigger) | yes | 0 | `main` |
| [`merge`](#merge) |  | any number | `main` |
| [`respondToWebhook`](#respondtowebhook) |  | 1 | `main` |
| [`scheduleTrigger`](#scheduletrigger) | yes | 0 | `main` |
| [`setFields`](#setfields) |  | 1 | `main` |
| [`switch`](#switch) |  | 1 | `fallback`, `case_0` … `case_N` |
| [`webhookTrigger`](#webhooktrigger) | yes | 0 | `main` |

## code

| Parameter | Type | Required |
|---|---|---|
| `code` | string | yes |
| `mode` | `"runOnceForAllItems"` \| `"runOnceForEachItem"` |  |

Behaviour: [workflow-format.md](workflow-format.md#code-parameters).

## executeCommand

| Parameter | Type | Required |
|---|---|---|
| `args` | array |  |
| `command` | string | yes |
| `cwd` | string |  |
| `env` | object |  |
| `envMode` | `"merge"` \| `"replace"` |  |
| `maxOutputBytes` | integer |  |
| `shell` | boolean |  |
| `stdin` | any |  |

Behaviour: [workflow-format.md](workflow-format.md#executecommand-parameters).

## httpRequest

| Parameter | Type | Required |
|---|---|---|
| `auth` | object {`credential`, `password`, `token`, `type`, `user`} |  |
| `batch` | boolean |  |
| `body` | any |  |
| `bodyType` | `"none"` \| `"json"` \| `"form-urlencoded"` \| `"multipart"` \| `"raw"` |  |
| `contentType` | string |  |
| `followRedirects` | boolean |  |
| `fullResponse` | boolean |  |
| `headers` | object |  |
| `maxResponseBytes` | integer |  |
| `maxTries` | integer |  |
| `method` | `"GET"` \| `"HEAD"` \| `"POST"` \| `"PUT"` \| `"PATCH"` \| `"DELETE"` \| `"OPTIONS"` |  |
| `query` | object |  |
| `responseFormat` | `"json"` \| `"text"` \| `"binary"` |  |
| `retryBaseMs` | integer |  |
| `retryNonIdempotent` | boolean |  |
| `timeoutMs` | integer |  |
| `url` | string | yes |

Behaviour: [workflow-format.md](workflow-format.md#httprequest-parameters).

## if

| Parameter | Type | Required |
|---|---|---|
| `combine` | `"and"` \| `"or"` |  |
| `conditions` | array of object {`left`, `operator`, `right`, `type`} | yes |

Behaviour: [workflow-format.md](workflow-format.md#output-ports).

## manualTrigger

No parameters.

## merge

| Parameter | Type | Required |
|---|---|---|
| `input1Field` | string |  |
| `input2Field` | string |  |
| `join` | `"inner"` \| `"left"` |  |
| `mode` | `"append"` \| `"joinByKey"` \| `"waitForAll"` |  |

Behaviour: [workflow-format.md](workflow-format.md#output-ports).

## respondToWebhook

| Parameter | Type | Required |
|---|---|---|
| `body` | any |  |
| `contentType` | any |  |
| `headers` | any |  |
| `respondWith` | `"firstItem"` \| `"allItems"` \| `"text"` \| `"json"` |  |
| `status` | any |  |

Behaviour: [workflow-format.md](workflow-format.md#respondtowebhook-parameters).

## scheduleTrigger

| Parameter | Type | Required |
|---|---|---|
| `cron` | string |  |
| `interval` | integer |  |
| `missedRuns` | `"skip"` \| `"runOnce"` |  |
| `timezone` | string |  |

Behaviour: [workflow-format.md](workflow-format.md#scheduletrigger-parameters).

## setFields

| Parameter | Type | Required |
|---|---|---|
| `fields` | array of object {`name`, `type`, `value`} |  |
| `keepOnlySet` | boolean |  |
| `remove` | array of string |  |
| `rename` | array of object {`from`, `to`} |  |

## switch

| Parameter | Type | Required |
|---|---|---|
| `fallback` | boolean |  |
| `mode` | `"rules"` \| `"expression"` |  |
| `output` | any |  |
| `rules` | array of object {`combine`, `conditions`} |  |

Behaviour: [workflow-format.md](workflow-format.md#output-ports).

## webhookTrigger

| Parameter | Type | Required |
|---|---|---|
| `headerAuth` | object {`name`, `value`} |  |
| `hmac` | object {`header`, `secret`} |  |
| `method` | any |  |
| `path` | string | yes |
| `rawBody` | boolean |  |
| `responseMode` | `"immediately"` \| `"lastNode"` \| `"responseNode"` |  |

Behaviour: [workflow-format.md](workflow-format.md#webhooktrigger-parameters).
