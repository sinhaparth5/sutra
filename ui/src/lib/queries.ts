import {
  infiniteQueryOptions,
  keepPreviousData,
  queryOptions,
  useInfiniteQuery,
  useMutation,
  useQuery,
  useQueryClient,
} from '@tanstack/react-query'
import { useNavigate } from '@tanstack/react-router'
import { useEffect, useState } from 'react'
import { toast } from 'sonner'

import {
  api,
  ApiError,
  type Definition,
  type PinnedItems,
  type ExecutionFilter,
  type Workflow,
  type WorkflowPage,
} from './api'

// Every key starts with its resource, so invalidating ['executions'] hits lists and details alike.
export const keys = {
  workflows: ['workflows'] as const,
  workflow: (id: string) => ['workflows', id] as const,
  versions: (id: string) => ['workflows', id, 'versions'] as const,
  version: (id: string, v: number) => ['workflows', id, 'versions', v] as const,
  executions: (filter: ExecutionFilter = {}) => ['executions', 'list', filter] as const,
  execution: (id: string) => ['executions', id] as const,
  nodeTypes: ['node-types'] as const,
  schedules: (from?: string, to?: string) => ['schedules', from, to] as const,
  stats: ['stats'] as const,
  credentials: ['credentials'] as const,
  credentialTypes: ['credential-types'] as const,
  dataTables: ['data-tables'] as const,
  dataTable: (id: string) => ['data-tables', id] as const,
  dataRows: (id: string) => ['data-tables', id, 'rows'] as const,
}

// ponytail: first 200 workflows only; make it infinite like executions once someone has more.
export const workflowsQuery = () =>
  queryOptions({ queryKey: keys.workflows, queryFn: () => api.workflows({ limit: 200 }) })
export const workflowQuery = (id: string) =>
  queryOptions({ queryKey: keys.workflow(id), queryFn: () => api.workflow(id) })
export const versionsQuery = (id: string) =>
  queryOptions({ queryKey: keys.versions(id), queryFn: () => api.versions(id) })
// A saved version never changes.
export const versionQuery = (id: string, v: number) =>
  queryOptions({ queryKey: keys.version(id, v), queryFn: () => api.version(id, v), staleTime: Infinity })
export const executionsQuery = (filter: ExecutionFilter = {}) =>
  infiniteQueryOptions({
    queryKey: keys.executions(filter),
    queryFn: ({ pageParam }) => api.executions({ ...filter, cursor: pageParam }),
    initialPageParam: undefined as string | undefined,
    getNextPageParam: (last) => last.nextCursor ?? undefined,
  })
export const executionQuery = (id: string) =>
  queryOptions({ queryKey: keys.execution(id), queryFn: () => api.execution(id) })
export const nodeTypesQuery = () =>
  queryOptions({ queryKey: keys.nodeTypes, queryFn: api.nodeTypes, staleTime: Infinity })
export const schedulesQuery = (from?: string, to?: string) =>
  queryOptions({ queryKey: keys.schedules(from, to), queryFn: () => api.schedules({ from, to }) })

// Frames keep the counts current; the refetch only lets runs older than 24 h drop out.
export const statsQuery = () =>
  queryOptions({ queryKey: keys.stats, queryFn: api.stats, refetchInterval: 60_000 })

export const meQuery = () => queryOptions({ queryKey: ['me'], queryFn: api.me, staleTime: Infinity })
export const credentialsQuery = () => queryOptions({ queryKey: keys.credentials, queryFn: api.credentials })
export const credentialTypesQuery = () =>
  queryOptions({ queryKey: keys.credentialTypes, queryFn: api.credentialTypes, staleTime: Infinity })

export const useWorkflows = () => useQuery(workflowsQuery())
export const useWorkflow = (id: string) => useQuery(workflowQuery(id))
export const useExecutions = (filter?: ExecutionFilter) => useInfiniteQuery(executionsQuery(filter))
export const useExecution = (id: string) => useQuery(executionQuery(id))
export const useNodeTypes = () => useQuery(nodeTypesQuery())
export const useSchedules = (from?: string, to?: string) => useQuery(schedulesQuery(from, to))
export const useStats = () => useQuery(statsQuery())
export const useMe = () => useQuery(meQuery())
export const useCredentials = () => useQuery(credentialsQuery())
export const useCredentialTypes = () => useQuery(credentialTypesQuery())

export const dataTablesQuery = () =>
  queryOptions({ queryKey: keys.dataTables, queryFn: async () => (await api.dataTables()).items })
export const dataTableQuery = (id: string) =>
  queryOptions({ queryKey: keys.dataTable(id), queryFn: () => api.dataTable(id) })
export const dataRowsQuery = (id: string) =>
  infiniteQueryOptions({
    queryKey: keys.dataRows(id),
    queryFn: ({ pageParam }) => api.dataRows(id, { cursor: pageParam, limit: 200 }),
    initialPageParam: undefined as string | undefined,
    getNextPageParam: (last) => last.nextCursor ?? undefined,
  })
