// Bro.Kodr — the N-API addon: Host (the engine and its control/audio boundary) and one
// Device (WASAPI on Windows, the offline WAV driver everywhere) behind a flat JS API.
//
// PHASE 5b, step 5d. Written against the C N-API (node_api.h), not node-addon-api, so it
// has no npm dependency and one binary loads in any Node or Electron with N-API >= 8
// (Electron 30 is Node 20, N-API 9). Everything here runs on the JS thread that loaded
// the module; the only other thread is the device's, which calls Host::render and
// nothing else. Host's control side is single-threaded by design, which the JS event
// loop gives us for free.
//
// Lifetime. One Host and at most one open Device per module instance (Electron's main
// process loads it once). create() builds a Host at a given rate; open() streams it
// through a device at that rate. The engine's state lives in the Host, so the caller
// pushes its state after create() and before or after open(); a rate change means a new
// Host, which is exactly what a new AudioWorkletNode at a new AudioContext rate is in the
// web build. The instance-data finaliser closes the device before the Host is freed, so
// a reload never leaves a callback pointing at freed memory.
//
// Errors: argument mistakes throw TypeError; device and engine failures are returned as
// { ok: false, error } or false, never thrown, because they are runtime conditions the
// UI must show (an endpoint unplugged, exclusive mode held by another app).

#include <node_api.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "brokodr/device.h"
#include "brokodr/dsp/effect-registry.h"
#include "brokodr/host.h"
#include "brokodr/layout.h"

using namespace brokodr;

namespace {

#define BK_VERSION "0.5.0"

struct State {
  std::unique_ptr<Host> host;
  std::unique_ptr<Device> dev;
  DriverKind kind = DriverKind::Offline;
  std::vector<double> pull;
  std::vector<double> keysScratch;
  struct Reply {
    int verb;
    double index;
    double a;
    double reply0;
  };
  std::vector<Reply> replies;

  void closeDevice() {
    if (dev) {
      dev->close();
      dev.reset();
    }
  }
  ~State() {
    closeDevice();  // the device thread must stop before the Host it renders goes
    host.reset();
  }
};

// ------------------------------------------------------------------ N-API helpers

#define CALL(env, x)                                                     \
  do {                                                                   \
    if ((x) != napi_ok) {                                                \
      const napi_extended_error_info* info_ = nullptr;                   \
      napi_get_last_error_info((env), &info_);                           \
      bool pending_ = false;                                             \
      napi_is_exception_pending((env), &pending_);                       \
      if (!pending_)                                                     \
        napi_throw_error((env), nullptr,                                 \
                         info_ && info_->error_message ? info_->error_message : "N-API call failed"); \
      return nullptr;                                                    \
    }                                                                    \
  } while (0)

State* state(napi_env env) {
  void* d = nullptr;
  napi_get_instance_data(env, &d);
  return static_cast<State*>(d);
}

struct Args {
  napi_value argv[12];
  size_t argc = 12;
  bool ok = false;
  Args(napi_env env, napi_callback_info info) {
    ok = napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr) == napi_ok;
    for (size_t i = argc; i < 12; i++) argv[i] = nullptr;
  }
};

napi_value undef(napi_env env) {
  napi_value v;
  napi_get_undefined(env, &v);
  return v;
}
napi_value null(napi_env env) {
  napi_value v;
  napi_get_null(env, &v);
  return v;
}
napi_value num(napi_env env, double x) {
  napi_value v;
  napi_create_double(env, x, &v);
  return v;
}
napi_value boolean(napi_env env, bool b) {
  napi_value v;
  napi_get_boolean(env, b, &v);
  return v;
}
napi_value str(napi_env env, const std::string& s) {
  napi_value v;
  napi_create_string_utf8(env, s.c_str(), s.size(), &v);
  return v;
}
void set(napi_env env, napi_value obj, const char* k, napi_value v) { napi_set_named_property(env, obj, k, v); }

bool isType(napi_env env, napi_value v, napi_valuetype t) {
  if (!v) return t == napi_undefined;
  napi_valuetype got;
  return napi_typeof(env, v, &got) == napi_ok && got == t;
}

