import tailwindcss from '@tailwindcss/vite'
import { tanstackRouter } from '@tanstack/router-plugin/vite'
import react from '@vitejs/plugin-react'
import { fileURLToPath } from 'node:url'
import { defineConfig, type Plugin } from 'vite'

const engine = 'http://localhost:8080'

// The Code editor only edits JavaScript and JSON. monaco-editor's entry also registers about 80
// other tokenizers, the CSS/HTML language services with their workers, and an LSP client. Every
// one of those chunks gets embedded in the binary (#85), so they are replaced with empty modules.
const monacoUnused =
  /monaco-editor\/esm\/vs\/(languages\/definitions\/(?!javascript\/|typescript\/)[^/]+\/register|languages\/features\/(css|html)\/register|external\/monaco-lsp-client\/out\/index)\.js$/
const trimMonaco: Plugin = {
  name: 'sutra:trim-monaco',
  enforce: 'pre',
  load: (id) => (monacoUnused.test(id) ? 'export {}' : null),
}

export default defineConfig({
  // pnpm sets npm_package_version from ui/package.json; release.yml checks it matches the tag.
  define: { __SUTRA_VERSION__: JSON.stringify(process.env.npm_package_version ?? 'dev') },
  plugins: [
    trimMonaco,
    tanstackRouter({ target: 'react', autoCodeSplitting: true }),
    react(),
    tailwindcss(),
  ],
  resolve: { alias: { '@': fileURLToPath(new URL('./src', import.meta.url)) } },
  build: {
    // Hash-only file names under /_sutra/: no framework, route or component names leak
    // into the network tab. Keep the dir in sync with kStaticPrefix in http_server.cpp.
    assetsDir: '_sutra',
    sourcemap: false,
    // Monaco (~4 MB) and its TS worker (~7 MB) are lazy chunks loaded only by the inspector.
    chunkSizeWarningLimit: 7500,
    rolldownOptions: {
      // react-compiler-runtime's "use no memo" directive is meant to be dropped by bundlers.
      onwarn(w, warn) {
        if (w.code !== 'MODULE_LEVEL_DIRECTIVE') warn(w)
      },
      output: {
        entryFileNames: '_sutra/[hash].js',
        chunkFileNames: '_sutra/[hash].js',
        assetFileNames: '_sutra/[hash][extname]',
      },
    },
  },
  // Monaco's workers, named the same way.
  worker: {
    format: 'es',
    rolldownOptions: {
      output: {
        entryFileNames: '_sutra/[hash].js',
        chunkFileNames: '_sutra/[hash].js',
        assetFileNames: '_sutra/[hash][extname]',
      },
    },
  },
  server: {
    proxy: {
      '/api': { target: engine, ws: true },
      '/webhook': engine,
      '/webhook-test': engine,
      '/chat': engine,
      '/chat-test': engine,
      '/mcp': engine,
      '/oauth2': engine,
    },
  },
})
