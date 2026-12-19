import { expect, test } from '@playwright/test'

import types from './node-types.json' with { type: 'json' }

const chatTrigger = {
  type: 'chatTrigger',
  source: 'native',
  trigger: true,
  inputs: 0,
  outputs: ['main'],
  casePorts: false,
  parameters: {},
}

const node = (id: string, type: string, x: number, parameters: Record<string, unknown> = {}) => ({
  id,
  name: type,
  type,
  typeVersion: 1,
  parameters,
  position: { x, y: 0 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})

test('the chat panel sends messages to the test chat and keeps one session until reset', async ({ page }) => {
  const wf = {
    id: 'w1',
    name: 'Support chat',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: {
      version: 1,
      name: 'Support chat',
      nodes: [
        node('c', 'chatTrigger', 0, { path: 'help' }),
        node('a', 'aiAgent', 320, { model: 'm', prompt: '{{ $json.message }}', sessionId: '{{ $json.sessionId }}' }),
      ],
      edges: [{ source: 'c', sourcePort: 'main', target: 'a', targetPort: 0 }],
    },
  }
  let listens = 0
  const sent: { sessionId: string; message: string }[] = []
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'POST' && path === '/workflows/w1/webhook-test') {
      listens++
      return json({
        expiresAt: new Date(Date.now() + 120_000).toISOString(),
        webhooks: [{ triggerId: 'c', methods: ['GET', 'POST'], path: '/chat-test/w1/help' }],
      })
    }
    if (path === '/workflows/w1') return json(wf)
    if (path === '/node-types') return json([...types, chatTrigger])
    if (path === '/executions') return json({ items: [], nextCursor: null })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.route('**/chat-test/w1/help', async (route) => {
    const body = route.request().postDataJSON() as { sessionId: string; message: string }
    sent.push(body)
    await route.fulfill({ json: { reply: `mocked reply to ${body.message}` } })
  })

  await page.goto('/workflows/w1')
  await page.getByRole('button', { name: 'Chat', exact: true }).click()
  const log = page.getByRole('log', { name: 'Chat messages' })
  const box = page.getByRole('textbox', { name: 'Message' })

  await box.fill('hello')
  await box.press('Enter')
  await expect(log).toContainText('mocked reply to hello')
  await box.fill('again')
  await page.getByRole('button', { name: 'Send' }).click()
  await expect(log).toContainText('mocked reply to again')
  expect(listens).toBe(1)
  expect(sent[0]!.sessionId).toMatch(/^[0-9a-f]{32}$/)
  expect(sent[1]!.sessionId).toBe(sent[0]!.sessionId)

  await page.getByRole('button', { name: 'New session' }).click()
  await expect(log).not.toContainText('mocked reply')
  await box.fill('fresh')
  await box.press('Enter')
  await expect(log).toContainText('mocked reply to fresh')
  expect(sent[2]!.sessionId).not.toBe(sent[0]!.sessionId)
})