/** A number argument; undefined/null give `def`. Anything else non-numeric throws. */
bool numArg(napi_env env, napi_value v, double def, double& out, const char* what) {
  if (!v || isType(env, v, napi_undefined) || isType(env, v, napi_null)) {
    out = def;
    return true;
  }
  if (napi_get_value_double(env, v, &out) != napi_ok) {
    napi_throw_type_error(env, nullptr, what);
    return false;
  }
  return true;
}

napi_value prop(napi_env env, napi_value obj, const char* k) {
  if (!obj || !isType(env, obj, napi_object)) return nullptr;
  bool has = false;
  if (napi_has_named_property(env, obj, k, &has) != napi_ok || !has) return nullptr;
  napi_value v;
  return napi_get_named_property(env, obj, k, &v) == napi_ok ? v : nullptr;
}

bool numProp(napi_env env, napi_value obj, const char* k, double def, double& out) {
  std::string what = std::string(k) + " must be a number";
  return numArg(env, prop(env, obj, k), def, out, what.c_str());
}

bool strProp(napi_env env, napi_value obj, const char* k, std::string& out) {
  napi_value v = prop(env, obj, k);
  if (!v || isType(env, v, napi_undefined) || isType(env, v, napi_null)) return true;
  size_t n = 0;
  if (napi_get_value_string_utf8(env, v, nullptr, 0, &n) != napi_ok) {
    std::string what = std::string(k) + " must be a string";
    napi_throw_type_error(env, nullptr, what.c_str());
    return false;
  }
  out.resize(n);
  napi_get_value_string_utf8(env, v, &out[0], n + 1, &n);
  return true;
}

/** A typed array of the given kind: pointer and element count. Null/undefined -> ok, null. */
template <typename T>
bool typedArg(napi_env env, napi_value v, napi_typedarray_type want, T*& data, size_t& len, const char* what,
              bool optional = false) {
  data = nullptr;
  len = 0;
  if (optional && (!v || isType(env, v, napi_undefined) || isType(env, v, napi_null))) return true;
  bool is = false;
  if (v) napi_is_typedarray(env, v, &is);
  if (!is) {
    napi_throw_type_error(env, nullptr, what);
    return false;
  }
  napi_typedarray_type t;
  void* p = nullptr;
  napi_value ab;
  size_t off = 0;
  if (napi_get_typedarray_info(env, v, &t, &len, &p, &ab, &off) != napi_ok || t != want) {
    napi_throw_type_error(env, nullptr, what);
    return false;
  }
  data = static_cast<T*>(p);
  return true;
}

/** Numbers from a plain array or any numeric typed array, appended to `out` as doubles. */
bool numbersArg(napi_env env, napi_value v, std::vector<double>& out, const char* what) {
  out.clear();
  if (!v || isType(env, v, napi_undefined) || isType(env, v, napi_null)) return true;
  bool isArr = false, isTyped = false;
  napi_is_array(env, v, &isArr);
  napi_is_typedarray(env, v, &isTyped);
  if (!isArr && !isTyped) {
    napi_throw_type_error(env, nullptr, what);
    return false;
  }
  uint32_t n = 0;
  if (isArr) {
    napi_get_array_length(env, v, &n);
  } else {
    napi_value len;
    napi_get_named_property(env, v, "length", &len);
    napi_get_value_uint32(env, len, &n);
  }
  out.reserve(n);
  for (uint32_t i = 0; i < n; i++) {
    napi_value e;
    double d;
    if (napi_get_element(env, v, i, &e) != napi_ok || napi_get_value_double(env, e, &d) != napi_ok) {
      napi_throw_type_error(env, nullptr, what);
      return false;
    }
    out.push_back(d);
  }
  return true;
}

Host* requireHost(napi_env env, State* s) {
  if (!s || !s->host) {
    napi_throw_error(env, "BK_NO_HOST", "no engine: call create() first");
    return nullptr;
  }
  return s->host.get();
}

napi_value float64Array(napi_env env, const double* src, size_t n) {
  napi_value ab, ta;
  void* p = nullptr;
  if (napi_create_arraybuffer(env, n * sizeof(double), &p, &ab) != napi_ok) return nullptr;
  if (n) std::memcpy(p, src, n * sizeof(double));
  if (napi_create_typedarray(env, napi_float64_array, n, ab, 0, &ta) != napi_ok) return nullptr;
  return ta;
}

