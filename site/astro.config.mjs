// UnSpike's website. `npm run build` writes plain HTML pages into dist/; the
// GitHub Actions workflow .github/workflows/pages.yml builds and publishes them
// to GitHub Pages on every push to main.
//
// The pages sit side by side (index.html, compatibility.html, comparison.html)
// and link to each other and to their assets with relative URLs, so the site
// works under any base path and straight from the disk (file://).
// Nothing in the pages needs JavaScript.
import { defineConfig } from 'astro/config';
import { rm } from 'node:fs/promises';

// Astro's content layer leaves two empty module stubs in the output; the site
// does not use it, so they are removed once the pages are written.
const dropContentStubs = {
  name: 'drop-content-stubs',
  hooks: {
    'astro:build:done': async ({ dir }) => {
      for (const f of ['content-assets.mjs', 'content-modules.mjs'])
        await rm(new URL(f, dir), { force: true });
    },
  },
};

export default defineConfig({
  build: { format: 'file' },
  compressHTML: false,
  devToolbar: { enabled: false },
  integrations: [dropContentStubs],
});
