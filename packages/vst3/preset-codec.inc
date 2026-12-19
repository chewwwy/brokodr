// Inside the BroKodr namespace, after the shared parameter table and defaults.
using Json = nlohmann::json;
static_assert(std::size(moduleTypes) == BK_FX_COUNT);

static const Json& member(const Json& object, const char* key) {
    static const Json absent;
    const auto it = object.find(key);
    return it == object.end() ? absent : *it;
}

static std::string decodePreset(std::string_view text, Values& values, bool dawState = false) {
    if (text.empty() || text.size() > maxPresetBytes) return "Preset file must be between 1 byte and 1 MB.";
    try {
        const auto depthLimit = [](int depth, Json::parse_event_t, Json&) {
            if (depth > 32) throw std::runtime_error("Preset structure is too deeply nested.");
            return true;
        };
        const auto data = Json::parse(text.begin(), text.end(), depthLimit);
        if (!data.is_object()) return "The preset must be a JSON object.";
        if (data.contains("format") && data["format"] != 1) return "This build reads Bro.Kodr preset format 1.";
        if (data.contains("app") && data["app"] != "Bro.Kodr") return "This isn't a Bro.Kodr preset.";
        const Json* chain = &data;
        if (data.contains("presets")) {
            const auto& bank = data["presets"];
            if (!bank.is_array() || bank.empty()) return "No presets found in the file.";
            if (bank.size() != 1) return "Export one preset from the app, rather than a preset bank.";
            chain = &member(bank[0], "chain");
        } else if (data.contains("preset")) {
            chain = &member(data["preset"], "chain");
        }
        const auto& slots = member(*chain, "slots");
        const auto& io = member(*chain, "io");
        if (!slots.is_array()) return "The preset has no rack slots array.";
        if (!io.is_null() && !io.is_object()) return "Invalid preset I/O settings.";
        for (const auto& entry : {std::pair<const char*, Json>{"inGain", 0}, {"outGain", 0},
                                  {"masterMix", 1}, {"mono", false}, {"swap", false}, {"mute", false}})
            if (io.contains(entry.first) && io[entry.first] != entry.second)
                return std::string("The VST3 doesn't support the preset's app-only I/O setting: ") + entry.first + ".";
        if (io.contains("bypass") && !io["bypass"].is_boolean()) return "Invalid rack bypass setting.";

        auto next = defaults();
        next[0] = io.contains("bypass") && io["bypass"].get<bool>() ? 1. : 0.;
        for (int i = 1; i < count; ++i) if (rack[i - 1].key == enableKey) next[i] = 0.;
        std::array<bool, BK_FX_COUNT> seen{};
        int order = 0;
        for (const auto& slot : slots) {
            const auto& type = member(slot, "type");
            if (!type.is_string()) return "A rack slot has no effect type.";
            const auto key = type.get<std::string>();
            const auto found = std::find(std::begin(moduleTypes), std::end(moduleTypes), key);
            if (found == std::end(moduleTypes)) return "Unsupported rack effect: " + key.substr(0, 64) + ".";
            const auto index = static_cast<int>(found - std::begin(moduleTypes));
            if (seen[index]) return "The VST3 supports one slot per effect. Duplicate: " + key + ".";
            seen[index] = true;
            const auto& params = member(slot, "params");
            const auto& mix = member(slot, "mix");
            const auto& bypassed = member(slot, "bypassed");
            if ((!params.is_null() && !params.is_object()) || (!mix.is_null() && !mix.is_number()) ||
                (!bypassed.is_null() && !bypassed.is_boolean())) return "Invalid settings in the " + key + " slot.";
            if ((key == "talkbox" || key == "vocoder") && params.contains("source") && params["source"] != 0)
                return "The VST3 doesn't support external audio carriers in " + key + ".";
            ++order;
            for (int i = 1; i < count; ++i) {
                const auto& p = rack[i - 1];
                if (p.type != index) continue;
                if (p.key == enableKey) next[i] = bypassed == true ? 0. : 1.;
                else if (p.key == rankKey) next[i] = p.normalized(order);
                else if (p.key == mixKey) next[i] = mix.is_number() ? std::clamp(mix.get<double>(), 0., 1.) : 1.;
                else if (p.presetKey && params.contains(p.presetKey)) {
                    const auto& v = params[p.presetKey];
                    if (!v.is_number()) return "Invalid value for " + key + "." + p.presetKey + ".";
                    next[i] = p.normalized(v.get<double>());
                }
            }
        }
        // Plugin-only extension keeps exact host ranks and normalized doubles.
        // The standalone app ignores it; portable file import uses rack slots.
        if (dawState && data.contains("brokodrVst3")) {
            const auto& ext = data["brokodrVst3"];
            const auto& entries = member(ext, "values");
            if (member(ext, "version") != 1 || !entries.is_array() || entries.size() > 8192) return "Invalid VST3 project state.";
            std::array<bool, count> visited{};
            for (const auto& pair : entries) {
                if (!pair.is_array() || pair.size() != 2 || !pair[0].is_number_integer() || !pair[1].is_number())
                    return "Invalid VST3 parameter entry.";
                const auto id = pair[0].get<int64>();
                const auto value = pair[1].get<double>();
                if (id < 0 || id > UINT32_MAX || value < 0. || value > 1.) return "Invalid VST3 parameter entry.";
                const auto index = indexFor(static_cast<ParamID>(id));
                if (index < 0) continue;
                if (visited[index]) return "Duplicate VST3 parameter entry.";
                visited[index] = true;
                next[index] = value;
            }
        }
        values = next;
        return {};
    } catch (const Json::exception&) { return "That file is not valid Bro.Kodr preset JSON."; }
    catch (const std::exception& error) { return error.what(); }
}