export const useDataTables = (enabled = true) => useQuery({ ...dataTablesQuery(), enabled })
export const useDataTable = (id: string) => useQuery(dataTableQuery(id))
/** An mcpServer credential's tools; idle until a credential id is picked. Errors stay on the query. */
export const useMcpTools = (credentialId: string | undefined) =>
  useQuery({
    queryKey: ['mcp-tools', credentialId],
    queryFn: () => api.mcpTools(credentialId!),
    enabled: !!credentialId,
    retry: false,
    staleTime: 60_000,
  })
export const useDataRows = (id: string) => useInfiniteQuery(dataRowsQuery(id))

/** Runs a data table write, then refreshes every table and row query; errors become toasts. */
export function useDataTableMutation<A extends unknown[], R>(fn: (...args: A) => Promise<R>) {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: (args: A) => fn(...args),
    onSuccess: () => qc.invalidateQueries({ queryKey: keys.dataTables }),
    onError: (e) => toast.error(e.message),
  })
}

/** Create (no id) or update a credential, then refresh the list. */
export function useSaveCredential() {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: ({
      id,
      ...body
    }: {
      id?: string
      name: string
      type: string
      data: Record<string, string>
    }) => (id ? api.updateCredential(id, { name: body.name, data: body.data }) : api.createCredential(body)),
    onError: (err) => toast.error('Could not save credential', { description: err.message }),
    onSuccess: () => qc.invalidateQueries({ queryKey: keys.credentials }),
  })
}

export function useDeleteCredential() {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: api.deleteCredential,
    onError: (err) => toast.error('Could not delete credential', { description: err.message }),
    onSuccess: () => qc.invalidateQueries({ queryKey: keys.credentials }),
  })
}

/** The node's input/output in the workflow's latest execution; null when that run didn't reach it. */
export const useLastRun = (workflowId: string, nodeId: string | undefined) =>
  useQuery({
    // Under 'executions' so a finished run (telemetry invalidates executions) refreshes it.
    queryKey: ['executions', 'lastRun', workflowId, nodeId],
    queryFn: async () => {
      const last = (await api.executions({ workflowId, limit: 1 })).items[0]
      return last ? api.nodeRun(last.id, nodeId!).catch(() => null) : null
    },
    enabled: !!nodeId,
  })

/** Pinned items by node id; manual runs emit them instead of running the node. */
export const usePins = (workflowId: string) =>
  useQuery({ queryKey: ['pins', workflowId], queryFn: () => api.pins(workflowId) })

/** Pins `items` to a node, or unpins it with null. */
export function useSetPin(workflowId: string) {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: ({ nodeId, items }: { nodeId: string; items: PinnedItems | null }) =>
      (items ? api.pin(workflowId, nodeId, items) : api.unpin(workflowId, nodeId)).then(() => {}),
    onSuccess: () => qc.invalidateQueries({ queryKey: ['pins', workflowId] }),
    onError: (e) => toast.error(`Pin failed: ${e.message}`),
  })
}

/** The engine's resolution of `expression` for a sample item, 250 ms after typing stops. */
export function usePreview(expression: string, json: unknown) {
  const [settled, setSettled] = useState(expression)
  useEffect(() => {
    const t = setTimeout(() => setSettled(expression), 250)
    return () => clearTimeout(t)
  }, [expression])
  return useQuery({
    queryKey: ['preview', settled, json],
    queryFn: () => api.preview(settled, json),
    enabled: settled.includes('{{'),
    placeholderData: keepPreviousData,
    staleTime: Infinity,
  })
}

/** Saves optimistically; on a 409 rolls back and offers to load the newer version. */
export function useSaveWorkflow(id: string) {
  const qc = useQueryClient()
  const key = keys.workflow(id)
  return useMutation({
    mutationFn: ({ version, definition }: { version: number; definition: Definition }) =>
      api.saveWorkflow(id, version, definition),
    onMutate: async ({ definition }) => {
      await qc.cancelQueries({ queryKey: key })
      const previous = qc.getQueryData<Workflow>(key)
      if (previous) qc.setQueryData<Workflow>(key, { ...previous, definition, name: definition.name })
      return { previous }
    },
    onError: (err, _vars, ctx) => {
      if (ctx?.previous) qc.setQueryData(key, ctx.previous)
      if (err instanceof ApiError && err.code === 'version_conflict')
        toast.error('Someone else saved this workflow first', {
          description: 'Your edit was not saved.',
          action: { label: 'Load theirs', onClick: () => qc.invalidateQueries({ queryKey: key }) },
        })
      else toast.error('Save failed', { description: err.message })
    },
    onSuccess: (saved) => {
      qc.setQueryData(key, saved)
      void qc.invalidateQueries({ queryKey: keys.workflows, exact: true })
    },
  })
}

