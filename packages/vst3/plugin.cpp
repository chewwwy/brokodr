#include "brokodr/dsp/effect-registry.h"
#include "brokodr/dsp/dynamics.h"
#include "brokodr/dsp/spectral.h"
#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>
#include "preset-codec.h"
#include "vendor/json.hpp"

namespace BroKodr {
using namespace Steinberg;
using namespace Steinberg::Vst;

const FUID processorId(0x8331A388, 0x3CE845F1, 0xA5F55FC2, 0x35C02F85);
const FUID controllerId(0xEF69A956, 0x62E84C7B, 0x9960435F, 0xFCCC2355);
constexpr ParamID bypassId = 0;
constexpr ParamID eqBase = 256;
constexpr int mixKey = 253, rankKey = 254, enableKey = 255;
constexpr uint32 legacyStateTag = 0x31564B42; // BKV1: implicit EQ-only parameter order
constexpr uint32 stateTag = 0x32564B42;       // BKV2: explicit (ParamID, normalized double) entries

struct Param {
    ParamID id;
    int type, key;
    const char16_t* name;
    const char16_t* unit;
    double min, max, def;
    int decimals, steps;
    bool log;
    const char16_t* const* labels;
    const char* presetKey;
    double plain(double v) const {
        if (steps) v = std::round(v * steps) / steps;
        return log ? min * std::pow(max / min, v) : min + (max - min) * v;
    }
    double normalized(double v) const {
        v = std::clamp(v, min, max);
        if (log) return std::log(v / min) / std::log(max / min);
        v = (v - min) / (max - min);
        return steps ? std::round(v * steps) / steps : v;
    }
};
#include "rack-params.inc"
constexpr int count = 1 + std::size(rack);
static_assert(std::atomic<double>::is_always_lock_free);
static_assert(BK_FX_COUNT <= BK_CHAIN_MAX_SLOTS);
using Values = std::array<double, count>;

constexpr auto makeLookup() {
    std::array<int, (BK_FX_COUNT + 1) * 256> entries{};
    for (int i = 1; i < count; ++i) entries[rack[i - 1].id] = i;
    return entries;
}
constexpr auto lookup = makeLookup();
int indexFor(ParamID id) {
    return id == bypassId ? 0 : id < lookup.size() && lookup[id] ? lookup[id] : -1;
}
ParamID idFor(int i) { return i == 0 ? bypassId : rack[i - 1].id; }
constexpr int slotFor(int type) { return type + 1; }
static_assert(lookup[eqBase + BK_P_EQ_COUNT - 1] == BK_P_EQ_COUNT);

const Values& defaults() {
    static const auto values = [] {
        Values values{};
        for (int i = 1; i < count; ++i) {
            const auto& p = rack[i - 1];
            values[i] = p.normalized(p.def);
        }
        return values;
    }();
    return values;
}

bool readLegacyState(IBStreamer& reader, uint32 tag, Values& values) {
    uint32 size;
    if (!reader.readInt32u(size) || size == 0 || size > (tag == legacyStateTag ? 256u : 8192u)) return false;
    values = defaults();
    std::array<bool, count> seen{};
    for (uint32 i = 0; i < size; ++i) {
        ParamID id = i == 0 ? bypassId : eqBase + i - 1;
        double v;
        if (tag == stateTag && !reader.readInt32u(id)) return false;
        if (!reader.readDouble(v) || !std::isfinite(v) || v < 0. || v > 1.) return false;
        if (tag == legacyStateTag && i > BK_P_EQ_COUNT) continue;
        const auto index = indexFor(id);
        if (index < 0) continue;
        if (seen[index]) return false;
        seen[index] = true;
        values[index] = v;
    }
    return true;
}

#include "preset-codec.inc"

class RackParameter final : public RangeParameter {
public:
    explicit RackParameter(const Param& p)
        : RangeParameter(p.name, p.id, p.unit, p.min, p.max, p.def, p.steps,
                         ParameterInfo::kCanAutomate | (p.labels ? ParameterInfo::kIsList : 0)), param(p) {
        info.defaultNormalizedValue = p.normalized(p.def);
        setNormalized(info.defaultNormalizedValue);
        setPrecision(p.decimals);
    }
    ParamValue toPlain(ParamValue v) const override { return param.plain(v); }
    ParamValue toNormalized(ParamValue v) const override { return param.normalized(v); }
    void toString(ParamValue v, String128 s) const override {
        if (!param.labels) { RangeParameter::toString(v, s); return; }
        const auto index = int(std::round(std::clamp(v, 0., 1.) * param.steps));
        UString(s, 128).assign(param.labels[index]);
    }
    bool fromString(const TChar* s, ParamValue& v) const override {
        if (!s || !*s) return false;
        if (!param.labels) return RangeParameter::fromString(s, v);
        for (int i = 0; i <= param.steps; ++i) {
            if (std::basic_string_view<TChar>(s) == param.labels[i]) {
                v = double(i) / param.steps;
                return true;
            }
        }
        return false;
    }
private:
    const Param& param;
};

#ifdef _WIN32
IPlugView* createRackEditor(EditController* controller);
#endif

class Controller final : public EditController {
public:
    static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller); }
    tresult PLUGIN_API initialize(FUnknown* context) override {
        auto result = EditController::initialize(context);
        if (result != kResultOk) return result;
        parameters.addParameter(u"Bypass", nullptr, 1, 0., ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, bypassId);
        for (const auto& param : rack) parameters.addParameter(new RackParameter(param));
        return kResultOk;
    }
    IPlugView* PLUGIN_API createView(FIDString name) override {
#ifdef _WIN32
        if (name && std::strcmp(name, ViewType::kEditor) == 0) return createRackEditor(this);
#endif
        return EditController::createView(name);
    }
    tresult PLUGIN_API setComponentState(IBStream* state) override {
        Values values;
        if (!readState(state, values)) return kResultFalse;
        for (int i = 0; i < count; ++i) setParamNormalized(idFor(i), values[i]);
        return kResultOk;
    }
};

