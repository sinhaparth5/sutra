import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/executions/$executionId')({
  head: () => ({ meta: [{ title: 'Execution · sutra' }] }),
  component: function ExecutionPage() {
    const { executionId } = Route.useParams()
    return <Page title="Execution" description={executionId} />
  },
})
