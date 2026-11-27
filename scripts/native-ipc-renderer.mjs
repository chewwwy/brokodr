import { NativeBackend } from '../packages/web/src/web/audio/native-backend.ts';
import { EngineClient } from '../packages/web/src/web/audio/engine-client.ts';
import { FILE_FIELD, FILE_ROUTE } from '../packages/web/src/web/audio/backend.ts';
import { encodeWav } from '../packages/web/src/web/audio/recorder.ts';

const assert = (value, label) => { if (!value) throw new Error(label); };
const rejects = async (fn, match) => {
  try { await fn(); } catch (error) { assert(match.test(String(error)), String(error)); return; }
  throw new Error(`Expected rejection: ${match}`);
};
const send = async (result) => { await fetch('/result', { method: 'POST', body: JSON.stringify(result) }); };
const test = async () => {
  const ipc = window.electronAPI?.nativeAudio;
  assert(typeof ipc === 'function' && window.managedAuth, 'sandboxed preload and managed auth exposed');
  if (location.pathname === '/foreign') {
    await rejects(() => ipc('probe'), /restricted/);
    await rejects(() => window.electronAPI.minimize(), /restricted/);
    return 'offline bridge, session replay, fallback and navigation isolation';
  }
  const probe = await ipc('probe');
  if (location.pathname === '/default') {
    assert(probe.driver === null, 'native is opt-in');
    const client = new EngineClient();
    await client.start();
    assert(client.getSnapshot().status === 'running' && !client.getSnapshot().info?.nativeStream, 'default starts AudioWorklet');
    await client.stop();
    client.dispose();
    return 'default AudioWorklet';
  }
  assert(probe.driver === 'offline' && probe.effectTypes.includes('comp'), 'offline addon and effect registry');
  const previous = Number(sessionStorage.getItem('lastSession'));
  if (previous) {
    await rejects(() => ipc('snapshot', { session: previous, scopeFrames: 0 }), /Stale/);
    location.href = `http://localhost:${location.port}/foreign`;
    return;
  }
  const adapter = new NativeBackend(ipc, probe, error => send({ error: String(error) }));
  await adapter.prepare({ inputDeviceId: 'none', bufferFrames: 128, sampleRate: 44100 });
  assert(adapter.preparedRate() === 48000, 'endpoint rate overrides browser preference');
  const clip = new Float32Array(8192).map((_, i) => Math.sin(i * 0.23) * 0.25);
  const bytes = await encodeWav(clip, clip, 48000, 32, true).arrayBuffer();
  assert((await adapter.loadFile(bytes))?.frames === clip.length, 'decode and transfer a deterministic WAV');
  adapter.setFile(FILE_FIELD.ROUTE, FILE_ROUTE.INPUT);
  adapter.setFile(FILE_FIELD.PLAY, 1);
  adapter.setRecording(true, false, true);
  const info = await adapter.open();
  assert(info.nativeStream?.driver === 'offline' && info.sampleRate === 48000 && !info.nativeStream.open, 'deterministic offline stream completed');
  const meter = await ipc('snapshot', { session: 1, scopeFrames: 2048 });
  assert(meter.meters instanceof Float64Array && Number.isInteger(meter.scopeWriteIndex) && meter.output.some(x => Math.abs(x) > 0.05), 'PCM reaches native mix and scope');
  adapter.setRecording(false, false, false);
  const take = await adapter.takeRecording();
  assert(take?.wet.l.length === 4096 && take.lost === 0 && take.wet.l.some(x => Math.abs(x) > 0.05), 'offline recording tail and samples');
  assert((await adapter.getVoiceCaptures(0, 8)).rows.length === 0, 'voice capture pull has usable shape');
  await rejects(() => ipc('edit', { session: 1, edits: [['command', 5, 0, 1, NaN, 0, 0]] }), /Invalid/);
  await rejects(() => ipc('open', { session: 1 }), /already been opened/);
  await adapter.stop();
  await rejects(() => ipc('snapshot', { session: 1, scopeFrames: 0 }), /Stale/);

  const client = new EngineClient();
  await client.applySettings({ nativeInputId: 'none', sampleRate: 44100 });
  const master = client.addEffect('comp');
  const pad = client.addPadEffect(0, 'comp');
  const loop = client.addLoopEffect(0, 'comp');
  assert(master && pad && loop, 'store effects while stopped');
  const checkChains = async (session) => {
    for (const [target, expected] of [[0, master], [1, pad], [2, loop]]) {
      assert(await ipc('pullBegin', { session, args: [4, target, 0, 0, 0, 0] }), 'begin chain pull');
      const result = await ipc('pullPoll', { session });
      assert(result?.values?.[0] === expected && result.values[1] === probe.effectTypes.indexOf('comp'), `restored chain ${target}`);
    }
  };
  await client.start();
  assert(client.getSnapshot().info?.sampleRate === 48000, `EngineClient native start: ${client.getSnapshot().nativeNote}`);
  await checkChains(2);
  await client.loadAudioBytes(bytes, 'offline.wav');
  assert(client.getSnapshot().fileState.file?.frames === clip.length, 'file loaded by EngineClient');
  await client.applySettings({ bufferFrames: 256 });
  await rejects(() => ipc('snapshot', { session: 2, scopeFrames: 0 }), /Stale/);
  assert(client.getSnapshot().info?.blockFrames === 256, 'reopen with the new block size');
  assert(client.getSnapshot().fileState.file?.frames === clip.length && !client.getSnapshot().fileState.playing, 'file restaged on reopen');
  await checkChains(3);
  await client.applySettings({ nativeOutputId: 'missing-endpoint' });
  assert(client.getSnapshot().status === 'running' && !client.getSnapshot().nativeSelected && /endpoint/i.test(client.getSnapshot().nativeNote), 'native endpoint failure starts AudioWorklet with reason');
  await client.stop();
  client.dispose();

  const current = await ipc('prepare', { inputId: 'none', outputId: 'default', inputChannelL: 0, inputChannelR: 0, blockFrames: 128, exclusive: false });
  sessionStorage.setItem('lastSession', String(current.session));
  location.reload();
};

test().then(result => { if (result) return send({ result }); }).catch(error => send({ error: error.stack ?? String(error) }));