using Frame = std::array<float, 2>;

// Integer stereo ring. Capacity and history are instance-owned and allocated
// only in setupProcessing. A zero delay reads back the sample just written.
class Delay {
public:
    void prepare(int maximum) { data.resize(size_t(maximum) + 1); reset(); }
    void reset() { std::fill(data.begin(), data.end(), Frame{}); cursor = 0; }
    Frame tick(Frame in, size_t samples) {
        data[cursor] = in;
        const auto read = cursor >= samples ? cursor - samples : data.size() + cursor - samples;
        if (++cursor == data.size()) cursor = 0;
        return data[read];
    }
private:
    std::vector<Frame> data;
    size_t cursor{};
};

class Processor final : public AudioEffect {
public:
    Processor() {
        setControllerClass(controllerId);
        auto init = defaults();
        for (int i = 0; i < count; ++i) values[i].store(init[i], std::memory_order_relaxed);
    }
    static FUnknown* create(void*) { return static_cast<IAudioProcessor*>(new Processor); }
    tresult PLUGIN_API initialize(FUnknown* context) override {
        auto result = AudioEffect::initialize(context);
        if (result != kResultOk) return result;
        addAudioInput(u"Stereo In", SpeakerArr::kStereo);
        addAudioOutput(u"Stereo Out", SpeakerArr::kStereo);
        return kResultOk;
    }
    tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 ni, SpeakerArrangement* out, int32 no) override {
        if (ni != 1 || no != 1 || !in || !out || *in != SpeakerArr::kStereo || *out != SpeakerArr::kStereo)
            return kResultFalse;
        return AudioEffect::setBusArrangements(in, ni, out, no);
    }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
        if (setup.maxSamplesPerBlock < 1 || setup.maxSamplesPerBlock > 1048576 ||
            !std::isfinite(setup.sampleRate) || setup.sampleRate < 8000. || setup.sampleRate > 768000. ||
            canProcessSampleSize(setup.symbolicSampleSize) != kResultTrue) return kResultFalse;
        try {
            latency = 0;
            chain.n_slots = 0;
            wetL.resize(setup.maxSamplesPerBlock);
            wetR.resize(setup.maxSamplesPerBlock);
            if (bk_chain_init(&chain, setup.sampleRate, setup.maxSamplesPerBlock, BK_FX_COUNT,
                              wetL.data(), wetR.data()) != 0) return kResultFalse;
            int total = 0;
            for (int type = 0; type < BK_FX_COUNT; ++type) {
                auto& fx = effects[type];
                fx.instance.reset(std::calloc(1, bk_effect_size(type)));
                if (!fx.instance) throw std::bad_alloc();
                fx.storage.resize(bk_effect_storage_floats(type, setup.sampleRate, setup.maxSamplesPerBlock));
                const auto* vt = bk_effect_create(type, fx.instance.get(), fx.storage.data(),
                                                  setup.sampleRate, setup.maxSamplesPerBlock);
                const bk_slot_spec spec{slotFor(type), type, BK_CHAIN_APPEND, 1., 1, fx.instance.get(), vt};
                if (!bk_chain_add(&chain, &spec)) { chain.n_slots = 0; return kResultFalse; }
                fx.budget = fixedBudget(type, setup.sampleRate);
                if (fx.budget) {
                    fx.dry.prepare(fx.budget);
                    fx.wet.prepare(fx.budget);
                    total += fx.budget;
                }
            }
            masterDry.prepare(total);
            bypassBlock.resize(setup.maxSamplesPerBlock);
            latency = total;
        } catch (...) { chain.n_slots = 0; return kOutOfMemory; }
        applied.fill(-1.);
        for (int i = 0; i < count; ++i) apply(i, values[i].load(std::memory_order_relaxed));
        reorder();
        snapMixes();
        return AudioEffect::setupProcessing(setup);
    }
    tresult PLUGIN_API setActive(TBool state) override {
        if (state) {
            for (int i = 0; i < count; ++i) apply(i, values[i].load(std::memory_order_relaxed));
            reorder();
            bk_chain_panic(&chain);
            masterDry.reset();
            for (auto& fx : effects) {
                fx.dry.reset();
                fx.wet.reset();
                fx.transition = 0;
            }
            snapMixes();
        }
        return AudioEffect::setActive(state);
    }
    tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }
    uint32 PLUGIN_API getLatencySamples() override { return latency; }
    uint32 PLUGIN_API getTailSamples() override { return kInfiniteTail; } // IIR response decays, not a finite FIR

    tresult PLUGIN_API getState(IBStream* state) override {
        if (!state) return kResultFalse;
        try {
            Values snapshot;
            for (int i = 0; i < count; ++i) snapshot[i] = values[i].load(std::memory_order_relaxed);
            auto json = encodePreset(snapshot, "Bro.Kodr Rack", true);
            int32 written{};
            const auto size = static_cast<int32>(json.size());
            return state->write(json.data(), size, &written) == kResultOk && written == size ? kResultOk : kResultFalse;
        } catch (...) { return kResultFalse; }
    }
    tresult PLUGIN_API setState(IBStream* state) override {
        Values restored;
        if (!readState(state, restored)) return kResultFalse;
        for (int i = 0; i < count; ++i) values[i].store(restored[i], std::memory_order_relaxed);
        return kResultOk;
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        if (data.numSamples < 0 || data.numSamples > chain.max_block || data.symbolicSampleSize != kSample32) return kResultFalse;
        if (chain.n_slots == 0 && data.numSamples > 0) return kResultFalse;
        // A host can flush automation with zero audio buffers. The cursors and DSP
        // scratch are fixed/preallocated; hosts are free to change block size each call.
        struct Cursor { IParamValueQueue* queue; int index; int32 next{}, offset{}; double value{}; };
        std::array<Cursor, count> cursors;
        int active = 0;
        std::array<bool, count> queued{};
        const auto advance = [&](Cursor& c) {
            while (c.next < c.queue->getPointCount()) {
                if (c.queue->getPoint(c.next++, c.offset, c.value) == kResultTrue && std::isfinite(c.value)) {
                    c.offset = std::clamp(c.offset, int32{0}, data.numSamples);
                    c.value = std::clamp(c.value, 0., 1.);
                    return;
                }
            }
            c.queue = nullptr;
        };
        if (data.inputParameterChanges) {
            for (int32 i = 0; i < data.inputParameterChanges->getParameterCount(); ++i) {
                auto* queue = data.inputParameterChanges->getParameterData(i);
                const int index = queue ? indexFor(queue->getParameterId()) : -1;
                if (index < 0 || queued[index]) continue;
                queued[index] = true;
                cursors[active] = {queue, index};
                advance(cursors[active]);
                if (cursors[active].queue) ++active;
            }
        }
        for (int i = 0; i < count; ++i) apply(i, values[i].load(std::memory_order_relaxed), true);
        const bool hasAudio = data.numSamples && data.numInputs == 1 && data.numOutputs == 1 && data.inputs &&
            data.outputs && data.inputs[0].numChannels == 2 && data.outputs[0].numChannels == 2 &&
            data.inputs[0].channelBuffers32 && data.outputs[0].channelBuffers32;
        uint64 silentInputs = 0;
        if (hasAudio) {
            auto& input = data.inputs[0];
            auto& output = data.outputs[0];
            for (int ch = 0; ch < 2; ++ch) {
                auto* dst = output.channelBuffers32[ch];
                const auto* src = input.channelBuffers32[ch];
                if (!dst) return kResultFalse;
                const auto bit = uint64{1} << ch;
                if (!src || (input.silenceFlags & bit)) {
                    silentInputs |= bit;
                    std::fill_n(dst, data.numSamples, 0.f);
                }
                else if (src != dst) std::memmove(dst, src, size_t(data.numSamples) * sizeof(float));
            }
            output.silenceFlags = 0;
        }
        int32 pos = 0;
        for (;;) {
            int32 next = data.numSamples;
            for (int i = 0; i < active;) {
                auto& c = cursors[i];
                while (c.queue && c.offset <= pos) {
                    values[c.index].store(c.value, std::memory_order_relaxed);
                    apply(c.index, c.value, true);
                    advance(c);
                }
                if (!c.queue) { c = cursors[--active]; continue; }
                next = std::min(next, c.offset);
                ++i;
            }
            reorder();
            if (pos == data.numSamples) break;
            if (hasAudio) {
                auto** out = data.outputs[0].channelBuffers32;
                render(out[0] + pos, out[1] + pos, next - pos);
            }
            pos = next;
        }
        // The rack can have tails or buffered audio on silent input. Flag only channels whose entire output is zero.
        if (hasAudio && silentInputs) {
            auto& out = data.outputs[0];
            for (int ch = 0; ch < 2; ++ch) {
                const auto bit = uint64{1} << ch;
                const auto* samples = out.channelBuffers32[ch];
                if ((silentInputs & bit) && std::all_of(samples, samples + data.numSamples,
                                                      [](float v) { return v == 0.f; }))
                    out.silenceFlags |= bit;
            }
        }
        return kResultOk;
    }
