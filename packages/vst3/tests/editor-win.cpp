#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>

#include "brokodr/dsp/effect-registry.h"
#include "brokodr/dsp/param-keys.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

class Handler final : public IComponentHandler {
public:
    Handler() { FUNKNOWN_CTOR }
    DECLARE_FUNKNOWN_METHODS
    enum Action { Begin, Change, End, Restart };
    struct Event { Action action; ParamID id; double value; };
    std::vector<Event> events;
    tresult PLUGIN_API beginEdit(ParamID id) override { events.push_back({Begin, id, 0.}); return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue v) override { events.push_back({Change, id, v}); return kResultOk; }
    tresult PLUGIN_API endEdit(ParamID id) override { events.push_back({End, id, 0.}); return kResultOk; }
    tresult PLUGIN_API restartComponent(int32) override { events.push_back({Restart, 0, 0.}); return kResultOk; }
    void check(ParamID id, double finalValue, size_t minChanges = 1) {
        require(events.size() >= minChanges + 2 && events.front().action == Begin && events.back().action == End,
                "editor sends a balanced VST3 host gesture");
        for (size_t i = 0; i < events.size(); ++i) {
            require(events[i].id == id, "editor notifies the original parameter ID");
            if (i > 0 && i + 1 < events.size()) require(events[i].action == Change, "host edits stay inside one gesture");
        }
        require(std::abs(events[events.size() - 2].value - finalValue) < 1e-9, "host receives the normalized control value");
        events.clear();
    }
};
IMPLEMENT_FUNKNOWN_METHODS(Handler, IComponentHandler, IComponentHandler::iid)

struct HostWindow {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"Bro.Kodr editor test host", WS_OVERLAPPEDWINDOW,
                               0, 0, 900, 650, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ~HostWindow() { if (hwnd) DestroyWindow(hwnd); }
};

void choose(HWND root, int id, int index) {
    const auto combo = GetDlgItem(root, id);
    require(combo && SendMessageW(combo, CB_SETCURSEL, index, 0) != CB_ERR, "choose a valid editor menu item");
    SendMessageW(root, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}
} // namespace

