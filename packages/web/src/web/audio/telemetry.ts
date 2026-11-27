import { PAD_COUNT, LOOP_TRACKS, LOOP_METER_BASE, LOOP_METER_STRIDE, TRANSPORT_METER_BASE, VOICE_CLASS_COUNT, VOICE_METER_BASE, VOICE_METER_STRIDE, type EngineMeters, type VoiceCapture } from "./backend";

/** Shared meter wire layout used by both render engines. */
export function decodeMeters(src: ArrayLike<number>, out: EngineMeters): void {
  out.peakInL = src[0];
  out.peakInR = src[1];
  out.peakOutL = src[2];
  out.peakOutR = src[3];
  out.rmsInL = src[4];
  out.rmsInR = src[5];
  out.rmsOutL = src[6];
  out.rmsOutR = src[7];
  out.clipIn = src[8] >= 0.5;
  out.clipOut = src[9] >= 0.5;
  out.cpu = src[10];
  out.latencySamples = src[11];
  out.slotCount = src[12] | 0;
  out.recording = src[13] >= 0.5;
  out.recordedFrames = src[14];
  out.recordOverflow = src[15] >= 0.5;
  for (let i = 0; i < Math.min(24, out.slots.length); i++) out.slots[i] = src[16 + i];
  out.filePosition = src[40];
  out.filePlaying = src[41] >= 0.5;
  out.fileLevel = src[44];
  for (let i = 0; i < PAD_COUNT; i++) out.pads[i] = src[48 + i];
  out.drumLevelL = src[64];
  out.drumLevelR = src[65];
  out.padsFired = src[66] | 0;

  // Looper: LOOP_TRACKS blocks of LOOP_METER_STRIDE, then the transport. Decoded into
  // the reused per-track objects rather than fresh ones — this runs every UI frame.
  for (let i = 0; i < LOOP_TRACKS; i++) {
    const o = LOOP_METER_BASE + i * LOOP_METER_STRIDE;
    const t = out.loops[i];
    if (!t) continue;
    t.state = src[o] | 0;
    t.pending = src[o + 1] | 0;
    t.level = src[o + 2];
    t.position = src[o + 3];
    t.frames = src[o + 4];
    t.chainLength = src[o + 5] | 0;
    t.layers = src[o + 6] | 0;
    t.canUndo = src[o + 7] >= 0.5;
  }
  const tb = TRANSPORT_METER_BASE;
  out.bpm = src[tb];
  out.beatsPerBar = src[tb + 1];
  out.quantize = src[tb + 2];
  out.clockRunning = src[tb + 3] >= 0.5;
  out.barPhase = src[tb + 4];
  out.bar = src[tb + 5] | 0;
  out.loopLevelL = src[tb + 6];
  out.loopLevelR = src[tb + 7];

  // Smart Voice: the detector's own readouts, then the live attack bands, then the
  // class -> pad map. Decoded into the meters object's existing arrays, never new ones.
  const vb = VOICE_METER_BASE;
  const v = out.voice;
  v.enabled = src[vb] >= 0.5;
  v.hits = src[vb + 1] | 0;
  v.lastClass = src[vb + 2] | 0;
  v.lastConf = src[vb + 3];
  v.lastVel = src[vb + 4];
  v.lastStage = src[vb + 5] | 0;
  v.level = src[vb + 6];
  v.lastStrength = src[vb + 7];
  v.captureClass = src[vb + 8] | 0;
  v.captureCount = src[vb + 9] | 0;
  v.corrections = src[vb + 10] | 0;
  v.onsets = src[vb + 11] | 0;
  for (let i = 0; i < 3; i++) v.band[i] = src[vb + VOICE_METER_STRIDE + i];
  for (let c = 0; c < VOICE_CLASS_COUNT; c++) v.classPads[c] = src[vb + VOICE_METER_STRIDE + 3 + c] | 0;

}

/**
 * Turns the worklet's flat capture reply into rows.
 *
 * The stride travels with the message rather than being assumed, so a DSP-side change to
 * how many features a capture carries degrades into fewer/more feature axes here instead
 * of silently shearing every row. Layout is
 * `[class, ...features, attackLow, attackMid, attackHigh, strength]`.
 */
export function decodeVoiceCaptures(flat: ArrayLike<number>, stride: number): VoiceCapture[] {
  const featureCount = stride - 5;
  if (featureCount < 1) return [];
  const out: VoiceCapture[] = [];
  for (let o = 0; o + stride <= flat.length; o += stride) {
    const features = new Float32Array(featureCount);
    for (let i = 0; i < featureCount; i++) features[i] = flat[o + 1 + i] ?? 0;
    const attack = new Float32Array(3);
    for (let i = 0; i < 3; i++) attack[i] = flat[o + 1 + featureCount + i] ?? 0;
    out.push({
      cls: (flat[o] ?? -1) | 0,
      features,
      attack,
      strength: flat[o + stride - 1] ?? 0,
    });
  }
  return out;
}

/**
 * Min/max peak envelope for the waveform display. Built once per file on the UI thread —
 * drawing from the raw PCM would mean iterating megabytes on every repaint.
 */
export function buildPeaks(l: Float32Array, r: Float32Array | null, buckets: number): Float32Array {
  const out = new Float32Array(buckets);
  const per = Math.max(1, Math.floor(l.length / buckets));
  for (let b = 0; b < buckets; b++) {
    const start = b * per;
    const end = Math.min(l.length, start + per);
    let pk = 0;
    for (let i = start; i < end; i++) {
      const v = r ? Math.max(Math.abs(l[i]), Math.abs(r[i])) : Math.abs(l[i]);
      if (v > pk) pk = v;
    }
    out[b] = pk;
  }
  return out;
}
