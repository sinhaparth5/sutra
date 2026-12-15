import {
  infiniteQueryOptions,
  queryOptions,
  useInfiniteQuery,
  useMutation,
  useQuery,
  useQueryClient,
} from '@tanstack/react-query'
import { toast } from 'sonner'

import { api, ApiError, type Definition, type ExecutionFilter, type Workflow } from './api'

// Every key starts with its resource, so invalidating ['executions'] hits lists and details alike.
export const keys = {
  workflows: ['workflows'] as const,
  workflow: (id: string) => ['workflows', id] as const,
  executions: (filter: ExecutionFilter = {}) => ['executions', 'list', filter] as const,
  execution: (id: string) => ['executions', id] as const,
  nodeTypes: ['node-types'] as const,
  schedules: (from?: string, to?: string) => ['schedules', from, to] as const,
  stats: ['stats'] as const,
}

// ponytail: first 200 workflows only; make it infinite like executions once someone has more.
export const workflowsQuery = () =>
  queryOptions({ queryKey: keys.workflows, queryFn: () => api.workflows({ limit: 200 }) })
export const workflowQuery = (id: string) =>
  queryOptions({ queryKey: keys.workflow(id), queryFn: () => api.workflow(id) })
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

export const useWorkflows = () => useQuery(workflowsQuery())
export const useWorkflow = (id: string) => useQuery(workflowQuery(id))
export const useExecutions = (filter?: ExecutionFilter) => useInfiniteQuery(executionsQuery(filter))
export const useExecution = (id: string) => useQuery(executionQuery(id))
export const useNodeTypes = () => useQuery(nodeTypesQuery())
export const useSchedules = (from?: string, to?: string) => useQuery(schedulesQuery(from, to))
export const useStats = () => useQuery(statsQuery())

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
