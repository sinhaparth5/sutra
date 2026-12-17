# Integrations

Built-in manifest nodes (`nodes/*.json`, compiled into the binary). Each takes a `credential` parameter: the id of a vault credential of the listed type. The manifest format is in [workflow-format.md](workflow-format.md#manifest-nodes); every node here has a replayed-response test in `engine/tests/fixtures/nodes/`.

Google accounts (Gmail, Sheets, Drive, Calendar) connect with one button once the instance has its OAuth client: see [Connect with Google](integrations/google.md).

Most nodes take a `baseUrl` parameter, defaulting to the public API, for self-hosted or Enterprise servers and for tests.

| Node | Credential type (fields) | What it does |
|---|---|---|
| [`anthropic.createMessage`](#anthropiccreatemessage) | `anthropicApiKey` (`token`) | Sends messages to Claude and returns its reply. |
| [`cloudflare.createDnsRecord`](#cloudflarecreatednsrecord) | `cloudflareToken` (`token`) | Creates a DNS record. |
| [`cloudflare.purgeCache`](#cloudflarepurgecache) | `cloudflareToken` (`token`) | Purges everything, or the given files, tags, hosts or prefixes. |
| [`cloudflare.updateDnsRecord`](#cloudflareupdatednsrecord) | `cloudflareToken` (`token`) | Overwrites a DNS record by id. |
| [`discord.sendWebhookMessage`](#discordsendwebhookmessage) | `discordWebhook` (`url`: the webhook URL) | Posts to a channel through its webhook URL (the credential). |
| [`github.createComment`](#githubcreatecomment) | `githubToken` (`token`) | Comments on an issue or pull request. |
| [`github.createIssue`](#githubcreateissue) | `githubToken` (`token`) | Opens an issue in a repository. |
| [`github.listPullRequests`](#githublistpullrequests) | `githubToken` (`token`) | Lists a repository's pull requests, one item each, following every page. |
| [`gitlab.createIssue`](#gitlabcreateissue) | `gitlabToken` (`token`) | Opens an issue in a project. |
| [`gmail.getMessage`](#gmailgetmessage) | `google` (Connect with Google) | Fetches one message by id. |
| [`gmail.modifyLabels`](#gmailmodifylabels) | `google` (Connect with Google) | Adds and removes label ids on a message (INBOX, UNREAD, STARRED or a Label_... id). |
| [`gmail.searchMessages`](#gmailsearchmessages) | `google` (Connect with Google) | Lists message ids matching a Gmail search query (from:, subject:, is:unread ...), one item each. |
| [`googleCalendar.createEvent`](#googlecalendarcreateevent) | `google` (Connect with Google) | Creates an event. start and end are RFC 3339 times (2026-12-17T10:00:00+05:30). |
| [`googleCalendar.listEvents`](#googlecalendarlistevents) | `google` (Connect with Google) | Lists events between timeMin and timeMax (RFC 3339), recurring ones expanded, in start order. |
| [`googleDrive.download`](#googledrivedownload) | `google` (Connect with Google) | Downloads a file's content as base64 (data, mimeType, size). Google Docs, Sheets and Slides cannot be downloaded this way. |
| [`googleDrive.listFiles`](#googledrivelistfiles) | `google` (Connect with Google) | Lists the files in a folder, one item each. |
| [`googleSheets.appendRow`](#googlesheetsappendrow) | `google` (Connect with Google) | Appends one row of values after the last row of the table in range. |
| [`jira.createIssue`](#jiracreateissue) | `jiraApiToken` (`email`, `token`) | Creates an issue (Jira Cloud REST v2). |
| [`linear.createIssue`](#linearcreateissue) | `linearApiKey` (`token`) | Creates an issue in a team. |
| [`notion.createPage`](#notioncreatepage) | `notionToken` (`token`) | Adds a page (row) to a database. |
| [`notion.queryDatabase`](#notionquerydatabase) | `notionToken` (`token`) | Returns a database's pages, one item each, following every page. |
| [`openai.chatCompletion`](#openaichatcompletion) | `openaiApiKey` (`token`) | Chat completion on OpenAI or any OpenAI-compatible server (set baseUrl). |
| [`resend.sendEmail`](#resendsendemail) | `resendApiKey` (`token`) | Sends an email. |
| [`slack.listChannels`](#slacklistchannels) | `slackToken` (`token`) | Lists conversations, one item each, following every page. |
| [`slack.postMessage`](#slackpostmessage) | `slackToken` (`token`) | Posts a message to a channel or thread. |
| [`stripe.createCustomer`](#stripecreatecustomer) | `stripeSecretKey` (`token`) | Creates a customer. |
| [`stripe.listCharges`](#stripelistcharges) | `stripeSecretKey` (`token`) | Lists charges, newest first, one item each. |
| [`telegram.sendMessage`](#telegramsendmessage) | `telegramBotToken` (`token`) | Sends a text message from a bot. |

## anthropic.createMessage

Anthropic: create message. Sends messages to Claude and returns its reply.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `model` | string | yes |  | e.g. claude-opus-5-5 |
| `messages` | array | yes |  | [{"role": "user", "content": "..."}] |
| `system` | string |  |  |  |
| `maxTokens` | integer |  | `1024` |  |
| `temperature` | number |  |  |  |
| `baseUrl` | string |  | `"https://api.anthropic.com"` |  |

## cloudflare.createDnsRecord

Cloudflare: create DNS record. Creates a DNS record.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `zoneId` | string | yes |  |  |
| `type` | string | yes |  | A, AAAA, CNAME, TXT, MX, ... |
| `name` | string | yes |  | Record name, e.g. www.example.com |
| `content` | string | yes |  |  |
| `ttl` | integer |  | `1` | Seconds; 1 means automatic |
| `proxied` | boolean |  |  |  |
| `comment` | string |  |  |  |
| `baseUrl` | string |  | `"https://api.cloudflare.com/client/v4"` |  |

Output: `result` of the response.

## cloudflare.purgeCache

Cloudflare: purge cache. Purges everything, or the given files, tags, hosts or prefixes.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `zoneId` | string | yes |  |  |
| `purgeEverything` | boolean |  |  |  |
| `files` | array |  |  |  |
| `tags` | array |  |  |  |
| `hosts` | array |  |  |  |
| `prefixes` | array |  |  |  |
| `baseUrl` | string |  | `"https://api.cloudflare.com/client/v4"` |  |

Output: `result` of the response.

## cloudflare.updateDnsRecord

Cloudflare: update DNS record. Overwrites a DNS record by id.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `zoneId` | string | yes |  |  |
| `recordId` | string | yes |  |  |
| `type` | string | yes |  | A, AAAA, CNAME, TXT, MX, ... |
| `name` | string | yes |  | Record name, e.g. www.example.com |
| `content` | string | yes |  |  |
| `ttl` | integer |  | `1` | Seconds; 1 means automatic |
| `proxied` | boolean |  |  |  |
| `comment` | string |  |  |  |
| `baseUrl` | string |  | `"https://api.cloudflare.com/client/v4"` |  |

Output: `result` of the response.

## discord.sendWebhookMessage

Discord: send webhook message. Posts to a channel through its webhook URL (the credential).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `content` | string | yes |  |  |
| `username` | string |  |  | Overrides the webhook's name |
| `avatarUrl` | string |  |  |  |
| `embeds` | array |  |  |  |

## github.createComment

GitHub: comment. Comments on an issue or pull request.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `owner` | string | yes |  |  |
| `repo` | string | yes |  |  |
| `number` | integer | yes |  |  |
| `body` | string | yes |  |  |
| `baseUrl` | string |  | `"https://api.github.com"` | GitHub Enterprise: https://<host>/api/v3 |

## github.createIssue

GitHub: create issue. Opens an issue in a repository.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `owner` | string | yes |  |  |
| `repo` | string | yes |  |  |
| `title` | string | yes |  |  |
| `body` | string |  |  |  |
| `labels` | array |  |  |  |
| `assignees` | array |  |  |  |
| `baseUrl` | string |  | `"https://api.github.com"` | GitHub Enterprise: https://<host>/api/v3 |

## github.listPullRequests

GitHub: list pull requests. Lists a repository's pull requests, one item each, following every page.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `owner` | string | yes |  |  |
| `repo` | string | yes |  |  |
| `state` | string |  | `"open"` | One of `open`, `closed`, `all`. |
| `base` | string |  |  | Only PRs into this branch |
| `baseUrl` | string |  | `"https://api.github.com"` | GitHub Enterprise: https://<host>/api/v3 |

Follows every page (linkHeader, at most 20).

## gitlab.createIssue

GitLab: create issue. Opens an issue in a project.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `project` | string | yes |  | Project id or path, e.g. group/app |
| `title` | string | yes |  |  |
| `description` | string |  |  |  |
| `labels` | string |  |  | Comma-separated |
| `baseUrl` | string |  | `"https://gitlab.com/api/v4"` | Self-managed: https://<host>/api/v4 |

## gmail.getMessage

Gmail: get message. Fetches one message by id.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `messageId` | string | yes |  |  |
| `format` | string |  | `"full"` | One of `full`, `metadata`, `minimal`, `raw`. |
| `baseUrl` | string |  | `"https://gmail.googleapis.com/gmail/v1"` |  |

Output: the response body.

## gmail.modifyLabels

Gmail: add / remove labels. Adds and removes label ids on a message (INBOX, UNREAD, STARRED or a Label_... id).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `messageId` | string | yes |  |  |
| `addLabelIds` | array |  |  |  |
| `removeLabelIds` | array |  |  |  |
| `baseUrl` | string |  | `"https://gmail.googleapis.com/gmail/v1"` |  |

Output: the response body.

## gmail.searchMessages

Gmail: search messages. Lists message ids matching a Gmail search query (from:, subject:, is:unread ...), one item each.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `query` | string |  |  | Gmail search syntax, e.g. is:unread from:alice@example.com |
| `maxResults` | integer |  | `100` |  |
| `baseUrl` | string |  | `"https://gmail.googleapis.com/gmail/v1"` |  |

Output: `messages` of the response, one item per element.

## googleCalendar.createEvent

Google Calendar: create event. Creates an event. start and end are RFC 3339 times (2026-12-17T10:00:00+05:30).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `calendarId` | string |  | `"primary"` |  |
| `summary` | string | yes |  |  |
| `start` | string | yes |  |  |
| `end` | string | yes |  |  |
| `timeZone` | string |  |  | IANA zone, e.g. Asia/Kolkata |
| `description` | string |  |  |  |
| `location` | string |  |  |  |
| `attendees` | array |  |  | Email addresses |
| `baseUrl` | string |  | `"https://www.googleapis.com/calendar/v3"` |  |

Output: the response body.

## googleCalendar.listEvents

Google Calendar: list events. Lists events between timeMin and timeMax (RFC 3339), recurring ones expanded, in start order.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `calendarId` | string |  | `"primary"` |  |
| `timeMin` | string |  |  |  |
| `timeMax` | string |  |  |  |
| `query` | string |  |  | Free-text search |
| `baseUrl` | string |  | `"https://www.googleapis.com/calendar/v3"` |  |

Output: `items` of the response, one item per element.

## googleDrive.download

Google Drive: download file. Downloads a file's content as base64 (data, mimeType, size). Google Docs, Sheets and Slides cannot be downloaded this way.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `fileId` | string | yes |  |  |
| `baseUrl` | string |  | `"https://www.googleapis.com/drive/v3"` |  |

Output: the response body.

## googleDrive.listFiles

Google Drive: list files. Lists the files in a folder, one item each.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `folderId` | string |  | `"root"` |  |
| `baseUrl` | string |  | `"https://www.googleapis.com/drive/v3"` |  |

Output: `files` of the response, one item per element.

## googleSheets.appendRow

Google Sheets: append row. Appends one row of values after the last row of the table in range.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `spreadsheetId` | string | yes |  |  |
| `range` | string |  | `"Sheet1"` |  |
| `values` | array | yes |  | Cell values, left to right |
| `baseUrl` | string |  | `"https://sheets.googleapis.com/v4"` |  |

Output: `updates` of the response.

## jira.createIssue

Jira: create issue. Creates an issue (Jira Cloud REST v2).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<site>.atlassian.net |
| `projectKey` | string | yes |  |  |
| `summary` | string | yes |  |  |
| `issueType` | string |  | `"Task"` |  |
| `description` | string |  |  |  |

## linear.createIssue

Linear: create issue. Creates an issue in a team.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `teamId` | string | yes |  |  |
| `title` | string | yes |  |  |
| `description` | string |  |  | Markdown |
| `priority` | integer |  |  | 0 none, 1 urgent ... 4 low |
| `baseUrl` | string |  | `"https://api.linear.app"` |  |

Output: `data.issueCreate.issue` of the response. A 200 response with `errors` set fails the node.

## notion.createPage

Notion: create page. Adds a page (row) to a database.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `databaseId` | string | yes |  |  |
| `properties` | object | yes |  | Notion property values, e.g. {"Name": {"title": [{"text": {"content": "Hi"}}]}} |
| `children` | array |  |  | Page content blocks |
| `baseUrl` | string |  | `"https://api.notion.com/v1"` |  |

## notion.queryDatabase

Notion: query database. Returns a database's pages, one item each, following every page.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `databaseId` | string | yes |  |  |
| `filter` | object |  |  |  |
| `sorts` | array |  |  |  |
| `baseUrl` | string |  | `"https://api.notion.com/v1"` |  |

Follows every page (cursor, at most 50). Output: `results` of the response, one item per element.

## openai.chatCompletion

OpenAI: chat completion. Chat completion on OpenAI or any OpenAI-compatible server (set baseUrl).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `model` | string | yes |  |  |
| `messages` | array | yes |  | [{"role": "user", "content": "..."}] |
| `temperature` | number |  |  |  |
| `maxTokens` | integer |  |  |  |
| `responseFormat` | object |  |  | e.g. {"type": "json_object"} |
| `baseUrl` | string |  | `"https://api.openai.com/v1"` |  |

## resend.sendEmail

Resend: send email. Sends an email.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `from` | string | yes |  | Name <you@yourdomain.com> |
| `to` | array | yes |  |  |
| `subject` | string | yes |  |  |
| `html` | string |  |  |  |
| `text` | string |  |  |  |
| `replyTo` | string |  |  |  |
| `baseUrl` | string |  | `"https://api.resend.com"` |  |

## slack.listChannels

Slack: list channels. Lists conversations, one item each, following every page.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `types` | string |  | `"public_channel"` | public_channel, private_channel, mpim, im (comma-separated) |
| `excludeArchived` | boolean |  | `true` |  |
| `baseUrl` | string |  | `"https://slack.com/api"` |  |

Follows every page (cursor, at most 50). Output: `channels` of the response, one item per element. A 200 response with `error` set fails the node.

## slack.postMessage

Slack: post message. Posts a message to a channel or thread.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `channel` | string | yes |  | Channel id or name |
| `text` | string | yes |  | Fallback text when blocks are set |
| `threadTs` | string |  |  | Reply in this thread |
| `blocks` | array |  |  | Block Kit blocks |
| `baseUrl` | string |  | `"https://slack.com/api"` |  |

A 200 response with `error` set fails the node.

## stripe.createCustomer

Stripe: create customer. Creates a customer.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `email` | string |  |  |  |
| `name` | string |  |  |  |
| `description` | string |  |  |  |
| `phone` | string |  |  |  |
| `baseUrl` | string |  | `"https://api.stripe.com/v1"` |  |

## stripe.listCharges

Stripe: list charges. Lists charges, newest first, one item each.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `customer` | string |  |  | Only this customer's charges |
| `limit` | integer |  | `10` |  |
| `startingAfter` | string |  |  | Charge id to continue after |
| `baseUrl` | string |  | `"https://api.stripe.com/v1"` |  |

Output: `data` of the response, one item per element.

## telegram.sendMessage

Telegram: send message. Sends a text message from a bot.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `chatId` | string | yes |  | Chat id or @channelusername |
| `text` | string | yes |  |  |
| `parseMode` | string |  |  | One of `MarkdownV2`, `HTML`, `Markdown`. |
| `disableNotification` | boolean |  |  |  |
| `baseUrl` | string |  | `"https://api.telegram.org"` |  |

Output: `result` of the response.
