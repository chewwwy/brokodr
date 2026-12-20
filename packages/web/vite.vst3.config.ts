import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import tailwind from '@tailwindcss/vite';
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';

const require = createRequire(import.meta.url);

// The DAW owns the audio engine. This entry ships only local UI assets; no
// server, API, analytics, worklet, service worker or dev runtime is bundled.
export default defineConfig({
  plugins: [react(), tailwind(), {
    name: 'brokodr-tailwind-license',
    generateBundle() {
      const folder = dirname(require.resolve('tailwindcss/package.json'));
      this.emitFile({ type: 'asset', fileName: 'Tailwind-CSS-LICENSE.txt', source: readFileSync(resolve(folder, 'LICENSE')) });
    },
  }],
  publicDir: false,
  base: './',
  build: {
    target: 'chrome120',
    license: { fileName: 'JS-LICENSES.md' },
    outDir: 'dist-vst3',
    emptyOutDir: true,
    modulePreload: false,
    rollupOptions: { input: resolve(import.meta.dirname, 'vst3.html') },
  },
});
