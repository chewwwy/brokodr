#!/usr/bin/env node
// Linux: node scripts/verify-addon.mjs && bun run build && xvfb-run -a node scripts/verify-native-ipc.mjs
// Windows: build the Electron addon first; no display wrapper is needed.
import { spawn, execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { createReadStream, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = fileURLToPath(new URL('../', import.meta.url));
const desktop = path.join(root, 'packages/desktop');
const electron = createRequire(path.join(desktop, 'package.json'))('electron');
const scratch = mkdtempSync(path.join(root, 'packages/native/build/test-native-ipc-'));
try {
  const bundle = path.join(scratch, 'fixture.js');
  execFileSync('bun', ['build', 'scripts/native-ipc-renderer.mjs', '--target=browser', '--outfile', bundle], { cwd: root, stdio: 'inherit' });
  const js = readFileSync(bundle);
  for (const mode of ['offline', 'default']) {
    const { promise, resolve, reject } = Promise.withResolvers();
    const server = createServer(async (req, res) => {
      const route = new URL(req.url, 'http://localhost').pathname;
      res.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
      res.setHeader('Cross-Origin-Embedder-Policy', 'credentialless');
      if (route === '/result' && req.method === 'POST') {
        let body = '';
        for await (const chunk of req) body += chunk;
        res.end('ok');
        const report = JSON.parse(body);
        if (report.error) reject(new Error(report.error));
        else resolve(report.result);
      } else if (route === '/fixture.js') {
        res.setHeader('Content-Type', 'text/javascript');
        res.end(js);
      } else if (/^\/dsp\/[a-z0-9_/.-]+$/i.test(route) && !route.includes('..')) {
        res.setHeader('Content-Type', route.endsWith('.wasm') ? 'application/wasm' : 'text/javascript');
        createReadStream(path.join(root, 'packages/web/public', route)).on('error', () => { res.statusCode = 404; res.end(); }).pipe(res);
      } else {
        res.setHeader('Content-Type', 'text/html');
        res.end('<!doctype html><meta charset="utf-8"><script type="module" src="/fixture.js"></script>');
      }
    });
    // Listen on IPv4; Electron also resolves localhost to IPv4 for the foreign-origin test.
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const env = { ...process.env, BROKODR_NATIVE_AUDIO: '',
      BROKODR_DEV_URL: `http://127.0.0.1:${server.address().port}/${mode}`, BROKODR_NATIVE_OFFLINE: mode === 'offline' ? '1' : '' };
    // On Windows the presence of this variable can enable Node mode even when empty.
    for (const key of Object.keys(env)) if (key.toUpperCase() === 'ELECTRON_RUN_AS_NODE') delete env[key];
    const child = spawn(electron, [desktop, ...(process.platform === 'linux' ? ['--no-sandbox', '--disable-dev-shm-usage'] : []),
      `--user-data-dir=${path.join(scratch, mode)}`, '--use-fake-device-for-media-stream'], {
      cwd: desktop, stdio: 'inherit', env,
    });
    const closed = once(child, 'close');
    child.on('error', reject);
    void closed.then(([code]) => reject(new Error(`Electron exited early (${code})`)), reject);
    const timer = setTimeout(() => reject(new Error(`Electron ${mode} timed out`)), 35_000);
    try { console.log(`PASS ${await promise}`); }
    finally {
      clearTimeout(timer);
      child.kill();
      server.closeAllConnections();
      server.close();
      await closed.catch(() => {});
    }
  }
} finally {
  rmSync(scratch, { force: true, recursive: true, maxRetries: 10 });
}
