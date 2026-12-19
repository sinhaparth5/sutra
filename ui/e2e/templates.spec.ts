import { expect, test } from '@playwright/test'

import types from './node-types.json' with { type: 'json' }

const slack = {
  type: 'slack.postMessage',
  source: 'manifest',
  trigger: false,
  inputs: 1,
  outputs: ['main'],
  casePorts: false,
  parameters: {},
  credentialType: 'slackToken',
}

test('a workflow is created from a template and opens in the editor with its nodes', async ({ page }) => {
  let created: { id: string; definition: Record<string, unknown> } | undefined
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'POST' && path === '/workflows') {
      const { definition } = req.postDataJSON() as { definition: { name: string } }
      created = {
        id: 'w9',
        ...{ name: definition.name, active: false, version: 1 },
        ...{ createdAt: '2026-01-01T00:00:00Z', updatedAt: '2026-01-01T00:00:00Z' },
        definition,
      }
      return json(created, 201)
    }
    if (path === '/workflows') return json({ items: [], nextCursor: null })
    if (path === '/workflows/w9') return json(created)
    if (path === '/node-types') return json([...types, slack])
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/workflows')
  await page.getByRole('button', { name: 'Start from a template' }).click()
  const card = page.getByRole('button', { name: /Uptime check/ })
  await expect(card).toContainText('slackToken')
  await card.click()

  await expect(page).toHaveURL(/\/workflows\/w9$/)
  await expect(page.locator('.react-flow__node-sutra')).toHaveCount(3)
  await expect(page.getByTestId('note')).toContainText('Setup')
})
