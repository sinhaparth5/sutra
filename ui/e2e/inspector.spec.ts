import { expect, test, type Page } from '@playwright/test'

// The engine's real catalog (GET /api/v1/node-types), so every built-in node's schema is exercised.
import types from './node-types.json' with { type: 'json' }

type Def = { nodes: ({ id: string; parameters?: Record<string, unknown> } & Record<string, unknown>)[] }

const node = (type: string, i: number) => ({
  id: `n${i}`,
  name: type,
  type,
  typeVersion: 1,
  parameters: {},
  position: { x: (i % 4) * 320, y: Math.floor(i / 4) * 160 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})

/** Last run's node outputs: manualTrigger n4 → httpRequest n2 → respondToWebhook n6. */
const runs: Record<string, unknown> = {
  n4: { output: [{ json: { id: 41, 'first name': 'Ada' }, port: 'main' }] },
  n2: { input: [{ json: { id: 41 }, input: 0 }], output: [{ json: { ok: true }, port: 'main' }] },
  n0: { output: [{ json: { n: 1 }, port: 'main' }], logs: 'hello from code\n' },
  n3: {
    output: [
      { json: { v: 1 }, port: 'true' },
      { json: { v: 2 }, port: 'true' },
      { json: { v: 3 }, port: 'false' },
    ],
  },
  n5: { output: Array.from({ length: 5000 }, (_, i) => ({ json: { i }, port: 'main' })) },
  n11: {
    output: [
      {
        port: 'main',
        json: {
          text: 'Order 7 has shipped.',
          iterations: 2,
          usage: { inputTokens: 40, outputTokens: 13 },
          toolCalls: [
            {
              iteration: 1,
              name: 'lookup_order',
              input: { order: 7 },
              output: [{ status: 'shipped' }],
              durationMs: 9,
            },
            {
              iteration: 1,
              name: 'send_email',
              input: { to: 'a@b.c' },
              error: 'smtp is down',
              durationMs: 3,
            },
          ],
        },
      },
    ],
  },
}

/** Mocks the engine: one workflow with a node of every type, a three-node chain and its last run. */
async function open(page: Page) {
  const wf = {
    id: 'w1',
    name: 'Inspect',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: {
      version: 1,
      name: 'Inspect',
      nodes: types.map((t, i) => node(t.type, i)),
      edges: [
        { source: 'n4', sourcePort: 'main', target: 'n2', targetPort: 0 },
        { source: 'n2', sourcePort: 'main', target: 'n6', targetPort: 0 },
      ],
    },
  }
  const pins: Record<string, unknown> = {}
  const pinCalls: string[] = []
  const previews: { at: number; expression: string; json: unknown }[] = []
  const external: string[] = []
  // Offline: anything not served by the Vite dev server fails (Monaco must not need a CDN).
  await page.route(
    (u) => u.hostname !== '127.0.0.1',
    (r) => (external.push(r.request().url()), r.abort()),
  )
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'PUT' && path === '/workflows/w1') {
      const { definition } = req.postDataJSON() as { definition: typeof wf.definition }
      Object.assign(wf, { definition, version: wf.version + 1 })
      return json(wf)
    }
    if (req.method() === 'POST' && path === '/expressions/preview') {
      const body = req.postDataJSON() as { expression: string; json: unknown }
      previews.push({ at: Date.now(), ...body })
      return json({ value: `${body.expression} with ${JSON.stringify(body.json)}` })
    }
    if (path === '/workflows/w1') return json(wf)
    if (path === '/node-types') return json(types)
    if (path === '/executions') return json({ items: [{ id: 'e1' }], nextCursor: null })
    const pin = path.match(/^\/workflows\/w1\/pins\/(\w+)$/)
    if (pin && req.method() === 'PUT') {
      pinCalls.push(`PUT ${pin[1]}`)
      return json((pins[pin[1]!] = req.postDataJSON()))
    }
    if (pin && req.method() === 'DELETE') {
      pinCalls.push(`DELETE ${pin[1]}`)
      delete pins[pin[1]!]
      return route.fulfill({ status: 204 })
    }
    if (path === '/workflows/w1/pins') return json(pins)
    const run = path.match(/^\/executions\/e1\/nodes\/(\w+)$/)?.[1]
    if (run && runs[run])
      return json({
        status: 'SUCCESS',
        durationMs: 12,
        itemCount: 1,
        error: null,
        input: [],
        logs: '',
        ...(runs[run] as object),
      })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.goto('/workflows/w1')
  await expect(page.locator('.react-flow__node')).toHaveCount(types.length)
  const dialog = page.getByRole('dialog')
  return {
    wf,
    pins,
    pinCalls,
    previews,
    external,
    dialog,
    /** Double-clicks the node and waits for its drawer. */
    inspect: async (name: string) => {
      await page
        .locator('.react-flow__node')
        .filter({ hasText: new RegExp(`^${name}`) })
        .first()
        .dblclick()
      await expect(dialog.getByRole('textbox', { name: 'Node name' })).toHaveValue(name)
    },
    /** Closes the drawer and saves with Ctrl+S; resolves to the saved definition. */
    save: async () => {
      await page.keyboard.press('Escape')
      await expect(dialog).toBeHidden()
      const v = wf.version
      await page.keyboard.press('ControlOrMeta+S')
      await expect.poll(() => wf.version).toBe(v + 1)
      return wf.definition as unknown as Def
    },
  }
}

