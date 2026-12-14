import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { executionsQuery } from '@/lib/queries'

export const Route = createFileRoute('/executions/')({
  loader: ({ context }) => context.queryClient.ensureInfiniteQueryData(executionsQuery()),
  head: () => ({ meta: [{ title: 'Executions · sutra' }] }),
  component: () => <Page title="Executions" description="Every run, newest first." />,
})
