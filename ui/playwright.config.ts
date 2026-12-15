import { defineConfig } from '@playwright/test'

// The API is mocked per test (e2e/*.spec.ts). Tests run against the production build, the bundle
// that is embedded in the engine binary (the dev server takes ~25 s to serve Monaco unbundled).
export default defineConfig({
  testDir: 'e2e',
  use: { baseURL: 'http://127.0.0.1:5199', browserName: 'chromium' },
  webServer: {
    command: 'vite build && vite preview --host 127.0.0.1 --port 5199 --strictPort',
    url: 'http://127.0.0.1:5199',
    reuseExistingServer: true,
    timeout: 180_000,
  },
})
