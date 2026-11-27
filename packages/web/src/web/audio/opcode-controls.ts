import { OP, PAD_FIELD, LOOP_FIELD, VOICE_CAL, padKeyIndex, drumKeyIndex, loopKeyIndex, looperKeyIndex, clockKeyIndex, voiceKeyIndex, type IoField, type PadKey, type DrumKey, type LoopKey, type LooperKey, type ClockKey, type VoiceKey, type FileField } from "./backend";
import { paramIndex } from "./param-schema";

/** One opcode/key mapping for both the worklet ring and the native control transport. */
export abstract class OpcodeControls {
  protected abstract push(op: number, id: number, key: number, value: number, aux1?: number, aux2?: number): void;

  setParam(id: number, type: string, key: string, value: number): void {
    const idx = paramIndex(type, key);
    if (idx < 0) return;
    this.push(OP.PARAM, id, idx, value);
  }

  setMix(id: number, value: number): void {
    this.push(OP.MIX, id, 0, value);
  }

  setBypass(id: number, bypassed: boolean): void {
    this.push(OP.BYPASS, id, 0, bypassed ? 1 : 0);
  }

  moveSlot(id: number, index: number): void {
    this.push(OP.MOVE, id, 0, index);
  }

  setIo(field: IoField, value: number): void {
    this.push(OP.IO, 0, field, value);
  }

  resetSlot(id: number): void {
    this.push(OP.RESET, id, 0, 0);
  }

  resetClip(): void {
    this.push(OP.CLIPRESET, 0, 0, 0);
  }

  panic(): void {
    this.push(OP.PANIC, 0, 0, 0);
  }

  triggerPad(index: number, velocity: number): void {
    this.push(OP.PAD, index, PAD_FIELD.TRIGGER, velocity);
  }

  releasePad(index: number): void {
    this.push(OP.PAD, index, PAD_FIELD.RELEASE, 0);
  }

  setPadParam(index: number, key: PadKey, value: number): void {
    const k = padKeyIndex(key);
    if (k < 0) return;
    this.push(OP.PAD, index, PAD_FIELD.PARAM, value, k);
  }

  setDrumParam(key: DrumKey, value: number): void {
    const k = drumKeyIndex(key);
    if (k < 0) return;
    this.push(OP.DRUM, 0, k, value);
  }

  setPadChainParam(index: number, slotId: number, type: string, key: string, value: number): void {
    const idx = paramIndex(type, key);
    if (idx < 0) return;
    this.push(OP.PADFX, slotId, idx, value, index);
  }

  loopRecord(index: number): void {
    this.push(OP.LOOP, index, LOOP_FIELD.REC, 0);
  }

  loopPlay(index: number): void {
    this.push(OP.LOOP, index, LOOP_FIELD.PLAY, 0);
  }

  loopStop(index: number): void {
    this.push(OP.LOOP, index, LOOP_FIELD.STOP, 0);
  }

  loopClear(index: number): void {
    this.push(OP.LOOP, index, LOOP_FIELD.CLEAR, 0);
  }

  loopUndo(index: number): void {
    this.push(OP.LOOP, index, LOOP_FIELD.UNDO, 0);
  }

  loopClearAll(): void {
    this.push(OP.LOOP, 0, LOOP_FIELD.CLEARALL, 0);
  }

  setLoopParam(index: number, key: LoopKey, value: number): void {
    const k = loopKeyIndex(key);
    if (k < 0) return;
    this.push(OP.LOOP, index, LOOP_FIELD.PARAM, value, k);
  }

  setLooperParam(key: LooperKey, value: number): void {
    const k = looperKeyIndex(key);
    if (k < 0) return;
    this.push(OP.LOOPER, 0, k, value);
  }

  setClockParam(key: ClockKey, value: number): void {
    const k = clockKeyIndex(key);
    if (k < 0) return;
    this.push(OP.CLOCK, 0, k, value);
  }

  setLoopChainParam(index: number, slotId: number, type: string, key: string, value: number): void {
    const idx = paramIndex(type, key);
    if (idx < 0) return;
    this.push(OP.LOOPFX, slotId, idx, value, index);
  }

  setVoiceParam(key: VoiceKey, value: number): void {
    const k = voiceKeyIndex(key);
    if (k < 0) return;
    this.push(OP.VOICE, 0, k, value);
  }

  setVoiceCentroid(cls: number, feature: number, value: number): void {
    this.push(OP.VOICECAL, cls, VOICE_CAL.CENTROID, value, feature);
  }

  setVoiceAttackCentroid(cls: number, band: number, value: number): void {
    this.push(OP.VOICECAL, cls, VOICE_CAL.ATTACK, value, band);
  }

  setVoiceClassPad(cls: number, pad: number): void {
    // A negative pad mutes the class; it rides in `value` untouched.
    this.push(OP.VOICECAL, cls, VOICE_CAL.PAD, pad);
  }

  setVoiceCapture(cls: number): void {
    // The class to capture rides in `value`, matching the DSP's own -1-to-disarm rule.
    this.push(OP.VOICECAL, 0, VOICE_CAL.CAPTURE, cls);
  }

  clearVoiceCaptures(): void {
    this.push(OP.VOICECAL, 0, VOICE_CAL.CLEAR, 0);
  }

  resetVoiceCentroids(): void {
    this.push(OP.VOICECAL, 0, VOICE_CAL.RESET, 0);
  }

  resetVoiceDetector(): void {
    this.push(OP.VOICECAL, 0, VOICE_CAL.DETRESET, 0);
  }

  setFile(field: FileField, value: number): void {
    this.push(OP.FILE, 0, field, value);
  }

}
