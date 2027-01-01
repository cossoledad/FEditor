#include "diagram_engine.h"
#include "diagram_script.h"
#include "diagram_channel.h"
#include "text_io.h"

#include <windows.h>
#include <wincrypt.h>
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include <cstring>

namespace diagrams {
using namespace Microsoft::WRL;
using namespace std::chrono_literals;
namespace {
constexpr std::wstring_view origin = L"https://feditor.invalid/";
struct Wide {
    LPWSTR value{};
    ~Wide() { CoTaskMemFree(value); }
};

struct Handle {
    HANDLE value{};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

ComPtr<IStream> Memory(std::string_view bytes) {
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(bytes.data()), static_cast<UINT>(bytes.size())));
    return stream;
}

ComPtr<IStream> Script(std::wstring_view name) {
    for (const auto kind : {Kind::mermaid, Kind::plantuml}) {
        const auto& package = Library(kind);
        for (const auto& asset : package.scripts) {
            if (name != asset.member || !Installed(kind))
                continue;
            const auto path = package.Directory() / name;
            // Hold the file read-only through verification and loading.
            Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
            if (file.value == INVALID_HANDLE_VALUE || !VerifyFile(path, asset, {}))
                return {};
            std::string bytes(asset.bytes, '\0');
            DWORD read{};
            if (ReadFile(file.value, bytes.data(), asset.bytes, &read, nullptr) && read == asset.bytes)
                return Memory(bytes);
        }
    }
    return {};
}

HRESULT Respond(ICoreWebView2Environment* env, ICoreWebView2WebResourceRequestedEventArgs* args, bool print) noexcept {
    ComPtr<IStream> stream;
    bool html = false;
    try {
        ComPtr<ICoreWebView2WebResourceRequest> request;
        Wide uri;
        if (SUCCEEDED(args->get_Request(&request)) && SUCCEEDED(request->get_Uri(&uri.value)) && uri.value) {
            const std::wstring_view url(uri.value);
            if (url == origin) {
                html = true;
                if (print)
                    SHCreateStreamOnFileEx(std::filesystem::absolute(L"print.html").c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream);
                else
                    stream = Memory(hostPage);
            } else if (url.starts_with(origin)) {
                const auto name = url.substr(origin.size());
                stream = name == L"bridge.js" ? Memory(bridge) : Script(name);
            }
        }
    } catch (...) {}
    ComPtr<ICoreWebView2WebResourceResponse> response;
    const auto headers = html ?
        L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
        L"Content-Security-Policy: default-src 'none'; base-uri 'none'; form-action 'none'; "
        L"script-src 'self' 'wasm-unsafe-eval'; style-src 'unsafe-inline'; img-src data: blob:; font-src data:" :
        L"Content-Type: text/javascript; charset=utf-8\r\nCache-Control: no-store";
    const auto hr = env->CreateWebResourceResponse(stream.Get(), stream ? 200 : 403,
                                                   stream ? L"OK" : L"Blocked", headers, &response);
    return FAILED(hr) ? hr : args->put_Response(response.Get());
}

void Pump() {
    MSG msg{};
    for (int count = 0; count < 64 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++count)
        DispatchMessageW(&msg);
}

struct Reply {
    bool done = false;
    std::wstring text;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
};

// WebView2 interfaces stay on a dedicated STA. The editor never waits for
// browser startup, rendering, or profile cleanup while handling messages.
class Browser {
    formatter::Scratch scratch_;
    HWND window_{};
    std::shared_ptr<Reply> state_ = std::make_shared<Reply>();
    ComPtr<ICoreWebView2> view_;
    HANDLE close_;

