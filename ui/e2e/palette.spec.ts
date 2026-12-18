import { expect, test } from '@playwright/test'

const node = (id: string, name: string, type: string, x: number) => ({
  id,
  name,
  type,
  typeVersion: 1,
  parameters: {},
  position: { x, y: 0 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})
const types = [
  { type: 'manualTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'code', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
]
const meta = {
  active: false,
  version: 1,
  createdAt: '2026-01-01T00:00:00Z',
  updatedAt: '2026-01-01T00:00:00Z',
}
const item = (id: string, name: string) => ({
  id,
  name,
  ...meta,
  triggers: ['manualTrigger'],
  nodeCount: 2,
  lastExecution: null,
})
const wf = {
  id: 'w2',
  name: 'Invoice sync',
  ...meta,
  definition: {
    version: 1,
    name: 'Invoice sync',
    nodes: [node('a', 'Start', 'manualTrigger', 0), node('b', 'Parse invoice', 'code', 2000)],
    edges: [{ source: 'a', sourcePort: 'main', target: 'b', targetPort: 0 }],
  },
}

test('Ctrl+K opens a workflow by name, then goes to a node in the editor', async ({ page }) => {
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const path = new URL(route.request().url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/workflows')
      return json({ items: [item('w1', 'Nightly'), item('w2', 'Invoice sync')], nextCursor: null })
    if (path === '/executions') return json({ items: [], nextCursor: null })
    if (path === '/workflows/w2') return json(wf)
    if (path === '/node-types') return json(types)
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/workflows')
  await expect(page.getByText('Nightly').first()).toBeVisible()
  await page.keyboard.press('Control+k')
  const input = page.getByPlaceholder('Search workflows, pages and actions…')
  await input.fill('invoice')
  await page.keyboard.press('Enter')
  await expect(page).toHaveURL(/\/workflows\/w2$/)
  await expect(page.locator('.react-flow__node')).toHaveCount(2)

  // Parse invoice sits far right, off screen after the initial fit at zoom ≤ 1.
  await page.keyboard.press('Control+k')
  await input.fill('go to parse')
  await expect(page.getByRole('option', { name: /Go to node Parse invoice/ })).toBeVisible()
  await page.keyboard.press('Enter')
  const target = page.locator('.react-flow__node', { hasText: 'Parse invoice' })
  await expect(target).toHaveClass(/selected/)
  await expect(target).toBeInViewport()
  await expect(page.locator('.react-flow__node.selected')).toHaveCount(1)

  await page.keyboard.press('Control+k')
  await input.fill('auto-layout')
  await expect(page.getByRole('option', { name: 'Auto-layout' })).toBeVisible()
  await page.keyboard.press('Escape')
  await page.locator('.react-flow__pane').click({ position: { x: 5, y: 5 } })
  await page.keyboard.press('?')
  await expect(page.getByText('Command palette: jump anywhere, go to a node')).toBeVisible()
})
