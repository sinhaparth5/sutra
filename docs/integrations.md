# Integrations

Built-in manifest nodes (`nodes/*.json`, compiled into the binary), plus `bluesky.createPost`, a native node. Each takes a `credential` parameter, the id of a vault credential of the listed type (Ollama's and ntfy's take none). The manifest format is in [workflow-format.md](workflow-format.md#manifest-nodes); every node here has a replayed-response test in `engine/tests/fixtures/nodes/`.

Google accounts (Gmail, Sheets, Drive, Calendar) connect with one button once the instance has its OAuth client: see [Connect with Google](integrations/google.md).

Most nodes take a `baseUrl` parameter, defaulting to the public API, for self-hosted or Enterprise servers and for tests.

The `s3.*` nodes sign with AWS SigV4 and work with any S3-compatible store: set `endpoint` (and `region`; `auto` for Cloudflare R2). Objects travel as base64 `data`, the same shape `googleDrive.download` and `s3.download` produce.

Postgres and MySQL are native nodes, `postgres` and `mysql` (credential types of the same names; `mysql` also works with MariaDB); see [workflow-format.md](workflow-format.md#data-shaping-nodes).

MCP servers connect through the native `mcp` node; see [MCP servers](#mcp-servers) below.

| Node | Credential type (fields) | What it does |
|---|---|---|
| [`airtable.createRecord`](#airtablecreaterecord) | `airtableToken` (`token`) | Creates a record from fields (by field name). |
| [`airtable.listRecords`](#airtablelistrecords) | `airtableToken` (`token`) | Lists a table's records, one item each ({id, createdTime, fields}), following every page. |
| [`airtable.updateRecord`](#airtableupdaterecord) | `airtableToken` (`token`) | Updates the given fields of a record; the others keep their values. |
| [`anthropic.createMessage`](#anthropiccreatemessage) | `anthropicApiKey` (`token`) | Sends messages to Claude and returns its reply. |
| [`asana.createTask`](#asanacreatetask) | `asanaToken` (`token`) | Creates a task in a workspace or in projects. |
| [`bluesky.createPost`](#blueskycreatepost) | `blueskyAccount` (`identifier`: handle or email, `appPassword`: an app password) | Posts text to Bluesky (a native node: it signs in, then posts). |
| [`clickup.createTask`](#clickupcreatetask) | `clickupToken` (`token`: a personal token (pk_...)) | Creates a task in a list. |
| [`cloudflare.createDnsRecord`](#cloudflarecreatednsrecord) | `cloudflareToken` (`token`) | Creates a DNS record. |
| [`cloudflare.purgeCache`](#cloudflarepurgecache) | `cloudflareToken` (`token`) | Purges everything, or the given files, tags, hosts or prefixes. |
| [`cloudflare.updateDnsRecord`](#cloudflareupdatednsrecord) | `cloudflareToken` (`token`) | Overwrites a DNS record by id. |
| [`discord.sendWebhookMessage`](#discordsendwebhookmessage) | `discordWebhook` (`url`: the webhook URL) | Posts to a channel through its webhook URL (the credential). |
| [`gemini.generateContent`](#geminigeneratecontent) | `geminiApiKey` (`token`) | Generates a reply with a Gemini model (Google AI Studio API key). |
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
| [`gotify.sendMessage`](#gotifysendmessage) | `gotifyAppToken` (`token`: an application token) | Sends a message to a Gotify server (the credential is an application token). |
| [`homeAssistant.callService`](#homeassistantcallservice) | `homeAssistantToken` (`token`: a long-lived access token) | Calls a service (light.turn_on, script.turn_on ...); one item per entity state it changed, none when nothing changed. |
| [`homeAssistant.getState`](#homeassistantgetstate) | `homeAssistantToken` (`token`: a long-lived access token) | Gets an entity's state and attributes. |
| [`hubspot.createContact`](#hubspotcreatecontact) | `hubspotToken` (`token`) | Creates a contact (a private app token with crm.objects.contacts.write). |
| [`hubspot.createDeal`](#hubspotcreatedeal) | `hubspotToken` (`token`) | Creates a deal, optionally associated with a contact. |
| [`hubspot.updateContact`](#hubspotupdatecontact) | `hubspotToken` (`token`) | Updates a contact by id, or by email with idProperty email. |
| [`jira.createIssue`](#jiracreateissue) | `jiraApiToken` (`email`, `token`) | Creates an issue (Jira Cloud REST v2). |
| [`linear.createIssue`](#linearcreateissue) | `linearApiKey` (`token`) | Creates an issue in a team. |
| [`mailchimp.addMember`](#mailchimpaddmember) | `mailchimpApiKey` (`token`: the API key, ending in -<dc>) | Adds a contact to an audience (fails if the address is already a member). |
| [`matrix.sendMessage`](#matrixsendmessage) | `matrixToken` (`token`: an access token) | Sends a text message to a room the account has joined. |
| [`mattermost.sendWebhookMessage`](#mattermostsendwebhookmessage) | `mattermostWebhook` (`url`: the webhook URL) | Posts to a channel through its incoming webhook URL (the credential). |
| [`notion.createPage`](#notioncreatepage) | `notionToken` (`token`) | Adds a page (row) to a database. |
| [`notion.queryDatabase`](#notionquerydatabase) | `notionToken` (`token`) | Returns a database's pages, one item each, following every page. |
| [`ntfy.publish`](#ntfypublish) | none | Publishes a notification to a topic on ntfy.sh or a self-hosted server (no credential). |
| [`ollama.chat`](#ollamachat) | none | Chat with a model on an Ollama server (no credential). |
| [`ollama.generate`](#ollamagenerate) | none | Completes a prompt on an Ollama server (no credential). |
| [`openai.chatCompletion`](#openaichatcompletion) | `openaiApiKey` (`token`) | Chat completion on OpenAI or any OpenAI-compatible server (set baseUrl). |
| [`pushover.sendMessage`](#pushoversendmessage) | `pushoverApi` (`token`: the application token) | Sends a push notification to a user or group (the credential is the application token). |
| [`resend.sendEmail`](#resendsendemail) | `resendApiKey` (`token`) | Sends an email. |
| [`s3.deleteObject`](#s3deleteobject) | `awsS3` (`accessKeyId`, `secretAccessKey`) | Deletes an object (a missing key is not an error). |
| [`s3.download`](#s3download) | `awsS3` (`accessKeyId`, `secretAccessKey`) | Downloads an object's content as base64 (data, mimeType, size). |
| [`s3.listObjects`](#s3listobjects) | `awsS3` (`accessKeyId`, `secretAccessKey`) | Lists the objects under a prefix, one item each ({Key, LastModified, ETag, Size}), following every page. |
| [`s3.upload`](#s3upload) | `awsS3` (`accessKeyId`, `secretAccessKey`) | Uploads base64 data as an object (AWS S3, Cloudflare R2, MinIO and other S3-compatible stores). |
| [`shopify.createCustomer`](#shopifycreatecustomer) | `shopifyToken` (`token`: an Admin API access token) | Creates a customer (Admin REST API). |
| [`shopify.listOrders`](#shopifylistorders) | `shopifyToken` (`token`: an Admin API access token) | Lists orders, one item each, following every page (Admin REST API). |
| [`slack.listChannels`](#slacklistchannels) | `slackToken` (`token`) | Lists conversations, one item each, following every page. |
| [`slack.postMessage`](#slackpostmessage) | `slackToken` (`token`) | Posts a message to a channel or thread. |
| [`stripe.createCustomer`](#stripecreatecustomer) | `stripeSecretKey` (`token`) | Creates a customer. |
| [`stripe.listCharges`](#stripelistcharges) | `stripeSecretKey` (`token`) | Lists charges, newest first, one item each. |
| [`supabase.insert`](#supabaseinsert) | `supabaseKey` (`token`: the service_role or anon key) | Inserts (or upserts) rows into a table through PostgREST; one item per stored row. |
| [`supabase.select`](#supabaseselect) | `supabaseKey` (`token`: the service_role or anon key) | Selects rows from a table through PostgREST; one item per row. |
| [`teams.sendWebhookMessage`](#teamssendwebhookmessage) | `teamsWebhook` (`url`: the webhook URL) | Posts to a channel through its incoming webhook or Workflows webhook URL (the credential), as an Adaptive Card. |
| [`telegram.sendMessage`](#telegramsendmessage) | `telegramBotToken` (`token`) | Sends a text message from a bot. |
| [`todoist.createTask`](#todoistcreatetask) | `todoistToken` (`token`) | Creates a task (Todoist API v1). |
| [`trello.createCard`](#trellocreatecard) | `trelloApi` (`apiKey`, `token`) | Creates a card in a list. |
| [`twilio.sendSms`](#twiliosendsms) | `twilioApi` (`accountSid`, `authToken`) | Sends an SMS from a Twilio number or messaging service. |
| [`whatsapp.sendMessage`](#whatsappsendmessage) | `whatsappToken` (`token`) | Sends a text, or a template message outside the 24-hour window (Cloud API). |
| [`x.createPost`](#xcreatepost) | `oauth2` (connected X account) | Posts to X (formerly Twitter) as the connected account, optionally as a reply or quote. |
| [`zendesk.createTicket`](#zendeskcreateticket) | `zendeskApiToken` (`email`, `token`) | Creates a ticket; comment is its first comment (the description). |

## airtable.createRecord

Airtable: create record. Creates a record from fields (by field name).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseId` | string | yes |  | app... |
| `table` | string | yes |  | Table name or id |
| `fields` | object | yes |  | {"Name": "Ada", "Status": "Open"} |
| `typecast` | boolean |  |  | Convert strings to the field types, creating select options |
| `baseUrl` | string |  | `"https://api.airtable.com/v0"` |  |

## airtable.listRecords

Airtable: list records. Lists a table's records, one item each ({id, createdTime, fields}), following every page.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseId` | string | yes |  | app... |
| `table` | string | yes |  | Table name or id |
| `view` | string |  |  |  |
| `filterByFormula` | string |  |  | e.g. {Status} = 'Open' |
| `maxRecords` | integer |  |  |  |
| `baseUrl` | string |  | `"https://api.airtable.com/v0"` |  |

Output: `records` of the response, one item per element.

## airtable.updateRecord

Airtable: update record. Updates the given fields of a record; the others keep their values.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseId` | string | yes |  | app... |
| `table` | string | yes |  | Table name or id |
| `recordId` | string | yes |  | rec... |
| `fields` | object | yes |  | {"Status": "Done"} |
| `typecast` | boolean |  |  |  |
| `baseUrl` | string |  | `"https://api.airtable.com/v0"` |  |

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

## asana.createTask

Asana: create task. Creates a task in a workspace or in projects.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `name` | string | yes |  |  |
| `workspace` | string |  |  | Workspace gid; or set projects |
| `projects` | array |  |  | Project gids |
| `assignee` | string |  |  | User gid, email or me |
| `notes` | string |  |  |  |
| `dueOn` | string |  |  | YYYY-MM-DD |
| `baseUrl` | string |  | `"https://app.asana.com/api/1.0"` |  |

Output: `data` of the response.

## bluesky.createPost

Bluesky: create post. A native node, since it takes two calls: it signs in once per run (`com.atproto.server.createSession`), then creates one post per item. Text is posted as plain text, so links and mentions are not clickable.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `text` | string | yes |  | At most 300 characters (graphemes), checked by Bluesky |
| `langs` | array |  |  | Language tags, e.g. ["en"] |
| `baseUrl` | string |  | `"https://bsky.social"` | The account's PDS |

Output: `{uri, cid}` of the new post.

## clickup.createTask

ClickUp: create task. Creates a task in a list.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `listId` | string | yes |  |  |
| `name` | string | yes |  |  |
| `description` | string |  |  |  |
| `status` | string |  |  |  |
| `priority` | integer |  |  | 1 urgent, 2 high, 3 normal, 4 low |
| `dueDate` | integer |  |  | Unix time in milliseconds |
| `assignees` | array |  |  | User ids |
| `tags` | array |  |  |  |
| `baseUrl` | string |  | `"https://api.clickup.com/api/v2"` |  |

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

## gemini.generateContent

Gemini: generate content. Generates a reply with a Gemini model (Google AI Studio API key).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `model` | string | yes |  | e.g. gemini-2.5-flash |
| `prompt` | string |  |  | One user turn; or set contents |
| `contents` | array |  |  | [{"role": "user", "parts": [{"text": "..."}]}] |
| `system` | string |  |  | System instruction |
| `temperature` | number |  |  |  |
| `maxOutputTokens` | integer |  |  |  |
| `responseMimeType` | string |  |  | application/json for JSON output |
| `baseUrl` | string |  | `"https://generativelanguage.googleapis.com/v1beta"` |  |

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

## gotify.sendMessage

Gotify: send message. Sends a message to a Gotify server (the credential is an application token).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://gotify.example.com |
| `message` | string | yes |  |  |
| `title` | string |  |  |  |
| `priority` | integer |  |  | 0 to 10; 8 and up are high |
| `extras` | object |  |  | {"client::display": {"contentType": "text/markdown"}} |

## homeAssistant.callService

Home Assistant: call service. Calls a service (light.turn_on, script.turn_on ...); one item per entity state it changed, none when nothing changed.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | http://homeassistant.local:8123 |
| `domain` | string | yes |  | e.g. light |
| `service` | string | yes |  | e.g. turn_on |
| `data` | object |  |  | {"entity_id": "light.kitchen", "brightness_pct": 50} |

## homeAssistant.getState

Home Assistant: get state. Gets an entity's state and attributes.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | http://homeassistant.local:8123 |
| `entityId` | string | yes |  | e.g. sensor.outside_temperature |

## hubspot.createContact

HubSpot: create contact. Creates a contact (a private app token with crm.objects.contacts.write).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `properties` | object | yes |  | {"email": "ada@example.com", "firstname": "Ada", "lastname": "Lovelace"} |
| `baseUrl` | string |  | `"https://api.hubapi.com"` |  |

## hubspot.createDeal

HubSpot: create deal. Creates a deal, optionally associated with a contact.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `properties` | object | yes |  | {"dealname": "Acme renewal", "amount": "5000", "pipeline": "default", "dealstage": "appointmentscheduled"} |
| `contactId` | string |  |  | Associates the deal with this contact |
| `baseUrl` | string |  | `"https://api.hubapi.com"` |  |

## hubspot.updateContact

HubSpot: update contact. Updates a contact by id, or by email with idProperty email.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `contactId` | string | yes |  | Contact id, or the value of idProperty |
| `idProperty` | string |  |  | e.g. email |
| `properties` | object | yes |  | {"lifecyclestage": "customer"} |
| `baseUrl` | string |  | `"https://api.hubapi.com"` |  |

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

## mailchimp.addMember

Mailchimp: add member. Adds a contact to an audience (fails if the address is already a member).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `listId` | string | yes |  | Audience id |
| `email` | string | yes |  |  |
| `status` | string |  | `"subscribed"` | pending sends a confirmation email. One of `subscribed`, `pending`, `unsubscribed`, `transactional`. |
| `mergeFields` | object |  |  | {"FNAME": "Ada", "LNAME": "Lovelace"} |
| `tags` | array |  |  |  |
| `baseUrl` | string |  |  | Default: https://<dc>.api.mailchimp.com/3.0, dc from the API key's suffix |

## matrix.sendMessage

Matrix: send message. Sends a text message to a room the account has joined.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `roomId` | string | yes |  | !abc123:example.org |
| `text` | string | yes |  | Plain-text body |
| `html` | string |  |  | Optional HTML version of the text |
| `msgtype` | string |  | `"m.text"` | One of `m.text`, `m.notice`. |
| `txnId` | string |  |  | Transaction id, so a retry does not post twice; default: a random id |
| `baseUrl` | string |  | `"https://matrix-client.matrix.org"` | The homeserver |

## mattermost.sendWebhookMessage

Mattermost: send webhook message. Posts to a channel through its incoming webhook URL (the credential).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `text` | string | yes |  | Markdown |
| `channel` | string |  |  | Overrides the webhook's channel, if allowed |
| `username` | string |  |  |  |
| `iconUrl` | string |  |  |  |
| `attachments` | array |  |  |  |
| `props` | object |  |  |  |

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

## ntfy.publish

ntfy: publish. Publishes a notification to a topic on ntfy.sh or a self-hosted server (no credential).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `topic` | string | yes |  |  |
| `message` | string | yes |  |  |
| `title` | string |  |  |  |
| `priority` | integer |  |  | 1 min ... 3 default ... 5 max |
| `tags` | array |  |  | Tags or emoji shortcodes, e.g. ["warning"] |
| `click` | string |  |  | URL opened when the notification is tapped |
| `markdown` | boolean |  |  |  |
| `baseUrl` | string |  | `"https://ntfy.sh"` |  |

## ollama.chat

Ollama: chat. Chat with a model on an Ollama server (no credential).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `model` | string | yes |  | e.g. llama3.2 |
| `messages` | array | yes |  | [{"role": "user", "content": "..."}] |
| `format` | string |  |  | json, or a JSON schema as a string |
| `options` | object |  |  | {"temperature": 0.2} |
| `baseUrl` | string |  | `"http://localhost:11434"` |  |

## ollama.generate

Ollama: generate. Completes a prompt on an Ollama server (no credential).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `model` | string | yes |  | e.g. llama3.2 |
| `prompt` | string | yes |  |  |
| `system` | string |  |  |  |
| `format` | string |  |  | json, or a JSON schema as a string |
| `options` | object |  |  | {"temperature": 0.2} |
| `baseUrl` | string |  | `"http://localhost:11434"` |  |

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

## pushover.sendMessage

Pushover: send message. Sends a push notification to a user or group (the credential is the application token).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `user` | string | yes |  | User or group key |
| `message` | string | yes |  |  |
| `title` | string |  |  |  |
| `priority` | integer |  |  | -2 lowest ... 2 emergency (needs retry and expire) |
| `retry` | integer |  |  | Seconds between emergency retries |
| `expire` | integer |  |  | Seconds an emergency keeps retrying |
| `url` | string |  |  |  |
| `urlTitle` | string |  |  |  |
| `sound` | string |  |  |  |
| `device` | string |  |  |  |
| `html` | boolean |  |  |  |
| `baseUrl` | string |  | `"https://api.pushover.net/1"` |  |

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

## s3.deleteObject

S3: delete object. Deletes an object (a missing key is not an error).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `key` | string | yes |  |  |
| `bucket` | string | yes |  |  |
| `endpoint` | string |  | `"https://s3.amazonaws.com"` | R2: https://<account>.r2.cloudflarestorage.com; MinIO: http://<host>:9000; other AWS regions: https://s3.<region>.amazonaws.com |
| `region` | string |  | `"us-east-1"` | auto for R2 |

## s3.download

S3: download object. Downloads an object's content as base64 (data, mimeType, size).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `key` | string | yes |  |  |
| `bucket` | string | yes |  |  |
| `endpoint` | string |  | `"https://s3.amazonaws.com"` | R2: https://<account>.r2.cloudflarestorage.com; MinIO: http://<host>:9000; other AWS regions: https://s3.<region>.amazonaws.com |
| `region` | string |  | `"us-east-1"` | auto for R2 |

## s3.listObjects

S3: list objects. Lists the objects under a prefix, one item each ({Key, LastModified, ETag, Size}), following every page.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `prefix` | string |  |  |  |
| `maxKeys` | integer |  |  | Per page; default 1000 |
| `bucket` | string | yes |  |  |
| `endpoint` | string |  | `"https://s3.amazonaws.com"` | R2: https://<account>.r2.cloudflarestorage.com; MinIO: http://<host>:9000; other AWS regions: https://s3.<region>.amazonaws.com |
| `region` | string |  | `"us-east-1"` | auto for R2 |

Output: `ListBucketResult.Contents` of the response, one item per element.

## s3.upload

S3: upload object. Uploads base64 data as an object (AWS S3, Cloudflare R2, MinIO and other S3-compatible stores).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `key` | string | yes |  | Object key, e.g. reports/2026/12.csv |
| `data` | string | yes |  | Base64 content, e.g. {{ $json.data }} from a download |
| `contentType` | string |  | `"application/octet-stream"` |  |
| `bucket` | string | yes |  |  |
| `endpoint` | string |  | `"https://s3.amazonaws.com"` | R2: https://<account>.r2.cloudflarestorage.com; MinIO: http://<host>:9000; other AWS regions: https://s3.<region>.amazonaws.com |
| `region` | string |  | `"us-east-1"` | auto for R2 |

## shopify.createCustomer

Shopify: create customer. Creates a customer (Admin REST API).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<shop>.myshopify.com |
| `apiVersion` | string |  | `"2025-10"` |  |
| `email` | string |  |  |  |
| `firstName` | string |  |  |  |
| `lastName` | string |  |  |  |
| `phone` | string |  |  | E.164 |
| `tags` | string |  |  | Comma-separated |
| `note` | string |  |  |  |

Output: `customer` of the response.

## shopify.listOrders

Shopify: list orders. Lists orders, one item each, following every page (Admin REST API).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<shop>.myshopify.com |
| `apiVersion` | string |  | `"2025-10"` |  |
| `status` | string |  | `"any"` | One of `open`, `closed`, `cancelled`, `any`. |
| `createdAtMin` | string |  |  | ISO 8601; only orders created at or after it |
| `fields` | string |  |  | Comma-separated fields to return |

Follows every page (linkHeader, at most 100). Output: `orders` of the response, one item per element.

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

## supabase.insert

Supabase: insert rows. Inserts (or upserts) rows into a table through PostgREST; one item per stored row.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<project>.supabase.co |
| `table` | string | yes |  |  |
| `rows` | array | yes |  | [{"name": "Ada"}] |
| `upsert` | boolean |  |  | Merge rows whose primary key exists |

## supabase.select

Supabase: select rows. Selects rows from a table through PostgREST; one item per row.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<project>.supabase.co |
| `table` | string | yes |  |  |
| `select` | string |  | `"*"` | Columns, e.g. id,name |
| `filters` | object |  |  | PostgREST filters, e.g. {"status": "eq.open", "age": "gt.18"} |
| `order` | string |  |  | e.g. created_at.desc |
| `limit` | integer |  |  |  |

## teams.sendWebhookMessage

Microsoft Teams: send webhook message. Posts to a channel through its incoming webhook or Workflows webhook URL (the credential), as an Adaptive Card.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `text` | string |  |  | Shown as one text block |
| `card` | object |  |  | An Adaptive Card; sent instead of text |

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

## todoist.createTask

Todoist: create task. Creates a task (Todoist API v1).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `content` | string | yes |  | The task name; Markdown |
| `description` | string |  |  |  |
| `projectId` | string |  |  | Default: the inbox |
| `sectionId` | string |  |  |  |
| `labels` | array |  |  |  |
| `priority` | integer |  |  | 1 normal ... 4 urgent |
| `dueString` | string |  |  | Natural language, e.g. tomorrow at 9 |
| `dueDate` | string |  |  | YYYY-MM-DD |
| `baseUrl` | string |  | `"https://api.todoist.com/api/v1"` |  |

## trello.createCard

Trello: create card. Creates a card in a list.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `idList` | string | yes |  |  |
| `name` | string | yes |  |  |
| `desc` | string |  |  |  |
| `due` | string |  |  | ISO 8601 date and time |
| `pos` | string |  |  | top, bottom or a number |
| `idLabels` | array |  |  |  |
| `idMembers` | array |  |  |  |
| `baseUrl` | string |  | `"https://api.trello.com/1"` |  |

## twilio.sendSms

Twilio: send SMS. Sends an SMS from a Twilio number or messaging service.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `to` | string | yes |  | E.164, e.g. +15550001 |
| `from` | string |  |  | E.164 Twilio number; or set messagingServiceSid |
| `messagingServiceSid` | string |  |  |  |
| `body` | string | yes |  |  |
| `baseUrl` | string |  | `"https://api.twilio.com"` |  |

## whatsapp.sendMessage

WhatsApp: send message. Sends a text, or a template message outside the 24-hour window (Cloud API).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `phoneNumberId` | string | yes |  | The sending number id from the app dashboard |
| `to` | string | yes |  | Recipient phone number with country code |
| `text` | string |  |  |  |
| `previewUrl` | boolean |  |  |  |
| `template` | object |  |  | {"name": "hello_world", "language": {"code": "en_US"}}; sent instead of text |
| `baseUrl` | string |  | `"https://graph.facebook.com/v21.0"` |  |

## x.createPost

X: create post. Posts to X (formerly Twitter) as the connected account, optionally as a reply or quote.

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `text` | string | yes |  | At most 280 characters on a free account |
| `replyTo` | string |  |  | Id of the post to reply to |
| `quotePostId` | string |  |  | Id of the post to quote |
| `baseUrl` | string |  | `"https://api.x.com/2"` |  |

Output: `data` of the response (`{id, text}`).

Credential: an `oauth2` credential connected to the account. In the X developer portal, set the app's type to Native App (a public client, so leave clientSecret empty) and add the callback URL `<origin>/oauth2/callback` (`http://localhost:8080/oauth2/callback` locally). Then create the credential with authUrl `https://x.com/i/oauth2/authorize`, tokenUrl `https://api.x.com/2/oauth2/token`, scope `tweet.read tweet.write users.read offline.access`, and connect it. `offline.access` gives the refresh token that keeps it signed in.

## zendesk.createTicket

Zendesk: create ticket. Creates a ticket; comment is its first comment (the description).

| Parameter | Type | Required | Default | Notes |
|---|---|---|---|---|
| `baseUrl` | string | yes |  | https://<subdomain>.zendesk.com |
| `subject` | string | yes |  |  |
| `comment` | string | yes |  |  |
| `requesterEmail` | string |  |  | Default: the credential's user |
| `requesterName` | string |  |  |  |
| `priority` | string |  |  | One of `urgent`, `high`, `normal`, `low`. |
| `ticketType` | string |  |  | One of `problem`, `incident`, `question`, `task`. |
| `tags` | array |  |  |  |

Output: `ticket` of the response.

## MCP servers

The `mcp` node (MCP Client) calls tools on any [Model Context Protocol](https://modelcontextprotocol.io) server that speaks the Streamable HTTP transport. It is native, not a manifest.

1. Create an `mcpServer` credential: `url` is the server's MCP endpoint (often ending in `/mcp`). For a token, set `headerValue` to what the server expects in `headerName` (default `Authorization`), for example `Bearer <token>`; it is sent as-is. For OAuth, create and connect an `oauth2` credential first and put its id in `oauth2Credential`: its access token is sent as a bearer token and refreshed like the HTTP Request node's. **Test** connects and lists the server's tools.
2. Add an MCP Client node and pick the credential. Operation `listTools` outputs one item per tool (`name`, `description`, `inputSchema`). `callTool` (the default) runs `tool` with `arguments` once per input item over one session; in the editor the tool is a dropdown from the server and the arguments are a form built from the tool's input schema (expressions work in every field).
3. Output: `{text, content, structuredContent?}`; `text` joins the text blocks. A tool that answers `isError` fails the node with its text, so `onError` applies.

As tools for the **AI Agent** node: add the credential under `mcpServers` (`[{credential, tools?}]`). Every tool of the server is offered to the model, or only the names in `tools`. A tool call goes to the server and its text comes back to the model; errors go back as error results, like workflow tools. `toolTimeoutMs` bounds each call.

Not supported yet: the stdio transport (it needs a local process), server-to-client requests (sampling, elicitation) and resources or prompts. A server that keeps its event stream open after answering holds the call until the node's timeout.

## sutra as an MCP server

`POST /mcp` lets Claude Code, Cursor and other MCP clients run your workflows as tools (Streamable HTTP; answers are plain JSON, no stream).

1. In a workflow that starts with **When called by a workflow** (`executeWorkflowTrigger`), turn on **Expose via MCP**, write a **Description** and, ideally, an **Input schema**. The tool's name is the workflow's name (letters, digits, `_` and `-`). A call runs the workflow with the arguments as its one item and returns the last node's items as JSON text; a failed run comes back as an error result with the execution id. Runs are listed as `webhook` executions.
2. In **Settings → MCP server**, create a token for each client. It is shown once, works only on `/mcp` (not on `/api/v1`), and can be revoked there. **Read-only tools** adds `list_workflows` and `get_execution`.
3. Connect the client. For Claude Code:

   ```sh
   claude mcp add --transport http sutra https://sutra.example.com/mcp \
     --header "Authorization: Bearer <token>"
   ```

   Other clients take the same URL and header in their MCP config, for example `{"mcpServers": {"sutra": {"type": "http", "url": "https://sutra.example.com/mcp", "headers": {"Authorization": "Bearer <token>"}}}}`.

A call waits up to 120 seconds for the run. Requests carrying an `Origin` other than the server's own are refused.
