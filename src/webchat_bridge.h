#pragma once
#include <winsock2.h>
#include <windows.h>
#include <minwindef.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlwapi.h>

#ifdef interface
#undef interface
#endif
#define interface struct

#include <initguid.h>
#include "../WebView2/include/WebView2.h"

#include <atomic>
#include <cstdio>
#include <functional>
#include <string>

class WebChatBridge {
public:
    std::function<void(const std::string&)> onMessage;

    bool init(HWND hwnd, const std::wstring& userDataDir,
              const std::wstring& startUrl, const std::wstring& webRootDir) {
        HMODULE mod = LoadLibraryW(L"WebView2Loader.dll");
        if (!mod) { printf("[webview] WebView2Loader.dll not found\n"); fflush(stdout); return false; }
        auto createEnv = reinterpret_cast<CreateEnvFn>(
            GetProcAddress(mod, "CreateCoreWebView2EnvironmentWithOptions"));
        if (!createEnv) { printf("[webview] missing CreateCoreWebView2EnvironmentWithOptions\n"); fflush(stdout); return false; }

        hwnd_ = hwnd;
        startUrl_ = startUrl;
        webRootDir_ = webRootDir;

        EnvHandler* envH = new EnvHandler(this);
        HRESULT hr = createEnv(nullptr, userDataDir.c_str(), nullptr, envH);
        envH->Release();
        if (FAILED(hr)) { printf("[webview] createEnv failed: 0x%08lx\n", hr); fflush(stdout); return false; }
        return true;
    }

    void resize() {
        if (controller_ && hwnd_) controller_->put_Bounds(clientRect());
    }

    // 任意线程安全：PostMessage 到 UI 线程
    void sendToJs(const std::string& json) {
        if (!hwnd_) return;
        auto* copy = new std::wstring(Utf8ToWide(json));
        PostMessageW(hwnd_, WM_APP + 1, 0, reinterpret_cast<LPARAM>(copy));
    }

    void handlePostedMessage(LPARAM lp) {
        auto* s = reinterpret_cast<std::wstring*>(lp);
        if (!s) return;
        if (webview_) webview_->PostWebMessageAsJson(s->c_str());
        delete s;
    }

    bool isReady() const { return ready_.load(); }

    bool requestOAuthWindow(const std::wstring& url) {
        if (!hwnd_) return false;
        auto* copy = new std::wstring(url);
        if (!PostMessageW(hwnd_, WM_APP + 3, 0, reinterpret_cast<LPARAM>(copy))) {
            delete copy;
            return false;
        }
        return true;
    }

    void handleOAuthWindowRequest(LPARAM lp) {
        auto* url = reinterpret_cast<std::wstring*>(lp);
        if (!url) return;
        const bool opened = openOAuthWindow(*url);
        delete url;
        if (!opened && hwnd_) PostMessageW(hwnd_, WM_APP + 5, 0, 0);
    }

    void closeOAuthWindow() {
        if (hwnd_) PostMessageW(hwnd_, WM_APP + 4, 0, 0);
    }

    void requestCloseOAuthWindow() {
        closeOAuthWindow();
    }

    void closeOAuthWindowOnUiThread() {
        destroyOAuthWindow();
    }

private:
    using CreateEnvFn = HRESULT (STDAPICALLTYPE*)(
        PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

    RECT clientRect() const {
        RECT rc{};
        if (hwnd_) GetClientRect(hwnd_, &rc);
        return rc;
    }
    static std::wstring Utf8ToWide(const std::string& s) {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
        return w;
    }
    static std::string WideToUtf8(const wchar_t* w) {
        if (!w || !*w) return {};
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        std::string s(n > 0 ? n - 1 : 0, 0);
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n - 1, nullptr, nullptr);
        return s;
    }

