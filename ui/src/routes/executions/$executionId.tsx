import { useQuery } from '@tanstack/react-query'
import { createFileRoute } from '@tanstack/react-router'

import { Editor } from '@/components/editor/editor'
import { Page } from '@/components/page'
import {
  executionQuery,
  nodeTypesQuery,
  useExecution,
  useNodeTypes,
  useWorkflow,
  versionQuery,
  workflowQuery,
} from '@/lib/queries'

export const Route = createFileRoute('/executions/$executionId')({
  loader: async ({ context: { queryClient: qc }, params }) => {
    const e = await qc.ensureQueryData(executionQuery(params.executionId))
    if (e.workflowId)
      await Promise.all([
        qc.ensureQueryData(workflowQuery(e.workflowId)),
        qc.ensureQueryData(nodeTypesQuery()),
        // The version it ran; a missing one (pruned with no run left) falls back to the current.
        e.workflowVersion &&
          qc.ensureQueryData(versionQuery(e.workflowId, e.workflowVersion)).catch(() => {}),
      ])
  },
  head: () => ({ meta: [{ title: 'Execution · sutra' }] }),
  component: function ExecutionPage() {
    const { executionId } = Route.useParams()
    const { data: execution } = useExecution(executionId)
    const { data: workflow } = useWorkflow(execution?.workflowId ?? '')
    const { data: types } = useNodeTypes()
    // Replays over the definition that ran, or the current one for runs from before version history.
    const v = execution?.workflowVersion
    const ran = useQuery({
      ...versionQuery(execution?.workflowId ?? '', v ?? 0),
      enabled: !!v && !!workflow && v !== workflow.version,
      retry: false,
    })
    if (!execution?.workflowId)
      return <Page title="Execution" description={`${executionId} · a CLI run, with no saved workflow`} />
    const waiting = ran.fetchStatus === 'fetching' && !ran.data
    const shown =
      workflow && ran.data && v !== workflow.version
        ? { ...workflow, definition: ran.data.definition }
        : workflow
    return (
      shown &&
      types &&
      !waiting && <Editor key={executionId} workflow={shown} types={types} replay={execution} />
    )
  },
})
