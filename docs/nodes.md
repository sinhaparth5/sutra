# Node reference

Generated from the node registry by `sutra node-types | python3 scripts/gen-node-docs.py`; do not edit by hand. Integration nodes (GitHub, Slack, …) are in [integrations.md](integrations.md); the common node fields and expressions are in [workflow-format.md](workflow-format.md).

| Node | Trigger | Inputs | Output ports |
|---|---|---|---|
| [`aggregate`](#aggregate) |  | 1 | `main` |
| [`aiAgent`](#aiagent) |  | 1 | `main` |
| [`bluesky.createPost`](#bluesky.createpost) |  | 1 | `main` |
| [`chatTrigger`](#chattrigger) | yes | 0 | `main` |
| [`code`](#code) |  | 1 | `main` |
| [`crypto`](#crypto) |  | 1 | `main` |
| [`dataTable`](#datatable) |  | 1 | `main`, `true`, `false` |
| [`dateTime`](#datetime) |  | 1 | `main` |
| [`errorTrigger`](#errortrigger) | yes | 0 | `main` |
| [`executeCommand`](#executecommand) |  | 1 | `main` |
| [`executeWorkflow`](#executeworkflow) |  | 1 | `main` |
| [`executeWorkflowTrigger`](#executeworkflowtrigger) | yes | 0 | `main` |
| [`fileTrigger`](#filetrigger) | yes | 0 | `main` |
| [`filter`](#filter) |  | 1 | `main`, `discarded` |
| [`formTrigger`](#formtrigger) | yes | 0 | `main` |
| [`githubTrigger`](#githubtrigger) | yes | 0 | `main` |
| [`gmailTrigger`](#gmailtrigger) | yes | 0 | `main` |
| [`googleDrive.upload`](#googledrive.upload) |  | 1 | `main` |
| [`googleSheets.readRows`](#googlesheets.readrows) |  | 1 | `main` |
| [`googleSheets.updateRow`](#googlesheets.updaterow) |  | 1 | `main` |
| [`html`](#html) |  | 1 | `main` |
| [`httpRequest`](#httprequest) |  | 1 | `main` |
| [`if`](#if) |  | 1 | `true`, `false` |
| [`imapTrigger`](#imaptrigger) | yes | 0 | `main` |
| [`limit`](#limit) |  | 1 | `main` |
| [`manualTrigger`](#manualtrigger) | yes | 0 | `main` |
| [`mcp`](#mcp) |  | 1 | `main` |
| [`merge`](#merge) |  | any number | `main` |
| [`mqtt`](#mqtt) |  | 1 | `main` |
| [`mqttTrigger`](#mqtttrigger) | yes | 0 | `main` |
| [`mysql`](#mysql) |  | 1 | `main` |
| [`noOp`](#noop) |  | 1 | `main` |
| [`postgres`](#postgres) |  | 1 | `main` |
| [`readWriteFile`](#readwritefile) |  | 1 | `main` |
| [`removeDuplicates`](#removeduplicates) |  | 1 | `main` |
| [`respondToChat`](#respondtochat) |  | 1 | `main` |
| [`respondToWebhook`](#respondtowebhook) |  | 1 | `main` |
| [`rssTrigger`](#rsstrigger) | yes | 0 | `main` |
| [`scheduleTrigger`](#scheduletrigger) | yes | 0 | `main` |
| [`sendEmail`](#sendemail) |  | 1 | `main` |
| [`setFields`](#setfields) |  | 1 | `main` |
| [`sort`](#sort) |  | 1 | `main` |
| [`splitOut`](#splitout) |  | 1 | `main` |
| [`stopAndError`](#stopanderror) |  | 1 | `main` |
| [`switch`](#switch) |  | 1 | `fallback`, `case_0` … `case_N` |
| [`telegramTrigger`](#telegramtrigger) | yes | 0 | `main` |
| [`wait`](#wait) |  | 1 | `main` |
| [`webhookTrigger`](#webhooktrigger) | yes | 0 | `main` |
| [`xml`](#xml) |  | 1 | `main` |

## aggregate

| Parameter | Type | Required |
|---|---|---|
| `fields` | array of object {`as`, `field`, `operation`, `separator`} |  |
| `groupBy` | array of string |  |

## aiAgent

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string |  |
| `maxIterations` | integer |  |
| `maxTokens` | integer |  |
| `maxTotalTokens` | integer |  |
| `mcpServers` | array of object {`credential`, `tools`} |  |
| `memoryTable` | string |  |
| `model` | string | yes |
| `prompt` | string | yes |
| `provider` | `"anthropic"` \| `"openai"` \| `"ollama"` |  |
| `sessionId` | string |  |
| `systemPrompt` | string |  |
| `temperature` | number |  |
| `toolTimeoutMs` | integer |  |
| `tools` | array of object {`description`, `name`, `workflowId`} |  |

## bluesky.createPost

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `langs` | array of string |  |
| `text` | string | yes |

## chatTrigger

| Parameter | Type | Required |
|---|---|---|
| `allowedOrigins` | string |  |
| `basicAuth` | object {`password`, `user`} |  |
| `path` | string | yes |
| `title` | string |  |
| `welcomeMessage` | string |  |

## code

| Parameter | Type | Required |
|---|---|---|
| `code` | string | yes |
| `mode` | `"runOnceForAllItems"` \| `"runOnceForEachItem"` |  |

Behaviour: [workflow-format.md](workflow-format.md#code-parameters).

## crypto

| Parameter | Type | Required |
|---|---|---|
| `action` | `"hash"` \| `"hmac"` \| `"base64Encode"` \| `"base64Decode"` \| `"uuid"` \| `"randomBytes"` |  |
| `algorithm` | `"md5"` \| `"sha1"` \| `"sha256"` \| `"sha512"` |  |
| `encoding` | `"hex"` \| `"base64"` |  |
| `length` | integer |  |
| `outputField` | string |  |
| `secret` | string |  |
| `value` | any |  |

## dataTable

| Parameter | Type | Required |
|---|---|---|
| `filterColumn` | string |  |
| `filterValue` | any |  |
| `limit` | integer |  |
| `operation` | `"insert"` \| `"upsert"` \| `"get"` \| `"update"` \| `"delete"` \| `"exists"` |  |
| `table` | string | yes |
| `values` | object |  |

## dateTime

| Parameter | Type | Required |
|---|---|---|
| `amount` | any |  |
| `endValue` | any |  |
| `format` | string |  |
| `operation` | `"format"` \| `"parse"` \| `"add"` \| `"subtract"` \| `"diff"` |  |
| `outputField` | string |  |
| `timezone` | string |  |
| `unit` | `"milliseconds"` \| `"seconds"` \| `"minutes"` \| `"hours"` \| `"days"` \| `"weeks"` |  |
| `value` | any |  |

## errorTrigger

No parameters.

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

## executeWorkflow

| Parameter | Type | Required |
|---|---|---|
| `batchSize` | integer |  |
| `waitForCompletion` | boolean |  |
| `workflowId` | string | yes |

## executeWorkflowTrigger

| Parameter | Type | Required |
|---|---|---|
| `description` | string |  |
| `exposeViaMcp` | boolean |  |
| `inputSchema` | any |  |

## fileTrigger

| Parameter | Type | Required |
|---|---|---|
| `events` | array of `"created"` \| `"modified"` \| `"deleted"` |  |
| `glob` | string |  |
| `path` | string | yes |
| `pollSeconds` | integer |  |
| `recursive` | boolean |  |
| `stableMs` | integer |  |

## filter

| Parameter | Type | Required |
|---|---|---|
| `combine` | `"and"` \| `"or"` |  |
| `conditions` | array of object {`left`, `operator`, `right`, `type`} | yes |

## formTrigger

| Parameter | Type | Required |
|---|---|---|
| `basicAuth` | object {`password`, `user`} |  |
| `description` | string |  |
| `fields` | array of object {`label`, `name`, `options`, `placeholder`, `required`, `type`} | yes |
| `honeypot` | boolean |  |
| `maxFileSizeMb` | number |  |
| `path` | string | yes |
| `redirectUrl` | string |  |
| `respondWith` | `"message"` \| `"redirect"` |  |
| `responseMessage` | string |  |
| `responseMode` | `"onSubmit"` \| `"lastNode"` \| `"responseNode"` |  |
| `title` | string |  |

## githubTrigger

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `events` | array of string |  |
| `owner` | string | yes |
| `repo` | string | yes |

## gmailTrigger

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `pollMinutes` | integer |  |
| `query` | string |  |

## googleDrive.upload

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `data` | string | yes |
| `folderId` | string |  |
| `mimeType` | string |  |
| `name` | string | yes |

## googleSheets.readRows

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `headerRow` | boolean |  |
| `range` | string |  |
| `spreadsheetId` | string | yes |

## googleSheets.updateRow

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `keyColumn` | string | yes |
| `sheet` | string |  |
| `spreadsheetId` | string | yes |
| `values` | object | yes |

## html

| Parameter | Type | Required |
|---|---|---|
| `extract` | array of object {`attribute`, `key`, `returnArray`, `returnValue`, `selector`} |  |
| `outputField` | string |  |
| `value` | any |  |

## httpRequest

| Parameter | Type | Required |
|---|---|---|
| `auth` | object {`accessKeyId`, `credential`, `password`, `region`, `secretAccessKey`, `service`, `token`, `type`, `user`} |  |
| `batch` | boolean |  |
| `body` | any |  |
| `bodyType` | `"none"` \| `"json"` \| `"form-urlencoded"` \| `"multipart"` \| `"raw"` \| `"binary"` |  |
| `contentType` | string |  |
| `followRedirects` | boolean |  |
| `fullResponse` | boolean |  |
| `headers` | object |  |
| `maxResponseBytes` | integer |  |
| `maxTries` | integer |  |
| `method` | `"GET"` \| `"HEAD"` \| `"POST"` \| `"PUT"` \| `"PATCH"` \| `"DELETE"` \| `"OPTIONS"` |  |
| `query` | object |  |
| `responseFormat` | `"json"` \| `"text"` \| `"xml"` \| `"binary"` |  |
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

## imapTrigger

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `downloadAttachments` | boolean |  |
| `mailbox` | string |  |
| `markAsRead` | boolean |  |
| `pollMinutes` | integer |  |
| `search` | string |  |

## limit

| Parameter | Type | Required |
|---|---|---|
| `keep` | `"first"` \| `"last"` |  |
| `maxItems` | integer |  |

## manualTrigger

No parameters.

## mcp

| Parameter | Type | Required |
|---|---|---|
| `arguments` | object |  |
| `credential` | string | yes |
| `operation` | `"callTool"` \| `"listTools"` |  |
| `tool` | string |  |

## merge

| Parameter | Type | Required |
|---|---|---|
| `input1Field` | string |  |
| `input2Field` | string |  |
| `join` | `"inner"` \| `"left"` |  |
| `mode` | `"append"` \| `"joinByKey"` \| `"waitForAll"` |  |

Behaviour: [workflow-format.md](workflow-format.md#output-ports).

## mqtt

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `payload` | any |  |
| `qos` | `0` \| `1` |  |
| `retain` | boolean |  |
| `topic` | string | yes |

## mqttTrigger

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `qos` | `0` \| `1` |  |
| `topic` | string | yes |

## mysql

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `keyColumn` | string |  |
| `operation` | `"executeQuery"` \| `"insert"` \| `"update"` |  |
| `query` | string |  |
| `queryParams` | array |  |
| `table` | string |  |
| `values` | object |  |

## noOp

No parameters.

## postgres

| Parameter | Type | Required |
|---|---|---|
| `credential` | string | yes |
| `keyColumn` | string |  |
| `operation` | `"executeQuery"` \| `"insert"` \| `"update"` |  |
| `query` | string |  |
| `queryParams` | array |  |
| `schema` | string |  |
| `table` | string |  |
| `values` | object |  |

## readWriteFile

| Parameter | Type | Required |
|---|---|---|
| `data` | any |  |
| `encoding` | `"text"` \| `"base64"` |  |
| `operation` | `"read"` \| `"write"` \| `"append"` \| `"list"` |  |
| `path` | string | yes |

## removeDuplicates

| Parameter | Type | Required |
|---|---|---|
| `compare` | `"allFields"` \| `"selectedFields"` |  |
| `fields` | array of string |  |

## respondToChat

| Parameter | Type | Required |
|---|---|---|
| `message` | string | yes |

## respondToWebhook

| Parameter | Type | Required |
|---|---|---|
| `body` | any |  |
| `contentType` | any |  |
| `headers` | any |  |
| `respondWith` | `"firstItem"` \| `"allItems"` \| `"text"` \| `"json"` |  |
| `status` | any |  |

Behaviour: [workflow-format.md](workflow-format.md#respondtowebhook-parameters).

## rssTrigger

| Parameter | Type | Required |
|---|---|---|
| `pollMinutes` | integer |  |
| `url` | string | yes |

## scheduleTrigger

| Parameter | Type | Required |
|---|---|---|
| `cron` | string |  |
| `interval` | integer |  |
| `missedRuns` | `"skip"` \| `"runOnce"` |  |
| `timezone` | string |  |

Behaviour: [workflow-format.md](workflow-format.md#scheduletrigger-parameters).

## sendEmail

| Parameter | Type | Required |
|---|---|---|
| `attachments` | array of object {`content`, `fileName`, `mimeType`} |  |
| `bcc` | string |  |
| `cc` | string |  |
| `credential` | string | yes |
| `from` | string | yes |
| `html` | string |  |
| `replyTo` | string |  |
| `subject` | string |  |
| `text` | string |  |
| `to` | string | yes |

## setFields

| Parameter | Type | Required |
|---|---|---|
| `fields` | array of object {`name`, `type`, `value`} |  |
| `keepOnlySet` | boolean |  |
| `remove` | array of string |  |
| `rename` | array of object {`from`, `to`} |  |

## sort

| Parameter | Type | Required |
|---|---|---|
| `fields` | array of object {`field`, `order`} |  |
| `type` | `"fields"` \| `"random"` |  |

## splitOut

| Parameter | Type | Required |
|---|---|---|
| `destination` | string |  |
| `field` | string | yes |
| `keepOtherFields` | boolean |  |

## stopAndError

| Parameter | Type | Required |
|---|---|---|
| `message` | string |  |

## switch

| Parameter | Type | Required |
|---|---|---|
| `fallback` | boolean |  |
| `mode` | `"rules"` \| `"expression"` |  |
| `output` | any |  |
| `rules` | array of object {`combine`, `conditions`} |  |

Behaviour: [workflow-format.md](workflow-format.md#output-ports).

## telegramTrigger

| Parameter | Type | Required |
|---|---|---|
| `baseUrl` | string |  |
| `credential` | string | yes |
| `updates` | array of string |  |

## wait

| Parameter | Type | Required |
|---|---|---|
| `amount` | number |  |
| `unit` | `"seconds"` \| `"minutes"` \| `"hours"` \| `"days"` |  |
| `until` | string |  |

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

## xml

| Parameter | Type | Required |
|---|---|---|
| `mode` | `"toJson"` \| `"toXml"` |  |
| `outputField` | string |  |
| `value` | any |  |