    struct EnvHandler : ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
        LONG ref = 1; WebChatBridge* bridge;
        explicit EnvHandler(WebChatBridge* b) : bridge(b) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
                *ppv = this; AddRef(); return S_OK;
            }
            *ppv = nullptr; return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override { LONG r = --ref; if (!r) delete this; return r; }
        HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Environment* env) override {
            if (FAILED(hr) || !env) { printf("[webview] env failed 0x%08lx\n", hr); fflush(stdout); return S_OK; }
            bridge->environment_ = env;
            env->AddRef();
            ControllerHandler* ctrlH = new ControllerHandler(bridge);
            HRESULT hr2 = env->CreateCoreWebView2Controller(bridge->hwnd_, ctrlH);
            ctrlH->Release();
            if (FAILED(hr2)) { printf("[webview] controller failed 0x%08lx\n", hr2); fflush(stdout); }
            return S_OK;
        }
    };

    struct ControllerHandler : ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
        LONG ref = 1; WebChatBridge* bridge;
        explicit ControllerHandler(WebChatBridge* b) : bridge(b) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
                *ppv = this; AddRef(); return S_OK;
            }
            *ppv = nullptr; return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override { LONG r = --ref; if (!r) delete this; return r; }
        HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* controller) override {
            if (FAILED(hr) || !controller) { printf("[webview] controller failed 0x%08lx\n", hr); fflush(stdout); return S_OK; }
            bridge->controller_ = controller;
            controller->AddRef();
            controller->get_CoreWebView2(&bridge->webview_);
            controller->put_Bounds(bridge->clientRect());
            controller->put_IsVisible(TRUE);

            MessageHandler* msgH = new MessageHandler(bridge);
            EventRegistrationToken tok{};
            bridge->webview_->add_WebMessageReceived(msgH, &tok);
            msgH->Release();

            ExternalLinkHandler* externalLinkHandler = new ExternalLinkHandler();
            EventRegistrationToken externalLinkToken{};
            const HRESULT externalLinkResult =
                bridge->webview_->add_NewWindowRequested(
                    externalLinkHandler, &externalLinkToken);
            externalLinkHandler->Release();
            if (FAILED(externalLinkResult)) {
                printf("[webview] external link handler registration failed: 0x%08lx\n",
                       externalLinkResult);
                fflush(stdout);
            }

            std::wstring navigationUrl = bridge->startUrl_;
            ICoreWebView2_3* webview3 = nullptr;
            if (SUCCEEDED(bridge->webview_->QueryInterface(
                    IID_ICoreWebView2_3, reinterpret_cast<void**>(&webview3)))) {
                const HRESULT mappingResult = webview3->SetVirtualHostNameToFolderMapping(
                    L"lanchat-assets.local", bridge->webRootDir_.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                if (SUCCEEDED(mappingResult)) {
                    navigationUrl += L"?materialHost=1";
                } else {
                    printf("[webview] asset host mapping failed: 0x%08lx\n", mappingResult);
                    fflush(stdout);
                }
                webview3->Release();
            } else {
                printf("[webview] virtual host mapping is unsupported\n");
                fflush(stdout);
            }
            bridge->webview_->Navigate(navigationUrl.c_str());
            bridge->ready_ = true;
            printf("[webview] ready\n");
            fflush(stdout);
            return S_OK;
        }
    };

    struct MessageHandler : ICoreWebView2WebMessageReceivedEventHandler {
        LONG ref = 1; WebChatBridge* bridge;
        explicit MessageHandler(WebChatBridge* b) : bridge(b) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown || riid == IID_ICoreWebView2WebMessageReceivedEventHandler) {
                *ppv = this; AddRef(); return S_OK;
            }
            *ppv = nullptr; return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override { LONG r = --ref; if (!r) delete this; return r; }
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) override {
            LPWSTR raw = nullptr;
            if (SUCCEEDED(args->get_WebMessageAsJson(&raw)) && raw) {
                std::string utf8 = WideToUtf8(raw);
                CoTaskMemFree(raw);
                if (bridge->onMessage) bridge->onMessage(utf8);
            }
            return S_OK;
        }
    };

    struct ExternalLinkHandler : ICoreWebView2NewWindowRequestedEventHandler {
        LONG ref = 1;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown ||
                riid == IID_ICoreWebView2NewWindowRequestedEventHandler) {
                *ppv = this;
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override {
            LONG remaining = --ref;
            if (!remaining) delete this;
            return remaining;
        }
        HRESULT STDMETHODCALLTYPE Invoke(
            ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) override {
            const HRESULT handledResult = args->put_Handled(TRUE);
            if (FAILED(handledResult)) {
                printf("[webview] could not suppress external popup: 0x%08lx\n",
                       handledResult);
                fflush(stdout);
                return handledResult;
            }

            LPWSTR uri = nullptr;
            const HRESULT uriResult = args->get_Uri(&uri);
            if (FAILED(uriResult) || !uri) {
                printf("[webview] could not read external link URL: 0x%08lx\n",
                       uriResult);
                fflush(stdout);
                CoTaskMemFree(uri);
                return S_OK;
            }

            const bool allowed = _wcsnicmp(uri, L"https://", 8) == 0 ||
                _wcsnicmp(uri, L"http://", 7) == 0;
            if (allowed) {
                const HINSTANCE result = ShellExecuteW(
                    nullptr, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
                if (reinterpret_cast<INT_PTR>(result) <= 32) {
                    printf("[webview] could not open link in default browser: %ld\n",
                           reinterpret_cast<INT_PTR>(result));
                    fflush(stdout);
                }
            } else {
                printf("[webview] blocked non-HTTP(S) external link\n");
                fflush(stdout);
            }
            CoTaskMemFree(uri);
            return S_OK;
        }
    };

    struct OAuthNewWindowHandler : ICoreWebView2NewWindowRequestedEventHandler {
        LONG ref = 1;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown ||
                riid == IID_ICoreWebView2NewWindowRequestedEventHandler) {
                *ppv = this;
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override {
            LONG remaining = --ref;
            if (!remaining) delete this;
            return remaining;
        }
        HRESULT STDMETHODCALLTYPE Invoke(
            ICoreWebView2* sender,
            ICoreWebView2NewWindowRequestedEventArgs* args) override {
            const HRESULT handled = args->put_Handled(TRUE);
            if (FAILED(handled)) return handled;
            LPWSTR uri = nullptr;
            if (FAILED(args->get_Uri(&uri)) || !uri) {
                CoTaskMemFree(uri);
                return S_OK;
            }
            const std::wstring target(uri);
            const bool allowed = target.rfind(L"https://", 0) == 0 ||
                target.rfind(L"http://127.0.0.1:45680/callback", 0) == 0;
            if (allowed && sender) sender->Navigate(uri);
            CoTaskMemFree(uri);
            return S_OK;
        }
    };

    struct OAuthControllerHandler : ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
        LONG ref = 1;
        WebChatBridge* bridge;
        HWND window;
        OAuthControllerHandler(WebChatBridge* owner, HWND target)
            : bridge(owner), window(target) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (riid == IID_IUnknown ||
                riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
                *ppv = this;
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++ref; }
        ULONG STDMETHODCALLTYPE Release() override {
            LONG remaining = --ref;
            if (!remaining) delete this;
            return remaining;
        }
        HRESULT STDMETHODCALLTYPE Invoke(
            HRESULT result, ICoreWebView2Controller* controller) override {
            if (FAILED(result) || !controller || bridge->oauthWindow_ != window) {
                if (controller) {
                    controller->Close();
                    controller->Release();
                }
                if (bridge->oauthWindow_ == window) bridge->failOAuthWindow();
                return S_OK;
            }
            bridge->oauthController_ = controller;
            controller->AddRef();
            if (FAILED(controller->get_CoreWebView2(&bridge->oauthWebView_)) ||
                !bridge->oauthWebView_) {
                bridge->failOAuthWindow();
                return S_OK;
            }
            RECT bounds{};
            GetClientRect(window, &bounds);
            controller->put_Bounds(bounds);
            controller->put_IsVisible(TRUE);

            OAuthNewWindowHandler* handler = new OAuthNewWindowHandler();
            EventRegistrationToken token{};
            const HRESULT eventResult =
                bridge->oauthWebView_->add_NewWindowRequested(handler, &token);
            handler->Release();
            if (FAILED(eventResult)) {
                bridge->failOAuthWindow();
                return S_OK;
            }
            if (!bridge->pendingOAuthUrl_.empty()) {
                bridge->oauthWebView_->Navigate(bridge->pendingOAuthUrl_.c_str());
                bridge->pendingOAuthUrl_.clear();
            }
            return S_OK;
        }
    };

    bool openOAuthWindow(const std::wstring& url) {
        if (!environment_ || url.empty()) return false;
        if (!oauthWindowClassRegistered_) {
            WNDCLASSW windowClass{};
            windowClass.lpfnWndProc = oauthWindowProc;
            windowClass.hInstance = GetModuleHandleW(nullptr);
            windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
            windowClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
            windowClass.lpszClassName = L"LANChatCPOAuthWindow";
            if (!RegisterClassW(&windowClass) &&
                GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
            oauthWindowClassRegistered_ = true;
        }
        pendingOAuthUrl_ = url;
        if (oauthWindow_) {
            ShowWindow(oauthWindow_, SW_SHOWNORMAL);
            SetForegroundWindow(oauthWindow_);
            if (oauthWebView_) {
                oauthWebView_->Navigate(pendingOAuthUrl_.c_str());
                pendingOAuthUrl_.clear();
            }
            return true;
        }
        HWND window = CreateWindowExW(
            0, L"LANChatCPOAuthWindow", L"LANChat - CP OAuth",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 560, 760,
            hwnd_, nullptr, GetModuleHandleW(nullptr), this);
        if (!window) return false;
        ShowWindow(window, SW_SHOWNORMAL);
        UpdateWindow(window);
        OAuthControllerHandler* handler = new OAuthControllerHandler(this, window);
        const HRESULT result = environment_->CreateCoreWebView2Controller(window, handler);
        handler->Release();
        if (FAILED(result)) {
            destroyOAuthWindow();
            return false;
        }
        return true;
    }

    void failOAuthWindow() {
        destroyOAuthWindow();
        if (hwnd_) PostMessageW(hwnd_, WM_APP + 5, 0, 0);
    }

    void destroyOAuthWindow() {
        HWND window = oauthWindow_;
        oauthWindow_ = nullptr;
        pendingOAuthUrl_.clear();
        if (oauthController_) {
            oauthController_->Close();
            oauthController_->Release();
            oauthController_ = nullptr;
        }
        if (oauthWebView_) {
            oauthWebView_->Release();
            oauthWebView_ = nullptr;
        }
        if (window && IsWindow(window)) DestroyWindow(window);
    }

    static LRESULT CALLBACK oauthWindowProc(
        HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        WebChatBridge* bridge = reinterpret_cast<WebChatBridge*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            bridge = static_cast<WebChatBridge*>(creation->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(bridge));
            if (bridge) bridge->oauthWindow_ = window;
        }
        if (message == WM_CLOSE && bridge) {
            if (bridge->hwnd_) PostMessageW(bridge->hwnd_, WM_APP + 5, 0, 0);
            bridge->destroyOAuthWindow();
            return 0;
        }
        if (message == WM_SIZE && bridge && bridge->oauthController_) {
            RECT bounds{};
            GetClientRect(window, &bounds);
            bridge->oauthController_->put_Bounds(bounds);
            return 0;
        }
        if (message == WM_DESTROY && bridge && bridge->oauthWindow_ == window) {
            bridge->oauthWindow_ = nullptr;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    HWND hwnd_ = nullptr;
    std::wstring startUrl_;
    std::wstring webRootDir_;
    ICoreWebView2Environment* environment_ = nullptr;
    ICoreWebView2Controller* controller_ = nullptr;
    ICoreWebView2* webview_ = nullptr;
    HWND oauthWindow_ = nullptr;
    ICoreWebView2Controller* oauthController_ = nullptr;
    ICoreWebView2* oauthWebView_ = nullptr;
    std::wstring pendingOAuthUrl_;
    bool oauthWindowClassRegistered_ = false;
    std::atomic<bool> ready_{false};
};  