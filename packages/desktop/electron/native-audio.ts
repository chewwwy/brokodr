import { app, ipcMain, type WebContents } from "electron";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import type { NativeConfig, NativeDriver, NativeEdit, NativeEndpoint, NativeProbe, NativeStream } from "../../web/src/web/audio/native-protocol";

interface Addon {
  drivers: string[]; effectTypes: string[]; meterFields: number;
  listDevices(driver: NativeDriver): NativeEndpoint[];
  create(config: { sampleRate: number; maxBlock: number; recordFrames: number }): { ok: boolean; error?: string; recordFrames: number };
  open(config: NativeConfig & { driver: NativeDriver; silentFrames: number }): { ok: boolean; error?: string; status: NativeStream };
  status(): NativeStream;
  destroy(): void;
  command(...args: number[]): boolean;
  post(...args: number[]): boolean;
  fxAdd(...args: Extract<NativeEdit, ["fx", ...unknown[]]> extends [string, ...infer A] ? A : never): boolean;
  padLoad(index: number, layer: number, data: Float32Array, rate: number): boolean;
  fileLoad(l: Float32Array, r: Float32Array | null, rate: number): boolean;
  batchBegin(): void;
  batchEnd(): boolean;
  pump(): void;
  collect(): unknown;
  meters(out: Float64Array): boolean;
  scope(input: Float32Array, output: Float32Array): number;
  recording(from: number, wet: Float32Array, dry: Float32Array): { frames: number; from: number; total: number; lost: number };
  pullBegin(...args: number[]): boolean;
  pullPoll(): unknown;
}

function check(ok: unknown, message: string): asserts ok {
  if (!ok) throw new Error(message);
}
const integer = (x: unknown, min: number, max: number): x is number =>
  typeof x === "number" && Number.isInteger(x) && x >= min && x <= max;
const scalar = (x: unknown): x is number => typeof x === "number" && Number.isFinite(x) && Math.abs(x) <= 1e9;
const pcm = (x: unknown, frames: number): x is Float32Array =>
  x instanceof Float32Array && x.length > 0 && x.length <= frames && x.every(v => Number.isFinite(v) && Math.abs(v) <= 1024);
const id = (x: unknown): x is string => typeof x === "string" && x.length <= 1024 && !x.includes("\0");

function editIsValid(e: unknown, types: number): e is NativeEdit {
  if (!Array.isArray(e)) return false;
  const [, a, b, c, d, f, g, h, i, j] = e;
  const target = (t: unknown, n: unknown) => integer(t, 0, 2) && integer(n, 0, t === 1 ? 15 : t === 2 ? 3 : 0);
  switch (e[0]) {
    case "command": return e.length === 7 && integer(a, 1, 19) && a !== 9 && integer(b, 0, 0x7fffffff) && integer(c, 0, 255) && [d, f, g].every(scalar);
    // Structural operations only; payload and transport operations have their own routes.
    case "post": return e.length === 9 && [1, 2, 4, 5, 7, 10, 17, 19, 28].includes(a) &&
      target(b, f) && integer(c, 0, 0x7fffffff) && d === 0 && [g, h, i].every(scalar);
    case "fx": return e.length === 10 && target(a, b) && integer(c, 0, types - 1) && integer(d, 1, 0x7fffffff) &&
      (f === null || integer(f, 0, 24)) && Array.isArray(g) && g.length <= 128 && g.every(x => integer(x, 0, 127)) &&
      Array.isArray(h) && h.length === g.length && h.every(scalar) && (i === null || scalar(i)) && integer(j, -1, 1);
    case "pad": return e.length === 5 && integer(a, 0, 15) && integer(b, 0, 3) && pcm(c, 2_880_000) && integer(d, 8000, 384000);
    case "file": return e.length === 4 && pcm(a, 5_760_000) && (b === null || (pcm(b, a.length) && b.length === a.length)) && integer(c, 8000, 384000);
    default: return false;
  }
}