const char* kindId(DriverKind k) {
  switch (k) {
    case DriverKind::Offline: return "offline";
    case DriverKind::WasapiShared: return "wasapi-shared";
    case DriverKind::WasapiExclusive: return "wasapi-exclusive";
    case DriverKind::Asio: return "asio";
  }
  return "unknown";
}

bool parseKind(const std::string& s, DriverKind& k) {
  if (s == "offline") k = DriverKind::Offline;
  else if (s == "wasapi-shared" || s == "wasapi") k = DriverKind::WasapiShared;
  else if (s == "wasapi-exclusive") k = DriverKind::WasapiExclusive;
  else if (s == "asio") k = DriverKind::Asio;
  else return false;
  return true;
}

/** A driver of that kind, or null with why (not compiled in on this platform). */
Device* makeDriver(DriverKind k, const std::string& inPath, const std::string& outPath, uint32_t silentFrames,
                   std::string& error) {
  switch (k) {
    case DriverKind::Offline:
      return makeOfflineDriver(inPath, outPath, silentFrames);
    case DriverKind::WasapiShared:
    case DriverKind::WasapiExclusive:
#ifdef _WIN32
      return makeWasapiDriver();
#else
      error = "WASAPI exists only on Windows";
      return nullptr;
#endif
    case DriverKind::Asio:
      error = "ASIO is not compiled in (deferred: needs the Steinberg SDK licence)";
      return nullptr;
  }
  error = "unknown driver";
  return nullptr;
}

napi_value statusObject(napi_env env, const StreamStatus& st) {
  napi_value o;
  napi_create_object(env, &o);
  set(env, o, "open", boolean(env, st.open));
  set(env, o, "driver", str(env, kindId(st.kind)));
  set(env, o, "sampleRate", num(env, st.sampleRate));
  set(env, o, "blockFrames", num(env, st.blockFrames));
  set(env, o, "roundTripMs", num(env, st.roundTripMs));
  set(env, o, "estimatedRoundTripMs", num(env, st.estimatedRoundTripMs));
  set(env, o, "periodFrames", num(env, st.periodFrames));
  set(env, o, "bufferFrames", num(env, st.bufferFrames));
  set(env, o, "format", str(env, st.format));
  set(env, o, "inputName", str(env, st.inputName));
  set(env, o, "outputName", str(env, st.outputName));
  set(env, o, "exclusiveDenied", boolean(env, st.exclusiveDenied));
  set(env, o, "note", str(env, st.note));
  set(env, o, "underruns", num(env, static_cast<double>(st.underruns)));
  set(env, o, "callbacks", num(env, static_cast<double>(st.callbacks)));
  set(env, o, "maxCallbackUs", num(env, st.maxCallbackUs));
  set(env, o, "captureGlitches", num(env, static_cast<double>(st.captureGlitches)));
  set(env, o, "inputUnderflowFrames", num(env, static_cast<double>(st.inputUnderflowFrames)));
  set(env, o, "inputDroppedFrames", num(env, static_cast<double>(st.inputDroppedFrames)));
  set(env, o, "inputWarmupMs", num(env, st.inputWarmupMs));
  set(env, o, "inputStarted", boolean(env, st.inputStarted));
  return o;
}

napi_value failure(napi_env env, const std::string& why) {
  napi_value o;
  napi_create_object(env, &o);
  set(env, o, "ok", boolean(env, false));
  set(env, o, "error", str(env, why));
  return o;
}

void onReply(void* user, const Call& c, double reply0) {
  auto* s = static_cast<State*>(user);
  s->replies.push_back({static_cast<int>(c.verb), c.index, c.a, reply0});
}

// ------------------------------------------------------------------ exports

