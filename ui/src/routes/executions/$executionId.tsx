import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { executionQuery } from '@/lib/queries'

export const Route = createFileRoute('/executions/$executionId')({
  loader: ({ context, params }) => context.queryClient.ensureQueryData(executionQuery(params.executionId)),
  head: () => ({ meta: [{ title: 'Execution · sutra' }] }),
  component: function ExecutionPage() {
    const { executionId } = Route.useParams()
    return <Page title="Execution" description={executionId} />
  },
})
