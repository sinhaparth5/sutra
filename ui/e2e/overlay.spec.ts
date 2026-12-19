import { expect, test, type Page, type WebSocketRoute } from '@playwright/test'

const node = (id: string, name: string, type: string, x: number) => ({
  id,
  name,
  type,
  typeVersion: 1,
  parameters: type === 'webhookTrigger' ? { method: 'POST', path: 'hook' } : {},
  position: { x, y: 0 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})
const types = [
  { type: 'webhookTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'code', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'httpRequest', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
]
const wf = {
  id: 'w1',
  name: 'Gate',
  active: false,
  version: 1,
  createdAt: '2026-01-01T00:00:00Z',
  updatedAt: '2026-01-01T00:00:00Z',
  definition: {
    version: 1,
    name: 'Gate',
    nodes: [
      node('a', 'Hook', 'webhookTrigger', 0),
      node('b', 'Code', 'code', 300),
      node('c', 'Fetch', 'httpRequest', 600),
    ],
    edges: [
      { source: 'a', sourcePort: 'main', target: 'b', targetPort: 0 },
      { source: 'b', sourcePort: 'main', target: 'c', targetPort: 0 },
    ],
  },
}
const detail = {
  id: 'e9',
  workflowId: 'w1',
  mode: 'webhook',
  status: 'FAILED',
  startedAt: '2026-01-01T00:00:00Z',
  finishedAt: '2026-01-01T00:00:01Z',
  error: 'boom',
  retryOf: null,
  nodes: [
    {
      nodeId: 'a',
      status: 'SUCCESS',
      startedAt: '2026-01-01T00:00:00Z',
      durationMs: 1,
      itemCount: 1,
      error: null,
    },
    {
      nodeId: 'b',
      status: 'SUCCESS',
      startedAt: '2026-01-01T00:00:00Z',
      durationMs: 7,
      itemCount: 2,
      error: null,
    },
    {
      nodeId: 'c',
      status: 'FAILED',
      startedAt: '2026-01-01T00:00:00Z',
      durationMs: 3,
      itemCount: 0,
      error: 'boom',
    },
  ],
}

/** Mocks the engine; `frame()` pushes a telemetry frame for execution x1 of w1. */
async function open(page: Page, at: string) {
  let ws: WebSocketRoute | undefined
  await page.routeWebSocket(/\/api\/v1\/ws/, (r) => void (ws = r))
  const calls: string[] = []
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'POST') calls.push(path)
    if (path === '/workflows/w1/run') return json({ executionId: 'x1' }, 202)
    if (path === '/workflows/w1/webhook-test')
      return json({
        expiresAt: new Date(Date.now() + 120_000).toISOString(),
        webhooks: [{ triggerId: 'a', methods: ['POST'], path: '/webhook-test/w1/hook' }],
      })
    if (path === '/workflows/w1') return json(wf)
    if (path === '/workflows/w1/pins') return json({})
    if (path === '/node-types') return json(types)
    if (path === '/executions/e9') return json(detail)
    if (path === '/executions/e9/nodes/b')
      return json({
        ...detail.nodes[1],
        input: [{ json: { n: 1 }, input: 0 }],
        output: [{ json: { doubled: 2 }, port: 'main' }],
        logs: 'hello from code',
      })
    if (path === '/executions/e9/retry') return json({ executionId: 'e10' }, 202)
    if (path === '/executions/e10') return json({ ...detail, id: 'e10', status: 'RUNNING', nodes: [] })
    if (path === '/executions/e10/cancel') return json({ id: 'e10', status: 'canceling' }, 202)
    if (path === '/executions') return json({ items: [], nextCursor: null })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.goto(at)
  await expect(page.locator('.react-flow__node')).toHaveCount(3)
  await expect.poll(() => !!ws).toBe(true)
  const frame = (f: Record<string, unknown>) =>
    ws!.send(
      JSON.stringify({ serverTime: new Date().toISOString(), executionId: 'x1', workflowId: 'w1', ...f }),
    )
  const status = (name: string) => page.locator('.react-flow__node', { hasText: name }).locator('[data-run]')
  return { calls, frame, status }
}

test('a run lights each node up in order, counts edge items and opens the failed node', async ({ page }) => {
  const { calls, frame, status } = await open(page, '/workflows/w1')
  await page.getByRole('button', { name: 'Test workflow' }).click()
  expect(calls).toEqual(['/workflows/w1/run'])

  frame({ type: 'EXECUTION_STARTED', mode: 'manual' })
  frame({ type: 'NODE_RUNNING', nodeId: 'a' })
  await expect(status('Hook')).toHaveAttribute('data-run', 'RUNNING')
  await expect(status('Code')).toHaveCount(0)
  const done = { type: 'NODE_COMPLETED', status: 'SUCCESS', error: '' }
  frame({ ...done, nodeId: 'a', durationMs: 4, itemCount: { main: 1 } })
  frame({ type: 'NODE_RUNNING', nodeId: 'b' })
  await expect(status('Hook')).toHaveAttribute('data-run', 'SUCCESS')
  await expect(status('Code')).toHaveAttribute('data-run', 'RUNNING')
  await expect(page.getByText('4 ms')).toBeVisible()
  await expect(page.getByText('1 item', { exact: true })).toBeVisible()
  frame({ ...done, nodeId: 'b', durationMs: 9, itemCount: { main: 3 } })
  // Another execution's frames leave this overlay alone.
  frame({ type: 'NODE_RUNNING', nodeId: 'c', executionId: 'other' })
  await expect(page.getByText('3 items')).toBeVisible()
  await expect(status('Fetch')).toHaveCount(0)

  frame({
    type: 'NODE_FAILED',
    nodeId: 'c',
    status: 'FAILED',
    durationMs: 2,
    itemCount: {},
    error: 'refused',
  })
  await expect(status('Fetch')).toHaveAttribute('data-run', 'FAILED')
  await expect(page.getByRole('dialog')).toContainText('Fetch')

  // The next run (here a production webhook run) starts from a clean overlay.
  await page.keyboard.press('Escape')
  frame({ type: 'EXECUTION_STARTED', mode: 'webhook', executionId: 'x2' })
  await expect(page.locator('[data-run]')).toHaveCount(0)
})

test('listen for test event shows the test URL with a countdown', async ({ page }) => {
  const { calls } = await open(page, '/workflows/w1')
  await page.getByRole('button', { name: 'Listen for test event' }).click()
  expect(calls).toEqual(['/workflows/w1/webhook-test'])
  const box = page.getByRole('status').filter({ hasText: 'Listening' })
  await expect(box).toContainText(/Listening for a test event · 1[12]\ds/)
  await expect(box).toContainText('/webhook-test/w1/hook')
  await expect(box.getByRole('button', { name: /^Copy http/ })).toBeVisible()
})

test('a past execution replays read-only', async ({ page }) => {
  const { calls, status } = await open(page, '/executions/e9')
  await expect(status('Hook')).toHaveAttribute('data-run', 'SUCCESS')
  await expect(status('Fetch')).toHaveAttribute('data-run', 'FAILED')
  await expect(page.getByText('7 ms')).toBeVisible()
  await expect(page.getByText('2 items')).toBeVisible() // Code → Fetch, from the stored total
  await expect(page.getByRole('button', { name: 'Add node' })).toHaveCount(0)
  await expect(page.getByRole('link', { name: 'Open in editor' })).toBeVisible()
  await expect(page.getByText('failed', { exact: true })).toBeVisible()

  // Double-click: that node's input and output in this run, nothing editable.
  await page.locator('.react-flow__node', { hasText: 'Code' }).dblclick()
  const dialog = page.getByRole('dialog')
  await expect(dialog.getByLabel('Input data', { exact: true })).toContainText('n')
  await expect(dialog.getByLabel('Output data', { exact: true })).toContainText('doubled')
  await expect(dialog.getByRole('button', { name: 'Pin' })).toBeHidden()
  await page.keyboard.press('Escape')

  // Retry opens the new run, whose Cancel stops it.
  await page.getByRole('button', { name: 'Retry' }).click()
  await expect(page).toHaveURL(/\/executions\/e10$/)
  await page.getByRole('button', { name: 'Cancel' }).click()
  expect(calls).toEqual(['/executions/e9/retry', '/executions/e10/cancel'])
})

test('the timeline shows a bar per node run, the slowest first, and opens a node on click', async ({
  page,
}) => {
  await open(page, '/executions/e9')
  await page.getByRole('button', { name: 'Timeline' }).click()
  const dialog = page.getByRole('dialog', { name: 'Timeline' })
  await expect(dialog.getByTestId('timeline-bar')).toHaveCount(3)
  await expect(dialog).toContainText('up to 3 at once') // all three start together in the mock
  await expect(dialog.getByLabel('Slowest nodes').getByRole('button').first()).toContainText('Code')
  await expect(dialog.getByTestId('timeline-bar').filter({ hasText: 'Fetch' })).toHaveAttribute(
    'title',
    /failed · 3 ms[\s\S]*boom/,
  )
  await dialog.getByTestId('timeline-bar').filter({ hasText: 'Code' }).click()
  await expect(page.getByRole('dialog', { name: 'Code' })).toContainText('doubled')
})