// listDevices(driver = "wasapi-shared" | "offline") -> DeviceInfo[]
napi_value ListDevices(napi_env env, napi_callback_info info) {
  Args a(env, info);
  std::string kindStr = "offline";
#ifdef _WIN32
  kindStr = "wasapi-shared";
#endif
  if (a.argv[0] && isType(env, a.argv[0], napi_string)) {
    size_t n = 0;
    char buf[64];
    napi_get_value_string_utf8(env, a.argv[0], buf, sizeof buf, &n);
    kindStr.assign(buf, n);
  }
  DriverKind k;
  if (!parseKind(kindStr, k)) {
    napi_throw_type_error(env, nullptr, "unknown driver");
    return nullptr;
  }
  std::string err;
  std::unique_ptr<Device> d(makeDriver(k, "", "", 0, err));
  napi_value arr;
  CALL(env, napi_create_array(env, &arr));
  if (!d) return arr;
  const std::vector<DeviceInfo> list = d->enumerate();
  for (size_t i = 0; i < list.size(); i++) {
    const DeviceInfo& di = list[i];
    napi_value o;
    CALL(env, napi_create_object(env, &o));
    set(env, o, "id", str(env, di.id));
    set(env, o, "name", str(env, di.name));
    set(env, o, "pairLabel", str(env, di.pairLabel));
    set(env, o, "inputChannels", num(env, di.inputChannels));
    set(env, o, "outputChannels", num(env, di.outputChannels));
    set(env, o, "defaultSampleRate", num(env, di.defaultSampleRate));
    set(env, o, "isDefault", boolean(env, di.isDefault));
    CALL(env, napi_set_element(env, arr, static_cast<uint32_t>(i), o));
  }
  return arr;
}

// create({ sampleRate, maxBlock, recordFrames, seed }) -> { ok, sampleRate, maxBlock,
// recordFrames } | { ok: false, error }. Replaces any existing Host; refused while open.
napi_value Create(napi_env env, napi_callback_info info) {
  Args a(env, info);
  State* s = state(env);
  if (s->dev) return failure(env, "close() the device before creating a new engine");
  HostOptions o;
  double sr, mb, rf, seed;
  if (!numProp(env, a.argv[0], "sampleRate", 48000, sr) || !numProp(env, a.argv[0], "maxBlock", 512, mb) ||
      !numProp(env, a.argv[0], "recordFrames", 0, rf) || !numProp(env, a.argv[0], "seed", 0x2545f491u, seed))
    return nullptr;
  if (!(sr >= 8000 && sr <= 384000) || !(mb >= 16 && mb <= 8192) || !(rf >= 0 && rf <= 1e8))
    return failure(env, "sampleRate, maxBlock or recordFrames out of range");
  o.sampleRate = sr;
  o.maxBlock = static_cast<int>(mb);
  o.recordFrames = static_cast<uint32_t>(rf);
  o.seed = static_cast<uint32_t>(seed);
  s->host.reset();
  std::string err;
  s->host = Host::create(o, err);
  if (!s->host) return failure(env, err.empty() ? "engine allocation failed" : err);
  napi_value r;
  CALL(env, napi_create_object(env, &r));
  set(env, r, "ok", boolean(env, true));
  set(env, r, "sampleRate", num(env, s->host->sampleRate()));
  set(env, r, "maxBlock", num(env, s->host->maxBlock()));
  set(env, r, "recordFrames", num(env, s->host->recordCapacity()));
  return r;
}

