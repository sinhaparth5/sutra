import { defineConfig } from '@playwright/test'

// The API is mocked per test (e2e/*.spec.ts), so only the Vite dev server is needed.
export default defineConfig({
  testDir: 'e2e',
  use: { baseURL: 'http://127.0.0.1:5199', browserName: 'chromium' },
  webServer: {
    command: 'vite --host 127.0.0.1 --port 5199 --strictPort',
    url: 'http://127.0.0.1:5199',
    reuseExistingServer: true,
  },
})
