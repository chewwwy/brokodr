import type { AddSlotSpec, DeviceList, EngineBackend, EngineInfo, EngineMeters, EngineStatus, ScopeFrame, StartOptions, VoiceCapture } from "./backend";
import { OpcodeControls } from "./opcode-controls";
import { paramNames } from "./param-schema";
import { buildPeaks, decodeMeters, decodeVoiceCaptures } from "./telemetry";
import type { NativeAudioBridge, NativeEdit, NativeProbe, NativeRequests, NativeStream } from "./native-protocol";

export const WORKLET_NOTE = "Using Chromium AudioWorklet.";
const REFRESH_MS = 33;
const WORDS = { Remove: 1, Move: 2, Mix: 4, Bypass: 5, Clear: 7, FileClear: 10, PadClear: 17, DrumReset: 19, RecState: 28 } as const;
type Stereo = { l: Float32Array; r: Float32Array };
type Take = { wet: Stereo; dry: Stereo; lost: number };
type PullArgs = NativeRequests["pullBegin"][0]["args"];

export class NativeBackend extends OpcodeControls implements EngineBackend {
  readonly name = "Native audio";
  readonly capabilities = { selectableSampleRate: false, exactBufferSize: false, lowLatencyExclusive: true, outputDeviceSelection: true };
  private state: EngineStatus = "idle";
  private engineInfo: EngineInfo | null = null;
  private session = 0;
  private lifecycle = 0;
  private rate = 0;
  private capacity = 0;
  private edits: NativeEdit[] = [];
  private editTimer: ReturnType<typeof setTimeout> | undefined;
  private editTail = Promise.resolve();
  private editError: unknown = null;
  private snapshot: NativeRequests["snapshot"][1] | null = null;
  private timer: ReturnType<typeof setTimeout> | undefined;
  private pullTail = Promise.resolve();
  private recordTail = Promise.resolve();
  private recordEpoch = 0;
  private recordReady = false;
  private recordFrom = 0;
  private recordTotal = 0;
  private recordLost = 0;
  private chunks: NativeRequests["record"][1][] = [];

  constructor(private bridge: NativeAudioBridge, private probe: NativeProbe, private onError: (error: unknown) => void) { super(); }
  info() { return this.engineInfo; }
  status() { return this.state; }
  preparedRate() { return this.rate; }

  async enumerateDevices(): Promise<DeviceList> {
    const endpoints = await this.bridge("devices", undefined);
    const list = (kind: "input" | "output") => endpoints.filter(d => (kind === "input" ? d.inputChannels : d.outputChannels) > 0).map(d => ({
      deviceId: d.id, label: d.name, kind, isDefault: d.isDefault, defaultSampleRate: d.defaultSampleRate,
      channels: kind === "input" ? d.inputChannels : d.outputChannels,
    }));
    return { inputs: list("input"), outputs: list("output"), labelsAvailable: true };
  }
  async requestPermission() { return true; }

  async prepare(opts: StartOptions) {
    const stopped = this.stop();
    const lifecycle = this.lifecycle;
    await stopped;
    if (lifecycle !== this.lifecycle) throw new Error("Native preparation cancelled");
    this.state = "starting";
    const devices = await this.enumerateDevices();
    if (lifecycle !== this.lifecycle) throw new Error("Native preparation cancelled");
    const inputId = opts.inputDeviceId ?? "default";
    const input = devices.inputs.find(d => inputId === "default" ? d.isDefault : d.deviceId === inputId);
    const last = Math.min(63, Math.max(0, (input?.channels ?? 1) - 1));
    const channel = (index: number) => Math.min(last, Math.max(0, Math.trunc(index)));
    const r = await this.bridge("prepare", {
      inputId, outputId: opts.outputDeviceId ?? "default", blockFrames: opts.bufferFrames ?? 128,
      exclusive: opts.exclusive === true, inputChannelL: channel(opts.inputChannelL ?? 0), inputChannelR: channel(opts.inputChannelR ?? 1),
    });
    if (lifecycle !== this.lifecycle) {
      await this.bridge("destroy", { session: r.session });
      throw new Error("Native preparation cancelled");
    }
    this.session = r.session;
    this.rate = r.sampleRate;
    this.capacity = r.recordFrames;
  }

