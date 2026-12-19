#include "brokodr/dsp/eq.h"
#include "brokodr/dsp/effect-registry.h"
#include "base/source/fstreamer.h"
#include "brokodr/dsp/param-keys.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <unordered_set>
#include <vector>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {
constexpr int blockMax = 256;
constexpr int frames = 3072;
constexpr double rate = 44100.;
constexpr ParamID gain = 256 + BK_P_EQ_B1_GAIN;
constexpr ParamID frequency = 256 + BK_P_EQ_B1_FREQ;
constexpr ParamID bypass = 0;
using Stereo = std::array<std::array<float, frames>, 2>;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void point(ParameterChanges& changes, ParamID id, int offset, double value) {
    int32 index{};
    auto* queue = changes.addParameterData(id, index);
    require(queue && queue->addPoint(offset, value, index) == kResultOk, "add automation point");
}

void run(PlugProvider& plug) {
    require(plug.initialize(), "initialize plugin");
    auto component = plug.getComponentPtr();
    auto controller = plug.getControllerPtr();
    auto processor = FUnknownPtr<IAudioProcessor>(component);
    require(component && controller && processor, "processor and generic controller exist");
    require(!controller->createView(ViewType::kEditor), "preview has no custom editor");
    require(std::abs(controller->normalizedParamToPlain(frequency, .5) - std::sqrt(40. * 2000.)) < 1e-9,
            "frequency uses log scale");
    ParamValue parsed{};
    String128 label{};
    require(controller->getParamStringByValue(frequency, .5, label) == kResultOk &&
            controller->getParamValueByString(frequency, label, parsed) == kResultOk &&
            std::abs(parsed - .5) < .001, "generic control shows and parses plain frequency");
    auto stereo = SpeakerArr::kStereo;
    require(processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk, "stereo arrangement");
    require(component->activateBus(kAudio, kInput, 0, true) == kResultOk &&
            component->activateBus(kAudio, kOutput, 0, true) == kResultOk, "activate stereo buses");
    ProcessSetup setup{kOffline, kSample32, blockMax, rate};
    require(processor->setupProcessing(setup) == kResultOk && processor->getLatencySamples() == 0,
            "float32 setup, zero latency");
    require(component->setActive(true) == kResultOk && processor->setProcessing(true) == kResultOk, "start");

    Stereo input{}, output{};
    for (int i = 0; i < frames; ++i) {
        input[0][i] = .2f * std::sin(.047 * i);
        input[1][i] = .3f * std::cos(.089 * i);
    }
    auto baseline = input;
    std::array<float, blockMax> wetL{}, wetR{};
    bk_eq filter{};
    bk_chain chain{};
    require(bk_chain_init(&chain, rate, blockMax, 1, wetL.data(), wetR.data()) == 0, "init bare C chain");
    bk_eq_init(&filter, rate, blockMax);
    const bk_slot_spec spec{1, 0, BK_CHAIN_APPEND, 1., 0, &filter, &bk_eq_vt};
    require(bk_chain_add(&chain, &spec) != 0, "add bare C EQ");

    constexpr int blocks[] = {128, 239, 1, 63, 256};
    constexpr int gainOffset = 23;
    constexpr int bypassOffset = 187;
    for (int pos = 0, index = 0; pos < frames; ++index) {
        const auto n = std::min(blocks[index % 5], frames - pos);
        auto* l = baseline[0].data() + pos;
        auto* r = baseline[1].data() + pos;
        float* src[] = {input[0].data() + pos, input[1].data() + pos};
        float* dst[] = {output[0].data() + pos, output[1].data() + pos};
        AudioBusBuffers in, out;
        in.numChannels = out.numChannels = 2;
        in.channelBuffers32 = src;
        out.channelBuffers32 = dst;
        ParameterChanges changes;
        if (index == 0) {
            point(changes, gain, gainOffset, 1.);
            bk_chain_process(&chain, l, r, gainOffset);
            bk_chain_set_param(&chain, 1, BK_P_EQ_B1_GAIN, 18.);
            bk_chain_process(&chain, l + gainOffset, r + gainOffset, n - gainOffset);
        } else if (index == 1) {
            point(changes, bypass, bypassOffset, 1.);
            bk_chain_process(&chain, l, r, bypassOffset);
        }
        ProcessData data;
        data.processMode = kOffline;
        data.numSamples = n;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &out;
        data.inputParameterChanges = &changes;
        require(processor->process(data) == kResultOk, "process variable stereo block");
        pos += n;
    }
    double peakError{}, peakChange{};
    for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < frames; ++i) {
        require(std::isfinite(output[ch][i]), "finite output");
        peakError = std::max(peakError, std::abs(double(output[ch][i]) - baseline[ch][i]));
        peakChange = std::max(peakChange, std::abs(double(output[ch][i]) - input[ch][i]));
        if (i >= blocks[0] + bypassOffset) require(output[ch][i] == input[ch][i], "exact dry bypass");
    }
    require(peakChange > .01 && peakError < 2e-6, "nontrivial EQ output matches the bare C chain");
    require(processor->setProcessing(false) == kResultOk && component->setActive(false) == kResultOk, "stop");
    MemoryStream saved, restored;
    require(component->getState(&saved) == kResultOk && saved.seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk &&
            controller->setComponentState(&saved) == kResultOk && controller->getParamNormalized(gain) == 1. &&
            controller->getParamNormalized(bypass) == 1., "generic controls restore from processor state");
    require(saved.seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk && component->setState(&saved) == kResultOk &&
            component->getState(&restored) == kResultOk && saved.getSize() == restored.getSize() &&
            std::equal(saved.getData(), saved.getData() + saved.getSize(), restored.getData()), "processor state round trip");
    std::cout << "Stereo C-chain parity (max error " << peakError << "), offset automation, bypass and state passed\n";
}
constexpr ParamID fxId(int type, int key) { return 256 * (type + 1) + key; }
constexpr int mixKey = 253, rankKey = 254, enableKey = 255;