export function registerNativeAudio() {
  let owner: WebContents | null = null;
  let origin = "";
  let addon: Addon | undefined;
  let probe: NativeProbe | undefined;
  let serial = 0;
  let active: { session: number; config: NativeConfig; opened: boolean } | undefined;
  const destroy = () => {
    if (!active) return;
    active = undefined;
    addon?.destroy(); // joins the device thread before freeing the Host
  };

  function load(): NativeProbe {
    if (probe) return probe;
    const offline = !app.isPackaged && process.env.BROKODR_NATIVE_OFFLINE === "1";
    const requested = offline ? "offline" : process.platform === "win32" && process.env.BROKODR_NATIVE_AUDIO === "1" ? "wasapi-shared" : null;
    if (!requested) return probe = { driver: null, effectTypes: [], reason: "Using AudioWorklet. Experimental native WASAPI is not enabled." };
    try {
      const devPath = requested === "offline" && process.platform !== "win32" ? "verify-addon" : "electron-addon";
      const filename = app.isPackaged ? path.join(process.resourcesPath, "native", "brokodr.node") :
        path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../../native/build", devPath, "brokodr.node");
      const loaded: Addon = createRequire(import.meta.url)(filename);
      check(loaded.drivers.includes(requested) && loaded.effectTypes.length > 0 && loaded.meterFields === 192, "incompatible addon");
      addon = loaded;
      return probe = { driver: requested, effectTypes: loaded.effectTypes, reason: "" };
    } catch (error) {
      console.warn("[brokodr] Native audio unavailable:", error instanceof Error ? error.message : error);
      return probe = { driver: null, effectTypes: [], reason: "Native audio addon could not load; using AudioWorklet." };
    }
  }

  ipcMain.handle("brokodr:audio", (event, kind: unknown, payload: unknown) => {
    const frame = event.senderFrame;
    check(owner && event.sender === owner && frame && frame === owner.mainFrame && new URL(frame.url).origin === origin,
      "Native audio is restricted to the app's main frame");
    if (kind === "probe") return load();
    const { driver } = load();
    check(addon && driver, "Native audio unavailable");
    const a = addon;
    if (kind === "devices") return a.listDevices(driver);
    check(payload && typeof payload === "object" && !Array.isArray(payload), "Invalid native audio request");
    if (kind === "prepare") {
      const p = payload as Partial<NativeConfig>;
      check(id(p.inputId) && id(p.outputId) && integer(p.blockFrames, 16, 8192) && typeof p.exclusive === "boolean" &&
        integer(p.inputChannelL, 0, 63) && integer(p.inputChannelR, 0, 63), "Invalid native audio configuration");
      const devices = a.listDevices(driver);
      const find = (endpoint: string, field: "inputChannels" | "outputChannels") => devices.find(d => d[field] > 0 &&
        (endpoint === "default" ? d.isDefault : d.id === endpoint));
      const output = find(p.outputId, "outputChannels");
      const input = p.inputId === "none" ? null : find(p.inputId, "inputChannels");
      check(output && integer(output.defaultSampleRate, 8000, 384000), "Selected output endpoint is unavailable");
      check(p.inputId === "none" || (input && p.inputChannelL < input.inputChannels && p.inputChannelR < input.inputChannels), "Selected input or channel is unavailable");
      destroy();
      const sampleRate = output.defaultSampleRate;
      const created = a.create({ sampleRate, maxBlock: p.blockFrames, recordFrames: sampleRate * 4 });
      check(created.ok, created.error ?? "Could not prepare native audio");
      const config = {
        inputId: input?.id ?? "none", outputId: output.id,
        inputChannelL: p.inputChannelL, inputChannelR: p.inputChannelR, blockFrames: p.blockFrames, exclusive: p.exclusive,
      };
      active = { session: ++serial, config, opened: false };
      return { session: active.session, sampleRate, recordFrames: created.recordFrames };
    }
    const p = payload as { session?: number; edits?: unknown; scopeFrames?: unknown; from?: unknown; args?: unknown };
    if (kind === "destroy") {
      if (active?.session === p.session) destroy();
      return;
    }
    check(active && active.session === p.session, "Stale native audio session");
    const settle = () => {
      // A failed real stream may still have a device thread to join. Only pump
      // before opening, or after the synchronous offline driver has returned.
      if (!active?.opened || driver === "offline") a.pump();
      a.collect();
    };
    switch (kind) {
      case "edit": {
        const edits = p.edits;
        check(Array.isArray(edits) && edits.length <= 64 && edits.every(e => editIsValid(e, a.effectTypes.length)) &&
          (edits.length === 1 || edits.every(e => e[0] !== "pad" && e[0] !== "file" && (e[0] === "command") === (edits[0]?.[0] === "command"))), "Invalid native audio edit batch");
        settle();
        a.batchBegin();
        let ok = true;
        let committed: boolean;
        try {
          for (const edit of edits as NativeEdit[]) {
            switch (edit[0]) {
              case "command": { const [, ...args] = edit; ok = a.command(...args) && ok; break; }
              case "post": { const [, ...args] = edit; ok = a.post(...args) && ok; break; }
              case "fx": { const [, ...args] = edit; ok = a.fxAdd(...args) && ok; break; }
              case "pad": { const [, ...args] = edit; ok = a.padLoad(...args) && ok; break; }
              case "file": { const [, ...args] = edit; ok = a.fileLoad(...args) && ok; break; }
            }
          }
        } finally { committed = a.batchEnd(); }
        settle();
        check(ok && committed, "Native audio rejected an edit or its queue is full");
        return;
      }
      case "open": {
        check(!active.opened, "Native stream has already been opened");
        settle();
        const config = active.config;
        const opened = a.open({ ...config, driver, silentFrames: driver === "offline" ? 4096 : 0 });
        check(opened.ok && (driver === "offline" || opened.status.open), opened.error ?? "Native endpoint did not start");
        active.opened = true;
        return opened.status;
      }
      case "snapshot": {
        check(integer(p.scopeFrames, 0, 2048), "Invalid scope length");
        const meters = new Float64Array(192);
        const input = new Float32Array(p.scopeFrames), output = new Float32Array(p.scopeFrames);
        return { meters: a.meters(meters) ? meters : null, input, output, scopeWritten: a.scope(input, output), status: a.status() };
      }
      case "record": {
        check(integer(p.from, 0, Number.MAX_SAFE_INTEGER), "Invalid recording cursor");
        const wet = new Float32Array(32768), dry = new Float32Array(32768);
        const r = a.recording(p.from, wet, dry);
        return { ...r, wet: wet.slice(0, r.frames * 2), dry: dry.slice(0, r.frames * 2) };
      }
      case "pullBegin": {
        check(Array.isArray(p.args) && p.args.length === 6 && integer(p.args[0], 1, 4) && integer(p.args[1], 0, 2) &&
          p.args.slice(2).every(v => integer(v, 0, 0x7fffffff)), "Invalid native audio pull");
        const begun = a.pullBegin(...p.args);
        settle();
        return begun;
      }
      case "pullPoll": return a.pullPoll();
      default: throw new Error("Unknown native audio request");
    }
  });
  app.on("before-quit", destroy);
  return (contents: WebContents, url: string) => {
    destroy();
    owner = contents;
    origin = new URL(url).origin;
    check(origin !== "null", "Native audio requires an HTTP(S) app origin");
    contents.on("did-start-navigation", (_event, _url, inPlace, mainFrame) => {
      if (owner === contents && mainFrame && !inPlace) destroy();
    });
    contents.on("did-navigate", () => { if (owner === contents) destroy(); });
    contents.on("render-process-gone", () => { if (owner === contents) destroy(); });
    contents.once("destroyed", () => { if (owner === contents) { destroy(); owner = null; } });
  };
}