  async open(): Promise<EngineInfo> {
    const session = this.session;
    await this.flush();
    if (!session || this.session !== session) throw new Error("Native open cancelled");
    const granted = await this.bridge("open", { session });
    if (this.session !== session) throw new Error("Native open cancelled");
    this.engineInfo = this.toInfo(granted);
    this.state = "running";
    this.poll(session);
    return this.engineInfo;
  }
  async start(opts: StartOptions) {
    try { await this.prepare(opts); return await this.open(); }
    catch (error) { await this.stop(); throw error; }
  }
  restart(opts: StartOptions) { return this.start(opts); }

  async stop() {
    const session = this.session;
    this.lifecycle++;
    this.session = 0;
    clearTimeout(this.timer);
    clearTimeout(this.editTimer);
    this.editTimer = undefined;
    this.edits = [];
    this.editTail = Promise.resolve();
    this.pullTail = Promise.resolve();
    this.recordTail = Promise.resolve();
    this.editError = null;
    this.snapshot = null;
    this.engineInfo = null;
    this.rate = 0;
    this.capacity = 0;
    this.state = "idle";
    this.recordReady = false;
    this.recordEpoch++;
    this.recordFrom = this.recordTotal = this.recordLost = 0;
    this.chunks = [];
    if (session) await this.bridge("destroy", { session });
  }
  dispose() { void this.stop().catch(this.onError); }

  private toInfo(stream: NativeStream): EngineInfo {
    const hasInput = stream.driver !== "offline" && stream.inputName !== "(none)";
    return {
      sampleRate: stream.sampleRate, blockFrames: stream.blockFrames, inputLatency: 0, outputLatency: 0,
      engineLatency: this.snapshot?.meters?.[11] ?? 0, sharedMemory: false, inputActive: hasInput,
      inputError: hasInput ? null : stream.driver === "offline" ? "Offline render; no hardware stream." : "No input selected.",
      backend: this.name, nativeStream: stream,
    };
  }
  private poll(session: number) {
    this.timer = setTimeout(async () => {
      if (this.session !== session) return;
      try {
        const snap = await this.bridge("snapshot", { session, scopeFrames: 2048 });
        if (this.session !== session) return;
        if (snap.status.driver !== "offline" && !snap.status.open) throw new Error(snap.status.note || "Native stream stopped");
        this.snapshot = snap;
        this.engineInfo = this.toInfo(snap.status);
        if (this.recordReady && (snap.meters?.[14] ?? 0) > this.recordFrom) await this.drain();
        if (this.session === session) this.poll(session);
      } catch (error) {
        if (this.session === session) { this.state = "error"; this.onError(error); }
      }
    }, REFRESH_MS);
  }