// open({ driver, inputId, outputId, blockFrames, exclusive, inputChannelL, inputChannelR,
//        offlineInput, offlineOutput, silentFrames }) -> { ok, status } | { ok: false, error }
// The stream runs at the Host's rate. A device that comes up at another rate is closed
// again and reported, so the caller can create() at the rate it names.
napi_value Open(napi_env env, napi_callback_info info) {
  Args a(env, info);
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  napi_value o = a.argv[0];
  std::string kindStr = "offline", inPath, outPath;
#ifdef _WIN32
  kindStr = "wasapi-shared";
#endif
  StreamConfig cfg;
  double block, inL, inR, silent;
  if (!strProp(env, o, "driver", kindStr) || !strProp(env, o, "inputId", cfg.inputId) ||
      !strProp(env, o, "outputId", cfg.outputId) || !strProp(env, o, "offlineInput", inPath) ||
      !strProp(env, o, "offlineOutput", outPath) || !numProp(env, o, "blockFrames", 128, block) ||
      !numProp(env, o, "inputChannelL", 0, inL) || !numProp(env, o, "inputChannelR", 1, inR) ||
      !numProp(env, o, "silentFrames", 0, silent))
    return nullptr;
  DriverKind k;
  if (!parseKind(kindStr, k)) {
    napi_throw_type_error(env, nullptr, "unknown driver");
    return nullptr;
  }
  napi_value ex = prop(env, o, "exclusive");
  bool wantEx = k == DriverKind::WasapiExclusive;
  if (ex && isType(env, ex, napi_boolean)) napi_get_value_bool(env, ex, &wantEx);
  if (!(block >= 16 && block <= 8192) || !(inL >= 0 && inL < 64) || !(inR >= 0 && inR < 64) || !(silent >= 0))
    return failure(env, "blockFrames or input channel out of range");

  s->closeDevice();
  std::string err;
  std::unique_ptr<Device> d(makeDriver(k, inPath, outPath, static_cast<uint32_t>(silent), err));
  if (!d) return failure(env, err);
  cfg.kind = k;
  cfg.sampleRate = static_cast<uint32_t>(std::lround(h->sampleRate()));
  cfg.blockFrames = static_cast<uint32_t>(block);
  cfg.wantExclusive = wantEx;
  cfg.inputChannelL = static_cast<uint32_t>(inL);
  cfg.inputChannelR = static_cast<uint32_t>(inR);
  if (!d->open(cfg, h, err)) {
    d->close();
    return failure(env, err.empty() ? "device open failed" : err);
  }
  const StreamStatus st = d->status();
  if (st.sampleRate != 0 && st.sampleRate != cfg.sampleRate) {
    d->close();
    return failure(env, "device runs at " + std::to_string(st.sampleRate) + " Hz, engine at " +
                            std::to_string(cfg.sampleRate) + " Hz: create() the engine at the device rate");
  }
  s->kind = k;
  // The offline driver has already rendered the whole file inside open(); keep it so
  // status() still answers, but nothing is streaming.
  s->dev = std::move(d);
  napi_value r;
  CALL(env, napi_create_object(env, &r));
  set(env, r, "ok", boolean(env, true));
  set(env, r, "status", statusObject(env, st));
  return r;
}

napi_value Close(napi_env env, napi_callback_info) {
  State* s = state(env);
  s->closeDevice();
  if (s->host) s->host->collect(onReply, s);
  return undef(env);
}

napi_value Status(napi_env env, napi_callback_info) {
  State* s = state(env);
  if (!s->dev) {
    StreamStatus st;
    return statusObject(env, st);
  }
  return statusObject(env, s->dev->status());
}

// command(op, id, key, value, aux1 = 0, aux2 = 0) -> bool (false: ring full, dropped)
napi_value Command(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  double v[6];
  for (int i = 0; i < 6; i++)
    if (!numArg(env, a.argv[i], 0.0, v[i], "command: numbers only")) return nullptr;
  return boolean(env, h->command(v[0], v[1], v[2], v[3], v[4], v[5]));
}

// post(verb, target, id, key, index, a, b, c) -> bool (false: mailbox full)
napi_value Post(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  double v[8];
  for (int i = 0; i < 8; i++)
    if (!numArg(env, a.argv[i], 0.0, v[i], "post: numbers only")) return nullptr;
  if (!(v[0] >= 0 && v[0] < static_cast<double>(Verb::Count)) || v[0] == static_cast<double>(Verb::FxAdd) ||
      v[0] == static_cast<double>(Verb::FileLoad) || v[0] == static_cast<double>(Verb::PadLoad)) {
    napi_throw_type_error(env, nullptr, "post: bad verb (FxAdd, FileLoad and PadLoad have their own calls)");
    return nullptr;
  }
  Call c;
  c.verb = static_cast<Verb>(static_cast<int>(v[0]));
  c.target = static_cast<int32_t>(v[1]);
  c.id = static_cast<int32_t>(v[2]);
  c.key = static_cast<int32_t>(v[3]);
  c.index = v[4];
  c.a = v[5];
  c.b = v[6];
  c.c = v[7];
  return boolean(env, h->post(c));
}

