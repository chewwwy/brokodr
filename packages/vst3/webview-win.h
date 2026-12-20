#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string_view>

namespace BroKodr {
// One STA session per attached rack. The Win32 rack remains visible until the
// bundled UI handshakes. These methods run on the editor thread, never process().
class RackWebView {
public:
    using Message = std::function<void(std::wstring_view)>;
    virtual ~RackWebView() = default;
    virtual bool tick() = 0;
    virtual void resize() = 0;
    virtual bool show() = 0;
    virtual bool send(std::wstring_view json) = 0;
    virtual void close() = 0;
};
std::shared_ptr<RackWebView> startRackWebView(HWND root, HINSTANCE instance, RackWebView::Message message);
}
