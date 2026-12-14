import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { nodeTypesQuery, workflowQuery } from '@/lib/queries'

export const Route = createFileRoute('/workflows/$workflowId')({
  loader: ({ context, params }) =>
    Promise.all([
      context.queryClient.ensureQueryData(workflowQuery(params.workflowId)),
      context.queryClient.ensureQueryData(nodeTypesQuery()),
    ]),
  head: () => ({ meta: [{ title: 'Workflow · sutra' }] }),
  component: function WorkflowPage() {
    const { workflowId } = Route.useParams()
    return <Page title="Workflow" description={workflowId} />
  },
})
