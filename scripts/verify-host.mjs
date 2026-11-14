#!/usr/bin/env node
/**
 * verify-host.mjs — Phase 5b gate: the native Host against the real AudioWorklet adapter.
 *
 * Host (packages/native/src/host.cc) is the native version of worklet-processor.js: the
 * command ring, the structural messages, the meter seqlock, the scope and the recording
 * ring. This gate drives both with one schedule and requires them to agree exactly.
 *
 *   native  tests/test-host.cc `replay`: a Host fed by the schedule, rendered in fixed
 *           blocks (128, 480, and 1000, which Host chunks to 512 + 488), built at -O2,
 *           under address + UB sanitizers and under the thread sanitizer.
 *   JS      packages/web/public/dsp/worklet-processor.js itself, loaded under Node with a
 *           stub AudioWorkletProcessor / port and real SharedArrayBuffers, fed the same
 *           schedule as the worklet backend would feed it: ring ops through the SAB ring,
 *           structural edits as the same port messages ("cmds", "padfx", "padload", ...),
 *           pulls as "getvisual" / "getlooppeaks" / "getvoicecaps".
 *
 * Ordering. Native fences every message behind the ring ops pushed before it; the worklet
 * applies a message on arrival and drains the ring at the next block. So the JS side sends
 * ops that precede a message in the same block as a "pcmds" message (the worklet's own
 * no-SAB transport, which applies them on arrival), and ops with no message after them
 * through the SAB ring. Native runs pulls after the whole block's control is applied, so
 * the JS side sends them last in the block.
 *
 * Required: every float32 output sample bit-identical (sign of zero included); the take
 * (wet and dry, after it has wrapped the two-second ring) and the scope ring bit-identical;
 * every snapshot meter block equal except slot 10 (CPU load, a wall-clock measurement);
 * every pull reply identical; only the deliberate bad-type add refused, nothing dropped,
 * posted == applied, and every object the native side built either freed or still referenced.
 * The same binary's own unit battery (tests/test-host.cc with no arguments) runs first.
 *
 * Toolchains (BK_NATIVE_TOOLCHAIN, as for the parity batteries): host (gcc, all three
 * builds; the default), mingw (a static Windows .exe under Wine, O2 only) and msvc (cl on
 * Windows, O2 only). gcc and mingw-w64 are held to bit-identity. MSVC's libm already misses
 * identity in eight DSP batteries, so under msvc samples and values may differ by up to
 * TOL_MSVC, and every miss is listed; counts, ordering and accounting stay exact.
 *
 * Run: node scripts/verify-host.mjs
 */