  private enqueue(edit: NativeEdit) {
    if (!this.session) return;
    if (this.edits.length && (this.edits.length >= 64 || (this.edits[0][0] === "command") !== (edit[0] === "command") || edit[0] === "pad" || edit[0] === "file")) this.submit();
    this.edits.push(edit);
    if (edit[0] === "pad" || edit[0] === "file") this.submit();
    else if (this.editTimer === undefined) this.editTimer = setTimeout(() => this.submit(), 0);
  }
  private submit() {
    clearTimeout(this.editTimer);
    this.editTimer = undefined;
    if (!this.edits.length) return;
    const edits = this.edits, session = this.session;
    this.edits = [];
    this.editTail = this.editTail.then(async () => {
      if (session === this.session && !this.editError) await this.bridge("edit", { session, edits });
    }).catch(error => {
      if (session !== this.session) return;
      this.editError = error;
      if (this.state === "running") this.onError(error);
    });
  }
  private async flush() {
    this.submit();
    await this.editTail;
    if (this.editError) throw this.editError;
  }
  protected push(op: number, id: number, key: number, value: number, aux1 = 0, aux2 = 0) {
    this.enqueue(["command", op, id, key, value, aux1, aux2]);
  }
  private post(verb: number, target = 0, id = 0, index = 0, a = 0, b = 0, c = 0) {
    this.enqueue(["post", verb, target, id, 0, index, a, b, c]);
  }
  private add(target: number, index: number, spec: AddSlotSpec) {
    const type = this.probe.effectTypes.indexOf(spec.type);
    if (type < 0) return;
    const keys: number[] = [], values: number[] = [];
    paramNames(spec.type).forEach((name, i) => {
      if (Number.isFinite(spec.params[name])) { keys.push(i); values.push(spec.params[name]); }
    });
    this.enqueue(["fx", target, index, type, spec.id, spec.index ?? null, keys, values, spec.mix, spec.bypassed ? 1 : 0]);
  }
  addSlot(spec: AddSlotSpec) { this.add(0, 0, spec); }
  removeSlot(id: number) { this.post(WORDS.Remove, 0, id); }
  clearChain() { this.post(WORDS.Clear); }
  setChain(specs: AddSlotSpec[]) { this.clearChain(); specs.forEach(spec => this.addSlot(spec)); }
  loadPadSample(index: number, layer: number, data: Float32Array, rate: number) { this.enqueue(["pad", index, layer, data, rate]); }
  clearPad(index: number) { this.post(WORDS.PadClear, 1, 0, index); }
  resetDrums() { this.post(WORDS.DrumReset); }
  padChainCommand(index: number, cmd: Record<string, unknown>) { this.chain(1, index, cmd); }
  loopChainCommand(index: number, cmd: Record<string, unknown>) { this.chain(2, index, cmd); }
  private chain(target: number, index: number, cmd: Record<string, unknown>) {
    const id = Number(cmd.id ?? 0);
    switch (cmd.op) {
      case "clear": this.post(WORDS.Clear, target, 0, index); break;
      case "remove": this.post(WORDS.Remove, target, id, index); break;
      case "move": this.post(WORDS.Move, target, id, index, Number(cmd.at)); break;
      case "mix": this.post(WORDS.Mix, target, id, index, Number(cmd.value)); break;
      case "bypass": this.post(WORDS.Bypass, target, id, index, Number(cmd.value)); break;
      case "add": this.add(target, index, { id, type: String(cmd.type), params: cmd.params as Record<string, number> ?? {},
        mix: Number(cmd.mix ?? 1), bypassed: Boolean(cmd.bypassed), index: typeof cmd.index === "number" ? cmd.index : undefined }); break;
    }
  }

  readMeters(out: EngineMeters) {
    const m = this.snapshot?.meters;
    if (!m) return false;
    decodeMeters(m, out);
    out.recordOverflow ||= this.recordLost > 0;
    return true;
  }
  readScope(out: ScopeFrame, frames: number) {
    const s = this.snapshot;
    if (!s) return false;
    const n = Math.min(frames, s.input.length, out.input.length, out.output.length);
    if (n <= 0) return false;
    out.input.set(s.input.subarray(s.input.length - n));
    out.output.set(s.output.subarray(s.output.length - n));
    out.frames = n;
    return true;
  }
  private async pull(args: PullArgs) {
    const session = this.session;
    if (!session) return null;
    const request = this.pullTail.then(async () => {
      if (this.session !== session) return null;
      await this.flush();
      const deadline = performance.now() + 1000;
      let begun = false;
      do {
        if (this.session !== session) return null;
        if (!begun) {
          await this.bridge("pullPoll", { session }); // discard a previous timed-out reply
          begun = await this.bridge("pullBegin", { session, args });
        }
        if (begun) {
          const r = await this.bridge("pullPoll", { session });
          if (r) return this.session === session ? r : null;
        }
        await new Promise(resolve => setTimeout(resolve, 16));
      } while (performance.now() < deadline);
      return null;
    });
    this.pullTail = request.then(() => {}, () => {});
    return request.catch(() => null);
  }
  async getVisual(id: number) { const r = await this.pull([1, 0, 0, id, 0, 0]); return r?.values ? new Float32Array(r.values) : null; }
  async getLoopPeaks(index: number, buckets: number) { const r = await this.pull([2, 2, index, 0, buckets, 0]); return r?.values ? new Float32Array(r.values) : null; }
  async getVoiceCaptures(from: number, max: number): Promise<{ from: number; total: number; rows: VoiceCapture[] }> {
    const r = await this.pull([3, 0, 0, 0, from, max]);
    return r?.values ? { from: r.meta[0], total: r.meta[1], rows: decodeVoiceCaptures(r.values, r.meta[2]) } : { from: 0, total: 0, rows: [] };
  }

