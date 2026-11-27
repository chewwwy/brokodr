#!/usr/bin/env node
/**
 * verify-addon.mjs — Phase 5b gate: the N-API addon (packages/native/addon/addon.cc),
 * built for this Node on Linux and driven through the offline WAV driver.
 *
 * verify-host.mjs already holds Host to the real worklet-processor.js. This gate holds the
 * addon to Host: one control sequence is posted through the addon's JS API and, as a
 * frame-0 schedule, through `test-host replay`, and the two runs must agree bit for bit
 * (output, take, meters bar CPU load). The rest is the binding's own contract: the export
 * shape, TypeErrors for bad arguments, false (not a throw) for refusals, the "no engine"
 * error before create() and after destroy(), pulls answered through pump(), open() at a
 * rate the engine was not built for refused, and accounting that closes.
 *
 * Run: node scripts/verify-addon.mjs
 */

import { spawnSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const root = join(dirname(fileURLToPath(import.meta.url)), "..");
const nat = join(root, "packages/native");
const out = join(nat, "build/verify-addon");
mkdirSync(out, { recursive: true });

let checks = 0, fails = 0;
const ok = (name, cond, detail = "") => {
  checks++;
  if (!cond) fails++;
  console.log(`  ${cond ? "ok  " : "FAIL"} ${name}${!cond && detail ? ` — ${detail}` : ""}`);
  return !!cond;
};
const throws = (fn, test) => {
  try {
    fn();
    return false;
  } catch (e) {
    return test(e);
  }
};

const { EFFECT_CLASSES } = await import("../packages/web/public/dsp/effects/registry.js");
const { EFFECTS } = await import("../packages/web/src/web/audio/param-schema.ts");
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
const VERBS = [
  "FxAdd", "FxRemove", "FxMove", "FxParam", "FxMix", "FxBypass", "FxReset", "FxClear", "Io",
  "FileLoad", "FileClear", "FileParam", "FileRoute", "Pad", "PadOff", "PadParam", "PadLoad",
  "PadClear", "Drum", "DrumReset", "Loop", "LoopParam", "LooperParam", "Voice", "VoiceCal",
  "Clock", "ClipReset", "Panic", "RecState",
];
const VB = Object.fromEntries(VERBS.map((v, i) => [v, i]));
const OP_IO = 5, IO_OUTGAIN = 1, FILE_PLAY = 0, MASTER = 0, PAD = 1;
const PULL_CHAIN = 4;

// ------------------------------------------------------------------ build

console.log("build");
const DSP = readdirSync(join(nat, "src/dsp")).filter((f) => f.endsWith(".c")).sort();
const inc = `-I${join(nat, "include")}`;
const objDir = join(out, "obj");
mkdirSync(objDir, { recursive: true });
const objs = [];
let built = true;
for (const f of DSP) {
  const o = join(objDir, f.replace(/\.c$/, ".o"));
  const r = spawnSync("gcc", ["-std=c99", "-O2", "-fPIC", "-Wall", "-Wextra", inc, "-c", join(nat, "src/dsp", f), "-o", o], { encoding: "utf8" });
  if (r.status !== 0) built = ok(`${f} compiles`, false, r.stderr);
  objs.push(o);
}
const addonPath = join(out, "brokodr.node");
const testHost = join(out, "test-host");
if (built) {
  let r = spawnSync(
    "g++",
    [
      "-std=c++17", "-O2", "-fPIC", "-shared", "-Wall", "-Wextra", "-Werror", "-DNAPI_VERSION=8", inc, "-I/usr/include/node",
      join(nat, "addon/addon.cc"), join(nat, "src/host.cc"), join(nat, "src/wav.cc"), join(nat, "src/offline-device.cc"),
      ...objs, "-lm", "-lpthread", "-o", addonPath,
    ],
    { encoding: "utf8" },
  );
  built = ok("addon builds clean (-Wall -Wextra -Werror, NAPI_VERSION 8)", r.status === 0, (r.stderr || "").split("\n").slice(0, 12).join("\n"));
  r = spawnSync(
    "g++",
    ["-std=c++17", "-O2", "-Wall", "-Wextra", inc, join(nat, "tests/test-host.cc"), join(nat, "src/host.cc"), join(nat, "src/wav.cc"), ...objs, "-lm", "-lpthread", "-o", testHost],
    { encoding: "utf8" },
  );
  built = ok("test-host (the reference) builds", r.status === 0, r.stderr) && built;
}
if (!built) {
  console.log(`\n${checks} checks, ${fails} FAILED`);
  process.exit(1);
}

// ------------------------------------------------------------------ stimulus

const SR = 48000;
const FRAMES = Math.round(1.5 * SR) + 77;
let seed = 0x13579bdf;
const rnd = () => {
  seed ^= seed << 13;
  seed >>>= 0;
  seed ^= seed >>> 17;
  seed ^= seed << 5;
  seed >>>= 0;
  return seed / 4294967296 - 0.5;
};
const inL = new Float32Array(FRAMES), inR = new Float32Array(FRAMES);
for (let j = 0; j < FRAMES; j++) {
  const env = j % 12000 < 6000 ? 1 : 0.2;
  inL[j] = env * (0.4 * Math.sin((2 * Math.PI * 220 * j) / SR) + 0.05 * rnd());
  inR[j] = env * (0.3 * Math.sin((2 * Math.PI * 330 * j) / SR) + 0.05 * rnd());
}
const writeWav = (path, l, r, sr) => {
  const n = l.length;
  const buf = Buffer.alloc(44 + n * 8);
  buf.write("RIFF", 0, "ascii");
  buf.writeUInt32LE(36 + n * 8, 4);
  buf.write("WAVE", 8, "ascii");
  buf.write("fmt ", 12, "ascii");
  buf.writeUInt32LE(16, 16);
  buf.writeUInt16LE(3, 20);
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
  let p = 12;
  while (p + 8 <= b.length) {
    const id = b.toString("ascii", p, p + 4);
    const size = b.readUInt32LE(p + 4);
    if (id === "data") {
      const n = size / 8;
      const l = new Float32Array(n), r = new Float32Array(n);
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

// ------------------------------------------------------------------ one control sequence, two ways

// Each step: [schedule line (frame 0), addon call]. Order is the order both sides post.
const FILE_FRAMES = 20000, PAD_FRAMES = 3000, PAD_OFF = 1000;
const comp = T("comp"), delay = T("delay"), eq = T("eq"), sat = T("sat");
const STEPS = [
  ["5", (a) => a.batchBegin()],
  [`1 ${VB.FxClear} 0 0 0 0 0 0 0`, (a) => a.post(VB.FxClear, MASTER, 0, 0, 0, 0, 0, 0)],
  [`2 0 0 ${comp} 1 nan nan -1 2 ${fxKey(comp, "threshold")} -24 ${fxKey(comp, "ratio")} 4`,
    (a) => a.fxAdd(MASTER, 0, comp, 1, NaN, [fxKey(comp, "threshold"), fxKey(comp, "ratio")], [-24, 4])],
  [`2 0 0 ${delay} 2 nan 0.5 -1 2 ${fxKey(delay, "time")} 90 ${fxKey(delay, "feedback")} 0.4`,
    (a) => a.fxAdd(MASTER, 0, delay, 2, NaN, new Float64Array([fxKey(delay, "time"), fxKey(delay, "feedback")]), new Float64Array([90, 0.4]), 0.5)],
  [`2 0 0 ${eq} 3 0 nan 0 1 ${fxKey(eq, "b1Gain")} 5`, (a) => a.fxAdd(MASTER, 0, eq, 3, 0, [fxKey(eq, "b1Gain")], [5], NaN, 0)],
  ["6", (a) => a.batchEnd()],
  [`2 1 0 ${sat} 10 nan nan -1 1 ${fxKey(sat, "drive")} 0.7`, (a) => a.fxAdd(PAD, 0, sat, 10, NaN, [fxKey(sat, "drive")], [0.7])],
  [`0 ${OP_IO} 0 ${IO_OUTGAIN} -2 0 0`, (a) => a.command(OP_IO, 0, IO_OUTGAIN, -2)],
  [`3 ${FILE_FRAMES} 44100 1`, (a) => a.fileLoad(inL.subarray(0, FILE_FRAMES), inR.subarray(0, FILE_FRAMES), 44100)],
  [`1 ${VB.FileParam} 0 0 ${FILE_PLAY} 0 1 0 0`, (a) => a.post(VB.FileParam, MASTER, 0, FILE_PLAY, 0, 1)],
  [`4 0 0 ${PAD_FRAMES} 48000 ${PAD_OFF}`, (a) => a.padLoad(0, 0, inL.subarray(PAD_OFF, PAD_OFF + PAD_FRAMES), 48000)],
  [`1 ${VB.Pad} 0 0 0 0 1 0 0`, (a) => a.post(VB.Pad, MASTER, 0, 0, 0, 1)],
  [`1 ${VB.RecState} 0 0 0 0 1 0 1`, (a) => a.post(VB.RecState, MASTER, 0, 0, 0, 1, 0, 1)],
];
const BLOCK = 480;
const schedPath = join(out, "schedule.txt");
writeFileSync(schedPath, STEPS.map(([l]) => `0 ${l}`).join("\n") + `\n${FRAMES} 8\n`);
const refOut = join(out, "ref-out.wav"), refEv = join(out, "ref-events.txt"), refRec = join(out, "ref-rec.bin"), refScope = join(out, "ref-scope.bin");
const rr = spawnSync(testHost, ["replay", inPath, refOut, schedPath, String(BLOCK), refEv, refRec, refScope], { encoding: "utf8" });
ok("reference replay passes", rr.status === 0 && rr.stdout.includes("replay: PASS"), rr.stdout + rr.stderr);
const refLines = readFileSync(refEv, "utf8").trim().split("\n");
const refM = refLines.filter((l) => l.startsWith("M ")).map((l) => l.split(" ").slice(1).map(Number));
ok("reference: nothing refused, one final meter block", !refLines.some((l) => l.startsWith("R ")) && refM.length === 1, refLines.filter((l) => !l.startsWith("M ")).join(" | "));

// ------------------------------------------------------------------ the addon

console.log("\naddon: shape and errors");
const require = createRequire(import.meta.url);
const bk = require(addonPath);
const FNS = ["listDevices", "create", "open", "close", "status", "command", "post", "fxAdd", "batchBegin", "batchEnd", "fileLoad", "padLoad", "collect", "pump", "meters", "scope", "recording", "pullBegin", "pullPoll", "stats", "destroy"];
ok("every export is a function", FNS.every((f) => typeof bk[f] === "function"), FNS.filter((f) => typeof bk[f] !== "function").join(","));
ok("version, drivers (offline only on Linux), layout constants", typeof bk.version === "string" && JSON.stringify(bk.drivers) === '["offline"]' && bk.meterFields === 192 && bk.scopeSize === 8192 && bk.pullCapacity === 8192,
  JSON.stringify({ v: bk.version, d: bk.drivers, m: bk.meterFields, s: bk.scopeSize }));
ok("before create(): control calls throw BK_NO_HOST", throws(() => bk.command(1, 0, 0, 0), (e) => e.code === "BK_NO_HOST"));
ok("status() with no device: closed", bk.status().open === false);
const devs = bk.listDevices("offline");
ok("listDevices('offline'): one stereo device", devs.length === 1 && devs[0].id === "offline" && devs[0].inputChannels === 2 && devs[0].outputChannels === 2, JSON.stringify(devs));
ok("listDevices('wasapi-shared') off Windows: empty, not a throw", Array.isArray(bk.listDevices("wasapi-shared")) && bk.listDevices("wasapi-shared").length === 0);
ok("listDevices('bogus') throws TypeError", throws(() => bk.listDevices("bogus"), (e) => e instanceof TypeError));
ok("create() with an absurd rate refuses (ok: false), no throw", bk.create({ sampleRate: 5 }).ok === false);
const c = bk.create({ sampleRate: SR });
ok("create({ sampleRate: 48000 }): ok, 512 max block, two-second take ring", c.ok && c.sampleRate === SR && c.maxBlock === 512 && c.recordFrames === 96000, JSON.stringify(c));
ok("command('x') throws TypeError", throws(() => bk.command("x", 0, 0, 0), (e) => e instanceof TypeError));
ok("post(FxAdd, ...) throws TypeError (it has its own call)", throws(() => bk.post(VB.FxAdd, 0, 0, 0, 0), (e) => e instanceof TypeError));
ok("fxAdd keys/values length mismatch throws TypeError", throws(() => bk.fxAdd(0, 0, comp, 99, NaN, [0, 1], [1]), (e) => e instanceof TypeError));
ok("fileLoad(non-Float32Array) throws TypeError", throws(() => bk.fileLoad([1, 2, 3], null, 48000), (e) => e instanceof TypeError));
ok("meters(short array) throws RangeError", throws(() => bk.meters(new Float64Array(10)), (e) => e instanceof RangeError));
ok("fxAdd with a bad type: false, nothing posted", bk.fxAdd(0, 0, 99, 98) === false);
ok("fxAdd with a key past the type's params: false", bk.fxAdd(0, 0, comp, 97, NaN, [999], [1]) === false);
ok("nothing posted by the refusals", bk.stats().messagesPosted === 0, JSON.stringify(bk.stats()));

console.log("\naddon: the control sequence, then the offline driver");
const results = STEPS.map(([, f]) => f(bk));
ok("every post accepted", results.every((r) => r === undefined || r === true), JSON.stringify(results));
const outPath = join(out, "addon-out.wav");
const o = bk.open({ driver: "offline", offlineInput: inPath, offlineOutput: outPath, blockFrames: BLOCK });
ok("open({ driver: 'offline', blockFrames: 480 }): ok at 48000 / 480", o.ok && o.status.sampleRate === SR && o.status.blockFrames === BLOCK && o.status.driver === "offline", JSON.stringify(o));
ok("create() while a device is held: refused", bk.create({ sampleRate: 44100 }).ok === false);
const replies = bk.collect();
ok("collect(): the PadLoad reply (one layer)", replies.some((r) => r.verb === VB.PadLoad && r.reply === 1), JSON.stringify(replies));

const nv = existsSync(outPath) ? readWav(outPath) : { l: new Float32Array(0), r: new Float32Array(0) };
const ref = readWav(refOut);
const sameBits = (a, b) => {
  if (a.length !== b.length) return false;
  const ua = new Uint32Array(a.buffer, a.byteOffset, a.length), ub = new Uint32Array(b.buffer, b.byteOffset, b.length);
  for (let i = 0; i < ua.length; i++) if (ua[i] !== ub[i]) return false;
  return true;
};
let peak = 0;
for (let j = 0; j < nv.l.length; j++) peak = Math.max(peak, Math.abs(nv.l[j]));
ok(`output: ${FRAMES} frames, not silent (peak ${peak.toFixed(3)})`, nv.l.length === FRAMES && peak > 0.05);
ok("output bit-identical to test-host replay of the same sequence", sameBits(nv.l, ref.l) && sameBits(nv.r, ref.r));

const m = new Float64Array(192);
let got = false;
for (let i = 0; i < 8 && !got; i++) got = bk.meters(m);
const mBad = [];
for (let k = 0; k < 192; k++) if (k !== 10 && !Object.is(m[k], refM[0]?.[k])) mBad.push(k);
ok("meters(): the final block, equal to the replay's except CPU load", got && mBad.length === 0, `${mBad.length} differ: ${mBad.slice(0, 6).join(",")}`);
ok("meters(): 3 master slots, recording on", m[12] === 3 && m[13] === 1, `${m[12]} ${m[13]}`);

const rb = readFileSync(refRec);
const total = rb.readDoubleLE(0), rgot = rb.readDoubleLE(16);
const refTake = new Float32Array(rb.buffer.slice(rb.byteOffset + 24, rb.byteOffset + rb.length));
const wet = new Float32Array(rgot * 2), dry = new Float32Array(rgot * 2);
const rec = bk.recording(0, wet, dry);
ok(`recording(0, ...): the whole take (${rec.frames} of ${rec.total}), nothing lost`, rec.frames === rgot && rec.total === total && rec.lost === 0 && rec.total === FRAMES, JSON.stringify(rec));
ok("take bit-identical to the replay's (wet and dry)", sameBits(wet, refTake.subarray(0, rgot * 2)) && sameBits(dry, refTake.subarray(rgot * 2, rgot * 4)));
const tail = bk.recording(FRAMES - 100, new Float32Array(1000), new Float32Array(1000));
ok("recording(from near the end): 100 frames, cursor moved to the end", tail.frames === 100 && tail.from === FRAMES, JSON.stringify(tail));

const sIn = new Float32Array(1024), sOut = new Float32Array(1024);
const w = bk.scope(sIn, sOut);
const sb = readFileSync(refScope);
const refW = sb.readDoubleLE(0);
const refScopeData = new Float32Array(sb.buffer.slice(sb.byteOffset + 8, sb.byteOffset + sb.length));
ok("scope(1024): same write index and newest frames as the replay",
  w === refW && sameBits(sIn, refScopeData.subarray(8192 - 1024, 8192)) && sameBits(sOut, refScopeData.subarray(16384 - 1024, 16384)), `w ${w} vs ${refW}`);

console.log("\naddon: pulls, accounting, teardown");
ok("pullBegin(Chain, master)", bk.pullBegin(PULL_CHAIN, MASTER, 0, 0, 0, 0) === true);
ok("a second pullBegin while one is in flight: false", bk.pullBegin(PULL_CHAIN, MASTER, 0, 0, 0, 0) === false);
ok("pullPoll() before anything ran: null", bk.pullPoll() === null);
bk.pump();
const p = bk.pullPoll();
ok("pump() answers it: eq, comp, delay (eq at position 0)", p && p.count === 9 && p.values instanceof Float64Array && p.meta.length === 4 && p.values[0] === 3 && p.values[1] === eq && p.values[3] === 1 && p.values[6] === 2,
  JSON.stringify(p && { count: p.count, v: Array.from(p.values ?? []), meta: Array.from(p.meta) }));
ok("pullPoll() again: null (slot free)", bk.pullPoll() === null);
bk.pullBegin(PULL_CHAIN, 3, 0, 0, 0, 0);
bk.pump();
const pn = bk.pullPoll();
ok("a Chain pull for a target that does not exist answers an empty chain (count 0, no values)",
  pn && pn.count === 0 && pn.values instanceof Float64Array && pn.values.length === 0 && pn.meta[1] === 0, JSON.stringify(pn));
bk.collect();
const st = bk.stats();
ok("stats: posted == applied, nothing dropped, every render counted", st.messagesPosted === st.messagesApplied && st.commandsDropped === 0 && st.frames === FRAMES,
  JSON.stringify(st));
const status = bk.status();
ok("status(): the offline run is finished (not open), 480-frame blocks", status.open === false && status.blockFrames === BLOCK, JSON.stringify(status));
bk.close();
ok("close(): then create() at another rate works", bk.create({ sampleRate: 44100 }).ok === true);
const mismatchDir = mkdtempSync(join(out, "rate-mismatch-"));
try {
  const output = join(mismatchDir, "must-not-exist.wav");
  const r = bk.open({ driver: "offline", offlineInput: inPath, offlineOutput: output });
  ok("mismatched WAV rate is rejected before rendering or opening an output file",
    !r.ok && /48000 Hz.*44100 Hz/.test(r.error) && bk.stats().frames === 0 && !existsSync(output), JSON.stringify(r));
} finally {
  rmSync(mismatchDir, { recursive: true, force: true });
}
ok("open() of a driver not compiled in: ok false with why", (() => {
  const r = bk.open({ driver: "wasapi-exclusive" });
  return r.ok === false && /Windows/.test(r.error);
})());
bk.destroy();
ok("after destroy(): control calls throw BK_NO_HOST", throws(() => bk.stats(), (e) => e.code === "BK_NO_HOST"));

console.log(fails === 0 ? `\n${checks} checks, 0 failed — addon: PASS` : `\n${checks} checks, ${fails} FAILED`);
process.exit(fails === 0 ? 0 : 1);
