import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/workflows/$workflowId')({
  component: function WorkflowPage() {
    const { workflowId } = Route.useParams()
    return <Page title="Workflow" description={workflowId} />
  },
})
