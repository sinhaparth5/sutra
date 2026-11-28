import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/executions/')({
  head: () => ({ meta: [{ title: 'Executions · sutra' }] }),
  component: () => <Page title="Executions" description="Every run, newest first." />,
})
