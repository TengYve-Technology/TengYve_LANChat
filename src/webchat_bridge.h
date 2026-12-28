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

    HWND hwnd_ = nullptr;
    std::wstring startUrl_;
    std::wstring webRootDir_;
    ICoreWebView2Controller* controller_ = nullptr;
    ICoreWebView2* webview_ = nullptr;
    std::atomic<bool> ready_{false};
};  