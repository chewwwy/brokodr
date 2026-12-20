import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import tailwind from '@tailwindcss/vite';
import { resolve } from 'node:path';

// The DAW owns the audio engine. This entry ships only local UI assets; no
// server, API, analytics, worklet, service worker or dev runtime is bundled.
export default defineConfig({
  plugins: [react(), tailwind()],
  publicDir: false,
  base: './',
  build: {
    target: 'chrome120',
    outDir: 'dist-vst3',
    emptyOutDir: true,
    modulePreload: false,
    rollupOptions: { input: resolve(import.meta.dirname, 'vst3.html') },
  },
});