import { spawnSync } from "node:child_process";
import { mkdirSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
const nat = process.env.BK_NATIVE_DIR || join(root, "packages/native");
const out = join(root, "packages/native/build/verify-host");
mkdirSync(out, { recursive: true });

let fails = 0;
let checks = 0;
const ok = (name, cond, detail = "") => {
  checks++;
  if (cond) console.log(`  ok   ${name}`);
  else {
    fails++;
    console.log(`  FAIL ${name}${detail ? ` — ${detail}` : ""}`);
  }
  return cond;
};

const { EFFECT_CLASSES } = await import("../packages/web/public/dsp/effects/registry.js");
const { EFFECTS } = await import("../packages/web/src/web/audio/param-schema.ts");
const backend = await import("../packages/web/src/web/audio/backend.ts");
const TYPES = Object.keys(EFFECT_CLASSES);
const T = (name) => {
  const i = TYPES.indexOf(name);
  if (i < 0) throw new Error(`no effect type ${name}`);
  return i;
};
const fxKey = (type, name) => {
  const i = EFFECTS[TYPES[type]].params.findIndex((p) => p.key === name);
  if (i < 0) throw new Error(`no param ${name} on ${TYPES[type]}`);
  return i;
};
const keyOf = (table, name) => {
  const i = table.indexOf(name);
  if (i < 0) throw new Error(`no key ${name}`);
  return i;
};
const paramNames = (type) => EFFECTS[TYPES[type]].params.map((p) => p.key);

// Wire tables, as worklet-processor.js and engine.h number them.
const OP = { PARAM: 1, MIX: 2, BYPASS: 3, MOVE: 4, IO: 5, CLIPRESET: 6, RESET: 7, PANIC: 8, FILE: 10, PAD: 11, DRUM: 12, PADFX: 13, LOOP: 14, LOOPER: 15, CLOCK: 16, LOOPFX: 17, VOICE: 18, VOICECAL: 19 };
const IO_NAME = ["inGain", "outGain", "mute", "bypass", "mono", "swap", "masterMix"];
const FILE_KEY = ["play", "seek", "loop", "loopin", "loopout", "speed", "pitch", "gain"];
const LOOP_OP = ["rec", "play", "stop", "clear", "undo", null, "clearall"];
const VOICECAL_OP = ["centroid", "attack", "pad", "capture", "clear", "reset", "detreset"];
const MASTER = 0, PAD = 1, LOOP = 2;
// host.h enum class Verb, in order.
const VERBS = [
  "FxAdd", "FxRemove", "FxMove", "FxParam", "FxMix", "FxBypass", "FxReset", "FxClear", "Io",
  "FileLoad", "FileClear", "FileParam", "FileRoute", "Pad", "PadOff", "PadParam", "PadLoad",
  "PadClear", "Drum", "DrumReset", "Loop", "LoopParam", "LooperParam", "Voice", "VoiceCal",
  "Clock", "ClipReset", "Panic", "RecState",
];
const VB = Object.fromEntries(VERBS.map((v, i) => [v, i]));
const PULL = { Visual: 1, LoopPeaks: 2, VoiceCaps: 3, Chain: 4 };

// ------------------------------------------------------------------ build

const DSP = readdirSync(join(nat, "src/dsp"))
  .filter((f) => f.endsWith(".c"))
  .sort();
const inc = `-I${join(nat, "include")}`;
const build = (label, cflags, bin) => {
  const objDir = join(out, `obj-${label}`);
  mkdirSync(objDir, { recursive: true });
  const objs = [];
  for (const f of DSP) {
    const o = join(objDir, f.replace(/\.c$/, ".o"));
    const r = spawnSync("gcc", ["-std=c99", "-Wall", "-Wextra", inc, ...cflags, "-c", join(nat, "src/dsp", f), "-o", o], {
      encoding: "utf8",
    });
    if (r.status !== 0) return ok(`${label}: ${f} compiles`, false, (r.stderr || "").split("\n").slice(0, 6).join("\n"));
    objs.push(o);
  }
  const r = spawnSync(
    "g++",
    [
      "-std=c++17", "-Wall", "-Wextra", "-Werror", inc, ...cflags,
      join(nat, "tests/test-host.cc"), join(nat, "src/host.cc"), join(nat, "src/wav.cc"),
      ...objs, "-lm", "-lpthread", "-o", bin,
    ],
    { encoding: "utf8" },
  );
  return ok(`${label}: builds clean (-Wall -Wextra, -Werror on the C++)`, r.status === 0, (r.stderr || "").split("\n").slice(0, 8).join("\n"));
};

// BK_NATIVE_TOOLCHAIN picks the native compiler, as for the parity batteries:
//   host   gcc/g++ here: O2, ASan+UBSan and TSan builds (the default)
//   mingw  a static Windows .exe from mingw-w64, run under Wine: O2 only
//   msvc   MSVC cl on a Windows host with the MSVC environment loaded: O2 only
const TOOLCHAIN = process.env.BK_NATIVE_TOOLCHAIN || "host";
const wineEnv = { WINEDEBUG: process.env.WINEDEBUG || "-all", WINEPREFIX: process.env.WINEPREFIX || `${process.env.HOME}/.wine-bk` };
const winPath = (p) => (p.startsWith("/") ? `Z:${p}` : p);
const buildMingw = (label, bin) => {
  const objDir = join(out, `obj-${label}`);
  mkdirSync(objDir, { recursive: true });
  const objs = [];
  for (const f of DSP) {
    const o = join(objDir, f.replace(/\.c$/, ".o"));
    const r = spawnSync("x86_64-w64-mingw32-gcc", ["-std=c99", "-O2", inc, "-c", join(nat, "src/dsp", f), "-o", o], { encoding: "utf8" });
    if (r.status !== 0) return ok(`${label}: ${f} compiles`, false, (r.stderr || "").split("\n").slice(0, 6).join("\n"));
    objs.push(o);
  }
  const r = spawnSync(
    "x86_64-w64-mingw32-g++",
    ["-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", inc, join(nat, "tests/test-host.cc"), join(nat, "src/host.cc"), join(nat, "src/wav.cc"), ...objs, "-static", "-o", bin],
    { encoding: "utf8" },
  );
  return ok(`${label}: builds clean (-Werror on the C++)`, r.status === 0, (r.stderr || "").split("\n").slice(0, 8).join("\n"));
};
const buildMsvc = (label, bin) => {
  const objDir = join(out, `obj-${label}`);
  mkdirSync(join(objDir, "c"), { recursive: true });
  mkdirSync(join(objDir, "cc"), { recursive: true });
  const I = `/I${join(nat, "include")}`;
  let r = spawnSync("cl", ["/nologo", "/c", "/O2", "/std:c11", "/fp:precise", "/W3", "/D_CRT_SECURE_NO_WARNINGS", I, ...DSP.map((f) => join(nat, "src/dsp", f)), `/Fo${join(objDir, "c")}/`], {
    encoding: "utf8",
  });
  if (r.status !== 0) return ok(`${label}: DSP compiles`, false, (r.stdout || "").split("\n").slice(-12).join("\n"));
  const objs = DSP.map((f) => join(objDir, "c", f.replace(/\.c$/, ".obj")));
  r = spawnSync(
    "cl",
    ["/nologo", "/O2", "/std:c++17", "/EHsc", "/fp:precise", "/W3", "/WX", "/D_CRT_SECURE_NO_WARNINGS", I, join(nat, "tests/test-host.cc"), join(nat, "src/host.cc"), join(nat, "src/wav.cc"), ...objs, `/Fo${join(objDir, "cc")}/`, `/Fe${bin}`],
    { encoding: "utf8" },
  );
  return ok(`${label}: builds clean (/W3 /WX)`, r.status === 0, (r.stdout || "").split("\n").slice(-12).join("\n"));
};

console.log(`build (${TOOLCHAIN})`);
const SAN = ["-O1", "-g", "-fsanitize=address,undefined", "-fsanitize=float-cast-overflow", "-fno-sanitize-recover=all"];
const TSAN = ["-O1", "-g", "-fsanitize=thread"];
let bins, built;
if (TOOLCHAIN === "host") {
  bins = { O2: join(out, "test-host-O2"), "asan-ubsan": join(out, "test-host-asan"), tsan: join(out, "test-host-tsan") };
  built = {
    O2: build("O2", ["-O2"], bins.O2),
    "asan-ubsan": build("asan-ubsan", SAN, bins["asan-ubsan"]),
    tsan: build("tsan", TSAN, bins.tsan),
  };
} else if (TOOLCHAIN === "mingw" || TOOLCHAIN === "msvc") {
  const label = `${TOOLCHAIN}-O2`;
  bins = { O2: join(out, `test-host-${label}.exe`) };
  built = { O2: TOOLCHAIN === "mingw" ? buildMingw(label, bins.O2) : buildMsvc(label, bins.O2) };
} else throw new Error(`BK_NATIVE_TOOLCHAIN: unknown toolchain "${TOOLCHAIN}" (host | mingw | msvc)`);
const runNative = (bin, args, extraEnv) =>
  TOOLCHAIN === "mingw"
    ? spawnSync("wine", [bin, ...args.map(winPath)], { encoding: "utf8", env: { ...process.env, ...wineEnv, ...extraEnv }, maxBuffer: 1 << 24 })
    : spawnSync(bin, args, { encoding: "utf8", env: { ...process.env, ...extraEnv }, maxBuffer: 1 << 24 });

// ------------------------------------------------------------------ stimulus

const SR = 48000;
const FRAMES = 3 * SR + 77; // 144077: short final blocks at 128 (77), 480 (77) and 1000 (77)
const xorshift = (x) => {
  x = (x ^ (x << 13)) >>> 0;
  x = (x ^ (x >>> 17)) >>> 0;
  return (x ^ (x << 5)) >>> 0;
};
const inL = new Float32Array(FRAMES);
const inR = new Float32Array(FRAMES);
{
  let s = 0x1234567;
  for (let j = 0; j < FRAMES; j++) {
    s = xorshift(s);
    const nz = s / 4294967296 - 0.5;
    const k = j % 9600;
    const env = k < 2400 ? (2400 - k) / 2400 : 0;
    const tone = Math.sin((2 * Math.PI * 220 * j) / SR);
    inL[j] = (nz * 0.9 + tone * 0.4) * env + tone * 0.05;
    inR[j] = (nz * 0.5 - tone * 0.3) * env - tone * 0.04;
  }
}
const writeWav = (path, l, r, sr) => {
  const n = l.length;
  const buf = Buffer.alloc(44 + n * 8);
  buf.write("RIFF", 0, "ascii");
  buf.writeUInt32LE(36 + n * 8, 4);
  buf.write("WAVE", 8, "ascii");
  buf.write("fmt ", 12, "ascii");
  buf.writeUInt32LE(16, 16);
  buf.writeUInt16LE(3, 20); // IEEE float
  buf.writeUInt16LE(2, 22);
  buf.writeUInt32LE(sr, 24);
  buf.writeUInt32LE(sr * 8, 28);
  buf.writeUInt16LE(8, 32);
  buf.writeUInt16LE(32, 34);
  buf.write("data", 36, "ascii");
  buf.writeUInt32LE(n * 8, 40);
  for (let j = 0; j < n; j++) {
    buf.writeFloatLE(l[j], 44 + j * 8);
    buf.writeFloatLE(r[j], 48 + j * 8);
  }
  writeFileSync(path, buf);
};
const readWav = (path) => {
  const b = readFileSync(path);
  if (b.toString("ascii", 0, 4) !== "RIFF" || b.toString("ascii", 8, 12) !== "WAVE") throw new Error("not a WAV");
  let p = 12;
  let fmt = null;
  while (p + 8 <= b.length) {
    const id = b.toString("ascii", p, p + 4);
    const size = b.readUInt32LE(p + 4);
    if (id === "fmt ") fmt = { format: b.readUInt16LE(p + 8), ch: b.readUInt16LE(p + 10), bits: b.readUInt16LE(p + 22) };
    if (id === "data") {
      if (!fmt || fmt.format !== 3 || fmt.ch !== 2 || fmt.bits !== 32) throw new Error("expected stereo float32");
      const n = size / 8;
      const l = new Float32Array(n);
      const r = new Float32Array(n);
      for (let j = 0; j < n; j++) {
        l[j] = b.readFloatLE(p + 8 + j * 8);
        r[j] = b.readFloatLE(p + 12 + j * 8);
      }
      return { l, r };
    }
    p += 8 + size + (size & 1);
  }
  throw new Error("no data chunk");
};
const inPath = join(out, "in.wav");
writeWav(inPath, inL, inR, SR);

// ------------------------------------------------------------------ schedule
// One list of events, written out for the native replay and interpreted for the JS one.

const E = [];
const op = (f, o, id, key, value, aux1 = 0, aux2 = 0) => E.push({ f, k: "op", a: [o, id, key, value, aux1, aux2] });
// call(frame, verb, {target, id, key, index, a, b, c})
const call = (f, verb, p = {}) =>
  E.push({ f, k: "call", v: VB[verb], target: p.target ?? MASTER, id: p.id ?? 0, key: p.key ?? 0, index: p.index ?? 0, a: p.a ?? 0, b: p.b ?? 0, c: p.c ?? 0 });
// add(frame, target, index, type, id, {position, mix, bypassed, params: [[name, value]...]})
const add = (f, target, index, type, id, p = {}) =>
  E.push({ f, k: "add", target, index, type, id, position: p.position ?? NaN, mix: p.mix ?? NaN, bypassed: p.bypassed ?? -1, params: p.params ?? [] });
const file = (f, frames, rate, stereo) => E.push({ f, k: "file", frames, rate, stereo });
const pad = (f, index, layer, frames, rate, offset) => E.push({ f, k: "pad", index, layer, frames, rate, offset });
const batch = (f) => E.push({ f, k: "batch" });
const end = (f) => E.push({ f, k: "end" });
const pull = (f, kind, p = {}) => E.push({ f, k: "pull", kind, target: p.target ?? 0, index: p.index ?? 0, id: p.id ?? 0, arg: p.arg ?? 0, arg2: p.arg2 ?? 0 });
const snap = (f) => E.push({ f, k: "snap" });

const CK = (n) => keyOf(backend.CLOCK_KEY, n);
const io = (n) => IO_NAME.indexOf(n);

// t = 0: a setChain (clear + five adds, one with an explicit position), a pad-chain effect,
// three pad loads (the third to layer 7, which the rack clamps to 3), a backing file, the
// clock and Smart Voice with a capture armed, and the take running.
batch(0);
call(0, "FxClear");
add(0, MASTER, 0, T("comp"), 1, { params: [["threshold", -20], ["ratio", 4]] });
add(0, MASTER, 0, T("glitch"), 2, { params: [["probability", 0.6], ["repeats", 3]], mix: 0.7 });
add(0, MASTER, 0, T("delay"), 3, { params: [["time", 120], ["feedback", 0.45]] });
add(0, MASTER, 0, T("eq"), 4, { position: 1, params: [["b1Gain", 6], ["hsGain", -3]] });
add(0, MASTER, 0, T("reverb"), 5, { mix: 0.3 });
end(0);
add(0, PAD, 0, T("sat"), 10, { params: [["drive", 0.6]] });
pad(0, 0, 0, 4800, 48000, 0);
pad(0, 1, 0, 2400, 44100, 1000);
pad(0, 1, 7, 1200, 48000, 5000);
file(0, 30000, 44100, 1);
op(0, OP.FILE, 0, 0, 1); // play
call(0, "FileRoute", { a: 1 });
op(0, OP.CLOCK, 0, CK("bpm"), 120);
op(0, OP.CLOCK, 0, CK("quantize"), 1); // one beat = 24000 frames
op(0, OP.CLOCK, 0, CK("run"), 1);
op(0, OP.VOICE, 0, keyOf(backend.VOICE_KEY, "enabled"), 1);
op(0, OP.VOICECAL, 0, 3, 0); // capture class 0
call(0, "RecState", { a: 1, b: 0, c: 1 });

op(400, OP.PAD, 0, 0, 0.8);
// An op then a message on the same slot in one block: native fences the message behind it.
op(1300, OP.PARAM, 3, fxKey(T("delay"), "feedback"), 0.6);
call(1300, "FxMix", { id: 5, a: 0.4 });
op(1300, OP.MIX, 5, 0, 0.35);
// Not integers where the worklet's `===` needs one: both sides ignore these.
op(2600, OP.PARAM, 2.5, 0, 1);
op(2600, 1.5, 1, 0, 1);
op(2600, 9, 0, 0, 1); // the removed REC_STATE opcode
call(2600, "FxParam", { id: 1, key: fxKey(T("comp"), "threshold"), a: -30 });
op(2600, OP.BYPASS, 2, 0, 1);
call(3200, "Pad", { index: 1, a: 1 });
op(5000, OP.IO, 0, io("inGain"), -6);
op(7680, OP.LOOP, 0, 0, 0); // arm record on track 0
op(9000, OP.PADFX, 10, fxKey(T("sat"), "drive"), 0.9, 0); // needs the pad add's paramNames
pull(12000, PULL.Chain, { target: MASTER });
snap(12000);
call(15000, "RecState", { a: 1, b: 1, c: 0 }); // pause
call(18000, "RecState", { a: 1, b: 0, c: 0 }); // resume
call(20000, "RecState", { a: 1, b: 0, c: 1 }); // restart: 124077 frames follow, past the 96000 ring
pull(24000, PULL.Visual, { id: 4 });
call(30000, "FxMove", { id: 4, a: 0 });
op(30000, OP.MOVE, 2, 0, 3);
batch(32000);
call(32000, "FxRemove", { id: 3 });
add(32000, MASTER, 0, T("chorus"), 6, { params: [["depth", 0.4]] });
end(32000);
pull(33000, PULL.Visual, { id: 1 }); // a comp: no visual, null on both sides
op(36000, OP.IO, 0, io("masterMix"), 0.5);
call(38000, "Io", { key: io("mute"), a: 1 });
call(40000, "Io", { key: io("mute"), a: 0 });
call(40000, "Drum", { key: keyOf(backend.DRUM_KEY, "route"), a: 2 });
op(45000, OP.PAD, 0, 2, 7, keyOf(backend.PAD_KEY, "pitch"));
op(45000, OP.PAD, 0, 0, 1);
pull(48000, PULL.VoiceCaps, { arg: 0, arg2: 0 });
op(50000, OP.LOOP, 0, 0, 0); // close the take: rec 24000..72000, then it plays
add(52000, LOOP, 0, T("flanger"), 20, { params: [["depth", 0.5]], mix: 0.6 });
op(55000, OP.LOOPFX, 20, fxKey(T("flanger"), "depth"), 0.8, 0);
call(60000, "FxBypass", { id: 6, a: 1 });
call(64000, "PadClear", { index: 1 });
pad(66000, 0, 0, 3000, 48000, 20000); // replaces pad 0 layer 0; the old buffer is freed
call(70000, "FxParam", { target: PAD, index: 0, id: 10, key: fxKey(T("sat"), "output"), a: -3 });
call(70000, "FxMix", { target: PAD, index: 0, id: 10, a: 0.5 });
op(72000, OP.PAD, 0, 0, 0.9);
call(72000, "Pad", { index: 1, a: 1 }); // cleared: silent
pull(76000, PULL.LoopPeaks, { index: 0, arg: 480 });
op(80000, OP.LOOP, 0, 5, 0.7, keyOf(backend.LOOP_KEY, "gain"));
call(82000, "LoopParam", { index: 0, key: keyOf(backend.LOOP_KEY, "pan"), a: -0.4 });
call(85000, "Drum", { key: keyOf(backend.DRUM_KEY, "route"), a: 1 });
call(85000, "FileParam", { key: FILE_KEY.indexOf("speed"), a: 1.2 });
op(88000, OP.PAD, 0, 1, 0); // release pad 0
pull(89000, PULL.VoiceCaps, { arg: 1, arg2: 2 });
call(90000, "FileClear");
batch(92000);
call(92000, "FxClear");
add(92000, MASTER, 0, T("limiter"), 30, { params: [["ceiling", -1]] });
add(92000, MASTER, 0, 99, 31); // no such type: the native post refuses it (one R line), the worklet ignores it
end(92000);
op(96000, OP.PARAM, 30, fxKey(T("limiter"), "ceiling"), -3);
op(96000, OP.IO, 0, io("outGain"), -3);
pull(100000, PULL.LoopPeaks, { index: 3, arg: 64 }); // an empty track: null
snap(110000);
call(120000, "Panic");
op(125000, OP.CLIPRESET, 0, 0, 0);
call(125000, "ClipReset");
pull(130000, PULL.Chain, { target: PAD, index: 0 });
pull(132000, PULL.Chain, { target: LOOP, index: 0 });
snap(140000);
snap(FRAMES - 1);

E.sort((x, y) => x.f - y.f); // stable: file order within a frame

const schedLine = (e) => {
  const n = (x) => (Number.isNaN(x) ? "nan" : String(x));
  switch (e.k) {
    case "op": return `${e.f} 0 ${e.a.map(n).join(" ")}`;
    case "call": return `${e.f} 1 ${e.v} ${e.target} ${e.id} ${e.key} ${n(e.index)} ${n(e.a)} ${n(e.b)} ${n(e.c)}`;
    case "add": {
      const kv = e.params.map(([name, v]) => `${fxKey(e.type, name)} ${n(v)}`).join(" ");
      return `${e.f} 2 ${e.target} ${n(e.index)} ${e.type} ${e.id} ${n(e.position)} ${n(e.mix)} ${e.bypassed} ${e.params.length}${kv ? " " + kv : ""}`;
    }
    case "file": return `${e.f} 3 ${e.frames} ${e.rate} ${e.stereo}`;
    case "pad": return `${e.f} 4 ${e.index} ${e.layer} ${e.frames} ${e.rate} ${e.offset}`;
    case "batch": return `${e.f} 5`;
    case "end": return `${e.f} 6`;
    case "pull": return `${e.f} 7 ${e.kind} ${e.target} ${e.index} ${e.id} ${e.arg} ${e.arg2}`;
    case "snap": return `${e.f} 8`;
  }
  throw new Error(e.k);
};
const schedPath = join(out, "schedule.txt");
writeFileSync(schedPath, E.map(schedLine).join("\n") + "\n");

// ------------------------------------------------------------------ the real worklet, in Node

let Processor = null;
const posted = [];
globalThis.sampleRate = SR;
globalThis.currentTime = 0;
globalThis.AudioWorkletProcessor = class {
  constructor() {
    this.port = { onmessage: null, postMessage: (m) => posted.push(m) };
  }
};
globalThis.registerProcessor = (name, cls) => {
  if (name === "brokodr-engine") Processor = cls;
};
await import("../packages/web/public/dsp/worklet-processor.js");
if (!Processor) throw new Error("worklet-processor.js did not register brokodr-engine");

const METERS = 192;
const SCOPE = 8192;
const CMD_SLOTS = 1024;

function replayJs(block) {
  const rng = { seed: 0x2545f491 };
  const saved = Math.random;
  Math.random = () => {
    rng.seed = xorshift(rng.seed);
    return rng.seed / 4294967296;
  };
  try {
    const recCap = Math.ceil(SR * 2);
    const sab = {
      cmdHeader: new SharedArrayBuffer(8),
      cmdData: new SharedArrayBuffer(CMD_SLOTS * 6 * 8),
      meterSeq: new SharedArrayBuffer(4),
      meterData: new SharedArrayBuffer(METERS * 4),
      scopeIdx: new SharedArrayBuffer(4),
      scopeIn: new SharedArrayBuffer(SCOPE * 4),
      scopeOut: new SharedArrayBuffer(SCOPE * 4),
      recIdx: new SharedArrayBuffer(8),
      recDry: new SharedArrayBuffer(recCap * 2 * 4),
      recWet: new SharedArrayBuffer(recCap * 2 * 4),
    };
    posted.length = 0;
    const p = new Processor({ processorOptions: sab });
    const header = new Int32Array(sab.cmdHeader);
    const cmd = new Float64Array(sab.cmdData);
    const send = (m) => p.port.onmessage({ data: m });
    const lastReply = (t) => {
      for (let i = posted.length - 1; i >= 0; i--) if (posted[i].t === t) return posted[i];
      return undefined;
    };
    const types = new Map(); // `${target}:${index}:${id}` -> type name

    let pending = []; // ring ops not yet sent
    const flushAsMessage = () => {
      if (pending.length) send({ t: "pcmds", a: pending.flat() });
      pending = [];
    };
    const flushToRing = () => {
      for (const a of pending) {
        const w = Atomics.load(header, 0);
        const r = Atomics.load(header, 1);
        if (w - r >= CMD_SLOTS) throw new Error("JS ring full");
        cmd.set(a, (w % CMD_SLOTS) * 6);
        Atomics.store(header, 0, w + 1);
      }
      pending = [];
    };
    let batchList = null;
    // A structural edit as the worklet backend sends it. In a batch, master-chain verbs join
    // the one "cmds" list (setChain); outside, each is its own message.
    const structural = (m) => {
      if (batchList) {
        if (m.t !== "cmds") throw new Error(`only "cmds" verbs batch, got ${m.t}`);
        batchList.push(...m.list);
        return;
      }
      flushAsMessage();
      send(m);
    };
    const cmds = (...list) => ({ t: "cmds", list });
    const chainMsg = (target, index, opName, fields) =>
      target === MASTER ? cmds({ t: opName, ...fields }) : { t: target === PAD ? "padfx" : "loopfx", index, op: opName, ...fields };

    const applyCall = (e) => {
      const verb = VERBS[e.v];
      const tkey = `${e.target}:${e.index}:${e.id}`;
      switch (verb) {
        case "FxRemove": return structural(chainMsg(e.target, e.index, "remove", { id: e.id }));
        case "FxMove":
          return structural(chainMsg(e.target, e.index, "move", e.target === MASTER ? { id: e.id, index: e.a } : { id: e.id, at: e.a }));
        case "FxParam":
          return structural(chainMsg(e.target, e.index, "param", { id: e.id, key: EFFECTS[types.get(tkey)].params[e.key].key, value: e.a }));
        case "FxMix": return structural(chainMsg(e.target, e.index, "mix", { id: e.id, value: e.a }));
        case "FxBypass": return structural(chainMsg(e.target, e.index, "bypass", { id: e.id, value: !!e.a }));
        case "FxReset": return structural(chainMsg(e.target, e.index, "reset", { id: e.id }));
        case "FxClear": return structural(chainMsg(e.target, e.index, "clear", {}));
        case "Io": return structural(cmds({ t: "io", [IO_NAME[e.key]]: e.a }));
        case "FileClear": return structural({ t: "fileclear" });
        case "FileParam": return structural(cmds({ t: "file", key: FILE_KEY[e.key], value: e.a }));
        case "FileRoute": return structural(cmds({ t: "fileroute", value: e.a }));
        case "Pad": return structural(cmds({ t: "pad", index: e.index, vel: e.a }));
        case "PadOff": return structural(cmds({ t: "padoff", index: e.index }));
        case "PadParam": return structural(cmds({ t: "padparam", index: e.index, key: backend.PAD_KEY[e.key], value: e.a }));
        case "PadClear": return structural({ t: "padclear", index: e.index });
        case "Drum": return structural(cmds({ t: "drum", key: backend.DRUM_KEY[e.key], value: e.a }));
        case "DrumReset": return structural(cmds({ t: "drumreset" }));
        case "Loop": return structural(cmds({ t: "loop", op: LOOP_OP[e.key], index: e.index }));
        case "LoopParam": return structural(cmds({ t: "loopparam", index: e.index, key: backend.LOOP_KEY[e.key], value: e.a }));
        case "LooperParam": return structural(cmds({ t: "looperparam", key: backend.LOOPER_KEY[e.key], value: e.a }));
        case "Voice": return structural(cmds({ t: "voice", key: backend.VOICE_KEY[e.key], value: e.a }));
        case "Clock": return structural(cmds({ t: "clock", key: backend.CLOCK_KEY[e.key], value: e.a }));
        case "ClipReset": return structural(cmds({ t: "clipreset" }));
        case "Panic": return structural(cmds({ t: "panic" }));
        case "RecState": return structural({ t: "recstate", recording: !!e.a, paused: !!e.b, reset: !!e.c });
      }
      throw new Error(`verb ${verb} not modelled`);
    };
    const applyAdd = (e) => {
      const name = TYPES[e.type];
      if (name === undefined) {
        // The native side refuses a bad type before posting; the JS createEffect returns
        // null and the add is a no-op. Send it anyway, as the UI would.
        structural(chainMsg(e.target, e.index, "add", { id: e.id, type: "no-such-effect" }));
        return;
      }
      types.set(`${e.target}:${e.index}:${e.id}`, name);
      const params = {};
      for (const [k, v] of e.params) params[k] = v;
      const spec = { id: e.id, type: name, params, paramNames: paramNames(e.type) };
      if (!Number.isNaN(e.mix)) spec.mix = e.mix;
      if (e.bypassed >= 0) spec.bypassed = !!e.bypassed;
      if (e.target === MASTER) {
        if (!Number.isNaN(e.position)) spec.index = e.position;
        structural(cmds({ t: "add", ...spec }));
      } else {
        structural({ t: e.target === PAD ? "padfx" : "loopfx", index: e.index, op: "add", ...spec });
      }
    };

    const replies = [];
    const runPull = (e) => {
      const eng = p.engine;
      switch (e.kind) {
        case PULL.Visual: {
          send({ t: "getvisual", id: e.id });
          const r = lastReply("visual");
          replies.push({ count: r.data ? r.data.length : -1, meta: [0, 0, 0, 0], values: r.data || [] });
          return;
        }
        case PULL.LoopPeaks: {
          send({ t: "getlooppeaks", index: e.index, buckets: e.arg });
          const r = lastReply("looppeaks");
          replies.push(
            r.data
              ? { count: r.data.length, meta: [e.index | 0, r.data.length / 2, 0, 0], values: r.data }
              : { count: -1, meta: [0, 0, 0, 0], values: [] },
          );
          return;
        }
        case PULL.VoiceCaps: {
          send({ t: "getvoicecaps", from: e.arg, max: e.arg2 });
          const r = lastReply("voicecaps");
          replies.push({ count: r.rows.length, meta: [r.from, r.total, r.stride, r.rows.length / r.stride], values: r.rows });
          return;
        }
        case PULL.Chain: {
          const chain = e.target === MASTER ? eng.chain : e.target === PAD ? eng.drums.padChains[e.index | 0] : eng.looper.track(e.index | 0)?.chain;
          const slots = chain ? chain.slots : [];
          const values = [];
          for (const s of slots) values.push(s.id, TYPES.indexOf(s.type), s.bypassed ? 1 : 0);
          replies.push({ count: values.length, meta: [e.target === MASTER ? eng.latencySamples : 0, slots.length, 0, 0], values });
          return;
        }
      }
      throw new Error(`pull ${e.kind}`);
    };

    const snaps = [];
    const oL = new Float32Array(FRAMES);
    const oR = new Float32Array(FRAMES);
    let next = 0;
    for (let pos = 0; pos < FRAMES; pos += block) {
      const n = Math.min(block, FRAMES - pos);
      let snapHere = false;
      const pulls = [];
      while (next < E.length && E[next].f <= pos) {
        const e = E[next++];
        switch (e.k) {
          case "op": pending.push(e.a); break;
          case "call": applyCall(e); break;
          case "add": applyAdd(e); break;
          case "file": {
            const l = new Float32Array(new SharedArrayBuffer(e.frames * 4));
            l.set(inL.subarray(0, e.frames));
            let r = null;
            if (e.stereo) {
              r = new Float32Array(new SharedArrayBuffer(e.frames * 4));
              r.set(inR.subarray(0, e.frames));
            }
            structural({ t: "fileload", chL: l.buffer, chR: r ? r.buffer : null, frames: e.frames, rate: e.rate });
            break;
          }
          case "pad": {
            const d = new Float32Array(new SharedArrayBuffer(e.frames * 4));
            d.set(inL.subarray(e.offset, e.offset + e.frames));
            structural({ t: "padload", index: e.index, layer: e.layer, data: d.buffer, frames: e.frames, rate: e.rate });
            break;
          }
          case "batch":
            batchList = [];
            break;
          case "end": {
            const list = batchList;
            batchList = null;
            if (list.length) structural({ t: "cmds", list });
            break;
          }
          case "pull": pulls.push(e); break;
          case "snap": snapHere = true; break;
        }
      }
      if (pulls.length) {
        flushAsMessage();
        for (const e of pulls) runPull(e);
      } else flushToRing();
      // The worklet sees at most a 512-frame quantum; Host chunks a longer callback the same way.
      for (let off = 0; off < n; off += 512) {
        const m = Math.min(512, n - off);
        const a = inL.slice(pos + off, pos + off + m);
        const b = inR.slice(pos + off, pos + off + m);
        const l = new Float32Array(m);
        const r = new Float32Array(m);
        p.process([[a, b]], [[l, r]]);
        oL.set(l, pos + off);
        oR.set(r, pos + off);
      }
      if (snapHere) {
        const s = new Array(METERS).fill(0);
        p.engine.readMeters(s);
        s[13] = p.recording;
        s[14] = p.recWrite;
        s[15] = p.recOverflow;
        snaps.push(s);
      }
    }
    // A snap stamped past the last block's start reads the final render's meters, as the
    // native replay does; any other leftover event is a schedule error.
    for (; next < E.length; next++) {
      if (E[next].k !== "snap") throw new Error(`event ${E[next].k} at ${E[next].f} is past the last block`);
      const s = new Array(METERS).fill(0);
      p.engine.readMeters(s);
      s[13] = p.recording;
      s[14] = p.recWrite;
      s[15] = p.recOverflow;
      snaps.push(s);
    }
    // The take as the UI would drain it: the newest min(total, cap) frames.
    const total = p.recWrite;
    const got = Math.min(total, recCap);
    const wet = new Float32Array(sab.recWet);
    const dry = new Float32Array(sab.recDry);
    const recWet = new Float32Array(got * 2);
    const recDry = new Float32Array(got * 2);
    for (let i = 0; i < got; i++) {
      const o = ((total - got + i) % recCap) * 2;
      recWet[i * 2] = wet[o];
      recWet[i * 2 + 1] = wet[o + 1];
      recDry[i * 2] = dry[o];
      recDry[i * 2 + 1] = dry[o + 1];
    }
    const w = Atomics.load(new Int32Array(sab.scopeIdx), 0);
    const sIn = new Float32Array(sab.scopeIn);
    const sOut = new Float32Array(sab.scopeOut);
    const scopeIn = new Float32Array(SCOPE);
    const scopeOut = new Float32Array(SCOPE);
    for (let i = 0; i < SCOPE; i++) {
      scopeIn[i] = sIn[(w + i) & (SCOPE - 1)];
      scopeOut[i] = sOut[(w + i) & (SCOPE - 1)];
    }
    // The meter block the worklet itself published last: Float32 of the same values.
    const pub = new Float32Array(sab.meterData);
    return { l: oL, r: oR, snaps, replies, rec: { total, lost: total - got, got, wet: recWet, dry: recDry }, scope: { w, in: scopeIn, out: scopeOut }, pub: Array.from(pub), engine: p.engine };
  } finally {
    Math.random = saved;
  }
}

// ------------------------------------------------------------------ run and compare

const u32 = new Uint32Array(1);
const f32 = new Float32Array(u32.buffer);
const bits = (x) => ((f32[0] = x), u32[0]);
const sameF32 = (a, b) => {
  if (a.length !== b.length) return { diff: Math.max(a.length, b.length), first: -1 };
  let diff = 0, first = -1;
  for (let i = 0; i < a.length; i++) {
    if (bits(a[i]) !== bits(b[i])) {
      diff++;
      if (first < 0) first = i;
    }
  }
  return { diff, first };
};
// Largest absolute difference; a length mismatch or a NaN on one side only is Infinity.
const maxAbs = (a, b) => {
  if (a.length !== b.length) return Infinity;
  let m = 0;
  for (let i = 0; i < a.length; i++) {
    if (Object.is(a[i], b[i])) continue;
    const d = Math.abs(a[i] - b[i]);
    m = Number.isNaN(d) ? Infinity : Math.max(m, d);
  }
  return m;
};

// Bit-identity is the bar for gcc and mingw-w64, where it is measured to hold. MSVC's libm
// already misses identity in eight DSP batteries (brobeats-plan.md, 5b), so under msvc a
// sample/value stream may differ by up to TOL_MSVC; the miss is reported, not failed.
const EXACT = TOOLCHAIN !== "msvc";
const TOL_MSVC = 1e-4;
const identityMisses = [];
const sameOrClose = (tag, what, diffCount, worst, detail) => {
  if (EXACT) return ok(`${tag}: ${what} bit-identical to worklet-processor.js`, diffCount === 0, detail);
  if (diffCount !== 0) identityMisses.push(`${tag}: ${what}: ${diffCount} differ, max |d| ${worst.toExponential(2)}`);
  return ok(`${tag}: ${what} ${diffCount === 0 ? "bit-identical" : `within ${TOL_MSVC} (${diffCount} differ, max ${worst.toExponential(2)})`}`,
    worst <= TOL_MSVC, detail);
};

const parseEvents = (text) => {
  const res = { P: [], M: [], R: [], S: null };
  for (const line of text.split("\n")) {
    if (!line) continue;
    const t = line.split(" ");
    const nums = t.slice(1).map(Number);
    if (t[0] === "P") res.P.push({ count: nums[0], meta: nums.slice(1, 5), values: nums.slice(5) });
    else if (t[0] === "M") res.M.push(nums);
    else if (t[0] === "R") res.R.push(nums);
    else if (t[0] === "S") res.S = { posted: nums[0], applied: nums[1], freed: nums[2], live: nums[3], dropped: nums[4] };
  }
  return res;
};

// Objects the native side builds: one per add with a real type, file load and pad load.
const owned = E.filter((e) => (e.k === "add" && TYPES[e.type] !== undefined) || e.k === "file" || e.k === "pad").length;
const jsCache = new Map();

function runCase(label, bin, block, extraEnv = {}) {
  console.log(`\n${label}: block ${block}`);
  const tag = `${label}-${block}`;
  const wav = join(out, `out-${tag}.wav`);
  const evp = join(out, `events-${tag}.txt`);
  const recp = join(out, `rec-${tag}.bin`);
  const scp = join(out, `scope-${tag}.bin`);
  const r = runNative(bin, ["replay", inPath, wav, schedPath, String(block), evp, recp, scp], extraEnv);
  const text = (r.stdout || "") + (r.stderr || "");
  process.stdout.write(text.split("\n").map((l) => (l.trim() ? `    ${l}` : l)).join("\n"));
  if (!ok(`${tag}: native replay passes (no render allocation, clean exit)`, r.status === 0 && text.includes("replay: PASS"), `exit ${r.status}`))
    return;
  ok(`${tag}: no sanitizer report`, !/WARNING: ThreadSanitizer|ERROR: AddressSanitizer|runtime error:/.test(text));

  if (!jsCache.has(block)) jsCache.set(block, replayJs(block));
  const js = jsCache.get(block);
  const nv = readWav(wav);
  const ev = parseEvents(readFileSync(evp, "utf8"));

  // Audio.
  let peak = 0, nonzero = 0;
  for (let j = 0; j < nv.l.length; j++) {
    if (nv.l[j] !== 0) nonzero++;
    peak = Math.max(peak, Math.abs(nv.l[j]), Math.abs(nv.r[j]));
  }
  ok(`${tag}: frame count`, nv.l.length === FRAMES);
  ok(`${tag}: output is not trivially silent`, nonzero > FRAMES / 2 && peak > 0.05, `peak ${peak}, ${nonzero} nonzero`);
  const dl = sameF32(nv.l, js.l), dr = sameF32(nv.r, js.r);
  sameOrClose(tag, "every float32 output sample", dl.diff + dr.diff, Math.max(maxAbs(nv.l, js.l), maxAbs(nv.r, js.r)),
    `L ${dl.diff} differ (first ${dl.first}), R ${dr.diff} differ (first ${dr.first})`);

  // Control accounting.
  ok(`${tag}: exactly one refusal, the bad-type add at 92000`, ev.R.length === 1 && ev.R[0][0] === 92000 && ev.R[0][1] === 2,
    ev.R.map((x) => `frame ${x[0]} kind ${x[1]}`).join(", "));
  const S = ev.S || {};
  ok(`${tag}: posted == applied, nothing dropped`, S.posted === S.applied && S.dropped === 0, JSON.stringify(S));
  ok(`${tag}: every built object freed or still referenced (${S.freed} freed + ${S.live} live = ${owned})`, S.freed + S.live === owned);

  // Pulls.
  ok(`${tag}: pull count`, ev.P.length === js.replies.length, `native ${ev.P.length}, js ${js.replies.length}`);
  for (let i = 0; i < Math.min(ev.P.length, js.replies.length); i++) {
    const a = ev.P[i], b = js.replies[i];
    const shape = a.count === b.count && a.values.length === b.values.length;
    const nDiff = a.meta.filter((x, k) => !Object.is(x, b.meta[k])).length + a.values.filter((x, k) => !Object.is(x, b.values[k])).length;
    const worst = shape ? Math.max(maxAbs(a.meta, b.meta), maxAbs(a.values, b.values)) : Infinity;
    sameOrClose(tag, `pull ${i} (count ${a.count})`, shape ? nDiff : Infinity, worst,
      `native count ${a.count} meta ${a.meta.join(",")}; js count ${b.count} meta ${b.meta.join(",")}`);
  }

  // Meter snapshots: equal except slot 10 (wall-clock load).
  const nSnap = E.filter((e) => e.k === "snap").length;
  ok(`${tag}: snapshot count (${nSnap}, the last after the final render)`, ev.M.length === nSnap && js.snaps.length === nSnap,
    `native ${ev.M.length}, js ${js.snaps.length}`);
  for (let i = 0; i < Math.min(ev.M.length, js.snaps.length); i++) {
    const a = ev.M[i], b = js.snaps[i];
    let exact = 0, worst = 0, worstAt = -1, nan = 0;
    for (let k = 0; k < METERS; k++) {
      if (k === 10) continue;
      if (Object.is(a[k], b[k])) {
        exact++;
        continue;
      }
      if (Number.isNaN(a[k]) || Number.isNaN(b[k])) {
        nan++;
        continue;
      }
      const rel = Math.abs(a[k] - b[k]) / Math.max(1, Math.abs(b[k]));
      if (rel > worst) (worst = rel), (worstAt = k);
    }
    ok(`${tag}: snapshot ${i} meters agree (${exact}/${METERS - 1} identical, worst ${worst.toExponential(2)} at [${worstAt}])`,
      nan === 0 && worst <= (EXACT ? 1e-12 : TOL_MSVC));
    if (!EXACT && exact !== METERS - 1) identityMisses.push(`${tag}: snapshot ${i}: ${METERS - 1 - exact} meters differ, worst rel ${worst.toExponential(2)}`);
  }
  // The last published block, as the worklet stored it (Float32), against the last native one.
  if (ev.M.length) {
    const a = ev.M[ev.M.length - 1];
    const bad = [];
    let worst = 0;
    for (let k = 0; k < METERS; k++)
      if (k !== 10 && bits(Math.fround(a[k])) !== bits(js.pub[k])) {
        bad.push(k);
        worst = Math.max(worst, Math.abs(a[k] - js.pub[k]) / Math.max(1, Math.abs(js.pub[k])));
      }
    sameOrClose(tag, "final meter block (float32) vs the worklet's published block", bad.length, worst,
      `${bad.length} differ: ` + bad.slice(0, 8).map((k) => `[${k}] ${a[k]} vs ${js.pub[k]}`).join(", "));
  }

  // Take and scope.
  const rb = readFileSync(recp);
  const total = rb.readDoubleLE(0), lost = rb.readDoubleLE(8), got = rb.readDoubleLE(16);
  const f = new Float32Array(rb.buffer.slice(rb.byteOffset + 24, rb.byteOffset + rb.length));
  ok(`${tag}: take length (${total} frames, ${lost} past the ring)`, total === js.rec.total && lost === js.rec.lost && got === js.rec.got,
    `native ${total}/${lost}/${got}, js ${js.rec.total}/${js.rec.lost}/${js.rec.got}`);
  ok(`${tag}: the take wrapped the ring`, total > got && got === Math.ceil(SR * 2));
  const dw = sameF32(f.subarray(0, got * 2), js.rec.wet), dd = sameF32(f.subarray(got * 2, got * 4), js.rec.dry);
  sameOrClose(tag, "take (wet and dry)", dw.diff + dd.diff,
    Math.max(maxAbs(f.subarray(0, got * 2), js.rec.wet), maxAbs(f.subarray(got * 2, got * 4), js.rec.dry)),
    `wet ${dw.diff} (first ${dw.first}), dry ${dd.diff} (first ${dd.first})`);
  const sb = readFileSync(scp);
  const sw = sb.readDoubleLE(0);
  const sf = new Float32Array(sb.buffer.slice(sb.byteOffset + 8, sb.byteOffset + sb.length));
  const si = sameF32(sf.subarray(0, SCOPE), js.scope.in), so = sameF32(sf.subarray(SCOPE, SCOPE * 2), js.scope.out);
  ok(`${tag}: scope write index`, sw === js.scope.w, `w ${sw}/${js.scope.w}`);
  sameOrClose(tag, "both scope rings", si.diff + so.diff,
    Math.max(maxAbs(sf.subarray(0, SCOPE), js.scope.in), maxAbs(sf.subarray(SCOPE, SCOPE * 2), js.scope.out)), `in ${si.diff}, out ${so.diff}`);
}

// The schedule must exercise what it claims to, or agreement proves little.
function sanity(js) {
  console.log("\nschedule coverage (JS side)");
  const r = js.replies;
  ok("master chain pull: 5 slots, eq moved to position 1", r[0]?.meta[1] === 5 && r[0].values[3] === 4, JSON.stringify(r[0]?.values));
  ok("eq visual is a curve", r[1]?.count > 0);
  ok("comp visual is null", r[2]?.count === -1);
  ok("voice caps pull answered", r[3] && r[3].meta[2] > 0);
  ok("loop peaks: 480 buckets of a recorded track", r[4]?.count === 960 && r[4].values.some((v) => v !== 0));
  ok("loop peaks of an empty track: null", r[6]?.count === -1);
  ok("pad chain pull: the sat", r[7]?.meta[1] === 1 && r[7].values[1] === T("sat"));
  ok("loop chain pull: the flanger", r[8]?.meta[1] === 1 && r[8].values[1] === T("flanger"));
  const m = js.snaps[0];
  ok("snapshot 0: master chain holds 5 slots", m[12] === 5, `${m[12]}`);
  const last = js.snaps[js.snaps.length - 1];
  ok("final: master chain holds the limiter alone", last[12] === 1, `${last[12]}`);
  const sat = js.engine.drums.padChains[0]?.find?.(10);
  const want = Math.pow(10, 0.9 / 20);
  ok("pad 0 sat drive followed the PADFX op (paramNames on the add)",
    !!sat?.paramNames && Math.abs((sat?.effect?.drive?.target ?? NaN) - want) < 1e-12, `${sat?.effect?.drive?.target} vs ${want}`);
}

const BLOCKS = [128, 480, 1000];
const O2LABEL = TOOLCHAIN === "host" ? "O2" : `${TOOLCHAIN}-O2`;
if (built.O2) {
  // The unit battery first: the same binary's own 72 (71 without the glibc allocation counter) checks.
  console.log(`\n${O2LABEL}: unit battery`);
  const u = runNative(bins.O2, [], {});
  const ut = (u.stdout || "") + (u.stderr || "");
  const last = (u.stdout || "").trim().split("\n").pop() || "";
  ok(`${O2LABEL}: test-host unit battery passes (${last})`, u.status === 0 && /0 failed/.test(last), ut.split("\n").filter((l) => l.includes("FAIL")).join("\n"));
  for (const b of BLOCKS) runCase(O2LABEL, bins.O2, b);
}
if (built["asan-ubsan"] && bins["asan-ubsan"])
  runCase("asan-ubsan", bins["asan-ubsan"], 128, {
    ASAN_OPTIONS: "detect_leaks=1:halt_on_error=1",
    UBSAN_OPTIONS: "halt_on_error=1:print_stacktrace=1",
  });
if (built.tsan && bins.tsan) runCase("tsan", bins.tsan, 480, { TSAN_OPTIONS: "halt_on_error=1" });
if (jsCache.has(128)) sanity(jsCache.get(128));

if (identityMisses.length) console.log(`\nidentity misses (${TOOLCHAIN}, within tolerance unless failed above):\n  ${identityMisses.join("\n  ")}`);
console.log(fails === 0 ? `\n${checks} checks, 0 failed — host: PASS` : `\n${checks} checks, ${fails} FAILED`);
process.exit(fails === 0 ? 0 : 1);
