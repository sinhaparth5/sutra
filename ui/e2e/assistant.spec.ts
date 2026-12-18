import { expect, test } from '@playwright/test'

const node = (id: string, name: string, type: string, x: number, parameters = {}) => ({
  id,
  name,
  type,
  typeVersion: 1,
  parameters,
  position: { x, y: 0 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
  notes: '',
})
const types = [
  { type: 'manualTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'httpRequest', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
]
const proposal = {
  version: 1,
  name: 'Ping',
  nodes: [
    node('t', 'Start', 'manualTrigger', 0),
    node('h', 'Ping', 'httpRequest', 280, { url: 'https://example.com' }),
  ],
  edges: [{ source: 't', sourcePort: 'main', target: 'h', targetPort: 0 }],
}

test('describe a workflow, apply the proposal, undo it, then apply and save', async ({ page }) => {
  const wf = {
    id: 'w1',
    name: 'Empty',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: { version: 1, name: 'Empty', nodes: [], edges: [] },
  }
  const asked: { messages: { role: string; content: string }[] }[] = []
  let saved: typeof proposal | undefined
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/settings/assistant') return json({ credentialId: '', model: 'llama3.2', baseUrl: '' })
    if (path === '/assistant') {
      asked.push(req.postDataJSON() as (typeof asked)[number])
      return json({
        reply: 'Pings example.com when you run it.',
        proposal: { summary: 'Pings example.com.', definition: proposal, warnings: [] },
        usage: { inputTokens: 10, outputTokens: 5 },
      })
    }
    if (req.method() === 'PUT' && path === '/workflows/w1') {
      saved = (req.postDataJSON() as { definition: typeof proposal }).definition
      return json({ ...wf, version: 2, name: saved.name, definition: saved })
    }
    if (path === '/workflows/w1') return json(wf)
    if (path === '/node-types') return json(types)
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/workflows/w1')
  const nodes = page.locator('.react-flow__node')
  await expect(nodes).toHaveCount(0)
  await page.getByRole('button', { name: 'Describe what to build' }).click()

  const sheet = page.getByRole('dialog')
  await sheet.getByRole('textbox', { name: 'Message' }).fill('ping example.com')
  await sheet.getByRole('button', { name: 'Send' }).click()
  const card = sheet.getByLabel('Proposal')
  await expect(card).toContainText('Add')
  await expect(card).toContainText('Ping')
  await expect(card.getByText('review')).toBeVisible() // HTTP node flagged
  expect(asked[0]!.messages).toEqual([{ role: 'user', content: 'ping example.com' }])
  await expect(nodes).toHaveCount(0) // nothing applied by itself

  await card.getByRole('button', { name: 'Apply' }).click()
  await expect(card).toContainText('Applied')
  await expect(nodes).toHaveCount(2)
  await page.keyboard.press('Escape')
  await expect(sheet).toBeHidden()

  // Ctrl+Z takes the whole proposal back off the canvas.
  await page.locator('.react-flow__pane').click({ position: { x: 5, y: 5 } })
  await page.keyboard.press('ControlOrMeta+z')
  await expect(nodes).toHaveCount(0)
  await page.keyboard.press('ControlOrMeta+Shift+z')
  await expect(nodes).toHaveCount(2)

  const save = page.getByRole('button', { name: /^Save/ })
  await save.click()
  await expect(save).toHaveText('Saved')
  expect(saved?.nodes.map((n) => n.name)).toEqual(['Start', 'Ping'])
  expect(saved?.edges).toHaveLength(1)
})

test('without a model the assistant links to settings', async ({ page }) => {
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const path = new URL(route.request().url()).pathname.replace('/api/v1', '')
    const json = (body: unknown) => route.fulfill({ json: body })
    if (path === '/settings/assistant') return json({ credentialId: '', model: '', baseUrl: '' })
    if (path === '/workflows/w1')
      return json({
        id: 'w1',
        name: 'Empty',
        active: false,
        version: 1,
        createdAt: '2026-01-01T00:00:00Z',
        updatedAt: '2026-01-01T00:00:00Z',
        definition: { version: 1, name: 'Empty', nodes: [], edges: [] },
      })
    if (path === '/node-types') return json(types)
    return route.fulfill({ status: 404, json: { error: { code: 'not_found', message: 'mock' } } })
  })
  await page.goto('/workflows/w1')
  await expect(page.getByRole('button', { name: 'Describe what to build' })).toBeVisible()
  await page.keyboard.press('Control+k')
  await page.getByRole('option', { name: /Ask the assistant/ }).click()
  const sheet = page.getByRole('dialog')
  await expect(sheet.getByRole('link', { name: 'Settings → Assistant' })).toBeVisible()
  await expect(sheet.getByRole('textbox', { name: 'Message' })).toBeDisabled()
})
