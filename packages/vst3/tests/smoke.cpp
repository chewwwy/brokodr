#include "brokodr/dsp/eq.h"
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
    require(controller->getParameterCount() == BK_P_EQ_COUNT + 1, "parameter count");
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
            return 0;
        }
        throw std::runtime_error("no audio effect class");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
