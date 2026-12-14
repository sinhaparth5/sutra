import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { workflowsQuery } from '@/lib/queries'

export const Route = createFileRoute('/workflows/')({
  loader: ({ context }) => context.queryClient.ensureQueryData(workflowsQuery()),
  head: () => ({ meta: [{ title: 'Workflows · sutra' }] }),
  component: () => (
    <Page title="Workflows" description="Every workflow, its trigger and whether it is active." />
  ),
})
