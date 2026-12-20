// WebView2 callbacks only enqueue. DAW callbacks and modal dialogs run later
// on the editor thread, outside the browser's COM event dispatch.
using Json = nlohmann::json;
std::shared_ptr<RackWebView> webView;
std::deque<std::wstring> packets;
std::map<ParamID, double> sentValues;
std::optional<ParamID> webGesture;
std::vector<HWND> hiddenControls;
bool sentInitial{}, webShown{}, pollingWeb{};

void startWeb() {
    webView = startRackWebView(root, instance, [this](std::wstring_view payload) {
        if (packets.size() < 256) packets.emplace_back(payload);
    });
}
void finishWebGesture() {
    if (const auto id = std::exchange(webGesture, std::nullopt)) controller->endEdit(*id);
}
void stopWeb() {
    if (auto session = std::exchange(webView, {})) session->close();
    packets.clear();
    sentValues.clear();
    sentInitial = webShown = false;
    for (const auto hwnd : std::exchange(hiddenControls, {}))
        if (root && GetParent(hwnd) == root) ShowWindow(hwnd, SW_SHOWNA);
    finishWebGesture();
}
bool snapshot(bool force) {
    auto current = sentValues;
    if (current.empty()) {
        current.emplace(0, 0.);
        for (const auto& module : modules)
            for (const auto& p : module.params) current.emplace(p.id, 0.);
    }
    for (auto& [id, value] : current) value = controller->getParamNormalized(id);
    if (!force && current == sentValues) return true;
    auto values = Json::object();
    for (const auto& [id, value] : current) values[std::to_string(id)] = value;
    const auto text = Json{{"op", "state"}, {"version", BROKODR_VERSION}, {"values", std::move(values)}}.dump();
    if (!webView || !webView->send(std::wstring(text.begin(), text.end()))) return false;
    sentValues = std::move(current);
    return true;
}
std::optional<ParamID> knownId(const Json& field) const {
    if (!field.is_number_unsigned()) return {};
    const auto raw = field.get<uint64_t>();
    if (raw > UINT32_MAX || !sentValues.count(static_cast<ParamID>(raw))) return {};
    return static_cast<ParamID>(raw);
}
static std::optional<double> normalized(const Json& field) {
    if (!field.is_number()) return {};
    const auto n = field.get<double>();
    if (!std::isfinite(n) || n < 0. || n > 1.) return {};
    return n;
}
void webPacket(const std::wstring& raw) {
    const auto data = Json::parse(raw.begin(), raw.end(), [&](int depth, auto, auto&) {
        if (depth > 4) throw std::invalid_argument("Invalid rack packet depth");
        return true;
    }, false);
    if (!data.is_object() || !data.contains("op") || !data["op"].is_string()) return;
    const auto& op = data["op"].get_ref<const std::string&>();
    if (op == "ready" && !sentInitial) {
        if (!(sentInitial = snapshot(true))) stopWeb();
        return;
    }
    if (!sentInitial) return;
    if (op == "shown" && !webShown) {
        // Capture native siblings before the WebView panel is made visible.
        for (auto child = GetWindow(root, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
            if (GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) hiddenControls.push_back(child);
        if (!(webShown = webView->show())) { stopWeb(); return; }
        finishGesture();
        for (const auto hwnd : hiddenControls) ShowWindow(hwnd, SW_HIDE);
        return;
    }
    if (!webShown) return;
    if (op == "native") { stopWeb(); return; }
    if (op == "load" || op == "save") {
        finishWebGesture();
        if (root) presetDialog(op == "save");
        return;
    }
    if (op == "order") {
        if (!data.contains("values") || !data["values"].is_array() || data["values"].size() > modules.size()) return;
        std::map<ParamID, double> changes;
        for (const auto& pair : data["values"]) {
            if (!pair.is_array() || pair.size() != 2) return;
            const auto id = knownId(pair[0]);
            const auto value = normalized(pair[1]);
            if (!id || *id % 256 != orderKey || !value || !changes.emplace(*id, *value).second) return;
        }
        finishWebGesture();
        const auto source = webView;
        for (const auto& [id, value] : changes) {
            if (!source || source != webView) break;
            edit(id, value, false);
        }
        return;
    }
    if (!data.contains("id")) return;
    const auto id = knownId(data["id"]);
    if (!id) return;
    if (op == "begin" && webGesture != id) {
        const auto source = webView;
        finishWebGesture();
        if (webView != source) return;
        webGesture = id;
        controller->beginEdit(*id);
    } else if (op == "end" && webGesture == id) {
        finishWebGesture();
    } else if (op == "set" && data.contains("value")) {
        if (const auto value = normalized(data["value"])) {
            const auto source = webView;
            if (webGesture && webGesture != id) finishWebGesture();
            if (source == webView) edit(*id, *value, webGesture == id);
        }
    }
}
bool pollWeb() {
    if (pollingWeb || !webView) return webShown;
    pollingWeb = true;
    try {
        if (!webView->tick() || packets.size() >= 256) stopWeb();
        const auto source = webView;
        auto pending = std::exchange(packets, {});
        for (const auto& raw : pending) {
            if (!source || source != webView) break;
            try { webPacket(raw); } catch (const std::invalid_argument&) { /* Invalid inbound packet. */ }
        }
        if (webView && webShown && !snapshot(false)) stopWeb();
    } catch (...) { stopWeb(); }
    pollingWeb = false;
    return webShown;
}