// fxAdd(target, index, type, id, position = NaN, keys = [], values = [], mix = NaN,
//       bypassed = -1) -> bool (false: bad type, bad key or mailbox full; nothing posted)
napi_value FxAdd(napi_env env, napi_callback_info info) {
  Args a(env, info);
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  double target, index, type, id, position, mix, bypassed;
  if (!numArg(env, a.argv[0], 0, target, "fxAdd: target") || !numArg(env, a.argv[1], 0, index, "fxAdd: index") ||
      !numArg(env, a.argv[2], -1, type, "fxAdd: type") || !numArg(env, a.argv[3], 0, id, "fxAdd: id") ||
      !numArg(env, a.argv[4], NAN, position, "fxAdd: position") || !numArg(env, a.argv[7], NAN, mix, "fxAdd: mix") ||
      !numArg(env, a.argv[8], -1, bypassed, "fxAdd: bypassed"))
    return nullptr;
  std::vector<double> values;
  if (!numbersArg(env, a.argv[5], s->keysScratch, "fxAdd: keys must be an array of numbers") ||
      !numbersArg(env, a.argv[6], values, "fxAdd: values must be an array of numbers"))
    return nullptr;
  if (s->keysScratch.size() != values.size()) {
    napi_throw_type_error(env, nullptr, "fxAdd: keys and values differ in length");
    return nullptr;
  }
  const int count = bk_effect_param_count(static_cast<int>(type));
  std::vector<int> keys(s->keysScratch.size());
  for (size_t i = 0; i < keys.size(); i++) {
    const double k = s->keysScratch[i];
    if (!(k >= 0 && k < count)) return boolean(env, false);
    keys[i] = static_cast<int>(k);
  }
  return boolean(env, h->postFxAdd(static_cast<int>(target), index, static_cast<int>(type), static_cast<int>(id), position,
                                   keys.data(), values.data(), static_cast<int>(keys.size()), mix,
                                   static_cast<int>(bypassed)));
}

napi_value BatchBegin(napi_env env, napi_callback_info) {
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  h->batchBegin();
  return undef(env);
}

napi_value BatchEnd(napi_env env, napi_callback_info) {
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  return boolean(env, h->batchEnd());
}

// fileLoad(left: Float32Array, right: Float32Array | null, rate) -> bool. Copies.
napi_value FileLoad(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  float *l, *r;
  size_t nl, nr;
  double rate;
  if (!typedArg(env, a.argv[0], napi_float32_array, l, nl, "fileLoad: left must be a Float32Array") ||
      !typedArg(env, a.argv[1], napi_float32_array, r, nr, "fileLoad: right must be a Float32Array or null", true) ||
      !numArg(env, a.argv[2], 0, rate, "fileLoad: rate"))
    return nullptr;
  if (r && nr != nl) {
    napi_throw_type_error(env, nullptr, "fileLoad: channels differ in length");
    return nullptr;
  }
  if (nl == 0 || nl > 0x7fffffff || !(rate > 0)) return boolean(env, false);
  return boolean(env, h->postFileLoad(l, r, static_cast<int>(nl), rate));
}

// padLoad(index, layer, data: Float32Array, rate) -> bool. Copies. The layer count comes
// back through collect().
napi_value PadLoad(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  double index, layer, rate;
  float* d;
  size_t n;
  if (!numArg(env, a.argv[0], 0, index, "padLoad: index") || !numArg(env, a.argv[1], 0, layer, "padLoad: layer") ||
      !typedArg(env, a.argv[2], napi_float32_array, d, n, "padLoad: data must be a Float32Array") ||
      !numArg(env, a.argv[3], 0, rate, "padLoad: rate"))
    return nullptr;
  if (n == 0 || n > 0x7fffffff || !(rate > 0)) return boolean(env, false);
  return boolean(env, h->postPadLoad(index, layer, d, static_cast<int>(n), rate));
}

// collect() -> [{ verb, index, a, reply }]: frees what the audio thread handed back and
// returns the replies (PadLoad: the pad's layer count). Call it with each meter poll.
napi_value Collect(napi_env env, napi_callback_info) {
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  s->replies.clear();
  h->collect(onReply, s);
  napi_value arr;
  CALL(env, napi_create_array_with_length(env, s->replies.size(), &arr));
  for (size_t i = 0; i < s->replies.size(); i++) {
    napi_value o;
    CALL(env, napi_create_object(env, &o));
    set(env, o, "verb", num(env, s->replies[i].verb));
    set(env, o, "index", num(env, s->replies[i].index));
    set(env, o, "a", num(env, s->replies[i].a));
    set(env, o, "reply", num(env, s->replies[i].reply0));
    CALL(env, napi_set_element(env, arr, static_cast<uint32_t>(i), o));
  }
  return arr;
}

