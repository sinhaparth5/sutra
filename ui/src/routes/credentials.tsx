import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/credentials')({
  head: () => ({ meta: [{ title: 'Credentials · sutra' }] }),
  component: () => <Page title="Credentials" description="Encrypted secrets used by integration nodes." />,
})