  setRecording(recording: boolean, paused: boolean, reset: boolean) {
    if (!this.session) return;
    const epoch = reset ? ++this.recordEpoch : this.recordEpoch;
    if (reset) {
      this.recordReady = false;
      this.recordFrom = this.recordTotal = this.recordLost = 0;
      this.chunks = [];
    }
    this.post(WORDS.RecState, 0, 0, 0, +recording, +paused, +reset);
    if (reset) void this.pull([4, 0, 0, 0, 0, 0]).then(r => { if (r && epoch === this.recordEpoch) this.recordReady = true; });
  }
  private drain() {
    const session = this.session, epoch = this.recordEpoch;
    const op = this.recordTail.then(async () => {
      const valid = () => this.session === session && this.recordEpoch === epoch;
      if (!session || !valid()) return;
      let total: number | undefined;
      do {
        const r = await this.bridge("record", { session, from: this.recordFrom });
        if (!valid()) return;
        total ??= r.total; // drain at most up to the write cursor at entry
        this.recordFrom = r.from;
        this.recordLost += r.lost;
        this.recordTotal += r.frames;
        if (r.frames) this.chunks.push(r);
        else break;
      } while (this.recordFrom < total);
    });
    this.recordTail = op.catch(() => {});
    return op;
  }
  private getTake(): Take {
    const planar = (k: "wet" | "dry") => {
      const l = new Float32Array(this.recordTotal), r = new Float32Array(this.recordTotal);
      let pos = 0;
      for (const chunk of this.chunks) for (let i = 0; i < chunk.frames; i++, pos++) { l[pos] = chunk[k][2 * i]; r[pos] = chunk[k][2 * i + 1]; }
      return { l, r };
    };
    return { wet: planar("wet"), dry: planar("dry"), lost: this.recordLost };
  }
  async takeRecording() {
    const epoch = this.recordEpoch;
    if (!await this.pull([4, 0, 0, 0, 0, 0]) || epoch !== this.recordEpoch) return null;
    await this.drain();
    return epoch === this.recordEpoch ? this.getTake() : null;
  }
  readRecording() {
    if (!this.recordTotal) return null;
    const t = this.getTake();
    const interleave = ({ l, r }: Stereo) => {
      const out = new Float32Array(l.length * 2);
      for (let i = 0; i < l.length; i++) { out[2 * i] = l[i]; out[2 * i + 1] = r[i]; }
      return out;
    };
    return { wet: interleave(t.wet), dry: interleave(t.dry) };
  }
  recordedFrames() { return this.recordTotal; }
  recordCapacity() { return this.capacity; }

  async loadFile(data: ArrayBuffer) {
    const session = this.session;
    if (!session || !this.rate) return null;
    const buffer = await new OfflineAudioContext(1, 1, this.rate).decodeAudioData(data.slice(0));
    if (this.session !== session) return null;
    if (buffer.length > 5_760_000) throw new Error("File exceeds the native preview limit of 5,760,000 frames");
    const l = buffer.getChannelData(0), r = buffer.numberOfChannels > 1 ? buffer.getChannelData(1) : null;
    this.enqueue(["file", l, r, buffer.sampleRate]);
    await this.flush();
    if (this.session !== session) return null;
    return { frames: buffer.length, sampleRate: buffer.sampleRate, peaks: buildPeaks(l, r, 1200) };
  }
  clearFile() { this.post(WORDS.FileClear); }
  context() { return null; }
  outputNode() { return null; }
}