// pump(): apply queued control and answer a pending pull on this thread. Only when no
// device is streaming (the offline driver has finished by the time open() returns).
napi_value Pump(napi_env env, napi_callback_info) {
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  if (s->dev && s->dev->status().open) {
    napi_throw_error(env, nullptr, "pump() while a device is streaming");
    return nullptr;
  }
  h->pump();
  return undef(env);
}

// meters(out: Float64Array(>= 192)) -> bool (false: a write was in progress; try again)
napi_value Meters(napi_env env, napi_callback_info info) {
  Args a(env, info);
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  double* out;
  size_t n;
  if (!typedArg(env, a.argv[0], napi_float64_array, out, n, "meters: out must be a Float64Array"))
    return nullptr;
  if (n < BK_METER_FIELDS) {
    napi_throw_range_error(env, nullptr, "meters: out must hold 192 values");
    return nullptr;
  }
  h->collect(onReply, s);
  return boolean(env, h->readMeters(out));
}

// scope(input: Float32Array, output: Float32Array) -> write index. Fills the newest
// min(lengths, 8192) frames, oldest first.
napi_value Scope(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  float *in, *out;
  size_t ni, no;
  if (!typedArg(env, a.argv[0], napi_float32_array, in, ni, "scope: input must be a Float32Array") ||
      !typedArg(env, a.argv[1], napi_float32_array, out, no, "scope: output must be a Float32Array"))
    return nullptr;
  size_t n = ni < no ? ni : no;
  if (n > BK_SCOPE_SIZE) n = BK_SCOPE_SIZE;
  return num(env, h->readScope(in, out, static_cast<uint32_t>(n)));
}

// recording(from, wet: Float32Array, dry: Float32Array) -> { frames, from, total, lost }.
// Interleaved stereo; at most min(lengths) / 2 frames. `from` comes back as the next
// cursor: advanced past the frames copied and past any frames the ring lost.
napi_value Recording(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  double fromD;
  float *wet, *dry;
  size_t nw, nd;
  if (!numArg(env, a.argv[0], 0, fromD, "recording: from") ||
      !typedArg(env, a.argv[1], napi_float32_array, wet, nw, "recording: wet must be a Float32Array") ||
      !typedArg(env, a.argv[2], napi_float32_array, dry, nd, "recording: dry must be a Float32Array"))
    return nullptr;
  if (!(fromD >= 0)) fromD = 0;
  uint64_t from = static_cast<uint64_t>(fromD), total = 0, lost = 0;
  const size_t max = (nw < nd ? nw : nd) / 2;
  const uint32_t got = h->readRecording(from, wet, dry, static_cast<uint32_t>(max > 0xffffffffu ? 0xffffffffu : max), total, lost);
  napi_value o;
  CALL(env, napi_create_object(env, &o));
  set(env, o, "frames", num(env, got));
  set(env, o, "from", num(env, static_cast<double>(from)));
  set(env, o, "total", num(env, static_cast<double>(total)));
  set(env, o, "lost", num(env, static_cast<double>(lost)));
  return o;
}

// pullBegin(kind, target, index, id, arg, arg2) -> bool (false: one already in flight)
napi_value PullBegin(napi_env env, napi_callback_info info) {
  Args a(env, info);
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  double v[6];
  for (int i = 0; i < 6; i++)
    if (!numArg(env, a.argv[i], 0.0, v[i], "pullBegin: numbers only")) return nullptr;
  if (!(v[0] >= 1 && v[0] <= 4)) {
    napi_throw_type_error(env, nullptr, "pullBegin: kind is 1 Visual, 2 LoopPeaks, 3 VoiceCaps or 4 Chain");
    return nullptr;
  }
  return boolean(env, h->pullBegin(static_cast<PullKind>(static_cast<int>(v[0])), static_cast<int>(v[1]), v[2],
                                   static_cast<int>(v[3]), v[4], v[5]));
}

// pullPoll() -> null (not answered yet) | { count, values: Float64Array | null, meta: Float64Array(4) }
napi_value PullPoll(napi_env env, napi_callback_info) {
  State* s = state(env);
  Host* h = requireHost(env, s);
  if (!h) return nullptr;
  if (s->pull.size() < Host::kPullCapacity) s->pull.resize(Host::kPullCapacity);
  int32_t count = 0;
  double meta[4] = {0, 0, 0, 0};
  if (!h->pullPoll(s->pull.data(), count, meta)) return null(env);
  napi_value o;
  CALL(env, napi_create_object(env, &o));
  set(env, o, "count", num(env, count));
  set(env, o, "values", count < 0 ? null(env) : float64Array(env, s->pull.data(), static_cast<size_t>(count)));
  set(env, o, "meta", float64Array(env, meta, 4));
  return o;
}

