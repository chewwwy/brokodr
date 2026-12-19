// Use the actual app codec, not a hand-maintained fixture. For Wine the
// executable can be run separately with matching Windows paths.
import assert from 'node:assert/strict';
import { DEFAULT_IO } from '../packages/web/src/web/audio/engine-client.ts';
import { encodePresetFile, decodePresetFile } from '../packages/web/src/web/audio/preset-file.ts';

const [mode, path] = process.argv.slice(2);
assert(path && (mode === 'write' || mode === 'verify'), 'usage: bun scripts/verify-vst3-preset.mjs write|verify path');

if (mode === 'write') {
  await Bun.write(path, encodePresetFile([{
    name: 'Preset interop', category: 'Test', description: '', chain: { io: DEFAULT_IO, slots: [
      { id: 1, type: 'comp', params: { threshold: -18, ratio: 4 }, mix: .63, bypassed: false, collapsed: false },
      { id: 2, type: 'eq', params: { b1Freq: 440, b1Gain: 6 }, mix: 1, bypassed: false, collapsed: false },
    ] },
  }]));
} else {
  const { presets, error } = decodePresetFile(await Bun.file(path).text());
  assert.equal(error, null);
  assert.equal(presets.length, 1);
  const { io, slots } = presets[0].chain;
  assert.deepEqual(io, DEFAULT_IO);
  assert.equal(slots.length, 22);
  const active = slots.filter((slot) => !slot.bypassed);
  assert.deepEqual(active.map((slot) => slot.type), ['comp', 'eq']);
  assert.equal(active[0].mix, .63);
  assert(Math.abs(active[0].params.ratio - 4) < 1e-9);
  assert(Math.abs(active[1].params.b1Freq - 440) < 1e-9);
  assert(Math.abs(active[1].params.b1Gain - 6) < 1e-9);
  console.log('App codec decoded hosted VST3 state with unchanged active rack');
}