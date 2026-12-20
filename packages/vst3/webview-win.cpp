#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include "webview-win.h"
#include <objbase.h>
#include <shlobj.h>
// MinGW lacks annotations emitted by current MIDL. They are not ABI features.
#ifndef DECLSPEC_XFGVIRT
#define DECLSPEC_XFGVIRT(base, func)
#endif
#include <WebView2.h>
#include <atomic>
#include <filesystem>
#include <string>
#include <utility>

namespace BroKodr {
namespace {
constexpr wchar_t page[] = L"https://brokodr-rack.invalid/vst3.html";
constexpr wchar_t origin[] = L"brokodr-rack.invalid";
constexpr wchar_t readyProperty[] = L"BroKodrWebViewReady";
constexpr GUID unknownId{0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

GUID guid(const wchar_t* value) {
    GUID id{};
    CLSIDFromString(value, &id);
    return id;
}

template<class T> struct ComRelease { void operator()(T* p) const { if (p) p->Release(); } };
template<class T> using Com = std::unique_ptr<T, ComRelease<T>>;
struct TaskFree { void operator()(wchar_t* p) const { CoTaskMemFree(p); } };
using TaskString = std::unique_ptr<wchar_t, TaskFree>;

template<class Interface, class Arg1, class Arg2, class Action>
class Callback final : public Interface {
public:
    Callback(const wchar_t* id, Action action) : id(guid(id)), action(std::move(action)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID requested, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (requested != id && requested != unknownId) return E_NOINTERFACE;
        *out = static_cast<Interface*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override { auto n = --refs; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE Invoke(Arg1 first, Arg2 second) override {
        try { return action(first, second); } catch (...) { return E_FAIL; }
    }
private:
    GUID id;
    Action action;
    std::atomic<ULONG> refs{1};
};

template<class Interface, class Arg1, class Arg2, class Action>
Com<Interface> callback(const wchar_t* id, Action action) {
    return Com<Interface>(new Callback<Interface, Arg1, Arg2, Action>(id, std::move(action)));
}

class Session final : public RackWebView, public std::enable_shared_from_this<Session> {
public:
    Session(HWND root, Message message) : root(root), receive(std::move(message)) {}
    ~Session() override {
        close();
        if (loader) FreeLibrary(loader);
        if (comInitialized) CoUninitialize();
    }
    bool start(HINSTANCE instance) {
        if (GetEnvironmentVariableW(L"BROKODR_NATIVE_EDITOR", nullptr, 0)) return false;
        wchar_t filename[32768]{};
        auto len = GetModuleFileNameW(instance, filename, static_cast<DWORD>(std::size(filename)));
        if (!len || len >= std::size(filename)) return false;
        const auto binaryFolder = std::filesystem::path(filename).parent_path();
        assets = binaryFolder.parent_path() / L"Resources" / L"webview";
        if (!std::filesystem::is_regular_file(assets / L"vst3.html")) return false;
        loader = LoadLibraryExW((binaryFolder / L"WebView2Loader.dll").c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loader) return false;
        auto create = reinterpret_cast<decltype(&CreateCoreWebView2EnvironmentWithOptions)>(
            GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions"));
        auto version = reinterpret_cast<decltype(&GetAvailableCoreWebView2BrowserVersionString)>(
            GetProcAddress(loader, "GetAvailableCoreWebView2BrowserVersionString"));
        if (!create || !version) return false;
        wchar_t* rawVersion{};
        auto result = version(nullptr, &rawVersion);
        const TaskString installedVersion(rawVersion);
        if (FAILED(result) || !installedVersion) return false;
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return false;
        comInitialized = true;
        wchar_t* localData{};
        result = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localData);
        const TaskString appData(localData);
        if (FAILED(result) || !appData) return false;
        const auto userData = std::filesystem::path(appData.get()) / L"Bro.Kodr" / L"VST3-WebView2";
        panel = CreateWindowExW(0, L"STATIC", L"Bro.Kodr WebView2", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                               0, 0, 0, 0, root, nullptr, instance, nullptr);
        if (!panel) return false;
        resize();
        // Environment/controller completion can arrive after the DAW releases
        // the last plug-in instance. Weak callbacks don't retain a view. Pin the
        // callback code and loader, not instances, until this DAW exits.
        HMODULE pin{};
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, filenameAddress(), &pin) ||
            !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(create), &pin)) return false;
        deadline = GetTickCount64() + 15000;
        auto handler = callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>(
            L"{4e8a3389-c9d8-4bd2-b6b5-124fee6cc14d}", [weak = weak_from_this()](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (const auto self = weak.lock(); self && !self->closed) {
                    if (FAILED(hr) || !env || !self->createController(env)) self->failed = true;
                }
                return S_OK;
            });
        return SUCCEEDED(create(nullptr, userData.c_str(), nullptr, handler.get()));
    }
    bool tick() override {
        if (closed || failed || (!ready && GetTickCount64() >= deadline)) return false;
        // Moving a DAW's top-level window needn't resize its plug-in child.
        POINT at{};
        if (controller && ClientToScreen(root, &at) && (at.x != lastOrigin.x || at.y != lastOrigin.y)) {
            lastOrigin = at;
            controller->NotifyParentWindowPositionChanged();
        }
        return true;
    }
    void resize() override {
        if (!panel || !IsWindow(panel) || !IsWindow(root)) return;
        RECT bounds{};
        GetClientRect(root, &bounds);
        SetWindowPos(panel, HWND_TOP, 0, 0, bounds.right, bounds.bottom, SWP_NOACTIVATE);
        if (controller) {
            controller->put_Bounds(bounds);
            controller->NotifyParentWindowPositionChanged();
        }
    }
    bool show() override {
        if (ready) return true;
        if (!controller || !panel || !IsWindow(panel) || FAILED(controller->put_IsVisible(TRUE))) return false;
        resize();
        ShowWindow(panel, SW_SHOWNA);
        ready = true;
        SetPropW(root, readyProperty, reinterpret_cast<HANDLE>(1));
        return true;
    }
    bool send(std::wstring_view json) override {
        return web && !closed && SUCCEEDED(web->PostWebMessageAsJson(std::wstring(json).c_str()));
    }
    void close() override {
        if (closed) return;
        closed = true;
        receive = {};
        if (IsWindow(root)) RemovePropW(root, readyProperty);
        if (controller) controller->Close();
        web.reset();
        controller.reset();
        if (IsWindow(panel)) DestroyWindow(panel);
        panel = nullptr;
    }
private:
    static LPCWSTR filenameAddress() {
        static const wchar_t anchor = 0;
        return &anchor;
    }
    bool createController(ICoreWebView2Environment* env) {
        auto handler = callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>(
            L"{6c4819f3-c9b7-4260-8127-c9f5bde7f68c}", [weak = weak_from_this()](HRESULT hr, ICoreWebView2Controller* ctl) -> HRESULT {
                if (auto self = weak.lock(); self && !self->closed) {
                    if (FAILED(hr) || !ctl || !self->configure(ctl)) self->failed = true;
                } else if (ctl) ctl->Close();
                return S_OK;
            });
        return IsWindow(panel) && SUCCEEDED(env->CreateCoreWebView2Controller(panel, handler.get()));
    }
    bool configure(ICoreWebView2Controller* ctl) {
        ctl->AddRef();
        controller.reset(ctl);
        ICoreWebView2* rawWeb{};
        if (FAILED(ctl->get_CoreWebView2(&rawWeb)) || !rawWeb) return false;
        web.reset(rawWeb);
        ICoreWebView2Settings* rawSettings{};
        if (FAILED(web->get_Settings(&rawSettings)) || !rawSettings) return false;
        Com<ICoreWebView2Settings> settings(rawSettings);
        if (FAILED(settings->put_AreHostObjectsAllowed(FALSE)) || FAILED(settings->put_AreDevToolsEnabled(FALSE)) ||
            FAILED(settings->put_AreDefaultContextMenusEnabled(FALSE)) || FAILED(settings->put_AreDefaultScriptDialogsEnabled(FALSE)) ||
            FAILED(settings->put_IsStatusBarEnabled(FALSE)) || FAILED(settings->put_IsZoomControlEnabled(FALSE))) return false;
        ctl->put_IsVisible(FALSE);
        ctl->put_ZoomFactor(1.0);
        resize();

        ICoreWebView2_3* raw3{};
        if (FAILED(web->QueryInterface(guid(L"{A0D6DF20-3B92-416D-AA0C-437A9C727857}"), reinterpret_cast<void**>(&raw3)))) return false;
        Com<ICoreWebView2_3> web3(raw3);
        if (FAILED(web3->SetVirtualHostNameToFolderMapping(origin, assets.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY))) return false;
        EventRegistrationToken token{};
        auto nav = callback<ICoreWebView2NavigationStartingEventHandler, ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*>(
            L"{9adbe429-f36d-432b-9ddc-f8881fbd76e3}", [](ICoreWebView2*, auto* args) -> HRESULT {
                wchar_t* uri{};
                const auto hr = args->get_Uri(&uri);
                const TaskString address(uri);
                return args->put_Cancel(FAILED(hr) || !address || std::wstring_view(address.get()) != page);
            });
        auto popup = callback<ICoreWebView2NewWindowRequestedEventHandler, ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs*>(
            L"{d4c185fe-c81c-4989-97af-2d3fa7ab5651}", [](ICoreWebView2*, auto* args) { return args->put_Handled(TRUE); });
        auto permission = callback<ICoreWebView2PermissionRequestedEventHandler, ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs*>(
            L"{15e1c6a3-c72a-4df3-91d7-d097fbec6bfd}", [](ICoreWebView2*, auto* args) { return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY); });
        auto crashed = callback<ICoreWebView2ProcessFailedEventHandler, ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*>(
            L"{79e0aea4-990b-42d9-aa1d-0fcc2e5bc7f1}", [weak = weak_from_this()](ICoreWebView2*, auto*) -> HRESULT {
                if (auto self = weak.lock()) self->failed = true;
                return S_OK;
            });
        auto messages = callback<ICoreWebView2WebMessageReceivedEventHandler, ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*>(
            L"{57213f19-00e6-49fa-8e07-898ea01ecbd2}", [weak = weak_from_this()](ICoreWebView2*, auto* args) -> HRESULT {
                const auto self = weak.lock();
                if (!self || self->closed || !self->receive) return S_OK;
                wchar_t* source{};
                auto hr = args->get_Source(&source);
                const TaskString address(source);
                if (FAILED(hr) || !address || std::wstring_view(source) != page) return S_OK;
                wchar_t* payload{};
                hr = args->get_WebMessageAsJson(&payload);
                const TaskString json(payload);
                const auto size = json ? wcsnlen(json.get(), 8193) : 0;
                if (SUCCEEDED(hr) && size && size <= 8192) {
                    // Copy before invoking: switching views can clear the stored callback.
                    auto fn = self->receive;
                    fn(std::wstring_view(json.get(), size));
                }
                return S_OK;
            });
        if (FAILED(web->add_NavigationStarting(nav.get(), &token)) || FAILED(web->add_NewWindowRequested(popup.get(), &token)) ||
            FAILED(web->add_PermissionRequested(permission.get(), &token)) || FAILED(web->add_ProcessFailed(crashed.get(), &token)) ||
            FAILED(web->add_WebMessageReceived(messages.get(), &token))) return false;
        ICoreWebView2_4* raw4{};
        if (FAILED(web->QueryInterface(guid(L"{20d02d59-6df2-42dc-bd06-f98a694b1302}"), reinterpret_cast<void**>(&raw4)))) return false;
        Com<ICoreWebView2_4> web4(raw4);
        auto download = callback<ICoreWebView2DownloadStartingEventHandler, ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs*>(
            L"{efedc989-c396-41ca-83f7-07f845a55724}", [](ICoreWebView2*, auto* args) {
                args->put_Handled(TRUE); return args->put_Cancel(TRUE);
            });
        if (FAILED(web4->add_DownloadStarting(download.get(), &token))) return false;
        ICoreWebView2_18* raw18{};
        if (FAILED(web->QueryInterface(guid(L"{7a626017-28be-49b2-b865-3ba2b3522d90}"), reinterpret_cast<void**>(&raw18)))) return false;
        Com<ICoreWebView2_18> web18(raw18);
        auto external = callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler, ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs*>(
            L"{74f712e0-8165-43a9-a13f-0cce597e75df}", [](ICoreWebView2*, auto* args) { return args->put_Cancel(TRUE); });
        return SUCCEEDED(web18->add_LaunchingExternalUriScheme(external.get(), &token)) && SUCCEEDED(web->Navigate(page));
    }
    HWND root{}, panel{};
    POINT lastOrigin{};
    HMODULE loader{};
    bool comInitialized{}, ready{}, failed{}, closed{};
    ULONGLONG deadline{};
    std::filesystem::path assets;
    Message receive;
    Com<ICoreWebView2Controller> controller;
    Com<ICoreWebView2> web;
};
} // namespace

std::shared_ptr<RackWebView> startRackWebView(HWND root, HINSTANCE instance, RackWebView::Message receive) {
    try {
        const auto session = std::make_shared<Session>(root, std::move(receive));
        if (session->start(instance)) return session;
    } catch (...) {}
    return {};
}
} // namespace BroKodr