/** Flips the switch at once; a refusal (e.g. 409 webhook path taken) flips it back with a toast. */
export function useSetActive() {
  const qc = useQueryClient()
  const patch = (id: string, active: boolean) =>
    qc.setQueryData<WorkflowPage>(
      keys.workflows,
      (p) => p && { ...p, items: p.items.map((w) => (w.id === id ? { ...w, active } : w)) },
    )
  return useMutation({
    mutationFn: ({ id, active }: { id: string; active: boolean }) => api.setActive(id, active),
    onMutate: async ({ id, active }) => {
      await qc.cancelQueries({ queryKey: keys.workflows, exact: true })
      patch(id, active)
    },
    onError: (err, { id, active }) => {
      patch(id, !active)
      toast.error(active ? 'Could not activate' : 'Could not deactivate', { description: err.message })
    },
    onSuccess: (w) => {
      patch(w.id, w.active)
      qc.setQueryData(keys.workflow(w.id), w)
      void qc.invalidateQueries({ queryKey: keys.stats })
      void qc.invalidateQueries({ queryKey: ['schedules'] })
    },
  })
}

/** Starts a test run of the saved definition; the toast links to the execution. */
export function useRunWorkflow(id: string) {
  const navigate = useNavigate()
  return useMutation({
    mutationFn: () => api.runWorkflow(id),
    onError: (err) => toast.error('Could not start run', { description: err.message }),
    onSuccess: ({ executionId }) =>
      toast.success('Test run started', {
        action: {
          label: 'View',
          onClick: () => void navigate({ to: '/executions/$executionId', params: { executionId } }),
        },
      }),
  })
}

/** Re-runs an execution's trigger items through the current definition, then opens the new run. */
export function useRetryExecution() {
  const navigate = useNavigate()
  return useMutation({
    mutationFn: api.retryExecution,
    onError: (err) => toast.error('Could not retry', { description: err.message }),
    onSuccess: ({ executionId }) =>
      void navigate({ to: '/executions/$executionId', params: { executionId } }),
  })
}

/** Asks the engine to stop a run; telemetry brings the CANCELED status. */
export function useCancelExecution() {
  return useMutation({
    mutationFn: api.cancelExecution,
    onError: (err) => toast.error('Could not cancel', { description: err.message }),
  })
}

/** Runs `f` on every id; reports failures in one toast and refreshes executions and stats. */
export function useBulkExecutions(verb: string, f: (id: string) => Promise<unknown>) {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: async (ids: string[]) => {
      // ponytail: one request per row; a bulk endpoint if people select thousands.
      const failed = (await Promise.allSettled(ids.map(f))).filter((r) => r.status === 'rejected')
      if (failed.length) toast.error(`Could not ${verb} ${failed.length} of ${ids.length}`)
      else toast.success(`${verb[0]!.toUpperCase()}${verb.slice(1)}: ${ids.length}`)
    },
    onSettled: () =>
      qc.invalidateQueries({ predicate: (q) => ['executions', 'stats'].includes(q.queryKey[0] as string) }),
  })
}

/** Creates (new, duplicate, import) or deletes, then refreshes the list. */
export function useCreateWorkflow() {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: api.createWorkflow,
    onError: (err) => toast.error('Could not create workflow', { description: err.message }),
    onSuccess: (w) => {
      qc.setQueryData(keys.workflow(w.id), w)
      void qc.invalidateQueries({ queryKey: keys.workflows, exact: true })
    },
  })
}

export function useDeleteWorkflow() {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: api.deleteWorkflow,
    onError: (err) => toast.error('Could not delete workflow', { description: err.message }),
    onSuccess: (_, id) => {
      qc.setQueryData<WorkflowPage>(
        keys.workflows,
        (p) => p && { ...p, items: p.items.filter((w) => w.id !== id) },
      )
      qc.removeQueries({ queryKey: keys.workflow(id), exact: true })
      void qc.invalidateQueries({ queryKey: keys.stats })
      void qc.invalidateQueries({ queryKey: ['schedules'] })
    },
  })
}

/** Saves version v's definition as a new version, then the editor adopts it like any newer copy. */
export function useRestoreVersion(id: string) {
  const qc = useQueryClient()
  return useMutation({
    mutationFn: (v: number) => api.restoreVersion(id, v),
    onError: (err) => toast.error('Could not restore', { description: err.message }),
    onSuccess: (w, v) => {
      qc.setQueryData(keys.workflow(id), w)
      void qc.invalidateQueries({ queryKey: keys.versions(id), exact: true })
      void qc.invalidateQueries({ queryKey: keys.workflows, exact: true })
      toast.success(`Restored v${v} as v${w.version}`)
    },
  })
}

export const assistantSettingsQuery = () =>
  queryOptions({ queryKey: ['settings', 'assistant'], queryFn: api.assistantSettings })
