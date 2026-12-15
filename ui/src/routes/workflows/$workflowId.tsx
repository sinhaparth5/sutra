import { createFileRoute } from '@tanstack/react-router'

import { Editor } from '@/components/editor/editor'
import { nodeTypesQuery, useNodeTypes, useWorkflow, workflowQuery } from '@/lib/queries'

export const Route = createFileRoute('/workflows/$workflowId')({
  loader: ({ context, params }) =>
    Promise.all([
      context.queryClient.ensureQueryData(workflowQuery(params.workflowId)),
      context.queryClient.ensureQueryData(nodeTypesQuery()),
    ]),
  head: () => ({ meta: [{ title: 'Workflow · sutra' }] }),
  component: function WorkflowPage() {
    const { workflowId } = Route.useParams()
    const { data: workflow } = useWorkflow(workflowId)
    const { data: types } = useNodeTypes()
    // The loader filled both queries; key by id so switching workflows starts a fresh canvas.
    return workflow && types && <Editor key={workflowId} workflow={workflow} types={types} />
  },
})
