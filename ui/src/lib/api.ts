import type { components, operations } from './api.gen'

export type Schemas = components['schemas']
export type Workflow = Schemas['Workflow']
export type WorkflowSummary = Schemas['WorkflowSummary']
export type WorkflowListItem = Schemas['WorkflowListItem']
export type Definition = Schemas['Definition']
export type Execution = Schemas['Execution']
export type WorkflowVersion = Schemas['WorkflowVersion']
export type WorkflowVersionSummary = Schemas['WorkflowVersionSummary']
export type ExecutionStatus = Schemas['ExecutionStatus']
export type NodeType = Schemas['NodeType']
export type NodeRun = Schemas['NodeRun']
export type Preview = Ok<'previewExpression'>
export type PinnedItems = Schemas['PinnedItems']
export type Credential = Schemas['Credential']
export type CredentialTypeInfo = Ok<'listCredentialTypes'>[number]
export type DataTable = Schemas['DataTable']
export type DataTableColumn = Schemas['DataTableColumn']
export type DataRow = Schemas['DataRow'] & Record<string, unknown>

type Ok<Op extends keyof operations> = operations[Op]['responses'] extends
  | { 200: { content: { 'application/json': infer T } } }
  | { 202: { content: { 'application/json': infer T } } }
  ? T
  : never
type Query<Op extends keyof operations> = NonNullable<operations[Op]['parameters']['query']>

export type WorkflowPage = Ok<'listWorkflows'>
export type AssistantAsk = NonNullable<
  operations['askAssistant']['requestBody']
>['content']['application/json']
export type AssistantReply = Ok<'askAssistant'>
export type ExecutionPage = Ok<'listExecutions'>
export type ExecutionDetail = Ok<'getExecution'>
export type ExecutionFilter = Omit<Query<'listExecutions'>, 'cursor'>
export type Schedules = Ok<'listSchedules'>
export type Stats = Ok<'getStats'>
export type ErrorCode = Schemas['Error']['error']['code'] | 'network'

/** Every failed call throws this: the server's error body, or `network` when there was none. */
export class ApiError extends Error {
  readonly status: number
  readonly code: ErrorCode
  readonly details: unknown
  constructor(status: number, code: ErrorCode, message: string, details?: unknown) {
    super(message)
    this.status = status
    this.code = code
    this.details = details
  }
}

function url(path: string, query?: Record<string, string | number | undefined>) {
  const q = new URLSearchParams()
  for (const [k, v] of Object.entries(query ?? {})) if (v !== undefined) q.set(k, String(v))
  const s = q.toString()
  return `/api/v1${path}${s ? `?${s}` : ''}`
}

/** Pages without the app shell that work logged out. */
export const PUBLIC_PAGES = ['/login', '/setup', '/forgot', '/reset']

async function request<T>(
  method: string,
  path: string,
  opts: { query?: Record<string, string | number | undefined>; body?: unknown } = {},
): Promise<T> {
  let res: Response
  try {
    res = await fetch(url(path, opts.query), {
      method,
      headers: {
        ...(opts.body === undefined ? {} : { 'Content-Type': 'application/json' }),
      },
      body: opts.body === undefined ? undefined : JSON.stringify(opts.body),
    })
  } catch (e) {
    throw new ApiError(0, 'network', e instanceof Error ? e.message : 'network error')
  }
  // The session cookie is missing or expired: log in (or finish setup), then come back here.
  if (res.status === 401 && !path.startsWith('/auth/') && !PUBLIC_PAGES.includes(location.pathname))
    location.assign(`/login?next=${encodeURIComponent(location.pathname + location.search)}`)
  if (res.status === 204) return undefined as T
  const body: unknown = await res.json().catch(() => undefined)
  if (res.ok) return body as T
  const err = (body as Partial<Schemas['Error']> | undefined)?.error
  throw new ApiError(res.status, err?.code ?? 'internal', err?.message ?? res.statusText, err?.details)
}

const enc = encodeURIComponent