    bool Wait(std::chrono::seconds timeout = 10s) {
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (!state_->done) {
            if (WaitForSingleObject(close_, 0) != WAIT_TIMEOUT || std::chrono::steady_clock::now() >= until)
                return false;
            MsgWaitForMultipleObjectsEx(0, nullptr, 35, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            Pump();
        }
        state_->done = false;
        return true;
    }

public:
    explicit Browser(HANDLE close) : close_(close) {}
    ~Browser() {
        UINT32 pid{};
        if (view_)
            view_->get_BrowserProcessId(&pid);
        Handle process{pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr};
        if (state_->controller)
            state_->controller->Close();
        view_.Reset();
        state_.reset();
        if (window_)
            DestroyWindow(window_);
        const auto until = std::chrono::steady_clock::now() + 2s;
        while (process.value && WaitForSingleObject(process.value, 20) == WAIT_TIMEOUT &&
               std::chrono::steady_clock::now() < until)
            Pump();
    }

    bool Start(bool print = false) {
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 1024, 768,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window_)
            return false;
        std::weak_ptr<Reply> weak = state_;
        auto options = Make<CoreWebView2EnvironmentOptions>();
        std::wstring args = L"--disable-background-networking --disable-sync --disable-extensions --no-first-run "
                            L"--disable-component-update --disk-cache-size=1048576 --host-resolver-rules=\"MAP * ~NOTFOUND\"";
        if (print)
            args += L" --disable-gpu --disable-gpu-compositing --js-flags=--optimize-for-size";
        if (!options || FAILED(options->put_AdditionalBrowserArguments(args.c_str())))
            return false;
        const auto envReady = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [weak](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (auto reply = weak.lock()) {
                    if (SUCCEEDED(result))
                        reply->environment = env;
                    reply->done = true;
                }
                return S_OK;
            });
        const auto& runtime = Runtime();
        const auto local = runtime.Version() == runtime.version ? runtime.Directory() : formatter::Path{};
        if (FAILED(CreateCoreWebView2EnvironmentWithOptions(local.empty() ? nullptr : local.c_str(),
                                                           scratch_.path.c_str(), options.Get(), envReady.Get())) ||
            !Wait() || !state_->environment)
            return false;
        const auto controllerReady = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [weak](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                if (auto reply = weak.lock()) {
                    if (SUCCEEDED(result))
                        reply->controller = controller;
                    reply->done = true;
                }
                return S_OK;
            });
        if (FAILED(state_->environment->CreateCoreWebView2Controller(window_, controllerReady.Get())) ||
            !Wait() || !state_->controller)
            return false;
        if (print) {
            Wide version;
            // Older runtimes silently omit page margin boxes and counters.
            if (FAILED(state_->environment->get_BrowserVersionString(&version.value)) ||
                !version.value || _wtoi(version.value) < 131)
                return false;
        }
        state_->controller->put_IsVisible(FALSE);
        state_->controller->put_Bounds({0,0,1024,768});
        if (FAILED(state_->controller->get_CoreWebView2(&view_)))
            return false;
        ComPtr<ICoreWebView2_19> memory;
        if (print && SUCCEEDED(view_.As(&memory)))
            memory->put_MemoryUsageTargetLevel(COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW);
        ComPtr<ICoreWebView2Settings> settings;
        if (FAILED(view_->get_Settings(&settings)))
            return false;
        settings->put_AreDevToolsEnabled(FALSE);
        settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        settings->put_AreHostObjectsAllowed(FALSE);
        EventRegistrationToken token{};
        auto requests = Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [env = state_->environment, print](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) {
                return Respond(env.Get(), args, print);
            });
        auto navigation = Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
                Wide uri;
                return args->put_Cancel(FAILED(args->get_Uri(&uri.value)) || !uri.value || uri.value != origin);
            });
        auto popups = Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
                return args->put_Handled(TRUE);
            });
        auto permissions = Callback<ICoreWebView2PermissionRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) {
                return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            });
        ComPtr<ICoreWebView2_4> downloads;
        auto download = Callback<ICoreWebView2DownloadStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) {
                return args->put_Cancel(TRUE);
            });
        auto messages = Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [weak](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                auto reply = weak.lock();
                Wide data, from;
                if (reply && SUCCEEDED(args->get_Source(&from.value)) && from.value && from.value == origin &&
                    SUCCEEDED(args->TryGetWebMessageAsString(&data.value)) && data.value) {
                    reply->done = true;
                    if (wcslen(data.value) <= 1500000)
                        reply->text = data.value;
                }
                return S_OK;
            });
        return SUCCEEDED(view_->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL)) &&
               SUCCEEDED(view_->add_WebResourceRequested(requests.Get(), &token)) &&
               SUCCEEDED(view_->add_NavigationStarting(navigation.Get(), &token)) &&
               SUCCEEDED(view_->add_NewWindowRequested(popups.Get(), &token)) &&
               SUCCEEDED(view_->add_PermissionRequested(permissions.Get(), &token)) &&
               SUCCEEDED(view_.As(&downloads)) && SUCCEEDED(downloads->add_DownloadStarting(download.Get(), &token)) &&
               SUCCEEDED(view_->add_WebMessageReceived(messages.Get(), &token)) &&
               SUCCEEDED(view_->Navigate(origin.data())) && Wait(print ? 90s : 10s) && (state_->text == L"ready" || (print && state_->text == L"fallback"));
    }

    PrintStatus Print(PrintSize size) {
        if (!Start(true))
            return PrintStatus::unavailable;
        const bool fallback = state_->text == L"fallback";
        ComPtr<ICoreWebView2Environment6> environment;
        ComPtr<ICoreWebView2_7> printer;
        ComPtr<ICoreWebView2PrintSettings> settings;
        if (FAILED(view_.As(&printer)) || FAILED(state_->environment.As(&environment)) ||
            FAILED(environment->CreatePrintSettings(&settings)))
            return PrintStatus::unavailable;
        if (FAILED(settings->put_PageWidth(size.width / 254.0)) || FAILED(settings->put_PageHeight(size.height / 254.0)) ||
            FAILED(settings->put_MarginTop(0)) || FAILED(settings->put_MarginBottom(0)) ||
            FAILED(settings->put_MarginLeft(0)) || FAILED(settings->put_MarginRight(0)) ||
            FAILED(settings->put_ShouldPrintBackgrounds(TRUE)) || FAILED(settings->put_ShouldPrintHeaderAndFooter(FALSE)))
            return PrintStatus::failed;
        std::weak_ptr<Reply> weak = state_;
        auto finished = Callback<ICoreWebView2PrintToPdfCompletedHandler>(
            [weak](HRESULT result, BOOL success) {
                if (auto reply = weak.lock()) {
                    if (SUCCEEDED(result) && success)
                        reply->text = L"printed";
                    reply->done = true;
                }
                return S_OK;
            });
        const auto output = std::filesystem::absolute(L"output.pdf");
        if (FAILED(printer->PrintToPdf(output.c_str(), settings.Get(), finished.Get())) ||
            !Wait(60s) || state_->text != L"printed")
            return PrintStatus::failed;
        return fallback ? PrintStatus::fallback : PrintStatus::complete;
    }

    bool Render(Diagram& item) {
        const auto kind = item.kind == Kind::mermaid ? L'm' : item.kind == Kind::dot ? L'd' : L'p';
        const auto request = kind + ToWide(item.source);
        state_->text.clear();
        if (FAILED(view_->PostWebMessageAsString(request.c_str())) || !Wait())
            return false;
        const auto& reply = state_->text;
        DWORD length{};
        item.status = Status::invalid;
        if (!reply.starts_with(L"iVBORw0KGgo") ||
            !CryptStringToBinaryW(reply.c_str(), 0, CRYPT_STRING_BASE64, nullptr, &length, nullptr, nullptr) ||
            length > 1024 * 1024)
            return true;
        auto png = std::make_shared<std::vector<unsigned char>>(length);
        if (CryptStringToBinaryW(reply.c_str(), 0, CRYPT_STRING_BASE64, png->data(), &length, nullptr, nullptr)) {
            item.png = std::move(png);
            item.status = Status::ready;
        }
        return true;
    }
};

}
int RunHost(const wchar_t* command) try {
    unsigned long long map{}, request{}, response{}, parent{}, close{};
    if (swscanf_s(command, L"--feditor-diagrams=%llu,%llu,%llu,%llu,%llu", &map, &request, &response, &parent, &close) != 5)
        return 1;
    const auto frame = Map(reinterpret_cast<HANDLE>(map));
    if (!frame || FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    const HANDLE events[]{reinterpret_cast<HANDLE>(close), reinterpret_cast<HANDLE>(request),
                          reinterpret_cast<HANDLE>(parent)};
    Browser browser(events[0]);
    bool started = false;
    for (;;) {
        const auto result = MsgWaitForMultipleObjectsEx(3, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result == WAIT_OBJECT_0 + 3) {
            Pump();
            continue;
        }
        if (result != WAIT_OBJECT_0 + 1 || !frame->length || frame->length > 32768)
            break;
        if (!started && !frame->type && frame->length == sizeof(PrintSize)) {
            PrintSize size{};
            std::memcpy(&size, frame->data, sizeof(size));
            frame->type = static_cast<unsigned>(browser.Print(size));
            SetEvent(reinterpret_cast<HANDLE>(response));
            break;
        }
        Diagram item{static_cast<Kind>(frame->type),
            std::string(reinterpret_cast<const char*>(frame->data), frame->length)};
        if (item.kind < Kind::mermaid || item.kind > Kind::dot || !Allowed(item.kind, item.source))
            return 1;
        if ((!started && !browser.Start()) || !browser.Render(item))
            return 1;
        started = true;
        frame->length = item.png ? static_cast<std::uint32_t>(item.png->size()) : 0;
        frame->type = static_cast<std::uint32_t>(item.status);
        if (item.png)
            std::memcpy(frame->data, item.png->data(), item.png->size());
        if (!SetEvent(reinterpret_cast<HANDLE>(response)))
            break;
    }
    return 0;
} catch (...) {
    return 1;
}
}
