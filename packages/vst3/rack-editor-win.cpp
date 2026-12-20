// Win32 editor and fallback for the optional WebView2 rack.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>

#include "preset-codec.h"
#ifdef BROKODR_WEBVIEW2
#include "webview-win.h"
#include "vendor/json.hpp"
#include <deque>
#include <map>
#include <optional>
#endif

#include "public.sdk/source/vst/vsteditcontroller.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

namespace BroKodr {
namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr int width = 680, height = 500, pageSize = 11;
constexpr int moduleId = 10, previousId = 11, nextId = 12, bypassControlId = 13;
constexpr int loadPresetId = 14, savePresetId = 15;
constexpr int enableKey = 255, mixKey = 253, orderKey = 254;
constexpr UINT_PTR refreshTimer = 1;
const int dllAnchor = 0;

struct Module {
    std::wstring name;
    std::vector<ParameterInfo> params;
};

bool hasChoices(const ParameterInfo& p) {
    return p.stepCount > 0 && (p.flags & ParameterInfo::kIsList);
}

void copyText(const TChar* in, wchar_t (&out)[128]) {
    int i = 0;
    for (; i < 127 && in[i]; ++i) out[i] = static_cast<wchar_t>(in[i]);
    out[i] = L'\0';
}

class RackEditor final : public EditorView {
public:
    explicit RackEditor(EditController* controller) : EditorView(controller) {
        setRect(ViewRect(0, 0, width, height));
        // Each append-only parameter bank is 256 IDs wide; ID zero is global bypass.
        for (int32 i = 0; i < controller->getParameterCount(); ++i) {
            ParameterInfo p{};
            if (controller->getParameterInfo(i, p) != kResultOk || p.id < 256) continue;
            if (modules.empty() || modules.back().params.front().id / 256 != p.id / 256)
                modules.emplace_back();
            auto& module = modules.back();
            module.params.push_back(p);
            if (p.id % 256 == enableKey) {
                module.name.assign(p.title, p.title + std::char_traits<TChar>::length(p.title));
                constexpr wchar_t suffix[] = L" Enabled";
                const auto pos = module.name.rfind(suffix);
                if (pos != std::wstring::npos && pos + std::size(suffix) - 1 == module.name.size()) module.name.resize(pos);
            }
        }
        for (auto& module : modules) {
            const auto priority = [](ParamID id) {
                switch (id % 256) {
                    case enableKey: return 0u;
                    case mixKey: return 1u;
                    case orderKey: return 2u;
                    default: return 3u + id % 256;
                }
            };
            std::sort(module.params.begin(), module.params.end(), [&](const auto& a, const auto& b) {
                return priority(a.id) < priority(b.id);
            });
        }
    }
    ~RackEditor() override { closeWindow(); }

    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
        return type && std::strcmp(type, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached(void* parent, FIDString type) override {
        if (!parent || !IsWindow(static_cast<HWND>(parent)) || root || modules.empty() ||
            isPlatformTypeSupported(type) != kResultTrue) return kResultFalse;
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES};
        if (!InitCommonControlsEx(&controls) ||
            !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCWSTR>(&dllAnchor), &instance)) return kResultFalse;
        // Instance-specific class avoids colliding with another plug-in DLL or open editor.
        std::swprintf(className, std::size(className), L"BroKodrRack_%p", static_cast<void*>(this));
        WNDCLASSW cls{};
        cls.lpfnWndProc = windowProc;
        cls.hInstance = instance;
        cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        cls.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        cls.lpszClassName = className;
        if (!RegisterClassW(&cls)) return kResultFalse;
        registered = true;
        root = CreateWindowExW(WS_EX_CONTROLPARENT, className, L"Bro.Kodr Rack",
                               WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                               0, 0, width, height, static_cast<HWND>(parent), nullptr, instance, this);
        if (!root || !buildHeader() || !showPage() || !SetTimer(root, refreshTimer, 50, nullptr)) {
            closeWindow();
            return kResultFalse;
        }
        ShowWindow(root, SW_SHOWNA);
        const auto result = EditorView::attached(parent, type);
#ifdef BROKODR_WEBVIEW2
        if (result == kResultOk) startWeb();
#endif
        return result;
    }
    tresult PLUGIN_API removed() override {
        closeWindow();
        return EditorView::removed();
    }
    tresult PLUGIN_API onSize(ViewRect* requested) override {
        if (!requested) return kInvalidArgument;
        // Fixed layout, but accept a host rectangle larger than the requested minimum.
        if (root) SetWindowPos(root, nullptr, 0, 0, requested->getWidth(), requested->getHeight(),
                               SWP_NOZORDER | SWP_NOACTIVATE);
#ifdef BROKODR_WEBVIEW2
        if (webView) webView->resize();
#endif
        return EditorView::onSize(requested);
    }

private:
    struct Row {
        const ParameterInfo* param{};
        HWND title{}, control{}, value{};
        int scale{};
    };

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<RackEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<RackEditor*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self) switch (message) {
            case WM_COMMAND: self->command(LOWORD(wp), HIWORD(wp)); return 0;
            case WM_HSCROLL: self->slide(reinterpret_cast<HWND>(lp), LOWORD(wp)); return 0;
            case WM_TIMER:
                if (wp == refreshTimer) {
                    const IPtr<RackEditor> keepAlive(self);
#ifdef BROKODR_WEBVIEW2
                    if (self->pollWeb()) return 0;
#endif
                    // Capture can be canceled by a host without a final scroll message.
                    if (self->gesture && GetCapture() != self->gesture->control) self->finishGesture();
                    self->refresh();
                }
                return 0;
            case WM_NCDESTROY:
                self->root = nullptr;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
#ifdef BROKODR_WEBVIEW2
                self->stopWeb();
#endif
                break;
            default: break;
        }
        return DefWindowProcW(hwnd, message, wp, lp);
    }

    HWND control(LPCWSTR kind, LPCWSTR title, DWORD style, int x, int y, int w, int h, unsigned id = 0) {
        auto hwnd = CreateWindowExW(0, kind, title, WS_CHILD | WS_VISIBLE | style, x, y, w, h,
                                    root, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        if (hwnd) SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return hwnd;
    }
    bool buildHeader() {
        if (!control(L"STATIC", L"Bro.Kodr  /  Full rack preview", SS_LEFT, 18, 12, 450, 20) ||
            !control(L"STATIC", L"In Ableton Live: click Configure, then change a control here to add it.",
                     SS_LEFT, 18, 35, 450, 20) ||
            !control(L"BUTTON", L"Load preset\u2026", BS_PUSHBUTTON | WS_TABSTOP, 468, 34, 94, 23, loadPresetId) ||
            !control(L"BUTTON", L"Save preset\u2026", BS_PUSHBUTTON | WS_TABSTOP, 568, 34, 94, 23, savePresetId) ||
            !control(L"STATIC", L"&Module", SS_LEFT, 18, 68, 64, 24)) return false;
        bypassButton = control(L"BUTTON", L"Rack &bypass", BS_AUTOCHECKBOX | WS_TABSTOP, 545, 12, 120, 22, bypassControlId);
        select = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 82, 64, 237, 360, moduleId);
        previous = control(L"BUTTON", L"Previous", BS_PUSHBUTTON | WS_TABSTOP, 353, 64, 78, 25, previousId);
        next = control(L"BUTTON", L"Next", BS_PUSHBUTTON | WS_TABSTOP, 568, 64, 78, 25, nextId);
        pageLabel = control(L"STATIC", L"", SS_CENTER, 434, 69, 131, 22);
        if (!bypassButton || !select || !previous || !next || !pageLabel) return false;
        for (const auto& module : modules)
            if (SendMessageW(select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(module.name.c_str())) < 0) return false;
        SendMessageW(select, CB_SETCURSEL, moduleIndex, 0);
        return true;
    }
    bool showPage() {
        finishGesture();
        for (auto& row : rows) {
            if (row.title) DestroyWindow(row.title);
            if (row.control) DestroyWindow(row.control);
            if (row.value) DestroyWindow(row.value);
            row = {};
        }
        const auto& params = modules[moduleIndex].params;
        const int pages = (static_cast<int>(params.size()) + pageSize - 1) / pageSize;
        wchar_t label[48];
        std::swprintf(label, std::size(label), L"Page %d of %d", page + 1, pages);
        SetWindowTextW(pageLabel, label);
        if (GetFocus() == previous && page == 0) SetFocus(select);
        if (GetFocus() == next && page + 1 == pages) SetFocus(select);
        EnableWindow(previous, page > 0);
        EnableWindow(next, page + 1 < pages);
        for (int i = 0; i < pageSize && page * pageSize + i < static_cast<int>(params.size()); ++i) {
            const auto& p = params[page * pageSize + i];
            auto& row = rows[i];
            row.param = &p;
            const int y = 105 + i * 34;
            wchar_t name[128];
            copyText(p.title, name);
            row.title = control(L"STATIC", name, SS_LEFT | SS_NOPREFIX, 18, y + 4, 241, 23);
            if (hasChoices(p)) {
                row.control = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                      264, y, 250, 256, p.id);
                if (!row.control) return false;
                for (int step = 0; step <= p.stepCount; ++step) {
                    String128 value{};
                    controller->getParamStringByValue(p.id, double(step) / p.stepCount, value);
                    wchar_t item[128];
                    copyText(value, item);
                    if (SendMessageW(row.control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item)) < 0) return false;
                }
            } else {
                row.scale = p.stepCount ? p.stepCount : 1000;
                row.control = control(TRACKBAR_CLASSW, L"", TBS_NOTICKS | WS_TABSTOP, 258, y, 260, 29, p.id);
                row.value = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 528, y + 4, 138, 24);
                if (!row.control || !row.value) return false;
                SendMessageW(row.control, TBM_SETRANGEMAX, FALSE, row.scale);
                SendMessageW(row.control, TBM_SETLINESIZE, 0, p.stepCount ? 1 : 5);
                SendMessageW(row.control, TBM_SETPAGESIZE, 0, std::max(1, row.scale / 20));
            }
            if (!row.title) return false;
        }
        refresh();
        return true;
    }
    void closeWindow() {
#ifdef BROKODR_WEBVIEW2
        stopWeb();
#endif
        finishGesture();
        if (root) {
            KillTimer(root, refreshTimer);
            DestroyWindow(root);
            root = nullptr;
        }
        if (registered) {
            UnregisterClassW(className, instance);
            registered = false;
        }
        rows = {};
    }
    void refresh() {
        if (!root) return;
        SendMessageW(bypassButton, BM_SETCHECK, controller->getParamNormalized(0) >= .5 ? BST_CHECKED : BST_UNCHECKED, 0);
        for (auto& row : rows) {
            if (!row.param || !row.control) continue;
            const auto& p = *row.param;
            const auto value = controller->getParamNormalized(p.id);
            const auto pos = std::lround(value * (row.scale ? row.scale : p.stepCount));
            if (row.scale) {
                if (&row != gesture && SendMessageW(row.control, TBM_GETPOS, 0, 0) != pos)
                    SendMessageW(row.control, TBM_SETPOS, TRUE, pos);
                String128 text{};
                controller->getParamStringByValue(p.id, value, text);
                wchar_t number[128], unit[128], display[260], current[260]{};
                copyText(text, number);
                copyText(p.units, unit);
                std::swprintf(display, std::size(display), L"%ls%ls%ls", number, unit[0] ? L" " : L"", unit);
                GetWindowTextW(row.value, current, static_cast<int>(std::size(current)));
                if (std::wcscmp(display, current)) SetWindowTextW(row.value, display);
            } else if (SendMessageW(row.control, CB_GETCURSEL, 0, 0) != pos) {
                SendMessageW(row.control, CB_SETCURSEL, pos, 0);
            }
        }
    }
    void finishGesture() {
        if (!gesture) return;
        const auto id = gesture->param->id;
        gesture = nullptr;
        controller->endEdit(id);
    }
    void edit(ParamID id, double value, bool partOfDrag) {
        if (controller->getParamNormalized(id) == value) return;
        if (!partOfDrag) controller->beginEdit(id);
        controller->setParamNormalized(id, value);
        controller->performEdit(id, value);
        if (!partOfDrag) controller->endEdit(id);
    }
