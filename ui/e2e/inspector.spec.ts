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

/** Mocks the engine: one workflow with a node of every type; the last run gave httpRequest {id: 41}. */
async function open(page: Page) {
  const wf = {
    id: 'w1',
    name: 'Inspect',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: { version: 1, name: 'Inspect', nodes: types.map((t, i) => node(t.type, i)), edges: [] },
  }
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
    if (path === '/executions/e1/nodes/n2')
      return json({ input: [{ json: { id: 41 }, input: 0 }], output: [{ json: { ok: true }, port: 'main' }] })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.goto('/workflows/w1')
  await expect(page.locator('.react-flow__node')).toHaveCount(types.length)
  const dialog = page.getByRole('dialog')
  return {
    wf,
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
  await page.keyboard.insertText(text)
}

test('every parameter of every built-in node takes an expression and saves', async ({ page }) => {
  test.setTimeout(120_000) // ~80 fields across 11 drawers, each JSON field mounting a Monaco
  const m = await open(page)
  const expected: Record<string, Record<string, unknown>> = {}
  for (const [i, t] of types.entries()) {
    await m.inspect(t.type)
    const props = Object.entries(
      (t.parameters as { properties?: Record<string, { editor?: string }> }).properties ?? {},
    )
    if (!props.length) await expect(m.dialog.getByText('This node has no parameters.')).toBeVisible()
    const want: Record<string, unknown> = {}
    for (const [k, s] of props) {
      if (s.editor) continue // Code's body is JavaScript, edited in Monaco (next test)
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
  await expect(d.getByText('"id": 41')).toBeVisible() // Input pane: last run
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
