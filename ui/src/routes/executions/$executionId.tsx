import { createFileRoute } from '@tanstack/react-router'

import { Editor } from '@/components/editor/editor'
import { Page } from '@/components/page'
import {
  executionQuery,
  nodeTypesQuery,
  useExecution,
  useNodeTypes,
  useWorkflow,
  workflowQuery,
} from '@/lib/queries'

export const Route = createFileRoute('/executions/$executionId')({
  loader: async ({ context: { queryClient: qc }, params }) => {
    const e = await qc.ensureQueryData(executionQuery(params.executionId))
    if (e.workflowId)
      await Promise.all([
        qc.ensureQueryData(workflowQuery(e.workflowId)),
        qc.ensureQueryData(nodeTypesQuery()),
      ])
  },
  head: () => ({ meta: [{ title: 'Execution · sutra' }] }),
  component: function ExecutionPage() {
    const { executionId } = Route.useParams()
    const { data: execution } = useExecution(executionId)
    const { data: workflow } = useWorkflow(execution?.workflowId ?? '')
    const { data: types } = useNodeTypes()
    if (!execution?.workflowId)
      return <Page title="Execution" description={`${executionId} · a CLI run, with no saved workflow`} />
    // ponytail: replays over the workflow's current definition; executions don't snapshot theirs.
    return (
      workflow && types && <Editor key={executionId} workflow={workflow} types={types} replay={execution} />
    )
  },
})