const params = (d: Def, id: string) => d.nodes.find((n) => n.id === id)!.parameters ?? {}

/** Types text into the first Monaco editor so labelled, as one insertion (no auto-closing brackets). */
async function monaco(page: Page, label: string, text: string) {
  const ed = page.getByLabel(label, { exact: true }).locator('.monaco-editor').first()
  await expect(ed).toBeVisible()
  await ed.click()
  await page.keyboard.press('ControlOrMeta+A')
  await page.keyboard.press('Delete')
  await page.keyboard.insertText(text)
}

test('every parameter of every built-in node takes an expression and saves', async ({ page }) => {
  test.setTimeout(120_000) // ~90 fields across 12 drawers, each JSON field mounting a Monaco
  const m = await open(page)
  const expected: Record<string, Record<string, unknown>> = {}
  for (const [i, t] of types.entries()) {
    await m.inspect(t.type)
    const props = Object.entries(
      (
        t.parameters as {
          properties?: Record<string, { editor?: string; credentialType?: string; format?: string }>
        }
      ).properties ?? {},
    )
    if (!props.length) await expect(m.dialog.getByText('This node has no parameters.')).toBeVisible()
    const want: Record<string, unknown> = {}
    for (const [k, s] of props) {
      if (s.editor) continue // Code's body is JavaScript, edited in Monaco (next test)
      if (s.credentialType || s.format) continue // pickers (credential, data table) have no expression mode
      const label = k
        .replace(/([a-z0-9])([A-Z])/g, '$1 $2')
        .toLowerCase()
        .replace(/^./, (c) => c.toUpperCase())
      await m.dialog
        .getByRole('button', { name: `${label}: expression`, exact: true })
        .first()
        .click()
      await m.dialog.getByRole('textbox', { name: `${label} expression`, exact: true }).fill(`{{ "${k}" }}`)
      want[k] = `{{ "${k}" }}`
    }
    expected[`n${i}`] = want
    await page.keyboard.press('Escape')
  }
  const saved = await m.save()
  for (const [id, want] of Object.entries(expected)) expect(params(saved, id)).toMatchObject(want)
})

test('fixed controls, expression preview and settings round-trip', async ({ page }) => {
  const m = await open(page)
  const d = m.dialog
  await m.inspect('httpRequest')
  await expect(d.getByLabel('Input data', { exact: true })).toContainText('first name') // Input pane: manualTrigger's output
  await d.getByLabel('Method', { exact: true }).selectOption('POST')
  await d.getByRole('textbox', { name: 'Url', exact: true }).fill('https://api.test/users')
  await d.getByRole('button', { name: 'Add headers' }).click()
  await d.getByLabel('Headers key 1').fill('Accept')
  await d.getByLabel('Headers value 1').fill('application/json')
  await d.getByRole('switch', { name: 'Follow redirects' }).click()
  await d.getByRole('spinbutton', { name: 'Timeout ms', exact: true }).fill('1500')
  await d.getByLabel('Type', { exact: true }).selectOption('bearer')
  await d.getByRole('textbox', { name: 'Token', exact: true }).fill('t0k')
  await monaco(page, 'Body', '{"a": [1, 2]}')

  // Expression mode keeps the text; the preview runs against item 0 of the last run's input.
  await d.getByRole('button', { name: 'Url: expression', exact: true }).click()
  const url = d.getByRole('textbox', { name: 'Url expression', exact: true })
  await expect(url).toHaveValue('https://api.test/users')
  await url.fill('https://api.test/users/{{ $json.id }}')
  const typed = Date.now()
  await expect(d.getByRole('status', { name: 'Expression result' })).toHaveText(
    'https://api.test/users/{{ $json.id }} with {"id":41}',
  )
  const sent = m.previews.find((p) => p.expression.endsWith('{{ $json.id }}'))!
  expect(sent.at - typed).toBeLessThan(300) // debounced, not throttled into the next second

  await d.getByRole('tab', { name: 'Settings' }).click()
  await d.getByRole('switch', { name: 'Retry on fail' }).click()
  await d.getByRole('spinbutton', { name: 'Max tries' }).fill('5')
  await d.getByLabel('On error').selectOption('errorPort')
  await d.getByRole('textbox', { name: 'Notes' }).fill('calls the users API')
  await d.getByRole('textbox', { name: 'Node name' }).fill('Fetch user')

  const saved = await m.save()
  const http = saved.nodes.find((n) => n.id === 'n2')!
  expect(http).toMatchObject({
    name: 'Fetch user',
    retryOnFail: true,
    maxTries: 5,
    onError: 'errorPort',
    notes: 'calls the users API',
    parameters: {
      method: 'POST',
      url: 'https://api.test/users/{{ $json.id }}',
      headers: { Accept: 'application/json' },
      followRedirects: true,
      timeoutMs: 1500,
      auth: { type: 'bearer', token: 't0k' },
      body: { a: [1, 2] },
    },
  })
  await expect(page.locator('.react-flow__node').filter({ hasText: 'Fetch user' })).toBeVisible()
})