private:
    void snapMixes() {
        for (int i = 0; i < chain.n_slots; ++i) {
            auto& slot = chain.slots[i];
            bk_smoother_reset(&slot.mix, slot.mix_target);
        }
    }
    static constexpr int fadeSamples = 64;
    static int fixedBudget(int type, double rate) {
        switch (type) {
        case BK_FX_COMP: return bk_compressor_max_latency(rate);
        case BK_FX_LIMITER: return bk_limiter_latency(rate);
        case BK_FX_PITCH: return BK_PV_MAX_FFT;
        default: return 0;
        }
    }
    static int actualDelay(const bk_slot& slot) {
        switch (slot.type) {
        case BK_FX_COMP: return bk_compressor_latency(static_cast<const bk_compressor*>(slot.effect));
        case BK_FX_LIMITER: return static_cast<const bk_limiter*>(slot.effect)->lookahead;
        case BK_FX_PITCH: return bk_pitch_formant_latency(static_cast<const bk_pitch_formant*>(slot.effect));
        default: return 0;
        }
    }
    void apply(int i, double v, bool live = false) {
        if (!chain.n_slots || v == applied[i]) return;
        if (i != 0) {
            const auto& p = rack[i - 1];
            const int id = slotFor(p.type);
            if (p.key == mixKey) bk_chain_set_mix(&chain, id, v);
            else if (p.key == enableKey) {
                auto* slot = bk_chain_find(&chain, id);
                if (slot && slot->bypassed != (v < .5)) {
                    bk_chain_set_bypass(&chain, id, v < .5);
                    auto& fx = effects[p.type];
                    if (live && !slot->bypassed && fx.budget) {
                        fx.wet.reset();
                        fx.transition = fx.budget + fadeSamples;
                    }
                }
            } else if (p.key == rankKey) {
                ranks[p.type] = int(p.plain(v));
                orderDirty = true;
            } else if ((p.type == BK_FX_PITCH && p.key == BK_P_PITCH_QUALITY) ||
                       (p.type == BK_FX_COMP && p.key == BK_P_COMP_LOOKAHEAD)) {
                auto* slot = bk_chain_find(&chain, id);
                const int before = actualDelay(*slot);
                bk_chain_set_param(&chain, id, p.key, p.plain(v));
                if (live && !slot->bypassed && before != actualDelay(*slot)) {
                    auto& fx = effects[p.type];
                    slot->vt->reset(slot->effect);
                    fx.wet.reset();
                    fx.transition = fx.budget + fadeSamples;
                }
            } else bk_chain_set_param(&chain, id, p.key, p.plain(v));
        }
        applied[i] = v;
    }
    void render(float* l, float* r, int n) {
        // Keep both paths primed so DAW bypass never moves the audio in time.
        const bool bypassed = applied[0] >= .5;
        for (int i = 0; i < n; ++i) {
            const auto dry = masterDry.tick({l[i], r[i]}, latency);
            if (bypassed) bypassBlock[i] = dry;
        }
        for (int s = 0; s < chain.n_slots; ++s) {
            auto& slot = chain.slots[s];
            auto& fx = effects[slot.type];
            if (!fx.budget) {
                bk_chain_process_slot(&slot, wetL.data(), wetR.data(), l, r, n);
                continue;
            }
            if (slot.bypassed) {
                for (int i = 0; i < n; ++i) {
                    const auto dry = fx.dry.tick({l[i], r[i]}, fx.budget);
                    l[i] = dry[0]; r[i] = dry[1];
                }
                continue;
            }
            std::copy_n(l, n, wetL.data());
            std::copy_n(r, n, wetR.data());
            slot.vt->process(slot.effect, wetL.data(), wetR.data(), n);
            const auto pad = fx.budget - actualDelay(slot);
            const bool full = bk_smoother_settled(&slot.mix) && slot.mix.value >= .9999;
            for (int i = 0; i < n; ++i) {
                const auto dry = fx.dry.tick({l[i], r[i]}, fx.budget);
                const auto wet = fx.wet.tick({wetL[i], wetR[i]}, pad);
                double mix = full ? 1. : bk_smoother_next(&slot.mix);
                if (fx.transition > 0) {
                    // Fall back to aligned dry while new lookahead history fills;
                    // fade in wet without asking the host to restart its PDC.
                    mix *= std::max(0, fadeSamples + 1 - fx.transition) / double(fadeSamples);
                    --fx.transition;
                }
                l[i] = mix == 0. ? dry[0] : mix == 1. ? wet[0] : float(dry[0] * (1. - mix) + wet[0] * mix);
                r[i] = mix == 0. ? dry[1] : mix == 1. ? wet[1] : float(dry[1] * (1. - mix) + wet[1] * mix);
            }
        }
        if (bypassed) for (int i = 0; i < n; ++i) {
            l[i] = bypassBlock[i][0]; r[i] = bypassBlock[i][1];
        }
    }
    void reorder() {
        if (!orderDirty) return;
        orderDirty = false;
        // Insertion sort is bounded and allocation-free. The type breaks rank ties.
        const auto order = [&](const bk_slot& s) { return ranks[s.type] * BK_FX_COUNT + s.type; };
        for (int i = 1; i < chain.n_slots; ++i) {
            const auto slot = chain.slots[i];
            int j = i;
            while (j > 0 && order(slot) < order(chain.slots[j - 1])) {
                chain.slots[j] = chain.slots[j - 1];
                --j;
            }
            chain.slots[j] = slot;
        }
    }
    struct EffectMemory {
        std::unique_ptr<void, decltype(&std::free)> instance{nullptr, &std::free};
        std::vector<float> storage;
        Delay dry, wet;
        int budget{}, transition{};
    };
    bk_chain chain{};
    std::array<EffectMemory, BK_FX_COUNT> effects;
    std::array<int, BK_FX_COUNT> ranks{};
    bool orderDirty{};
    uint32 latency{};
    Delay masterDry;
    std::vector<Frame> bypassBlock;
    std::vector<float> wetL, wetR;
    std::array<std::atomic<double>, count> values{};
    Values applied = defaults();
};
} // namespace BroKodr

using namespace Steinberg;
using namespace Steinberg::Vst;
BEGIN_FACTORY_DEF("Bro.Kodr", "https://github.com/chewwwy/brokodr", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(BroKodr::processorId), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "Bro.Kodr", Vst::kDistributable, "Fx", BROKODR_VERSION, kVstVersionString, BroKodr::Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(BroKodr::controllerId), PClassInfo::kManyInstances,
           kVstComponentControllerClass, "Bro.Kodr Controller", 0, "", BROKODR_VERSION, kVstVersionString, BroKodr::Controller::create)
END_FACTORY
