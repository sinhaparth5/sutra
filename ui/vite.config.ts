import tailwindcss from '@tailwindcss/vite'
import { tanstackRouter } from '@tanstack/router-plugin/vite'
import react from '@vitejs/plugin-react'
import { fileURLToPath } from 'node:url'
import { defineConfig } from 'vite'

const engine = 'http://localhost:8080'

export default defineConfig({
  plugins: [tanstackRouter({ target: 'react', autoCodeSplitting: true }), react(), tailwindcss()],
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
      '/oauth2': engine,
    },
  },
})