test('repeatable groups: setFields rows and if conditions', async ({ page }) => {
  const m = await open(page)
  const d = m.dialog
  await m.inspect('setFields')
  await d.getByRole('button', { name: 'Add fields' }).click()
  await d.getByRole('button', { name: 'Add fields' }).click()
  await d.getByRole('textbox', { name: 'Name', exact: true }).first().fill('total')
  await d.getByLabel('Type', { exact: true }).first().selectOption('number')
  await monaco(page, 'Value', '5')
  await d.getByRole('button', { name: 'Remove fields 2' }).click()
  // The filled entry folds to one summary line and reopens on click.
  const entry = d.getByRole('button', { name: 'total · number · 5' })
  await expect(entry).toHaveAttribute('aria-expanded', 'false')
  await entry.click()
  await expect(d.getByRole('textbox', { name: 'Name', exact: true })).toHaveValue('total')
  await d.getByRole('button', { name: 'Add remove' }).click()
  await d.getByRole('textbox', { name: 'Remove 1', exact: true }).fill('tmp')
  await page.keyboard.press('Escape')

  await m.inspect('if')
  await d.getByLabel('Combine', { exact: true }).selectOption('or')
  await d.getByRole('button', { name: 'Add conditions' }).click()
  await d.getByLabel('Operator', { exact: true }).selectOption('isTrue')
  await d.getByRole('button', { name: 'Left: expression', exact: true }).click()
  await d.getByRole('textbox', { name: 'Left expression', exact: true }).fill('{{ $json.ok }}')

  const saved = await m.save()
  expect(params(saved, 'n8')).toEqual({
    fields: [{ name: 'total', type: 'number', value: 5 }],
    remove: ['tmp'],
  })
  expect(params(saved, 'n3')).toEqual({
    combine: 'or',
    conditions: [{ operator: 'isTrue', left: '{{ $json.ok }}' }],
  })
})

test('Code opens bundled Monaco offline and saves the body', async ({ page }) => {
  const m = await open(page)
  await m.inspect('code')
  await monaco(page, 'Code', 'return items.map((i) => ({ json: { n: i.json.id } }))')
  await m.dialog.getByLabel('Mode', { exact: true }).selectOption('runOnceForEachItem')
  const saved = await m.save()
  expect(params(saved, 'n0')).toEqual({
    code: 'return items.map((i) => ({ json: { n: i.json.id } }))',
    mode: 'runOnceForEachItem',
  })
  expect(m.external).toEqual([])
})

