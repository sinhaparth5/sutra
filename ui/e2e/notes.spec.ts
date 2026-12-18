import { expect, test } from '@playwright/test'

const types = [
  { type: 'manualTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
]

test('a sticky note is added, edited, resized, saved and still there after a reload', async ({ page }) => {
  const wf = {
    id: 'w1',
    name: 'Notes',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: {
      version: 1,
      name: 'Notes',
      nodes: [
        {
          id: 'a',
          name: 'Start',
          type: 'manualTrigger',
          typeVersion: 1,
          parameters: {},
          position: { x: 0, y: 0 },
          disabled: false,
          retryOnFail: false,
          maxTries: 3,
          timeoutMs: 0,
          onError: 'stop',
        },
      ],
      edges: [],
    } as Record<string, unknown>,
  }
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
    if (path === '/workflows/w1') return json(wf)
    if (path === '/node-types') return json(types)
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.goto('/workflows/w1')
  await expect(page.locator('.react-flow__node')).toHaveCount(1)

  // Add from the canvas menu, then write markdown in it.
  const pane = page.locator('.react-flow__pane')
  const box = (await pane.boundingBox())!
  await pane.click({ button: 'right', position: { x: box.width / 2, y: box.height - 220 } })
  await page.getByRole('menuitem', { name: 'Add note' }).click()
  const note = page.getByTestId('note')
  await expect(note).toHaveCount(1)
  await note.dblclick()
  await page.getByLabel('Note text').fill('**Setup**\n\n- add a credential\n- see [docs](https://example.com)')
  await page.getByRole('button', { name: 'Note color blue' }).click()
  await expect(note.locator('strong')).toHaveText('Setup')
  await expect(note.getByRole('link', { name: 'docs' })).toHaveAttribute('href', 'https://example.com')
  await expect(note.locator('li')).toHaveCount(2)

  // Resize from the bottom-right corner; notes take no part in auto-layout.
  const before = (await note.boundingBox())!
  const handle = page.locator('.react-flow__resize-control.handle.bottom.right')
  const h = (await handle.boundingBox())!
  await page.mouse.move(h.x + h.width / 2, h.y + h.height / 2)
  await page.mouse.down()
  await page.mouse.move(h.x + 100, h.y + 60, { steps: 5 })
  await page.mouse.up()
  await expect.poll(async () => (await note.boundingBox())!.width).toBeGreaterThan(before.width + 50)

  // Shift+N adds another note and undo takes it away again.
  await pane.click({ position: { x: 10, y: 10 } })
  await page.keyboard.press('Shift+N')
  await expect(note).toHaveCount(2)
  await page.keyboard.press('Control+Z')
  await expect(note).toHaveCount(1)

  await page.getByRole('button', { name: /^Save/ }).click()
  await expect(page.getByRole('button', { name: 'Saved' })).toBeVisible()
  const notes = wf.definition.notes as { text: string; color: string; size: { width: number } }[]
  expect(notes).toHaveLength(1)
  expect(notes[0]).toMatchObject({ text: expect.stringContaining('**Setup**'), color: 'blue' })
  expect(notes[0]!.size.width).toBeGreaterThan(240)

  await page.reload()
  await expect(note).toHaveCount(1)
  await expect(note.locator('strong')).toHaveText('Setup')
  await expect(page.getByRole('button', { name: 'Saved' })).toBeVisible()
})