#include "preset-dialog-win.inc"
#ifdef BROKODR_WEBVIEW2
#include "webview-bridge-win.inc"
#endif
    void command(unsigned id, unsigned notice) {
        if (!root) return;
        if ((id == loadPresetId || id == savePresetId) && notice == BN_CLICKED) {
            presetDialog(id == savePresetId);
            return;
        }
        if ((id == moduleId && notice == CBN_SELCHANGE) || ((id == previousId || id == nextId) && notice == BN_CLICKED)) {
            if (id == moduleId) {
                const auto item = SendMessageW(select, CB_GETCURSEL, 0, 0);
                if (item < 0 || static_cast<size_t>(item) >= modules.size()) return;
                moduleIndex = static_cast<size_t>(item);
                page = 0;
            } else {
                const auto candidate = page + (id == previousId ? -1 : 1);
                if (candidate < 0 || candidate * pageSize >= static_cast<int>(modules[moduleIndex].params.size())) return;
                page = candidate;
            }
            showPage();
            return;
        }
        if (id == bypassControlId && notice == BN_CLICKED) {
            finishGesture();
            edit(0, SendMessageW(bypassButton, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1. : 0., false);
        } else if (notice == CBN_SELCHANGE) {
            for (const auto& row : rows) {
                if (!row.param || row.param->id != id || row.scale) continue;
                const auto selected = SendMessageW(row.control, CB_GETCURSEL, 0, 0);
                if (selected >= 0 && selected <= row.param->stepCount) {
                    finishGesture();
                    edit(id, double(selected) / row.param->stepCount, false);
                }
                break;
            }
        }
    }
    void slide(HWND sender, unsigned notice) {
        if (!sender) return;
        for (auto& row : rows) {
            if (row.control != sender || !row.scale) continue;
            if (gesture && gesture != &row) finishGesture();
            if (notice == TB_ENDTRACK) { finishGesture(); return; }
            if (notice == TB_THUMBTRACK && !gesture) {
                gesture = &row;
                controller->beginEdit(row.param->id);
            }
            const double value = double(SendMessageW(sender, TBM_GETPOS, 0, 0)) / row.scale;
            edit(row.param->id, value, gesture == &row);
            refresh();
            return;
        }
    }

    std::vector<Module> modules;
    std::array<Row, pageSize> rows{};
    Row* gesture{};
    HINSTANCE instance{};
    wchar_t className[64]{};
    bool registered{};
    HWND root{}, select{}, previous{}, next{}, pageLabel{}, bypassButton{};
    size_t moduleIndex{};
    int page{};
};
} // namespace

IPlugView* createRackEditor(EditController* controller) {
    try { return new RackEditor(controller); }
    catch (...) { return nullptr; }
}
} // namespace BroKodr