void seekStart(MemoryStream& state) {
    require(state.seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk, "rewind state");
}

struct HostRack {
    PlugProvider plug;
    IPtr<IComponent> component;
    IPtr<IEditController> controller;
    FUnknownPtr<IAudioProcessor> processor;
    HostRack(const PlugProvider::PluginFactory& factory, const PlugProvider::ClassInfo& info)
        : plug(factory, info) {
        require(plug.initialize(), "initialize rack");
        component = plug.getComponentPtr();
        controller = plug.getControllerPtr();
        processor = FUnknownPtr<IAudioProcessor>(component);
        require(component && controller && processor, "rack interfaces available");
        auto stereo = SpeakerArr::kStereo;
        ProcessSetup setup{kOffline, kSample32, blockMax, rate};
        require(processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk &&
                component->activateBus(kAudio, kInput, 0, true) == kResultOk &&
                component->activateBus(kAudio, kOutput, 0, true) == kResultOk &&
                processor->setupProcessing(setup) == kResultOk && processor->getLatencySamples() == 0,
                "prepare stereo rack");
    }
    void state(MemoryStream& stream) {
        seekStart(stream);
        require(component->setState(&stream) == kResultOk, "load processor state");
        seekStart(stream);
        require(controller->setComponentState(&stream) == kResultOk, "load generic controls");
    }
    Stereo render(Stereo& input, ParameterChanges* changes = nullptr) {
        Stereo output{};
        require(component->setActive(true) == kResultOk && processor->setProcessing(true) == kResultOk, "start rack");
        for (int pos = 0; pos < frames; pos += blockMax) {
            float* src[] = {input[0].data() + pos, input[1].data() + pos};
            float* dst[] = {output[0].data() + pos, output[1].data() + pos};
            AudioBusBuffers in, out;
            in.numChannels = out.numChannels = 2;
            in.channelBuffers32 = src;
            out.channelBuffers32 = dst;
            ProcessData data;
            data.processMode = kOffline;
            data.numSamples = std::min(blockMax, frames - pos);
            data.numInputs = data.numOutputs = 1;
            data.inputs = &in;
            data.outputs = &out;
            data.inputParameterChanges = pos == 0 ? changes : nullptr;
            require(processor->process(data) == kResultOk, "render rack block");
        }
        require(processor->setProcessing(false) == kResultOk && component->setActive(false) == kResultOk, "stop rack");
        return output;
    }
};

