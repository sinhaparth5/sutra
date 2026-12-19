import type { Definition } from '@/lib/api'

// ui/src/templates/*.json, bundled at build time; engine/tests/templates_test.cpp validates each one.
export type Template = { slug: string; description: string; tags: string[]; workflow: Definition }

const files = import.meta.glob<Omit<Template, 'slug'>>('../templates/*.json', {
  eager: true,
  import: 'default',
})

export const templates: Template[] = Object.entries(files).map(([path, t]) => ({
  slug: path.slice(path.lastIndexOf('/') + 1, -'.json'.length),
  ...t,
}))
