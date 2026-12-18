import { expect, test } from '@playwright/test'

// #97: add a Form trigger, listen for a test event, fill and submit the hosted test form, and
// read the submitted values in the editor's output pane.
test('fill and submit a test form; the execution shows the values', async ({ page, context }) => {
  await page.goto('/workflows')
  await expect(page).toHaveURL(/\/login\?next=/)
  await page.getByLabel('Username or email').fill('admin')
  await page.getByLabel('Password', { exact: true }).fill('gate-test-password')
  await page.getByRole('button', { name: 'Log in' }).click()
  await expect(page).toHaveURL(/\/workflows$/)
  await page.getByRole('button', { name: 'New workflow' }).first().click()
  await expect(page).toHaveURL(/\/workflows\/[\w-]+$/)

  await page.getByRole('button', { name: 'Add first node' }).click()
  await page.getByPlaceholder('Search nodes…').fill('Form')
  await page.getByRole('option', { name: /^Form/ }).first().click()
  await page.getByRole('button', { name: 'Add node' }).click() // closes the palette
  const node = page.locator('.react-flow__node', { hasText: 'Form' })
  await expect(node).toHaveCount(1)
  await page.getByRole('button', { name: 'Save', exact: true }).click()
  await expect(page.getByRole('button', { name: 'Saved' })).toBeVisible()

  await page.getByRole('button', { name: 'Listen for test event' }).click()
  const link = page.getByRole('status').getByRole('link', { name: /\/form-test\// })
  const url = await link.getAttribute('href')
  expect(url).toMatch(/\/form-test\/[\w-]+\/contact$/)

  const form = await context.newPage()
  await form.goto(url!)
  await expect(form.getByRole('heading', { name: 'Contact us' })).toBeVisible()
  await form.getByRole('button', { name: 'Submit' }).click() // the browser stops empty required fields
  await expect(form.getByRole('heading', { name: 'Contact us' })).toBeVisible()
  await form.getByLabel('Name').fill('Ada Lovelace')
  await form.getByLabel('Email').fill('ada@example.com')
  await form.getByLabel('Message').fill('Hello from the form')
  await form.getByRole('button', { name: 'Submit' }).click()
  await expect(form.getByText('Thanks, your response was recorded.')).toBeVisible()
  await form.close()

  await expect(node.locator('[data-run]')).toHaveAttribute('data-run', 'SUCCESS')
  await node.dblclick()
  const output = page.getByRole('dialog').getByLabel('Output data', { exact: true })
  await expect(output).toContainText('Ada Lovelace')
  await expect(output).toContainText('ada@example.com')
  await expect(output).toContainText('Hello from the form')
})