std::string importPreset(EditController& ctl, std::string_view text) {
    Values values;
    auto error = decodePreset(text, values);
    if (!error.empty()) return error;
    // Validate completely before touching controller state. Host performs all
    // processor edits via the same standard VST3 callbacks as the rack controls.
    for (int i = 0; i < count; ++i) {
        const auto id = idFor(i);
        const auto value = values[i];
        if (std::abs(value - ctl.getParamNormalized(id)) < 1e-14) continue;
        ctl.beginEdit(id);
        ctl.setParamNormalized(id, value);
        ctl.performEdit(id, value);
        ctl.endEdit(id);
    }
    return {};
}

static std::string encodePreset(const Values& values, std::string_view name, bool dawState = false) {
    const auto get = [&](ParamID id) { return values[indexFor(id)]; };
    std::array<int, BK_FX_COUNT> types{};
    for (int i = 0; i < BK_FX_COUNT; ++i) types[i] = i;
    const auto rank = [&](int type) {
        const auto i = indexFor(slotFor(type) * 256 + rankKey);
        return rack[i - 1].plain(values[i]);
    };
    std::stable_sort(types.begin(), types.end(), [&](auto a, auto b) {
        return rank(a) < rank(b);
    });
    auto slots = Json::array();
    for (const auto type : types) {
        auto params = Json::object();
        const auto base = slotFor(type) * 256;
        for (const auto& p : rack) if (p.type == type && p.presetKey)
            params[p.presetKey] = p.plain(get(p.id));
        slots.push_back({{"id", slots.size() + 1}, {"type", moduleTypes[type]}, {"params", std::move(params)},
                         {"mix", get(base + mixKey)}, {"bypassed", get(base + enableKey) < .5},
                         {"collapsed", false}});
    }
    Json io = {{"inGain", 0}, {"outGain", 0}, {"mute", false}, {"bypass", get(bypassId) >= .5},
               {"mono", false}, {"swap", false}, {"masterMix", 1}};
    Json preset = {{"name", name.empty() ? "Bro.Kodr Rack" : name}, {"category", "User"}, {"description", ""},
                   {"chain", {{"slots", std::move(slots)}, {"io", std::move(io)}}}};
    Json document = {{"format", 1}, {"app", "Bro.Kodr"}, {"presets", Json::array({std::move(preset)})}};
    if (dawState) {
        auto entries = Json::array();
        for (int i = 0; i < count; ++i) entries.push_back(Json::array({idFor(i), values[i]}));
        document["brokodrVst3"] = {{"version", 1}, {"values", std::move(entries)}};
    }
    return document.dump(dawState ? -1 : 2);
}

std::string exportPreset(EditController& ctl, std::string_view name) {
    Values values;
    for (int i = 0; i < count; ++i) values[i] = ctl.getParamNormalized(idFor(i));
    return encodePreset(values, name);
}

bool readState(IBStream* state, Values& values) {
    if (!state) return false;
    IBStreamer reader(state, kLittleEndian);
    uint32 tag;
    if (!reader.readInt32u(tag)) return false;
    if (tag == stateTag || tag == legacyStateTag) return readLegacyState(reader, tag, values);
    try {
        std::string text;
        for (int i = 0; i < 4; ++i) text.push_back(static_cast<char>(tag >> (i * 8)));
        char chunk[4096];
        while (text.size() <= maxPresetBytes) {
            int32 read{};
            const auto result = state->read(chunk, sizeof(chunk), &read);
            if (result != kResultOk && result != kResultFalse) return false;
            if (read < 0 || read > static_cast<int32>(sizeof(chunk))) return false;
            if (read == 0) return decodePreset(text, values, true).empty();
            text.append(chunk, read);
        }
    } catch (...) {}
    return false;
}