test('input fields insert expressions at the caret, by click or drag', async ({ page }) => {
  const m = await open(page)
  const d = m.dialog
  await m.inspect('httpRequest')
  const input = d.getByLabel('Input data', { exact: true })

  // Click: inserts at the caret of the last focused field.
  await d.getByRole('button', { name: 'Url: expression', exact: true }).click()
  const url = d.getByRole('textbox', { name: 'Url expression', exact: true })
  await url.fill('https://api.test/users/?x=1')
  await url.press('End')
  for (let i = 0; i < 4; i++) await url.press('ArrowLeft') // caret before "?x=1"
  await input.getByRole('button', { name: '{{ $json.id }}' }).click()
  await expect(url).toHaveValue('https://api.test/users/{{ $json.id }}?x=1')

  // Drag: the browser drops the text where it lands; a fixed field becomes an expression.
  await d.getByRole('button', { name: 'Add query' }).click()
  await d.getByLabel('Query key 1').fill('who')
  await input.getByRole('button', { name: '{{ $json["first name"] }}' }).dragTo(d.getByLabel('Query value 1'))
  await expect(d.getByLabel('Query value 1')).toHaveValue('{{ $json["first name"] }}')
  await d.getByRole('button', { name: 'Body: expression', exact: true }).click()
  const body = d.getByRole('textbox', { name: 'Body expression', exact: true })
  await input.getByRole('button', { name: '{{ $json.id }}' }).dragTo(body)
  await expect(body).toHaveValue('{{ $json.id }}')
  await page.keyboard.press('Escape')

  // Further upstream than the direct input: $node["name"].
  await m.inspect('respondToWebhook')
  await expect(input).toContainText('ok')
  await d.getByLabel('Input from').selectOption({ label: 'manualTrigger' })
  await d.getByRole('button', { name: 'Body: expression', exact: true }).click()
  await d.getByRole('textbox', { name: 'Body expression', exact: true }).focus()
  await input.getByRole('button', { name: '{{ $node["manualTrigger"].json.id }}' }).click()

  const saved = await m.save()
  expect(params(saved, 'n2')).toMatchObject({
    url: 'https://api.test/users/{{ $json.id }}?x=1',
    query: { who: '{{ $json["first name"] }}' },
    body: '{{ $json.id }}',
  })
  expect(params(saved, 'n6')).toMatchObject({ body: '{{ $node["manualTrigger"].json.id }}' })
})

test('output pane: ports, console, table view, virtualized rows, pin and unpin', async ({ page }) => {
  const m = await open(page)
  const d = m.dialog
  const out = d.getByLabel('Output data', { exact: true })

  await m.inspect('if')
  await expect(d.getByRole('button', { name: 'true · 2' })).toHaveAttribute('aria-pressed', 'true')
  await d.getByRole('button', { name: 'false · 1' }).click()
  await d.getByRole('radio', { name: 'Table' }).last().click()
  await expect(out.getByText('3', { exact: true })).toBeVisible()
  await page.keyboard.press('Escape')

  await m.inspect('code')
  await d.getByText('Console').click()
  await expect(d.getByLabel('Console')).toHaveText('hello from code')
  await page.keyboard.press('Escape')

  await m.inspect('merge')
  await expect(out).toContainText('item 0')
  expect(await out.locator('[data-index]').count()).toBeLessThan(50) // of 5000

  // Pin httpRequest's output: badge on the canvas, and the pane shows the pinned items.
  await page.keyboard.press('Escape')
  await m.inspect('httpRequest')
  await d.getByRole('button', { name: 'Pin', exact: true }).click()
  await expect(d.getByText('Pinned', { exact: true })).toBeVisible()
  expect(m.pins.n2).toEqual([{ json: { ok: true } }])
  // The modal hides the canvas from the accessibility tree: close it to see the badge.
  await page.keyboard.press('Escape')
  const http = page.locator('.react-flow__node').filter({ hasText: /^httpRequest/ })
  await expect(http.getByRole('img', { name: 'Pinned data' })).toBeVisible()
  await m.inspect('httpRequest')

  // Edit the pinned JSON, then unpin.
  await d.getByRole('button', { name: 'Edit' }).click()
  await monaco(page, 'Pinned data', '{"id": 7}')
  await d.getByRole('button', { name: 'Save pinned data' }).click()
  await expect.poll(() => m.pins.n2).toEqual([{ json: { id: 7 } }])
  await expect(out).toContainText('7')
  await d.getByRole('button', { name: 'Unpin' }).click()
  await expect(d.getByText('Pinned', { exact: true })).toBeHidden()
  await page.keyboard.press('Escape')
  await expect(http.getByRole('img', { name: 'Pinned data' })).toBeHidden()
  expect(m.pinCalls).toEqual(['PUT n2', 'PUT n2', 'DELETE n2'])
})

test('aiAgent output shows its tool calls as an expandable trace', async ({ page }) => {
  const m = await open(page)
  await m.inspect('aiAgent')
  const trace = m.dialog.getByRole('region', { name: 'Agent trace' })
  await expect(trace).toContainText('2 model calls · 2 tool calls · 40 in / 13 out tokens')
  await expect(trace).toContainText('Order 7 has shipped.')
  await expect(trace.getByText('"shipped"')).toBeHidden()
  await trace.getByText('1. lookup_order').click()
  await expect(trace.getByText('"shipped"')).toBeVisible()
  await trace.getByText('1. send_email').click()
  await expect(trace.getByText('smtp is down')).toBeVisible()
})
