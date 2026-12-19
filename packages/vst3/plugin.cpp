#include "brokodr/dsp/eq.h"
#include "brokodr/dsp/param-keys.h"
#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstaudioeffect.h"
#include "public.sdk/source/vst/vsteditcontroller.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string_view>
#include <vector>

namespace BroKodr {
using namespace Steinberg;
using namespace Steinberg::Vst;

const FUID processorId(0x8331A388, 0x3CE845F1, 0xA5F55FC2, 0x35C02F85);
const FUID controllerId(0xEF69A956, 0x62E84C7B, 0x9960435F, 0xFCCC2355);
constexpr ParamID bypassId = 0;
constexpr ParamID eqBase = 256;
constexpr int eqSlot = 1;
constexpr int count = 1 + BK_P_EQ_COUNT;
constexpr uint32 stateTag = 0x31564B42; // little-endian "BKV1", preview state format

struct Param {
    const char16_t* name;
    const char16_t* unit;
    double min, max, def;
    int decimals, steps;
    bool log;
    double plain(double v) const {
        return steps ? min + std::round(v * steps) : log ? min * std::pow(max / min, v) : min + (max - min) * v;
    }
    double normalized(double v) const {
        v = std::clamp(v, min, max);
        return log ? std::log(v / min) / std::log(max / min) : (v - min) / (max - min);
    }
};
constexpr Param eq[] = {
#include "eq-params.inc"
};
static_assert(std::size(eq) == BK_P_EQ_COUNT);
static_assert(std::atomic<double>::is_always_lock_free);
using Values = std::array<double, count>;

int indexFor(ParamID id) {
    return id == bypassId ? 0 : id >= eqBase && id < eqBase + BK_P_EQ_COUNT ? int(id - eqBase) + 1 : -1;
}
ParamID idFor(int index) { return index == 0 ? bypassId : eqBase + index - 1; }

Values defaults() {
    Values values{};
    for (int i = 1; i < count; ++i) values[i] = eq[i - 1].normalized(eq[i - 1].def);
    return values;
}

bool readState(IBStream* state, Values& values) {
    if (!state) return false;
    IBStreamer reader(state, kLittleEndian);
    uint32 tag, size;
    if (!reader.readInt32u(tag) || tag != stateTag || !reader.readInt32u(size) || size == 0 || size > 256) return false;
    values = defaults();
    for (uint32 i = 0; i < size; ++i) {
        double v;
        if (!reader.readDouble(v) || !std::isfinite(v) || v < 0. || v > 1.) return false;
        if (i < values.size()) values[i] = v;
    }
    return true;
}

class EqParameter final : public RangeParameter {
public:
    EqParameter(const Param& p, ParamID id)
        : RangeParameter(p.name, id, p.unit, p.min, p.max, p.def, p.steps), param(p) {
        info.defaultNormalizedValue = p.normalized(p.def);
        setNormalized(info.defaultNormalizedValue);
        setPrecision(p.decimals);
    }
    ParamValue toPlain(ParamValue v) const override { return param.plain(v); }
    ParamValue toNormalized(ParamValue v) const override { return param.normalized(v); }
    void toString(ParamValue v, String128 s) const override {
        if (!param.steps) { RangeParameter::toString(v, s); return; }
        const char16_t* const slopes[] = {u"12 dB", u"24 dB", u"36 dB", u"48 dB"};
        UString(s, 128).assign(slopes[std::clamp(int(param.plain(v)), 0, 3)]);
    }
    bool fromString(const TChar* s, ParamValue& v) const override {
        if (!s || !*s) return false;
        if (!param.steps) return RangeParameter::fromString(s, v);
        for (int i = 0; i <= param.steps; ++i) {
            String128 label{};
            toString(double(i) / param.steps, label);
            if (std::basic_string_view<TChar>(s) == label) {
                v = double(i) / param.steps;
                return true;
            }
        }
        return false;
    }
private:
    const Param& param;
};

class Controller final : public EditController {
public:
    static FUnknown* create(void*) { return static_cast<IEditController*>(new Controller); }
    tresult PLUGIN_API initialize(FUnknown* context) override {
        auto result = EditController::initialize(context);
        if (result != kResultOk) return result;
        parameters.addParameter(u"Bypass", nullptr, 1, 0., ParameterInfo::kCanAutomate | ParameterInfo::kIsBypass, bypassId);
        for (int i = 1; i < count; ++i) parameters.addParameter(new EqParameter(eq[i - 1], idFor(i)));
        return kResultOk;
    }
    tresult PLUGIN_API setComponentState(IBStream* state) override {
        Values values;
        if (!readState(state, values)) return kResultFalse;
        for (int i = 0; i < count; ++i) setParamNormalized(idFor(i), values[i]);
        return kResultOk;
    }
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
            wetL.resize(setup.maxSamplesPerBlock);
            wetR.resize(setup.maxSamplesPerBlock);
        } catch (...) { return kOutOfMemory; }
        if (bk_chain_init(&chain, setup.sampleRate, setup.maxSamplesPerBlock, 1, wetL.data(), wetR.data()) != 0)
            return kResultFalse;
        bk_eq_init(&filter, setup.sampleRate, setup.maxSamplesPerBlock);
        const bk_slot_spec spec{eqSlot, 0, BK_CHAIN_APPEND, 1., 0, &filter, &bk_eq_vt};
        if (!bk_chain_add(&chain, &spec)) return kResultFalse;
        applied.fill(-1.);
        return AudioEffect::setupProcessing(setup);
    }
    tresult PLUGIN_API setProcessing(TBool running) override {
        if (running) bk_eq_reset(&filter);
        return kResultOk;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }
    uint32 PLUGIN_API getLatencySamples() override { return 0; }
    uint32 PLUGIN_API getTailSamples() override { return kInfiniteTail; } // IIR response decays, not a finite FIR

    tresult PLUGIN_API getState(IBStream* state) override {
        if (!state) return kResultFalse;
        IBStreamer stream(state, kLittleEndian);
        if (!stream.writeInt32u(stateTag) || !stream.writeInt32u(count)) return kResultFalse;
        for (auto& v : values) if (!stream.writeDouble(v.load(std::memory_order_relaxed))) return kResultFalse;
        return kResultOk;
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
        struct Cursor { IParamValueQueue* queue{}; int32 next{}, offset{}; double value{}; };
        std::array<Cursor, count> cursors{};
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
                if (index < 0) continue;
                cursors[index] = {queue};
                advance(cursors[index]);
            }
        }
        for (int i = 0; i < count; ++i) apply(i, values[i].load(std::memory_order_relaxed));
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
            for (int i = 0; i < count; ++i) {
                auto& c = cursors[i];
                while (c.queue && c.offset <= pos) {
                    values[i].store(c.value, std::memory_order_relaxed);
                    apply(i, c.value);
                    advance(c);
                }
                if (c.queue) next = std::min(next, c.offset);
            }
            if (pos == data.numSamples) break;
            if (hasAudio && applied[0] < .5) {
                auto** out = data.outputs[0].channelBuffers32;
                bk_chain_process(&chain, out[0] + pos, out[1] + pos, next - pos);
            }
            pos = next;
        }
        // The EQ can ring on silent input. Flag only channels whose entire output is zero.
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
    void apply(int i, double v) {
        if (v == applied[i]) return;
        if (i == 0) {
            if (v >= .5 && applied[0] < .5 && chain.n_slots) bk_eq_reset(&filter);
        } else if (chain.n_slots) bk_chain_set_param(&chain, eqSlot, i - 1, eq[i - 1].plain(v));
        applied[i] = v;
    }
    bk_chain chain{};
    bk_eq filter{};
    std::vector<float> wetL, wetR;
    std::array<std::atomic<double>, count> values{};
    Values applied = defaults();
};
} // namespace BroKodr

using namespace Steinberg;
using namespace Steinberg::Vst;
BEGIN_FACTORY_DEF("Bro.Kodr", "https://github.com/chewwwy/brokodr", "")
DEF_CLASS2(INLINE_UID_FROM_FUID(BroKodr::processorId), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "Bro.Kodr", Vst::kDistributable, "Fx|EQ", "0.1.0", kVstVersionString, BroKodr::Processor::create)
DEF_CLASS2(INLINE_UID_FROM_FUID(BroKodr::controllerId), PClassInfo::kManyInstances,
           kVstComponentControllerClass, "Bro.Kodr Controller", 0, "", "0.1.0", kVstVersionString, BroKodr::Controller::create)
END_FACTORY