export const api = {
  authStatus: () => request<Ok<'authStatus'>>('GET', '/auth/status'),
  me: () => request<Ok<'me'>>('GET', '/auth/me'),
  updateMe: (body: { username: string; email: string; currentPassword: string; newPassword?: string }) =>
    request<void>('PATCH', '/auth/me', { body }),
  login: (username: string, password: string) =>
    request<void>('POST', '/auth/login', { body: { username, password } }),
  setup: (body: { username: string; email: string; password: string; code: string }) =>
    request<void>('POST', '/auth/setup', { body }),
  logout: () => request<void>('POST', '/auth/logout'),
  forgotPassword: (email: string) => request<void>('POST', '/auth/forgot', { body: { email } }),
  resetPassword: (token: string, password: string) =>
    request<void>('POST', '/auth/reset', { body: { token, password } }),
  emailSettings: () => request<Ok<'getEmailSettings'>>('GET', '/settings/email'),
  putEmailSettings: (body: Ok<'getEmailSettings'>) =>
    request<Ok<'putEmailSettings'>>('PUT', '/settings/email', { body }),
  testEmail: () => request<Ok<'testEmail'>>('POST', '/settings/email/test'),
  alertSettings: () => request<Ok<'getAlertSettings'>>('GET', '/settings/alerts'),
  putAlertSettings: (body: Ok<'getAlertSettings'>) =>
    request<Ok<'putAlertSettings'>>('PUT', '/settings/alerts', { body }),
  testAlert: () => request<Ok<'testAlert'>>('POST', '/settings/alerts/test'),
  assistantSettings: () => request<Ok<'getAssistantSettings'>>('GET', '/settings/assistant'),
  putAssistantSettings: (body: Ok<'getAssistantSettings'>) =>
    request<Ok<'putAssistantSettings'>>('PUT', '/settings/assistant', { body }),
  mcpSettings: () => request<Ok<'getMcpSettings'>>('GET', '/settings/mcp'),
  putMcpSettings: (readTools: boolean) =>
    request<Ok<'putMcpSettings'>>('PUT', '/settings/mcp', { body: { readTools } }),
  createMcpToken: (name: string) =>
    request<{ id: string; name: string; token: string }>('POST', '/settings/mcp/tokens', { body: { name } }),
  deleteMcpToken: (id: string) => request<void>('DELETE', `/settings/mcp/tokens/${enc(id)}`),
  askAssistant: (body: AssistantAsk) => request<AssistantReply>('POST', '/assistant', { body }),
  nodeTypes: () => request<Ok<'listNodeTypes'>>('GET', '/node-types'),
  workflows: (query: Query<'listWorkflows'> = {}) => request<WorkflowPage>('GET', '/workflows', { query }),
  workflow: (id: string) => request<Workflow>('GET', `/workflows/${enc(id)}`),
  createWorkflow: (definition: Definition) =>
    request<Workflow>('POST', '/workflows', { body: { definition } }),
  deleteWorkflow: (id: string) => request<void>('DELETE', `/workflows/${enc(id)}`),
  setActive: (id: string, active: boolean) =>
    request<Workflow>('POST', `/workflows/${enc(id)}/${active ? 'activate' : 'deactivate'}`),
  saveWorkflow: (id: string, version: number, definition: Definition) =>
    request<Workflow>('PUT', `/workflows/${enc(id)}`, { body: { version, definition } }),
  listenWebhookTest: (id: string) =>
    request<Ok<'listenWebhookTest'>>('POST', `/workflows/${enc(id)}/webhook-test`),
  runWorkflow: (id: string) => request<Ok<'runWorkflow'>>('POST', `/workflows/${enc(id)}/run`),
  versions: (id: string) => request<Ok<'listWorkflowVersions'>>('GET', `/workflows/${enc(id)}/versions`),
  version: (id: string, v: number) => request<WorkflowVersion>('GET', `/workflows/${enc(id)}/versions/${v}`),
  restoreVersion: (id: string, v: number) =>
    request<Workflow>('POST', `/workflows/${enc(id)}/versions/${v}/restore`),
  executions: (query: Query<'listExecutions'> = {}) =>
    request<ExecutionPage>('GET', '/executions', { query }),
  execution: (id: string) => request<ExecutionDetail>('GET', `/executions/${enc(id)}`),
  cancelExecution: (id: string) => request<Ok<'cancelExecution'>>('POST', `/executions/${enc(id)}/cancel`),
  retryExecution: (id: string) => request<Ok<'retryExecution'>>('POST', `/executions/${enc(id)}/retry`),
  deleteExecution: (id: string) => request<void>('DELETE', `/executions/${enc(id)}`),
  nodeRun: (id: string, nodeId: string) =>
    request<NodeRun>('GET', `/executions/${enc(id)}/nodes/${enc(nodeId)}`),
  preview: (expression: string, json: unknown) =>
    request<Preview>('POST', '/expressions/preview', { body: { expression, json } }),
  pins: (id: string) => request<Record<string, PinnedItems>>('GET', `/workflows/${enc(id)}/pins`),
  pin: (id: string, nodeId: string, items: PinnedItems) =>
    request<PinnedItems>('PUT', `/workflows/${enc(id)}/pins/${enc(nodeId)}`, { body: items }),
  unpin: (id: string, nodeId: string) => request<void>('DELETE', `/workflows/${enc(id)}/pins/${enc(nodeId)}`),
  stats: () => request<Stats>('GET', '/stats'),
  schedules: (query: Query<'listSchedules'> = {}) => request<Schedules>('GET', '/schedules', { query }),
  credentialTypes: () => request<CredentialTypeInfo[]>('GET', '/credential-types'),
  credentials: () => request<Credential[]>('GET', '/credentials'),
  createCredential: (body: { name: string; type: string; data: Record<string, string> }) =>
    request<Credential>('POST', '/credentials', { body }),
  updateCredential: (id: string, body: { name: string; data: Record<string, string> }) =>
    request<Credential>('PUT', `/credentials/${enc(id)}`, { body }),
  deleteCredential: (id: string) => request<void>('DELETE', `/credentials/${enc(id)}`),
  testCredential: (id: string) => request<Ok<'testCredential'>>('POST', `/credentials/${enc(id)}/test`),
  mcpTools: (id: string) => request<Ok<'mcpTools'>>('GET', `/credentials/${enc(id)}/mcp-tools`),
  dataTables: () => request<{ items: DataTable[] }>('GET', '/data-tables'),
  dataTable: (id: string) => request<DataTable>('GET', `/data-tables/${enc(id)}`),
  createDataTable: (body: { name: string; columns: DataTableColumn[] }) =>
    request<DataTable>('POST', '/data-tables', { body }),
  updateDataTable: (id: string, body: { name?: string; columns?: DataTableColumn[] }) =>
    request<DataTable>('PATCH', `/data-tables/${enc(id)}`, { body }),
  deleteDataTable: (id: string) => request<void>('DELETE', `/data-tables/${enc(id)}`),
  dataRows: (id: string, query: Query<'listDataRows'> = {}) =>
    request<{ items: DataRow[]; nextCursor: string | null }>('GET', `/data-tables/${enc(id)}/rows`, {
      query,
    }),
  insertDataRows: (id: string, rows: Record<string, unknown>[]) =>
    request<{ items: DataRow[] }>('POST', `/data-tables/${enc(id)}/rows`, { body: { rows } }),
  updateDataRow: (id: string, rowId: number, values: Record<string, unknown>) =>
    request<DataRow>('PATCH', `/data-tables/${enc(id)}/rows/${rowId}`, { body: { values } }),
  deleteDataRow: (id: string, rowId: number) =>
    request<void>('DELETE', `/data-tables/${enc(id)}/rows/${rowId}`),
  oauth2AuthUrl: (credentialId: string, redirectUri: string) =>
    request<Ok<'oauth2AuthUrl'>>('GET', '/oauth2/auth-url', { query: { credentialId, redirectUri } }),
}