using Entry = std::pair<ParamID, double>;
void writeState(MemoryStream& stream, std::initializer_list<Entry> entries) {
    IBStreamer writer(&stream, kLittleEndian);
    require(writer.writeInt32u(0x32564B42) && writer.writeInt32u(static_cast<uint32>(entries.size())), "BKV2 header");
    for (auto [id, value] : entries)
        require(writer.writeInt32u(id) && writer.writeDouble(value), "BKV2 entry");
}

double difference(const Stereo& a, const Stereo& b) {
    double peak = 0.;
    for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < frames; ++i) {
        require(std::isfinite(a[ch][i]) && std::isfinite(b[ch][i]), "finite rack sample");
        peak = std::max(peak, std::abs(double(a[ch][i]) - b[ch][i]));
    }
    return peak;
}

void rackSmoke(const PlugProvider::PluginFactory& factory, const PlugProvider::ClassInfo& info) {
    HostRack rack(factory, info);
    auto& ctl = rack.controller;
    std::unordered_set<ParamID> ids;
    for (int32 i = 0; i < ctl->getParameterCount(); ++i) {
        ParameterInfo p{};
        require(ctl->getParameterInfo(i, p) == kResultOk && ids.insert(p.id).second, "unique host parameter IDs");
    }
    require(ids.count(bypass) == 1, "host bypass ID unchanged");
    MemoryStream legacy;
    IBStreamer writer(&legacy, kLittleEndian);
    require(writer.writeInt32u(0x31564B42) && writer.writeInt32u(BK_P_EQ_COUNT + 1) && writer.writeDouble(0.),
            "legacy EQ header and bypass");
    for (int k = 0; k < BK_P_EQ_COUNT; ++k)
        require(writer.writeDouble(k == BK_P_EQ_B1_GAIN ? 1. : ctl->getParamNormalized(fxId(BK_FX_EQ, k))), "legacy EQ data");
    rack.state(legacy);
    Stereo input{};
    for (int i = 0; i < frames; ++i) {
        input[0][i] = .31f * std::sin(.047 * i);
        input[1][i] = .28f * std::cos(.089 * i) + .23f * std::sin(.026 * i);
    }
    require(ctl->getParamNormalized(gain) == 1. && difference(rack.render(input), input) > .01, "legacy gain recalled and processed");
    int admitted = 0;
    for (int type = 0; type < BK_FX_COUNT; ++type) {
        const bool supported = type != BK_FX_LIMITER && type != BK_FX_PITCH;
        for (int key : {mixKey, rankKey, enableKey})
            require(bool(ids.erase(fxId(type, key))) == supported, "rack slot control exposure");
        for (int key = 0; key < bk_effect_param_count(type); ++key) {
            const bool deferred = (type == BK_FX_COMP && key == BK_P_COMP_LOOKAHEAD) ||
                (type == BK_FX_VOCODER && key == BK_P_VOCODER_SOURCE) ||
                (type == BK_FX_TALKBOX && key == BK_P_TALKBOX_SOURCE);
            require(bool(ids.erase(fxId(type, key))) == (supported && !deferred), "effect parameter exposure");
        }
        if (!supported) continue;
        ++admitted;
        // Each trial replaces the whole state; test legacy defaults separately below.
        if (type != BK_FX_EQ) {
            MemoryStream state;
            writeState(state, {{fxId(BK_FX_EQ, enableKey), 0.}, {fxId(type, enableKey), 1.}});
            rack.state(state);
            difference(rack.render(input), input);
        }
    }
    ids.erase(bypass);
    require(admitted == 20 && ids.empty(), "exactly the supported 20-module schema");
    rack.state(legacy);
    for (int type = 0; type < BK_FX_COUNT; ++type)
        if (type != BK_FX_LIMITER && type != BK_FX_PITCH)
            require(ctl->getParamNormalized(fxId(type, enableKey)) == (type == BK_FX_EQ ? 1. : 0.), "legacy rack enable defaults");

    constexpr auto distEnabled = fxId(BK_FX_DIST, enableKey);
    constexpr auto distRank = fxId(BK_FX_DIST, rankKey);
    constexpr auto distMix = fxId(BK_FX_DIST, mixKey);
    constexpr auto eqRank = fxId(BK_FX_EQ, rankKey);
    MemoryStream seed, saved;
    writeState(seed, {{gain, 1.}, {distEnabled, 1.}, {distRank, 2. / 255}, {eqRank, 5. / 255}, {distMix, .39}});
    HostRack original(factory, info);
    original.state(seed);
    const auto wet = original.render(input);
    require(original.component->getState(&saved) == kResultOk, "save populated rack");
    HostRack recalled(factory, info);
    recalled.state(saved);
    require(recalled.controller->getParamNormalized(distEnabled) == 1. &&
            recalled.controller->getParamNormalized(distRank) == 2. / 255 &&
            recalled.controller->getParamNormalized(distMix) == .39 &&
            difference(wet, recalled.render(input)) == 0., "fresh instance recalls rack controls and audio exactly");

    // Independent C-chain reference: build the slots in the expected order and
    // transfer only their effect parameters, not host order/mix/enable state.
    bk_chain chain{};
    std::array<float, blockMax> tmpL{}, tmpR{};
    require(bk_chain_init(&chain, rate, blockMax, 2, tmpL.data(), tmpR.data()) == 0, "init parity rack");
    using Effect = std::unique_ptr<void, decltype(&std::free)>;
    Effect dist(std::calloc(1, bk_effect_size(BK_FX_DIST)), &std::free);
    Effect eq(std::calloc(1, bk_effect_size(BK_FX_EQ)), &std::free);
    require(dist && eq, "allocate parity effects");
    std::vector<float> distStorage(bk_effect_storage_floats(BK_FX_DIST, rate, blockMax));
    std::vector<float> eqStorage(bk_effect_storage_floats(BK_FX_EQ, rate, blockMax));
    const bk_slot_spec specs[]{
        {1, BK_FX_DIST, BK_CHAIN_APPEND, .39, 0, dist.get(), bk_effect_create(BK_FX_DIST, dist.get(), distStorage.data(), rate, blockMax)},
        {2, BK_FX_EQ, BK_CHAIN_APPEND, 1., 0, eq.get(), bk_effect_create(BK_FX_EQ, eq.get(), eqStorage.data(), rate, blockMax)}};
    for (const auto& spec : specs) {
        require(bk_chain_add(&chain, &spec) != nullptr, "add parity slot");
        for (int key = 0; key < bk_effect_param_count(spec.type); ++key) {
            const auto id = fxId(spec.type, key);
            const auto& controls = original.controller;
            bk_chain_set_param(&chain, spec.id, key, controls->normalizedParamToPlain(id, controls->getParamNormalized(id)));
        }
    }
    bk_chain_panic(&chain);
    auto native = input;
    for (int pos = 0; pos < frames; pos += blockMax)
        bk_chain_process(&chain, native[0].data() + pos, native[1].data() + pos, std::min(blockMax, frames - pos));
    const auto error = difference(wet, native);
    require(error < 2e-6, "reordered partial-wet rack matches C chain, including first block");
    HostRack swapped(factory, info);
    swapped.state(seed);
    ParameterChanges reverse;
    point(reverse, eqRank, 0, 0.);
    require(difference(wet, swapped.render(input, &reverse)) > .001, "order automation changes noncommuting effects");
    MemoryStream dry;
    writeState(dry, {{fxId(BK_FX_EQ, enableKey), 0.}});
    swapped.state(dry);
    require(difference(swapped.render(input), input) == 0., "disabling every slot returns exact dry audio");
    std::cout << admitted << " modules, legacy EQ, fresh rack recall and reordered C-chain parity (max error " << error << ") passed\n";
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "supply path to Bro.Kodr.vst3");
        HostApplication host;
        PluginContextFactory::instance().setPluginContext(&host);
        std::string error;
        auto module = VST3::Hosting::Module::create(argv[1], error);
        require(bool(module), "load VST3 module: " + error);
        module->getFactory().setHostContext(&host);
        for (const auto& info : module->getFactory().classInfos()) {
            if (info.category() != kVstAudioEffectClass) continue;
            PlugProvider plug(module->getFactory(), info);
            run(plug);
            rackSmoke(module->getFactory(), info);
            return 0;
        }
        throw std::runtime_error("no audio effect class");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