napi_value Stats(napi_env env, napi_callback_info) {
  Host* h = requireHost(env, state(env));
  if (!h) return nullptr;
  const HostStats st = h->stats();
  napi_value o;
  CALL(env, napi_create_object(env, &o));
  set(env, o, "renders", num(env, static_cast<double>(st.renders)));
  set(env, o, "frames", num(env, static_cast<double>(st.frames)));
  set(env, o, "commandsDropped", num(env, static_cast<double>(st.commandsDropped)));
  set(env, o, "messagesPosted", num(env, static_cast<double>(st.messagesPosted)));
  set(env, o, "messagesApplied", num(env, static_cast<double>(st.messagesApplied)));
  set(env, o, "objectsFreed", num(env, static_cast<double>(st.objectsFreed)));
  set(env, o, "liveObjects", num(env, static_cast<double>(st.liveObjects)));
  set(env, o, "loadAvg", num(env, st.loadAvg));
  return o;
}

// destroy(): close the device and free the engine (the finaliser does the same at exit).
napi_value Destroy(napi_env env, napi_callback_info) {
  State* s = state(env);
  s->closeDevice();
  s->host.reset();
  return undef(env);
}

void finalize(napi_env, void* data, void*) { delete static_cast<State*>(data); }

napi_value Init(napi_env env, napi_value exports) {
  auto* s = new State();
  if (napi_set_instance_data(env, s, finalize, nullptr) != napi_ok) {
    delete s;
    napi_throw_error(env, nullptr, "brokodr: napi_set_instance_data failed");
    return nullptr;
  }
  const napi_property_descriptor fns[] = {
      {"listDevices", nullptr, ListDevices, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"create", nullptr, Create, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"open", nullptr, Open, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"close", nullptr, Close, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"status", nullptr, Status, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"command", nullptr, Command, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"post", nullptr, Post, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"fxAdd", nullptr, FxAdd, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"batchBegin", nullptr, BatchBegin, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"batchEnd", nullptr, BatchEnd, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"fileLoad", nullptr, FileLoad, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"padLoad", nullptr, PadLoad, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"collect", nullptr, Collect, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"pump", nullptr, Pump, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"meters", nullptr, Meters, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"scope", nullptr, Scope, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"recording", nullptr, Recording, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"pullBegin", nullptr, PullBegin, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"pullPoll", nullptr, PullPoll, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"stats", nullptr, Stats, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
      {"destroy", nullptr, Destroy, nullptr, nullptr, nullptr, napi_enumerable, nullptr},
  };
  CALL(env, napi_define_properties(env, exports, sizeof fns / sizeof fns[0], fns));

  set(env, exports, "version", str(env, BK_VERSION));
  napi_value drivers;
  CALL(env, napi_create_array(env, &drivers));
  uint32_t nd = 0;
#ifdef _WIN32
  napi_set_element(env, drivers, nd++, str(env, "wasapi-shared"));
  napi_set_element(env, drivers, nd++, str(env, "wasapi-exclusive"));
#endif
  napi_set_element(env, drivers, nd++, str(env, "offline"));
  set(env, exports, "drivers", drivers);
  napi_value effectTypes;
  CALL(env, napi_create_array_with_length(env, BK_FX_COUNT, &effectTypes));
  for (int i = 0; i < BK_FX_COUNT; ++i)
    CALL(env, napi_set_element(env, effectTypes, static_cast<uint32_t>(i), str(env, bk_effect_type_name(i))));
  set(env, exports, "effectTypes", effectTypes);
  set(env, exports, "meterFields", num(env, BK_METER_FIELDS));
  set(env, exports, "scopeSize", num(env, BK_SCOPE_SIZE));
  set(env, exports, "pullCapacity", num(env, Host::kPullCapacity));
  return exports;
}

}  // namespace

NAPI_MODULE_INIT() { return Init(env, exports); }
