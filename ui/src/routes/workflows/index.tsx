import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/workflows/')({
  head: () => ({ meta: [{ title: 'Workflows · sutra' }] }),
  component: () => (
    <Page title="Workflows" description="Every workflow, its trigger and whether it is active." />
  ),
})
