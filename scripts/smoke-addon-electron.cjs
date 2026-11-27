// Run with ELECTRON_RUN_AS_NODE=1 <electron> scripts/smoke-addon-electron.cjs <brokodr.node>.
// No windows, permissions, or physical audio endpoints required.
const assert = require('node:assert/strict');
const { resolve } = require('node:path');

assert.match(process.versions.electron ?? '', /^30\./, 'this smoke test must run inside Electron 30');
assert.ok(process.argv[2], 'pass the path to brokodr.node');
const bk = require(resolve(process.argv[2]));
const sampleRate = 44100;
const blockFrames = 128;
const frames = blockFrames * 2 + 1;

try {
  assert.equal(bk.listDevices('offline')[0].id, 'offline');
  const created = bk.create({ sampleRate, maxBlock: blockFrames });
  assert.equal(created.ok, true, created.error);
  const stream = bk.open({ driver: 'offline', blockFrames, silentFrames: frames });
  assert.equal(stream.ok, true, stream.error);
  const status = bk.status();
  assert.equal(status.driver, 'offline');
  assert.equal(status.sampleRate, sampleRate);
  assert.equal(status.blockFrames, blockFrames);
  assert.equal(status.open, false); // synchronous render already finished
  assert.equal(bk.stats().frames, frames);
  assert.equal(bk.stats().renders, 3);
  const meters = new Float64Array(bk.meterFields);
  assert.equal(bk.meters(meters), true);
  assert.ok(meters.every(Number.isFinite));
} finally {
  bk.destroy();
}
assert.throws(() => bk.stats(), { code: 'BK_NO_HOST' });
console.log(`Electron ${process.versions.electron}: native offline smoke PASS (${frames} frames)`);