void editorSmoke(Steinberg::Vst::IEditController& ctl) {
    SetEnvironmentVariableW(L"BROKODR_NATIVE_EDITOR", L"1");
    constexpr auto pitch = (BK_FX_PITCH + 1) * 256 + BK_P_PITCH_PITCH;
    constexpr auto pitchOn = (BK_FX_PITCH + 1) * 256 + 255;
    constexpr auto quality = (BK_FX_PITCH + 1) * 256 + BK_P_PITCH_QUALITY;
    constexpr int moduleId = 10, nextId = 12, bypassButton = 13;
    HostWindow host;
    require(host.hwnd != nullptr, "create host window");
    ShowWindow(host.hwnd, SW_SHOWNOACTIVATE);
    auto handler = owned(new Handler);
    require(ctl.setComponentHandler(handler) == kResultOk, "set editor host handler");
    auto view = owned(ctl.createView(ViewType::kEditor));
    ViewRect size{};
    require(view && view->getSize(&size) == kResultTrue && size.getWidth() > 0 && size.getHeight() > 0 &&
            view->isPlatformTypeSupported(kPlatformTypeHWND) == kResultTrue &&
            view->isPlatformTypeSupported("unsupported") != kResultTrue &&
            view->attached(nullptr, kPlatformTypeHWND) != kResultTrue &&
            view->attached(host.hwnd, kPlatformTypeHWND) == kResultOk, "attach Windows VST3 rack editor");
    const auto root = GetWindow(host.hwnd, GW_CHILD);
    require(root && IsWindowVisible(root), "rack child is actually visible");
    require(SendDlgItemMessageW(root, moduleId, CB_GETCOUNT, 0, 0) == BK_FX_COUNT, "all modules are selectable");
    for (const int id : {14, 15}) {
        const auto button = GetDlgItem(root, id);
        require(button && IsWindowVisible(button) && IsWindowEnabled(button), "preset button is available");
    }

    std::unordered_set<int> remaining;
    for (int32 i = 0; i < ctl.getParameterCount(); ++i) {
        ParameterInfo p{};
        require(ctl.getParameterInfo(i, p) == kResultOk, "read host parameter info");
        if (p.id) remaining.insert(p.id);
    }
    for (int module = 0; module < BK_FX_COUNT; ++module) {
        choose(root, moduleId, module);
        for (int page = 0;; ++page) {
            for (auto hwnd = GetWindow(root, GW_CHILD); hwnd; hwnd = GetWindow(hwnd, GW_HWNDNEXT)) {
                const int id = GetDlgCtrlID(hwnd);
                if (id >= 256) require(remaining.erase(id) == 1, "every parameter appears just once in the UI");
            }
            const auto next = GetDlgItem(root, nextId);
            require(next && page < 20, "finite editor paging");
            if (!IsWindowEnabled(next)) break;
            SendMessageW(next, BM_CLICK, 0, 0);
        }
    }
    require(remaining.empty() && handler->events.empty(), "editor exposes every parameter; navigation doesn't write automation");
    choose(root, moduleId, BK_FX_PITCH);
    choose(root, pitchOn, 1);
    handler->check(pitchOn, 1.);
    choose(root, quality, 3);
    handler->check(quality, 1.);
    SendDlgItemMessageW(root, bypassButton, BM_CLICK, 0, 0);
    handler->check(0, 1.);
    const auto slider = GetDlgItem(root, pitch);
    require(slider && SendMessageW(slider, TBM_GETPOS, 0, 0) == 24, "pitch slider starts neutral");
    SendMessageW(slider, WM_KEYDOWN, VK_RIGHT, 0);
    SendMessageW(slider, WM_KEYUP, VK_RIGHT, 0);
    handler->check(pitch, 25. / 48);
    require(ctl.getParamNormalized(pitch) == 25. / 48, "editor update reaches controller");

    RECT thumb{}, channel{};
    SendMessageW(slider, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
    SendMessageW(slider, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
    const auto x = (thumb.left + thumb.right) / 2;
    const auto y = (thumb.top + thumb.bottom) / 2;
    SendMessageW(slider, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(slider, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((x + channel.right) / 2, y));
    SendMessageW(slider, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(channel.right - 2, y));
    SendMessageW(slider, WM_LBUTTONUP, 0, MAKELPARAM(channel.right - 2, y));
    const auto thumbPosition = SendMessageW(slider, TBM_GETPOS, 0, 0);
    require(thumbPosition > 25, "drag moves the pitch slider");
    handler->check(pitch, double(thumbPosition) / 48, 2);

    ctl.setParamNormalized(pitch, .25);
    ctl.setParamNormalized(pitchOn, 0.);
    SendMessageW(root, WM_TIMER, 1, 0);
    require(SendMessageW(slider, TBM_GETPOS, 0, 0) == 12 &&
            SendDlgItemMessageW(root, pitchOn, CB_GETCURSEL, 0, 0) == 0 && handler->events.empty(),
            "host automation/recall updates editor controls without an edit loop");
    for (const auto id : {ParamID(pitch), ParamID(pitchOn), ParamID(quality), ParamID(0)}) {
        for (int32 i = 0; i < ctl.getParameterCount(); ++i) {
            ParameterInfo p{};
            ctl.getParameterInfo(i, p);
            if (p.id == id) { ctl.setParamNormalized(id, p.defaultNormalizedValue); break; }
        }
    }
    require(view->removed() == kResultOk && !IsWindow(root) &&
            view->attached(host.hwnd, kPlatformTypeHWND) == kResultOk && view->removed() == kResultOk &&
            !GetWindow(host.hwnd, GW_CHILD), "editor detaches and can reopen cleanly");
    ctl.setComponentHandler(nullptr);
    std::cout << "Windows rack editor: all parameter pages, host gestures, automation refresh and reopen passed\n";
}


void webViewSmoke(Steinberg::Vst::IEditController& ctl) {
    HostWindow host;
    require(host.hwnd != nullptr, "create WebView2 test host window");
    ShowWindow(host.hwnd, SW_SHOWNOACTIVATE);
    auto view = owned(ctl.createView(ViewType::kEditor));
    require(bool(view), "create WebView2 test view");
    const auto attach = [&] {
        require(view->attached(host.hwnd, kPlatformTypeHWND) == kResultOk, "attach WebView2 rack");
        const auto child = GetWindow(host.hwnd, GW_CHILD);
        require(child && IsWindowVisible(child), "WebView2 rack child exists");
        return child;
    };
    const auto detach = [&](HWND child) {
        require(view->removed() == kResultOk && !IsWindow(child), "detach WebView2 rack");
    };
    const auto waitForRack = [&](HWND child) {
        const auto deadline = GetTickCount64() + 20000;
        bool ready = false;
        do {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            ready = GetPropW(child, L"BroKodrWebViewReady") != nullptr;
            if (!ready) MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
        } while (!ready && GetTickCount64() < deadline);
        require(ready, "WebView2 didn't display the bundled React rack (check Evergreen Runtime)");
        require(!IsWindowVisible(GetDlgItem(child, 10)), "WebView2 takes over from the fallback controls");
    };
    detach(attach()); // close while browser initialization is still pending
    for (int i = 0; i < 2; ++i) {
        const auto child = attach();
        waitForRack(child);
        detach(child);
    }
    std::cout << "WebView2 rack loaded bundled React assets, closed early, and reopened twice\n";
}
