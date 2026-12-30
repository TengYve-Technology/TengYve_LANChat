/*
#include "discovery.h"
#include "crypto.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>

#include <atomic>
#include <cstdio>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

static std::atomic<bool> g_running{true};
static std::mutex g_peersMutex;
static std::unordered_map<SOCKET, std::string> g_peers;
static std::mutex g_sendMutex;

struct PeerSession {
    SOCKET sock = INVALID_SOCKET;
    std::string ip;
    std::array<unsigned char, crypto_ns::KEY_BYTES> sessionKey{};
};
static std::unordered_map<SOCKET, std::shared_ptr<PeerSession>> g_sessions;

static bool recvAll(SOCKET s, void* buf, int len) {
    char* p = static_cast<char*>(buf);
    int got = 0;
    while (got < len) {
        int n = recv(s, p + got, len - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}

static bool sendAll(SOCKET s, const void* buf, int len) {
    const char* p = static_cast<const char*>(buf);
    int sent = 0;
    while (sent < len) {
        int n = send(s, p + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

static bool sendFrame(SOCKET s, uint8_t type,
                      const unsigned char* payload, size_t len) {
    if (len > (1u << 20)) return false;
    std::lock_guard<std::mutex> lk(g_sendMutex);
    uint32_t netLen = htonl(static_cast<uint32_t>(len + 1));
    if (!sendAll(s, &netLen, 4)) return false;
    if (!sendAll(s, &type, 1)) return false;
    if (len && !sendAll(s, payload, static_cast<int>(len))) return false;
    return true;
}

static bool recvFrame(SOCKET s, uint8_t& type, std::vector<unsigned char>& payload) {
    uint32_t netLen = 0;
    if (!recvAll(s, &netLen, 4)) return false;
    uint32_t len = ntohl(netLen);
    if (len == 0 || len > (1u << 20)) return false;

    if (!recvAll(s, &type, 1)) return false;
    payload.resize(len - 1);
    if (!payload.empty() && !recvAll(s, payload.data(), static_cast<int>(payload.size())))
        return false;
    return true;
}

static bool doHandshake(SOCKET s, bool isServer,
                        std::array<unsigned char, crypto_ns::KEY_BYTES>& outKey) {
    try {
        auto kp = crypto_ns::generateKeyPair();

        if (!sendAll(s, kp.publicKey.data(), crypto_ns::PUB_BYTES)) return false;

        unsigned char peerPub[crypto_ns::PUB_BYTES];
        if (!recvAll(s, peerPub, crypto_ns::PUB_BYTES)) return false;

        outKey = crypto_ns::deriveSessionKey(kp, peerPub, isServer);
        return true;
    } catch (const std::exception& e) {
        printf("[crypto] handshake failed: %s\n", e.what());
        return false;
    }
}

static void readerLoop(std::shared_ptr<PeerSession> session) {
    SOCKET s = session->sock;
    std::vector<unsigned char> payload;

    while (g_running.load()) {
        uint8_t type = 0;
        if (!recvFrame(s, type, payload)) break;

        if (type != 0x10) {
            printf("[%s] unknown frame type %u\n", session->ip.c_str(), type);
            continue;
        }

        try {
            std::string plain = crypto_ns::decryptToString(
                session->sessionKey, payload.data(), payload.size());
            printf("[%s] %s\n", session->ip.c_str(), plain.c_str());
        } catch (const std::exception& e) {
            printf("[%s] decrypt failed: %s\n", session->ip.c_str(), e.what());
            break; 
        }
    }

    printf("[%s] disconnected\n", session->ip.c_str());
    closesocket(s);
    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        g_peers.erase(s);
        g_sessions.erase(s);
    }
    pushStateToJs();
}

static void registerSession(SOCKET s, const std::string& ip,
                            const std::array<unsigned char, crypto_ns::KEY_BYTES>& key) {
    auto session = std::make_shared<PeerSession>();
    session->sock = s;
    session->ip = ip;
    session->sessionKey = key;

    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        g_peers[s] = ip;
        g_sessions[s] = session;
    }
    std::thread(readerLoop, session).detach();
    auto cipher = crypto_ns::encryptString(key, "hello from " + ip);
    sendFrame(s, 0x10, cipher.data(), cipher.size());
    printf("[test] sent encrypted hello to %s\n", ip.c_str());
}

int main() {
    SetConsoleOutputCP(CP_UTF8);

    if (!crypto_ns::init()) {
        printf("[crypto] sodium_init failed\n");
        return 1;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        printf("[net] WSAStartup failed\n");
        return 1;
    }

    const int TCP_PORT = 45676;

    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET) { printf("[net] socket failed\n"); return 1; }

    int opt = 1;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<u_short>(TCP_PORT));

    if (bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
        printf("[net] bind/listen %d failed: %d\n", TCP_PORT, WSAGetLastError());
        closesocket(listenSock);
        return 1;
    }

    discovery_ns::set_name("TEST");
    discovery_ns::start(TCP_PORT);
    discovery_ns::set_listening(true);

    std::thread acceptThread([listenSock] {
        while (g_running.load()) {
            sockaddr_in peer{};
            int plen = sizeof(peer);
            SOCKET s = accept(listenSock, reinterpret_cast<sockaddr*>(&peer), &plen);
            if (s == INVALID_SOCKET) {
                if (!g_running.load()) break;
                Sleep(50);
                continue;
            }

            char ip[64];
            inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
            printf("[accept] %s\n", ip);

            std::array<unsigned char, crypto_ns::KEY_BYTES> key{};
            if (!doHandshake(s, true, key)) {
                closesocket(s);
                continue;
            }
            registerSession(s, ip, key);
        }
    });

    std::unordered_map<std::string, ULONGLONG> lastTry;

    while (g_running.load()) {
        auto devices = discovery_ns::get_devices();
        ULONGLONG now = GetTickCount64();

        for (const auto& d : devices) {
            auto it = lastTry.find(d.id);
            if (it != lastTry.end() && now - it->second < 5000) continue;

            bool alreadyConnected = false;
            {
                std::lock_guard<std::mutex> lk(g_peersMutex);
                for (const auto& kv : g_peers) {
                    if (kv.second == d.ip) { alreadyConnected = true; break; }
                }
            }
            if (alreadyConnected) continue;

            lastTry[d.id] = now;

            SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s == INVALID_SOCKET) continue;

            sockaddr_in dst{};
            dst.sin_family = AF_INET;
            dst.sin_port = htons(static_cast<u_short>(d.port));
            inet_pton(AF_INET, d.ip.c_str(), &dst.sin_addr);

            if (connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == 0) {
                printf("[connect] %s:%d ok\n", d.ip.c_str(), d.port);

                std::array<unsigned char, crypto_ns::KEY_BYTES> key{};
                if (!doHandshake(s, false, key)) {
                    closesocket(s);
                    continue;
                }
                registerSession(s, d.ip, key);
            } else {
                closesocket(s);
            }
        }

        Sleep(1000);
    }

    g_running.store(false);
    discovery_ns::set_listening(false);
    discovery_ns::stop();

    if (acceptThread.joinable()) acceptThread.join();
    closesocket(listenSock);
    WSACleanup();
    return 0;
}
*/
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <sddl.h>
#include <winhttp.h>
#include <bcrypt.h>

#include "discovery.h"
#include "crypto.h"
#include "version.h"
#include "webchat_bridge.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shlwapi.lib")

static std::atomic<bool> g_running{true};
static HANDLE g_singleInstanceMutex = nullptr;
static std::mutex g_peersMutex;
static std::unordered_map<SOCKET, std::string> g_peers;
static std::mutex g_sendMutex;
static std::mutex g_statePushMutex;
static std::string g_lastStateJson;
static std::mutex g_retractableMessagesMutex;
static std::unordered_map<std::string, std::chrono::steady_clock::time_point>
    g_retractableMessages;

struct PeerSession {
    SOCKET sock = INVALID_SOCKET;
    std::string ip;
    std::string name;
    std::string id;
    std::string version;
    int port = 45679;
    std::array<unsigned char, crypto_ns::KEY_BYTES> rxKey{};
    std::array<unsigned char, crypto_ns::KEY_BYTES> txKey{};
};
static std::unordered_map<SOCKET, std::shared_ptr<PeerSession>> g_sessions;

static std::mutex g_uiMutex;
static std::string g_displayName = "User";

static WebChatBridge g_bridge;
static std::atomic<HWND> g_hwnd{nullptr};
static std::atomic<bool> g_appLocked{false};
static std::atomic<bool> g_appLockEnabled{false};
static std::atomic<bool> g_networkStarted{false};
static std::atomic<int> g_pendingDiscoveryConnects{0};
static constexpr int MAX_PENDING_DISCOVERY_CONNECTS = 4;
static bool g_appLockConfigError = false;
static std::string g_appLockHash;
static std::mutex g_historyPersistMutex;
static std::atomic<bool> g_updateCheckRunning{false};
static std::atomic<bool> g_cpoauthRunning{false};
static std::atomic<bool> g_cpoauthCancelled{false};
struct LuoguAwardInfo {
    uint64_t ccfLevel = 0;
    bool hasAwards = false;
};
static std::mutex g_luoguAwardMutex;
static std::unordered_map<std::string, LuoguAwardInfo> g_luoguAwardCache;
static std::unordered_set<std::string> g_luoguAwardPending;
static constexpr char CPOAUTH_CLIENT_ID[] = "b1f91ca0-ab2e-4ab2-abe9-23905eb26744";
static SOCKET g_listenSock = INVALID_SOCKET;
static std::thread g_acceptThread;

static std::atomic<bool> g_desktopNotificationsEnabled{true};
static std::mutex g_chatNotificationMutex;
static std::unordered_set<std::string> g_mutedChatNotifications;
static constexpr UINT WM_APP_NATIVE_NOTIFICATION = WM_APP + 2;
static constexpr UINT_PTR DESKTOP_NOTIFICATION_TIMER = 20;
static constexpr UINT_PTR TOAST_ANIMATION_TIMER = 1;
static constexpr ULONGLONG DESKTOP_NOTIFICATION_COOLDOWN_MS = 3500;
static HWND g_toastWindow = nullptr;
static ICoreWebView2Environment* g_toastEnvironment = nullptr;
static ICoreWebView2Controller* g_toastController = nullptr;
static ICoreWebView2* g_toastWebView = nullptr;
static bool g_toastPageReady = false;
static bool g_toastEnvironmentRequested = false;
static bool g_toastPendingDisplay = false;
static bool g_toastWindowClassRegistered = false;
static std::string g_notificationPosition = "top-right";
static std::string g_notificationTheme = "system";
static std::atomic<int> g_animationSpeedPercent{100};
static bool g_toastFallbackDismissStarted = false;

static UINT toastHideFallbackMs() {
    const int speed = g_animationSpeedPercent.load();
    return static_cast<UINT>((26000 + speed - 1) / speed);
}
static bool isValidNotificationPosition(const std::string& position) {
    return position == "top-left" || position == "top-center" ||
           position == "top-right" || position == "bottom-left" ||
           position == "bottom-center" || position == "bottom-right";
}
static bool isValidNotificationTheme(const std::string& theme) {
    return theme == "system" || theme == "light" || theme == "dark";
}
static std::string g_toastTitle;
static std::string g_toastBody;
static int g_pendingNotificationCount = 0;
static std::string g_pendingNotificationTitle;
static std::string g_pendingNotificationBody;
static bool g_pendingNotificationForce = false;
static ULONGLONG g_lastNotificationTick = 0;
static int g_toastX = 0;
static int g_toastTargetY = 0;
static int g_toastWidth = 344;
static int g_toastHeight = 50;
static std::wstring getExeDirW();
static LRESULT CALLBACK toastWndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
static bool applyToastWindowRegion(HWND window);
static bool startNetworking();
static void sendAppLockState();
static bool loadAppLock();
static bool persistAppLock(const std::string& hash);
static bool verifyAppPassword(std::string password);
static bool persistChatHistory(const std::string& json);
static void sendChatHistory();

struct NativeNotification {
    std::string title;
    std::string body;
    std::string chatKey;
    bool force = false;
};

struct IncomingBubbleProfile {
    std::string extension;
    std::vector<unsigned char> data;
    std::vector<bool> receivedChunks;
    size_t receivedBytes = 0;
    std::chrono::steady_clock::time_point createdAt;
};
static std::mutex g_bubbleTransferMutex;
static std::unordered_map<std::string, IncomingBubbleProfile> g_incomingBubbleProfiles;
static std::mutex g_bubbleSendMutex;
static std::atomic<uint64_t> g_bubbleTransferSequence{1};

static std::string jsonEscape(const std::string& s);
static std::wstring utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                   static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return L"New message";
    std::wstring result(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), &result[0], size);
    return result;
}

static std::string truncateUtf8(const std::string& value, size_t maxBytes) {
    std::string result = value.substr(0, maxBytes);
    while (!result.empty() &&
           MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, result.data(),
                               static_cast<int>(result.size()), nullptr, 0) <= 0) {
        result.pop_back();
    }
    return result;
}

static std::string jsString(const std::string& value) {
    return "\"" + jsonEscape(value) + "\"";
}

static std::string toastHtml() {
    return R"HTML(<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><style>
*{box-sizing:border-box}
:root{color-scheme:dark;--glass-surface:rgba(30,28,36,.92);--glass-border:rgba(255,255,255,.30);--on-glass:#fff;--on-glass-variant:rgba(255,255,255,.90);--accent:#d0bcff;--glass-highlight:rgba(255,255,255,.20);--toast-enter-duration:240ms;--toast-leave-duration:230ms}
:root[data-theme="light"]{color-scheme:light;--glass-surface:rgba(250,248,255,.94);--glass-border:rgba(73,69,79,.20);--on-glass:#1d1b20;--on-glass-variant:#49454f;--accent:#6750a4;--glass-highlight:rgba(255,255,255,.75)}
:root[data-theme="dark"]{color-scheme:dark}
@media(prefers-color-scheme:light){:root:not([data-theme]){color-scheme:light;--glass-surface:rgba(250,248,255,.94);--glass-border:rgba(73,69,79,.20);--on-glass:#1d1b20;--on-glass-variant:#49454f;--accent:#6750a4;--glass-highlight:rgba(255,255,255,.75)}}
html,body{width:100%;height:100%;margin:0;overflow:hidden;background:transparent;font:14px "Segoe UI",sans-serif;color:var(--on-glass);clip-path:inset(0 round 999px)}
.card{width:calc(100% - 4px);height:calc(100% - 4px);margin:2px;display:flex;align-items:center;gap:10px;padding:0 8px 0 14px;border:1px solid var(--glass-border);border-radius:999px;background:var(--glass-surface);-webkit-backdrop-filter:blur(30px) saturate(170%);backdrop-filter:blur(30px) saturate(170%);box-shadow:inset 0 1px var(--glass-highlight),inset 0 -1px rgba(0,0,0,.08);opacity:0;transform:translateY(-9px) scale(.985);will-change:opacity,transform}
.card.show{animation:enter var(--toast-enter-duration) cubic-bezier(.2,0,0,1) forwards}.card.hide{animation:leave var(--toast-leave-duration) cubic-bezier(.2,0,0,1) forwards}
.card[data-edge="bottom"]{transform:translateY(9px) scale(.985)}
.card[data-edge="bottom"].show{animation:enter-bottom var(--toast-enter-duration) cubic-bezier(.2,0,0,1) forwards}.card[data-edge="bottom"].hide{animation:leave-bottom var(--toast-leave-duration) cubic-bezier(.2,0,0,1) forwards}
.dot{width:7px;height:7px;flex:none;border-radius:50%;background:var(--accent);box-shadow:0 0 10px color-mix(in srgb,var(--accent) 72%,transparent)}
.title{max-width:92px;flex:none;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;font-weight:600;line-height:20px}
.body{min-width:0;flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;color:var(--on-glass-variant);line-height:20px}
.close{display:grid;place-items:center;width:30px;height:30px;flex:none;padding:0;border:0;border-radius:50%;background:transparent;color:var(--on-glass-variant);font:20px/1 "Segoe UI",sans-serif;cursor:pointer}
.close:hover{background:rgba(128,128,128,.16);color:var(--on-glass)}
@keyframes enter{from{opacity:0;transform:translateY(-9px) scale(.985)}to{opacity:1;transform:translateY(0) scale(1)}}
@keyframes leave{from{opacity:1;transform:translateY(0) scale(1)}to{opacity:0;transform:translateY(-7px) scale(.985)}}
@keyframes enter-bottom{from{opacity:0;transform:translateY(9px) scale(.985)}to{opacity:1;transform:translateY(0) scale(1)}}
@keyframes leave-bottom{from{opacity:1;transform:translateY(0) scale(1)}to{opacity:0;transform:translateY(7px) scale(.985)}}
@media(prefers-reduced-motion:reduce){.card.show,.card.hide{animation-duration:1ms}}
</style></head><body><div class="card" id="card" role="status" aria-live="polite"><span class="dot"></span><strong class="title" id="title"></strong><span class="body" id="body"></span><button class="close" id="close" aria-label="关闭">×</button></div><script>
const card=document.getElementById("card"),title=document.getElementById("title"),body=document.getElementById("body");let timer=0;
function post(value){if(window.chrome&&window.chrome.webview)window.chrome.webview.postMessage(value)}
window.setTheme=theme=>{if(theme==="light"||theme==="dark")document.documentElement.dataset.theme=theme;else document.documentElement.removeAttribute("data-theme")};
window.setAnimationSpeed=value=>{const speed=Math.max(50,Math.min(200,Number(value)||100));document.documentElement.style.setProperty("--toast-enter-duration",`${24000/speed}ms`);document.documentElement.style.setProperty("--toast-leave-duration",`${23000/speed}ms`)};
window.showNotice=(t,b,edge,theme,speed)=>{clearTimeout(timer);window.setAnimationSpeed(speed);window.setTheme(theme);title.textContent=t;body.textContent=b;card.dataset.edge=edge;card.classList.remove("hide","show");void card.offsetWidth;card.classList.add("show");timer=setTimeout(window.hideNotice,4400)};
window.hideNotice=()=>{clearTimeout(timer);if(card.classList.contains("hide"))return;card.classList.remove("show");card.classList.add("hide")};
card.addEventListener("animationend",event=>{if(event.target===card&&card.classList.contains("hide")){card.classList.remove("hide");post("dismiss")}});
document.getElementById("close").addEventListener("click",event=>{event.stopPropagation();window.hideNotice()});
card.addEventListener("click",event=>{if(event.target.id!=="close"){post("open");window.hideNotice()}});
</script></body></html>)HTML";
}

static void displayToastNow() {
    if (!g_toastWindow || !g_toastController || !g_toastWebView || !g_toastPageReady) return;
    g_toastPendingDisplay = false;
    g_toastFallbackDismissStarted = false;
    RECT bounds{0, 0, g_toastWidth, g_toastHeight};
    g_toastController->put_Bounds(bounds);
    g_toastController->put_IsVisible(FALSE);
    if (!SetWindowPos(g_toastWindow, HWND_TOPMOST, g_toastX, g_toastTargetY,
                      g_toastWidth, g_toastHeight,
                      SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW)) {
        printf("[notification] window positioning failed: %lu\n", GetLastError());
        fflush(stdout);
        return;
    }
    if (!applyToastWindowRegion(g_toastWindow)) {
        printf("[notification] rounded window region update failed: %lu\n", GetLastError());
        fflush(stdout);
    }
    g_toastController->put_IsVisible(TRUE);
    const std::string script = "window.showNotice(" + jsString(g_toastTitle) + "," +
                               jsString(g_toastBody) + "," +
                               jsString(g_notificationPosition.rfind("bottom-", 0) == 0
                                            ? "bottom" : "top") + "," +
                               jsString(g_notificationTheme) + "," +
                               std::to_string(g_animationSpeedPercent.load()) + ")";
    g_toastWebView->ExecuteScript(utf8ToWide(script).c_str(), nullptr);
    SetTimer(g_toastWindow, TOAST_ANIMATION_TIMER, 5200, nullptr);
}

static void initializeToastController();

static bool applyToastWindowRegion(HWND window) {
    HRGN roundedRegion = CreateRoundRectRgn(
        0, 0, g_toastWidth + 1, g_toastHeight + 1, g_toastHeight, g_toastHeight);
    if (!roundedRegion) return false;
    if (!SetWindowRgn(window, roundedRegion, TRUE)) {
        DeleteObject(roundedRegion);
        return false;
    }
    return true;
}

static bool ensureToastWindow() {
    if (!g_toastWindowClassRegistered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = toastWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"LanChatDesktopNotification";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            printf("[notification] window class registration failed: %lu\n", GetLastError());
            fflush(stdout);
            return false;
        }
        g_toastWindowClassRegistered = true;
    }

    if (g_toastWindow) return true;
    g_toastWindow = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"LanChatDesktopNotification", L"", WS_POPUP,
        0, 0, g_toastWidth, g_toastHeight,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_toastWindow) {
        printf("[notification] popup creation failed: %lu\n", GetLastError());
        fflush(stdout);
        return false;
    }
    if (!applyToastWindowRegion(g_toastWindow)) {
        printf("[notification] rounded window region setup failed: %lu\n", GetLastError());
        fflush(stdout);
    }
    return true;
}

static void updateToastPosition() {
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    HMONITOR monitor = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
    const bool hasMonitor = GetMonitorInfoW(monitor, &monitorInfo) != FALSE;
    const int left = hasMonitor ? monitorInfo.rcWork.left : 0;
    const int top = hasMonitor ? monitorInfo.rcWork.top : 0;
    const int right = hasMonitor ? monitorInfo.rcWork.right : GetSystemMetrics(SM_CXSCREEN);
    const int bottom = hasMonitor ? monitorInfo.rcWork.bottom : GetSystemMetrics(SM_CYSCREEN);
    const int workWidth = right - left;
    g_toastWidth = std::max(1, std::min(344, workWidth - 24));
    g_toastHeight = 50;
    const bool leftAligned = g_notificationPosition == "top-left" ||
                             g_notificationPosition == "bottom-left";
    const bool rightAligned = g_notificationPosition == "top-right" ||
                              g_notificationPosition == "bottom-right";
    const bool bottomAligned = g_notificationPosition.rfind("bottom-", 0) == 0;
    if (leftAligned) g_toastX = left + 12;
    else if (rightAligned) g_toastX = right - g_toastWidth - 12;
    else g_toastX = left + (workWidth - g_toastWidth) / 2;
    g_toastTargetY = bottomAligned
        ? bottom - g_toastHeight - 12
        : top + 12;
    if (g_toastTargetY < top) g_toastTargetY = top;
    if (g_toastTargetY + g_toastHeight > bottom) {
        g_toastTargetY = std::max(top, bottom - g_toastHeight);
    }
}

static void prepareDesktopToast() {
    if (!ensureToastWindow()) return;
    initializeToastController();
}

static void showDesktopToast(const std::string& title, const std::string& body) {
    g_toastTitle = title.empty() ? "LAN Chat" : truncateUtf8(title, 80);
    g_toastBody = truncateUtf8(body, 220);
    updateToastPosition();
    if (!ensureToastWindow()) return;
    g_toastPendingDisplay = true;
    if (g_toastController) {
        RECT bounds{0, 0, g_toastWidth, g_toastHeight};
        g_toastController->put_Bounds(bounds);
    }
    if (g_toastPageReady) displayToastNow();
    else initializeToastController();
}

static void hideToastWindowNow(HWND window) {
    KillTimer(window, TOAST_ANIMATION_TIMER);
    g_toastFallbackDismissStarted = false;
    if (g_toastController) g_toastController->put_IsVisible(FALSE);
    ShowWindow(window, SW_HIDE);
}

static void requestToastDismiss(HWND window) {
    KillTimer(window, TOAST_ANIMATION_TIMER);
    if (g_toastWebView && g_toastPageReady) {
        g_toastFallbackDismissStarted = true;
        g_toastWebView->ExecuteScript(L"window.hideNotice()", nullptr);
        SetTimer(window, TOAST_ANIMATION_TIMER, toastHideFallbackMs(), nullptr);
    } else {
        hideToastWindowNow(window);
    }
}

struct ToastWebMessageHandler : ICoreWebView2WebMessageReceivedEventHandler {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (iid == IID_IUnknown || iid == IID_ICoreWebView2WebMessageReceivedEventHandler) {
            *object = this; AddRef(); return S_OK;
        }
        *object = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&refs);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) override {
        LPWSTR message = nullptr;
        if (SUCCEEDED(args->TryGetWebMessageAsString(&message)) && message) {
            const std::wstring value(message);
            CoTaskMemFree(message);
            if (value == L"dismiss") hideToastWindowNow(g_toastWindow);
            else if (value == L"open") {
                if (g_hwnd && IsWindow(g_hwnd)) {
                    ShowWindow(g_hwnd, SW_RESTORE);
                    SetForegroundWindow(g_hwnd);
                }
                requestToastDismiss(g_toastWindow);
            }
        }
        return S_OK;
    }
};

struct ToastNavigationHandler : ICoreWebView2NavigationCompletedEventHandler {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (iid == IID_IUnknown || iid == IID_ICoreWebView2NavigationCompletedEventHandler) {
            *object = this; AddRef(); return S_OK;
        }
        *object = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&refs);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) override {
        g_toastPageReady = true;
        if (g_toastPendingDisplay) displayToastNow();
        return S_OK;
    }
};

struct ToastControllerHandler : ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (iid == IID_IUnknown || iid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *object = this; AddRef(); return S_OK;
        }
        *object = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&refs);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
        if (FAILED(result) || !controller) {
            printf("[notification] WebView2 controller creation failed: 0x%08lx\n", result);
            fflush(stdout);
            return S_OK;
        }
        g_toastController = controller;
        controller->AddRef();
        RECT bounds{0, 0, g_toastWidth, g_toastHeight};
        controller->put_Bounds(bounds);
        controller->put_IsVisible(FALSE);
        ICoreWebView2Controller2* transparentController = nullptr;
        if (SUCCEEDED(controller->QueryInterface(
                IID_ICoreWebView2Controller2,
                reinterpret_cast<void**>(&transparentController)))) {
            COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
            transparentController->put_DefaultBackgroundColor(transparent);
            transparentController->Release();
        }
        controller->get_CoreWebView2(&g_toastWebView);
        if (!g_toastWebView) return S_OK;
        ToastWebMessageHandler* messageHandler = new ToastWebMessageHandler();
        EventRegistrationToken messageToken{};
        g_toastWebView->add_WebMessageReceived(messageHandler, &messageToken);
        messageHandler->Release();
        ToastNavigationHandler* navigationHandler = new ToastNavigationHandler();
        EventRegistrationToken navigationToken{};
        g_toastWebView->add_NavigationCompleted(navigationHandler, &navigationToken);
        navigationHandler->Release();
        g_toastWebView->NavigateToString(utf8ToWide(toastHtml()).c_str());
        return S_OK;
    }
};

struct ToastEnvironmentHandler : ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (iid == IID_IUnknown || iid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *object = this; AddRef(); return S_OK;
        }
        *object = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&refs);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* environment) override {
        if (FAILED(result) || !environment) {
            g_toastEnvironmentRequested = false;
            printf("[notification] WebView2 environment creation failed: 0x%08lx\n", result);
            fflush(stdout);
            return S_OK;
        }
        g_toastEnvironment = environment;
        environment->AddRef();
        ToastControllerHandler* controllerHandler = new ToastControllerHandler();
        HRESULT createResult = environment->CreateCoreWebView2Controller(g_toastWindow, controllerHandler);
        controllerHandler->Release();
        if (FAILED(createResult)) {
            printf("[notification] WebView2 controller request failed: 0x%08lx\n", createResult);
            fflush(stdout);
        }
        return S_OK;
    }
};

static void initializeToastController() {
    if (g_toastEnvironment || g_toastEnvironmentRequested || !g_toastWindow) return;
    HMODULE loader = LoadLibraryW(L"WebView2Loader.dll");
    if (!loader) {
        printf("[notification] WebView2Loader.dll missing; toast cannot be rendered\n");
        fflush(stdout);
        return;
    }
    using CreateEnvironment = HRESULT (STDAPICALLTYPE*)(
        PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
    auto create = reinterpret_cast<CreateEnvironment>(
        GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions"));
    if (!create) {
        printf("[notification] WebView2 environment API missing\n");
        fflush(stdout);
        return;
    }
    g_toastEnvironmentRequested = true;
    ToastEnvironmentHandler* handler = new ToastEnvironmentHandler();
    const std::wstring userData = getExeDirW() + L"\\webview_toasts";
    HRESULT result = create(nullptr, userData.c_str(), nullptr, handler);
    handler->Release();
    if (FAILED(result)) {
        g_toastEnvironmentRequested = false;
        printf("[notification] WebView2 environment request failed: 0x%08lx\n", result);
        fflush(stdout);
    }
}

static LRESULT CALLBACK toastWndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_TIMER && wParam == TOAST_ANIMATION_TIMER) {
        if (!g_toastFallbackDismissStarted && g_toastWebView && g_toastPageReady) {
            g_toastFallbackDismissStarted = true;
            g_toastWebView->ExecuteScript(L"window.hideNotice()", nullptr);
            SetTimer(window, TOAST_ANIMATION_TIMER, toastHideFallbackMs(), nullptr);
            return 0;
        }
        hideToastWindowNow(window);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

static void showNextDesktopNotification(HWND window) {
    if ((!g_desktopNotificationsEnabled.load() && !g_pendingNotificationForce) ||
        g_appLocked.load()) {
        g_pendingNotificationCount = 0;
        g_pendingNotificationForce = false;
        KillTimer(window, DESKTOP_NOTIFICATION_TIMER);
        return;
    }
    if (g_pendingNotificationCount <= 0) return;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG elapsed = now - g_lastNotificationTick;
    if (g_lastNotificationTick && elapsed < DESKTOP_NOTIFICATION_COOLDOWN_MS) {
        SetTimer(window, DESKTOP_NOTIFICATION_TIMER,
                 static_cast<UINT>(DESKTOP_NOTIFICATION_COOLDOWN_MS - elapsed), nullptr);
        return;
    }

    std::string body = g_pendingNotificationBody;
    if (g_pendingNotificationCount > 1) {
        body = "收到 " + std::to_string(g_pendingNotificationCount) + " 条新消息 · " + body;
    }
    showDesktopToast(g_pendingNotificationTitle, body);
    g_lastNotificationTick = now;
    g_pendingNotificationCount = 0;
    g_pendingNotificationForce = false;
}

static bool isChatNotificationMuted(const std::string& chatKey) {
    if (chatKey.empty()) return false;
    std::lock_guard<std::mutex> lock(g_chatNotificationMutex);
    return g_mutedChatNotifications.find(chatKey) != g_mutedChatNotifications.end();
}

static void queueDesktopNotification(const std::string& title, const std::string& body,
                                     const std::string& chatKey, bool force = false) {
    if ((!g_desktopNotificationsEnabled.load() && !force) ||
        g_appLocked.load() || !g_hwnd) return;
    if (isChatNotificationMuted(chatKey)) return;
    auto* notice = new NativeNotification{title, body, chatKey, force};
    if (!PostMessageW(g_hwnd, WM_APP_NATIVE_NOTIFICATION, 0,
                      reinterpret_cast<LPARAM>(notice))) {
        delete notice;
    }
}

// ---------- 群组状态 ----------
struct Group {
    std::string groupId;
    std::string name;
    std::string description;
    std::string owner;              // 创建者 ip（本机则是 localIps[0]）
    bool isOwner = false;
    int epoch = 1;
    std::vector<std::string> members; // ip 列表
};
static std::mutex g_groupMutex;
static std::mutex g_groupPersistMutex;
static std::unordered_map<std::string, Group> g_groups;
static std::mutex g_blockedPeersMutex;
static std::unordered_set<std::string> g_blockedPeers;
static std::wstring getExeDirW();
static bool persistGroups();
static bool loadGroups();
static bool persistBlockedPeers();
static bool loadBlockedPeers();
static bool persistNotificationPreference(bool enabled);
static bool loadNotificationPreference();

static bool isPeerBlocked(const std::string& ip) {
    std::lock_guard<std::mutex> lock(g_blockedPeersMutex);
    return g_blockedPeers.find(ip) != g_blockedPeers.end();
}

static std::vector<std::string> blockedPeersSnapshot() {
    std::lock_guard<std::mutex> lock(g_blockedPeersMutex);
    return {g_blockedPeers.begin(), g_blockedPeers.end()};
}

struct PendingInvite {
    std::string inviteId;
    std::string groupId;
    std::string name;
    std::string inviter;
};
static std::unordered_map<std::string, PendingInvite> g_pendingInvites;
static std::unordered_map<std::string, std::string> g_inviteToGroup; // inviteId -> groupId

static constexpr uint64_t AUTO_ACCEPT_FILE_BYTES = 20ull * 1024 * 1024;
static constexpr uint64_t MAX_TRANSFER_BYTES = 1024ull * 1024 * 1024;
static constexpr size_t FILE_CHUNK_BYTES = 32 * 1024;
static constexpr size_t MAX_ACTIVE_TRANSFERS = 8;
static constexpr ULONGLONG FILE_OFFER_TIMEOUT_MS = 60 * 1000;
static constexpr ULONGLONG FILE_OFFER_RETENTION_MS = 30 * 60 * 1000;

struct IncomingFileTransfer {
    std::string fileId;
    std::string groupId;
    std::wstring name;
    uint64_t size = 0;
    size_t chunkCount = 0;
    size_t chunksReceived = 0;
    ULONGLONG lastActivity = 0;
    std::vector<bool> received;
    std::filesystem::path temporaryPath;
    std::filesystem::path finalPath;
    std::fstream stream;
};
struct IncomingFileOffer {
    std::string fileId;
    std::string groupId;
    std::string fileName;
    uint64_t size = 0;
    bool accepted = false;
    ULONGLONG expiresAt = 0;
};
struct OutgoingFileOffer {
    std::string fileId;
    std::string chatType;
    std::string chatId;
    std::string fileName;
    uint64_t size = 0;
    std::vector<std::string> targets;
    std::unordered_set<std::string> accepted;
    std::unordered_set<std::string> responded;
    bool ready = false;
    ULONGLONG expiresAt = 0;
};
static std::mutex g_fileTransferMutex;
static std::unordered_map<std::string, std::shared_ptr<IncomingFileTransfer>> g_incomingTransfers;
static std::unordered_map<std::string, IncomingFileOffer> g_incomingFileOffers;
static std::unordered_map<std::string, OutgoingFileOffer> g_outgoingFileOffers;
static std::unordered_set<std::string> g_failedOutgoingTransfers;

// ---------- 网络基础 ----------
static bool recvAll(SOCKET s, void* buf, int len) {
    char* p = static_cast<char*>(buf);
    int got = 0;
    while (got < len) {
        int n = recv(s, p + got, len - got, 0);
        if (n <= 0) return false;
        got += n;
    }
    return true;
}
static bool sendAll(SOCKET s, const void* buf, int len) {
    const char* p = static_cast<const char*>(buf);
    int sent = 0;
    while (sent < len) {
        int n = send(s, p + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}
static bool sendFrame(SOCKET s, uint8_t type,
                      const unsigned char* payload, size_t len) {
    if (len > (1u << 20)) return false;
    std::lock_guard<std::mutex> lk(g_sendMutex);
    uint32_t netLen = htonl(static_cast<uint32_t>(len + 1));
    if (!sendAll(s, &netLen, 4)) return false;
    if (!sendAll(s, &type, 1)) return false;
    if (len && !sendAll(s, payload, static_cast<int>(len))) return false;
    return true;
}
static bool recvFrame(SOCKET s, uint8_t& type, std::vector<unsigned char>& payload) {
    uint32_t netLen = 0;
    if (!recvAll(s, &netLen, 4)) return false;
    uint32_t len = ntohl(netLen);
    if (len == 0 || len > (1u << 20)) return false;
    if (!recvAll(s, &type, 1)) return false;
    payload.resize(len - 1);
    if (!payload.empty() && !recvAll(s, payload.data(), static_cast<int>(payload.size())))
        return false;
    return true;
}

static bool doHandshake(SOCKET s, bool isServer,
                        crypto_ns::SessionKeys& outKeys) {
    try {
        auto kp = crypto_ns::generateKeyPair();
        if (!sendAll(s, kp.publicKey.data(), crypto_ns::PUB_BYTES)) return false;
        unsigned char peerPub[crypto_ns::PUB_BYTES];
        if (!recvAll(s, peerPub, crypto_ns::PUB_BYTES)) return false;
        outKeys = crypto_ns::deriveSessionKeys(kp, peerPub, isServer);
        return true;
    } catch (const std::exception& e) {
        printf("[crypto] handshake failed: %s\n", e.what());
        fflush(stdout);
        return false;
    }
}

// ---------- JSON 工具 ----------
static std::string jsonEscape(const std::string& s) {
    std::string out; out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out.push_back((char)c);
        }
    }
    return out;
}
static std::string getStr(const std::string& json, const char* key) {
    auto p = json.find(std::string("\"") + key + "\"");
    if (p == std::string::npos) return {};
    p += std::strlen(key) + 2;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' ||
                               json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p++] != ':') return {};
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' ||
                               json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size() || json[p++] != '"') return {};

    std::string value;
    while (p < json.size()) {
        unsigned char c = static_cast<unsigned char>(json[p++]);
        if (c == '"') return value;
        if (c != '\\') {
            value.push_back(static_cast<char>(c));
            continue;
        }
        if (p >= json.size()) return {};
        switch (json[p++]) {
            case '"': value.push_back('"'); break;
            case '\\': value.push_back('\\'); break;
            case '/': value.push_back('/'); break;
            case 'b': value.push_back('\b'); break;
            case 'f': value.push_back('\f'); break;
            case 'n': value.push_back('\n'); break;
            case 'r': value.push_back('\r'); break;
            case 't': value.push_back('\t'); break;
            case 'u': {
                auto readCodeUnit = [&json, &p](uint32_t& codeUnit) {
                    if (p + 4 > json.size()) return false;
                    codeUnit = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char hex = json[p++];
                        codeUnit <<= 4;
                        if (hex >= '0' && hex <= '9') codeUnit |= hex - '0';
                        else if (hex >= 'a' && hex <= 'f') codeUnit |= hex - 'a' + 10;
                        else if (hex >= 'A' && hex <= 'F') codeUnit |= hex - 'A' + 10;
                        else return false;
                    }
                    return true;
                };
                uint32_t codePoint = 0;
                if (!readCodeUnit(codePoint)) return {};
                if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
                    if (p + 2 <= json.size() && json[p] == '\\' && json[p + 1] == 'u') {
                        p += 2;
                        uint32_t low = 0;
                        if (!readCodeUnit(low) || low < 0xdc00 || low > 0xdfff) return {};
                        codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + (low - 0xdc00);
                    } else {
                        return {};
                    }
                } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
                    return {};
                }
                if (codePoint <= 0x7f) value.push_back(static_cast<char>(codePoint));
                else if (codePoint <= 0x7ff) {
                    value.push_back(static_cast<char>(0xc0 | (codePoint >> 6)));
                    value.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
                } else if (codePoint <= 0xffff) {
                    value.push_back(static_cast<char>(0xe0 | (codePoint >> 12)));
                    value.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
                    value.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
                } else {
                    value.push_back(static_cast<char>(0xf0 | (codePoint >> 18)));
                    value.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3f)));
                    value.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3f)));
                    value.push_back(static_cast<char>(0x80 | (codePoint & 0x3f)));
                }
                break;
            }
            default: return {};
        }
    }
    return {};
}
static std::string getJsonObject(const std::string& json, const std::string& key) {
    const std::string token = "\"" + key + "\"";
    for (size_t position = 0; position < json.size();) {
        if (json[position] != '"') {
            ++position;
            continue;
        }
        const size_t stringStart = position++;
        bool escaped = false;
        while (position < json.size()) {
            const char ch = json[position++];
            if (!escaped && ch == '"') break;
            if (!escaped && ch == '\\') escaped = true;
            else escaped = false;
        }
        if (position > json.size() || json.substr(stringStart, position - stringStart) != token)
            continue;
        size_t valueStart = position;
        while (valueStart < json.size() &&
               std::isspace(static_cast<unsigned char>(json[valueStart]))) ++valueStart;
        if (valueStart >= json.size() || json[valueStart++] != ':') continue;
        while (valueStart < json.size() &&
               std::isspace(static_cast<unsigned char>(json[valueStart]))) ++valueStart;
        if (valueStart >= json.size() || json[valueStart] != '{') continue;

        size_t depth = 0;
        bool inString = false;
        escaped = false;
        for (size_t end = valueStart; end < json.size(); ++end) {
            const char ch = json[end];
            if (inString) {
                if (!escaped && ch == '"') inString = false;
                if (!escaped && ch == '\\') escaped = true;
                else escaped = false;
                continue;
            }
            if (ch == '"') inString = true;
            else if (ch == '{') ++depth;
            else if (ch == '}' && --depth == 0)
                return json.substr(valueStart, end - valueStart + 1);
        }
        return {};
    }
    return {};
}
static bool getBool(const std::string& json, const char* key) {
    std::string pat = std::string("\"") + key + "\":";
    auto p = json.find(pat);
    if (p == std::string::npos) return false;
    p += pat.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    return json.compare(p, 4, "true") == 0;
}
static bool hasKey(const std::string& json, const char* key) {
    return json.find(std::string("\"") + key + "\"") != std::string::npos;
}

static std::string findJsonObjectByStringField(const std::string& json,
                                               const std::string& key,
                                               const std::string& expected) {
    const std::string token = "\"" + key + "\"";
    size_t searchFrom = 0;
    while ((searchFrom = json.find(token, searchFrom)) != std::string::npos) {
        size_t objectStart = json.rfind('{', searchFrom);
        if (objectStart == std::string::npos) return {};
        size_t cursor = searchFrom + token.size();
        while (cursor < json.size() && std::isspace(static_cast<unsigned char>(json[cursor]))) ++cursor;
        if (cursor >= json.size() || json[cursor++] != ':') {
            searchFrom += token.size();
            continue;
        }
        while (cursor < json.size() && std::isspace(static_cast<unsigned char>(json[cursor]))) ++cursor;
        if (cursor >= json.size() || json[cursor++] != '"') {
            searchFrom += token.size();
            continue;
        }
        const size_t valueStart = cursor;
        bool escaped = false;
        while (cursor < json.size()) {
            const char ch = json[cursor];
            if (!escaped && ch == '"') break;
            if (!escaped && ch == '\\') escaped = true;
            else escaped = false;
            ++cursor;
        }
        if (cursor >= json.size()) return {};
        if (json.substr(valueStart, cursor - valueStart) != expected) {
            searchFrom += token.size();
            continue;
        }

        int depth = 0;
        bool inString = false;
        escaped = false;
        for (size_t end = objectStart; end < json.size(); ++end) {
            const char ch = json[end];
            if (inString) {
                if (!escaped && ch == '"') inString = false;
                if (!escaped && ch == '\\') escaped = true;
                else escaped = false;
                continue;
            }
            if (ch == '"') inString = true;
            else if (ch == '{') ++depth;
            else if (ch == '}' && --depth == 0) return json.substr(objectStart, end - objectStart + 1);
        }
        return {};
    }
    return {};
}

static bool parseVersion(const std::string& version, std::array<uint64_t, 3>& parts) {
    std::string value = version;
    if (!value.empty() && (value[0] == 'v' || value[0] == 'V')) value.erase(value.begin());
    parts = {0, 0, 0};
    size_t start = 0;
    for (size_t index = 0; index < parts.size(); ++index) {
        const size_t dot = value.find('.', start);
        const size_t end = dot == std::string::npos ? value.size() : dot;
        if (end == start) return false;
        uint64_t part = 0;
        for (size_t i = start; i < end; ++i) {
            const unsigned char ch = static_cast<unsigned char>(value[i]);
            if (!std::isdigit(ch) || part > (UINT64_MAX - (ch - '0')) / 10) return false;
            part = part * 10 + (ch - '0');
        }
        parts[index] = part;
        if (dot == std::string::npos) return index >= 1;
        start = dot + 1;
    }
    return false;
}

static int compareVersions(const std::array<uint64_t, 3>& left,
                           const std::array<uint64_t, 3>& right) {
    for (size_t i = 0; i < left.size(); ++i) {
        if (left[i] < right[i]) return -1;
        if (left[i] > right[i]) return 1;
    }
    return 0;
}

static std::string wideToUtf8(const std::wstring& value);

static bool isAllowedReleaseUrl(const std::string& url) {
    return url.rfind(
               "https://github.com/TengYve-Technology/TengYve_LANChat/releases/",
               0) == 0 ||
        url.rfind("https://tylanchatupdte.dpdns.org/", 0) == 0;
}

static std::string versionFromReleaseUrl(const std::string& url) {
    for (const char* marker : {"/releases/download/", "/releases/tag/"}) {
        const size_t markerPos = url.find(marker);
        if (markerPos == std::string::npos) continue;
        const size_t start = markerPos + std::strlen(marker);
        const size_t end = url.find_first_of("/?#", start);
        const std::string candidate = url.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        std::array<uint64_t, 3> parts{};
        if (parseVersion(candidate, parts)) return candidate;
    }
    return {};
}

static bool httpGet(const std::string& url, size_t maxBytes,
                    std::vector<unsigned char>& output, DWORD& statusCode,
                    std::string* failureReason = nullptr,
                    std::string* redirectUrl = nullptr,
                    const std::string* bearerToken = nullptr) {
    statusCode = 0;
    output.clear();
    if (failureReason) failureReason->clear();
    if (redirectUrl) redirectUrl->clear();
    auto fail = [&](const char* stage, DWORD error) {
        if (failureReason) {
            *failureReason = std::string(stage) + " (WinHTTP " +
                std::to_string(error) + ")";
        }
        return false;
    };
    const std::wstring wideUrl = utf8ToWide(url);
    if (wideUrl.empty()) return fail("URL 转换", ERROR_NO_UNICODE_TRANSLATION);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &parts)) {
        const DWORD error = GetLastError();
        return fail("WinHttpCrackUrl", error);
    }
    if (parts.nScheme != INTERNET_SCHEME_HTTPS ||
        !parts.lpszHostName || parts.dwHostNameLength == 0) {
        return fail("URL 协议或主机无效", ERROR_INVALID_PARAMETER);
    }

    const std::wstring agent = std::wstring(L"LANChat/") + utf8ToWide(LANCHAT_VERSION);
    HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        const DWORD error = GetLastError();
        return fail("WinHttpOpen", error);
    }
    if (!WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(session);
        return fail("WinHttpSetTimeouts", error);
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connection) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(session);
        return fail("WinHttpConnect", error);
    }
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpOpenRequest", error);
    }
    if (redirectUrl) {
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY,
                &redirectPolicy, sizeof(redirectPolicy))) {
            const DWORD error = GetLastError();
            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return fail("WinHttpSetOption redirect policy", error);
        }
    }
    std::wstring headers = L"Accept: application/json, text/plain, */*\r\n";
    if (bearerToken) {
        headers += L"Authorization: Bearer " + utf8ToWide(*bearerToken) + L"\r\n";
    }
    if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpSendRequest", error);
    }
    if (!WinHttpReceiveResponse(request, nullptr)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpReceiveResponse", error);
    }
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
            WINHTTP_NO_HEADER_INDEX)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpQueryHeaders", error);
    }
    if (redirectUrl && statusCode >= 300 && statusCode < 400) {
        DWORD locationSize = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
            WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &locationSize,
            WINHTTP_NO_HEADER_INDEX);
        const DWORD locationError = GetLastError();
        if (locationError == ERROR_INSUFFICIENT_BUFFER && locationSize >= sizeof(wchar_t)) {
            std::vector<wchar_t> location(locationSize / sizeof(wchar_t));
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                    WINHTTP_HEADER_NAME_BY_INDEX, location.data(), &locationSize,
                    WINHTTP_NO_HEADER_INDEX)) {
                *redirectUrl = wideToUtf8(std::wstring(location.data()));
            }
        }
    }
    bool ok = true;
    while (ok && statusCode == HTTP_STATUS_OK) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            const DWORD error = GetLastError();
            fail("WinHttpQueryDataAvailable", error);
            ok = false;
            break;
        }
        if (!available) break;
        if (available > maxBytes - output.size()) {
            fail("响应超过大小限制", ERROR_FILE_TOO_LARGE);
            ok = false;
            break;
        }
        const size_t offset = output.size();
        output.resize(offset + available);
        DWORD read = 0;
        if (!WinHttpReadData(request, output.data() + offset, available, &read)) {
            const DWORD error = GetLastError();
            fail("WinHttpReadData", error);
            ok = false;
            break;
        }
        if (read == 0) {
            fail("WinHttpReadData", ERROR_WINHTTP_CONNECTION_ERROR);
            ok = false;
            break;
        }
        output.resize(offset + read);
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

static std::string formUrlEncode(const std::string& value) {
    static const char digits[] = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
            ch == '.' || ch == '~') {
            encoded.push_back(static_cast<char>(ch));
        } else if (ch == ' ') {
            encoded.push_back('+');
        } else {
            encoded.push_back('%');
            encoded.push_back(digits[ch >> 4]);
            encoded.push_back(digits[ch & 0x0f]);
        }
    }
    return encoded;
}

static void clearSensitiveString(std::string& value) {
    if (!value.empty()) SecureZeroMemory(value.data(), value.size());
    value.clear();
}

static bool hexValue(char ch, unsigned char& value) {
    if (ch >= '0' && ch <= '9') value = static_cast<unsigned char>(ch - '0');
    else if (ch >= 'a' && ch <= 'f') value = static_cast<unsigned char>(ch - 'a' + 10);
    else if (ch >= 'A' && ch <= 'F') value = static_cast<unsigned char>(ch - 'A' + 10);
    else return false;
    return true;
}

static std::string urlDecode(const std::string& value) {
    std::string decoded;
    decoded.reserve(value.size());
    for (size_t index = 0; index < value.size(); ++index) {
        if (value[index] == '+') {
            decoded.push_back(' ');
        } else if (value[index] == '%') {
            unsigned char high = 0;
            unsigned char low = 0;
            if (index + 2 >= value.size() ||
                !hexValue(value[index + 1], high) ||
                !hexValue(value[index + 2], low)) return {};
            decoded.push_back(static_cast<char>((high << 4) | low));
            index += 2;
        } else {
            decoded.push_back(value[index]);
        }
    }
    return decoded;
}

static std::unordered_map<std::string, std::string> parseUrlQuery(
    const std::string& query) {
    std::unordered_map<std::string, std::string> values;
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const std::string part = query.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        const size_t separator = part.find('=');
        const std::string key = urlDecode(part.substr(0, separator));
        const std::string value = separator == std::string::npos
            ? std::string() : urlDecode(part.substr(separator + 1));
        if (!key.empty()) values[key] = value;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return values;
}

static std::string base64UrlEncode(const unsigned char* bytes, size_t length) {
    const size_t capacity = sodium_base64_ENCODED_LEN(
        length, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    std::vector<char> encoded(capacity);
    sodium_bin2base64(encoded.data(), encoded.size(), bytes, length,
                      sodium_base64_VARIANT_URLSAFE_NO_PADDING);
    return std::string(encoded.data());
}

static std::string randomOAuthValue(size_t byteCount) {
    const std::vector<unsigned char> bytes = crypto_ns::randomBytes(byteCount);
    return base64UrlEncode(bytes.data(), bytes.size());
}

static bool httpPostForm(const std::string& url, const std::string& form,
                         std::vector<unsigned char>& output, DWORD& statusCode,
                         std::string& failureReason) {
    output.clear();
    statusCode = 0;
    failureReason.clear();
    auto fail = [&](const char* stage, DWORD error) {
        failureReason = std::string(stage) + " (WinHTTP " + std::to_string(error) + ")";
        return false;
    };
    const std::wstring wideUrl = utf8ToWide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (wideUrl.empty() ||
        !WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.lpszHostName ||
        !parts.dwHostNameLength) {
        return fail("OAuth URL 无效", ERROR_INVALID_PARAMETER);
    }

    const std::wstring agent = std::wstring(L"LANChat/") + utf8ToWide(LANCHAT_VERSION);
    HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return fail("WinHttpOpen", GetLastError());
    if (!WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(session);
        return fail("WinHttpSetTimeouts", error);
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connection) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(session);
        return fail("WinHttpConnect", error);
    }
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    HINTERNET request = WinHttpOpenRequest(connection, L"POST", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("WinHttpOpenRequest", error);
    }
    const wchar_t* headers =
        L"Accept: application/json\r\nContent-Type: application/x-www-form-urlencoded\r\n";
    if (!WinHttpSendRequest(request, headers, static_cast<DWORD>(-1),
            form.empty() ? WINHTTP_NO_REQUEST_DATA :
                const_cast<char*>(form.data()),
            static_cast<DWORD>(form.size()), static_cast<DWORD>(form.size()), 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("OAuth token 请求失败", error);
    }
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
            WINHTTP_NO_HEADER_INDEX)) {
        const DWORD error = GetLastError();
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return fail("OAuth token 状态读取失败", error);
    }

    bool ok = true;
    while (ok) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            failureReason = "读取 OAuth token 响应失败（WinHTTP " +
                std::to_string(GetLastError()) + "）";
            ok = false;
            break;
        }
        if (!available) break;
        if (available > 1024 * 1024 - output.size()) {
            failureReason = "OAuth token 响应超过 1 MB";
            ok = false;
            break;
        }
        const size_t offset = output.size();
        output.resize(offset + available);
        DWORD readBytes = 0;
        if (!WinHttpReadData(request, output.data() + offset, available, &readBytes) ||
            !readBytes) {
            failureReason = "读取 OAuth token 响应失败（WinHTTP " +
                std::to_string(GetLastError()) + "）";
            ok = false;
            break;
        }
        output.resize(offset + readBytes);
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

static std::string getJsonScalar(const std::string& json, const char* key) {
    const std::string token = std::string("\"") + key + "\"";
    const size_t keyPosition = json.find(token);
    if (keyPosition == std::string::npos) return {};
    size_t valuePosition = keyPosition + token.size();
    while (valuePosition < json.size() &&
           std::isspace(static_cast<unsigned char>(json[valuePosition]))) ++valuePosition;
    if (valuePosition >= json.size() || json[valuePosition++] != ':') return {};
    while (valuePosition < json.size() &&
           std::isspace(static_cast<unsigned char>(json[valuePosition]))) ++valuePosition;
    if (valuePosition >= json.size()) return {};
    if (json[valuePosition] == '"') return getStr(json, key);
    const size_t start = valuePosition;
    while (valuePosition < json.size() &&
           std::isdigit(static_cast<unsigned char>(json[valuePosition]))) ++valuePosition;
    return json.substr(start, valuePosition - start);
}

static std::string getLinkedLuoguAccount(const std::string& userInfo) {
    std::string account = getJsonObject(userInfo, "luogu");
    for (const char* containerKey : {"links", "linked", "accounts", "linked_accounts"}) {
        if (!account.empty()) break;
        const std::string links = getJsonObject(userInfo, containerKey);
        account = getJsonObject(links, "luogu");
        if (!account.empty()) break;
        for (const char* key : {"platform", "provider", "site"}) {
            account = findJsonObjectByStringField(links, key, "luogu");
            if (account.empty()) account = findJsonObjectByStringField(links, key, "Luogu");
            if (!account.empty()) break;
        }
    }
    if (account.empty()) {
        for (const char* key : {"platform", "provider", "site"}) {
            account = findJsonObjectByStringField(userInfo, key, "luogu");
            if (account.empty()) account = findJsonObjectByStringField(userInfo, key, "Luogu");
            if (!account.empty()) break;
        }
    }
    return account;
}

static bool waitForOAuthCallback(const std::string& expectedState,
                                 std::string& code, std::string& failureReason,
                                 const std::function<bool()>& openOAuthWindow) {
    constexpr u_short CALLBACK_PORT = 45680;
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        failureReason = "无法创建 OAuth 回调监听器（" +
            std::to_string(WSAGetLastError()) + "）";
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(CALLBACK_PORT);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ==
            SOCKET_ERROR || listen(listener, 1) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(listener);
        failureReason = "OAuth 回调端口 45680 无法监听（" + std::to_string(error) +
            "）；请关闭占用该端口的程序后重试";
        return false;
    }
    if (!openOAuthWindow()) {
        closesocket(listener);
        failureReason = "无法打开 LANChat CP OAuth 授权窗口";
        return false;
    }
    const ULONGLONG deadline = GetTickCount64() + 600000;
    while (true) {
        if (g_cpoauthCancelled.load()) {
            closesocket(listener);
            failureReason = "CP OAuth 授权窗口已关闭";
            return false;
        }
        if (GetTickCount64() >= deadline) {
            closesocket(listener);
            g_bridge.requestCloseOAuthWindow();
            failureReason = "等待 CP OAuth 授权超时";
            return false;
        }
        fd_set readers;
        FD_ZERO(&readers);
        FD_SET(listener, &readers);
        timeval timeout{1, 0};
        const int ready = select(0, &readers, nullptr, nullptr, &timeout);
        if (ready > 0) break;
        if (ready == SOCKET_ERROR) {
            closesocket(listener);
            g_bridge.requestCloseOAuthWindow();
            failureReason = "等待 CP OAuth 回调失败（" +
                std::to_string(WSAGetLastError()) + "）";
            return false;
        }
    }
    SOCKET client = accept(listener, nullptr, nullptr);
    closesocket(listener);
    if (client == INVALID_SOCKET) {
        g_bridge.requestCloseOAuthWindow();
        failureReason = "无法接收 CP OAuth 回调（" +
            std::to_string(WSAGetLastError()) + "）";
        return false;
    }
    DWORD receiveTimeout = 10000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
        reinterpret_cast<const char*>(&receiveTimeout), sizeof(receiveTimeout));
    char requestBuffer[8192]{};
    const int received = recv(client, requestBuffer, sizeof(requestBuffer) - 1, 0);
    if (received <= 0) {
        closesocket(client);
        g_bridge.requestCloseOAuthWindow();
        failureReason = "读取 CP OAuth 回调失败";
        return false;
    }
    const std::string request(requestBuffer, static_cast<size_t>(received));
    const size_t lineEnd = request.find("\r\n");
    const std::string requestLine = request.substr(0, lineEnd);
    const size_t queryStart = requestLine.find('?');
    const size_t queryEnd = requestLine.find(' ', queryStart);
    const std::string callbackPath = requestLine.substr(0, queryStart);
    const bool validPath = requestLine.rfind("GET ", 0) == 0 &&
        callbackPath == "GET /callback";
    const std::string query = queryStart == std::string::npos
        ? std::string() : requestLine.substr(queryStart + 1,
            queryEnd == std::string::npos ? std::string::npos : queryEnd - queryStart - 1);
    const auto values = parseUrlQuery(query);
    auto valueFor = [&values](const char* key) {
        const auto found = values.find(key);
        return found == values.end() ? std::string() : found->second;
    };
    const std::string callbackState = valueFor("state");
    code = valueFor("code");
    const std::string oauthError = valueFor("error");
    const bool accepted = validPath && oauthError.empty() &&
        !code.empty() && callbackState == expectedState;
    const char* body = accepted
        ? "<!doctype html><meta charset=utf-8><title>LANChat</title><p>CP OAuth login finished. You can close this window and return to LANChat.</p>"
        : "<!doctype html><meta charset=utf-8><title>LANChat</title><p>CP OAuth login failed. Return to LANChat for details.</p>";
    const std::string response = std::string("HTTP/1.1 ") +
        (accepted ? "200 OK" : "400 Bad Request") +
        "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
        std::to_string(std::strlen(body)) + "\r\n\r\n" + body;
    sendAll(client, response.data(), static_cast<int>(response.size()));
    closesocket(client);
    g_bridge.requestCloseOAuthWindow();
    if (!accepted) {
        failureReason = oauthError.empty()
            ? "CP OAuth 回调 state 无效或缺少授权码"
            : "CP OAuth 授权失败：" + oauthError;
        return false;
    }
    return true;
}

static std::string sha256Hex(const std::vector<unsigned char>& data) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        return {};
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    bool ok = true;
    for (size_t offset = 0; offset < data.size();) {
        const ULONG count = static_cast<ULONG>(
            std::min<size_t>(data.size() - offset, std::numeric_limits<ULONG>::max()));
        if (BCryptHashData(hash, const_cast<PUCHAR>(data.data() + offset), count, 0) < 0) {
            ok = false;
            break;
        }
        offset += count;
    }
    std::array<unsigned char, 32> digest{};
    if (ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        ok = false;
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return {};
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(digest.size() * 2);
    for (unsigned char byte : digest) {
        hex.push_back(digits[byte >> 4]);
        hex.push_back(digits[byte & 0x0f]);
    }
    return hex;
}

static bool launchDownloadedUpdater(const std::filesystem::path& archivePath,
                                    const std::filesystem::path& appPath) {
    auto quotePowerShell = [](const std::wstring& value) {
        std::wstring result = L"'";
        for (wchar_t ch : value) {
            if (ch == L'\'') result += L"''";
            else result.push_back(ch);
        }
        result.push_back(L'\'');
        return result;
    };
    const std::filesystem::path installDirectory = appPath.parent_path();
    const DWORD parentProcessId = GetCurrentProcessId();
    std::wstring script =
        L"$ErrorActionPreference='Stop';"
        L"$root=" + quotePowerShell(installDirectory.wstring()) + L";"
        L"$archive=" + quotePowerShell(archivePath.wstring()) + L";"
        L"$pidToWait=" + std::to_wstring(parentProcessId) + L";"
        L"$stage=Join-Path $root ('.lanchat-update-'+$pidToWait);"
        L"$backupSuffix='.lanchat-backup-'+$pidToWait;"
        L"$records=New-Object System.Collections.Generic.List[object];"
        L"try {"
        L"$parent=$null;try{$parent=[Diagnostics.Process]::GetProcessById($pidToWait)}catch [ArgumentException]{$parent=$null};"
        L"if($parent -and -not $parent.WaitForExit(120000)){throw 'Timed out waiting for LAN Chat to close'};"
        L"$mainExe=Join-Path $root 'lanchat.exe';"
        L"if(-not (Test-Path -LiteralPath $mainExe -PathType Leaf)){throw 'Could not find lanchat.exe in the installation folder'};"
        L"Add-Type -AssemblyName System.IO.Compression.FileSystem;"
        L"if(Test-Path -LiteralPath $stage){Remove-Item -LiteralPath $stage -Recurse -Force};"
        L"[void][IO.Directory]::CreateDirectory($stage);"
        L"$zip=[IO.Compression.ZipFile]::OpenRead($archive);"
        L"$protected=@('app-lock.dat','chat-history.dat','groups.dat','notifications.dat','blocked-peers.dat');"
        L"$exeEntries=@($zip.Entries | Where-Object { -not $_.FullName.EndsWith('/') -and [IO.Path]::GetFileName($_.FullName) -ieq 'lanchat.exe' });"
        L"if($exeEntries.Count -ne 1){throw 'Update archive must contain exactly one lanchat.exe'};"
        L"$exeParts=$exeEntries[0].FullName.Replace('\\','/').Split('/');"
        L"if($exeParts.Count -lt 1 -or $exeParts.Count -gt 3){throw 'lanchat.exe may be nested at most two folders deep'};"
        L"$packagePrefix=''; if($exeParts.Count -gt 1){$packagePrefix=($exeParts[0..($exeParts.Count-2)] -join '/')+'/'};"
        L"try { foreach($entry in $zip.Entries){"
        L"$relative=$entry.FullName.Replace('\\','/');"
        L"if($relative.StartsWith('/') -or $relative -match '(^|/)\\.\\.(/|$)' -or $relative -match '^[A-Za-z]:'){throw 'Unsafe path in update archive'};"
        L"if($relative.Contains(':')){throw 'Alternate data stream paths are not allowed'};"
        L"if(-not $entry.FullName.EndsWith('/') -and $protected -contains [IO.Path]::GetFileName($relative).ToLowerInvariant()){throw 'Update archive must not contain user data files'};"
        L"$unixMode=($entry.ExternalAttributes -shr 16) -band 61440;"
        L"if($unixMode -eq 40960){throw 'Symbolic links are not allowed in update archives'}"
        L"} } finally {$zip.Dispose()};"
        L"[IO.Compression.ZipFile]::ExtractToDirectory($archive,$stage);"
        L"$packageRoot=if($packagePrefix){Join-Path $stage ($packagePrefix.TrimEnd('/'))}else{$stage};"
        L"$packageExe=Join-Path $packageRoot 'lanchat.exe';"
        L"if(-not (Test-Path -LiteralPath $packageExe -PathType Leaf)){throw 'lanchat.exe was not extracted from the validated package'};"
        L"$files=Get-ChildItem -LiteralPath $packageRoot -File -Recurse;"
        L"foreach($file in $files){"
        L"$relative=$file.FullName.Substring($packageRoot.Length).TrimStart([IO.Path]::DirectorySeparatorChar,[IO.Path]::AltDirectorySeparatorChar);"
        L"$parts=$relative -split '[\\\\/]';"
        L"if($parts | Where-Object {$_ -in @('webview_data','webview_toasts','.git')}){continue};"
        L"if($parts.Count -eq 1 -and $protected -contains $parts[0]){continue};"
        L"$target=Join-Path $root $relative;"
        L"$targetFull=[IO.Path]::GetFullPath($target);"
        L"if(-not $targetFull.StartsWith([IO.Path]::GetFullPath($root).TrimEnd('\\')+'\\',[StringComparison]::OrdinalIgnoreCase)){throw 'Update path escapes install directory'};"
        L"$parentDir=[IO.Path]::GetDirectoryName($targetFull);"
        L"[void][IO.Directory]::CreateDirectory($parentDir);"
        L"$backup=$targetFull+$backupSuffix;"
        L"$hadBackup=Test-Path -LiteralPath $targetFull;"
        L"if($hadBackup){Move-Item -LiteralPath $targetFull -Destination $backup -Force};"
        L"$record=[pscustomobject]@{Target=$targetFull;Backup=$backup;HadBackup=$hadBackup;Installed=$false};"
        L"$records.Add($record);"
        L"Move-Item -LiteralPath $file.FullName -Destination $targetFull -Force;"
        L"$record.Installed=$true"
        L"};"
        L"Start-Process -FilePath $mainExe" +
        L" -WorkingDirectory $root;"
        L"foreach($record in $records){if($record.HadBackup){Remove-Item -LiteralPath $record.Backup -Force -ErrorAction SilentlyContinue}};"
        L"Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue;"
        L"Remove-Item -LiteralPath $archive -Force -ErrorAction SilentlyContinue"
        L"} catch {"
        L"for($i=$records.Count-1;$i -ge 0;$i--){$record=$records[$i];"
        L"if($record.Installed){Remove-Item -LiteralPath $record.Target -Force -ErrorAction SilentlyContinue};"
        L"if($record.HadBackup -and (Test-Path -LiteralPath $record.Backup)){Move-Item -LiteralPath $record.Backup -Destination $record.Target -Force -ErrorAction SilentlyContinue}};"
        L"Add-Type -AssemblyName System.Windows.Forms;"
        L"[void][Windows.Forms.MessageBox]::Show(('LAN Chat 更新失败：'+$_.Exception.Message),'LAN Chat 更新失败','OK','Error');"
        L"Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue"
        L"}";

    const std::vector<unsigned char> scriptBytes(
        reinterpret_cast<const unsigned char*>(script.data()),
        reinterpret_cast<const unsigned char*>(script.data()) + script.size() * sizeof(wchar_t));
    DWORD encodedLength = 0;
    if (!CryptBinaryToStringW(scriptBytes.data(), static_cast<DWORD>(scriptBytes.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &encodedLength)) return false;
    std::wstring encoded(encodedLength, L'\0');
    if (!CryptBinaryToStringW(scriptBytes.data(), static_cast<DWORD>(scriptBytes.size()),
            CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &encoded[0], &encodedLength)) return false;
    while (!encoded.empty() && encoded.back() == L'\0') encoded.pop_back();

    wchar_t systemDirectory[MAX_PATH]{};
    const UINT systemLength = GetSystemDirectoryW(systemDirectory, MAX_PATH);
    if (!systemLength || systemLength >= MAX_PATH) return false;
    std::filesystem::path powershellPath(systemDirectory);
    powershellPath /= L"WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring commandLine = L"\"" + powershellPath.wstring() +
        L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand \"" +
        encoded + L"\"";
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(powershellPath.c_str(), mutableCommand.data(), nullptr, nullptr,
                        FALSE, CREATE_NO_WINDOW, nullptr, installDirectory.c_str(),
                        &startup, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

#if 0
[[maybe_unused]] static void legacyAutomaticUpdateDisabled() {
    bool expected = false;
    if (!g_updateCheckRunning.compare_exchange_strong(expected, true)) return;
    std::thread([] {
        const std::string currentVersion = LANCHAT_VERSION;
        auto finish = [&] { g_updateCheckRunning.store(false); };
        auto report = [&](const std::string& latest, const std::string& status) {
            g_bridge.sendToJs("{\"type\":\"updateCheckResult\",\"currentVersion\":\"" +
                jsonEscape(currentVersion) + "\",\"latestVersion\":\"" +
                jsonEscape(latest) + "\",\"status\":\"" + jsonEscape(status) + "\"}");
        };
        std::vector<unsigned char> response;
        DWORD statusCode = 0;
        std::string requestFailure;
        if (!httpGet("https://api.github.com/repos/TengYve-Technology/"
                     "TengYve_LANChat/releases/latest", 4 * 1024 * 1024,
                     response, statusCode, &requestFailure)) {
            report("", "GitHub Release 请求失败：" + requestFailure);
            finish();
            return;
        }
        if (statusCode == HTTP_STATUS_NOT_FOUND) {
            report("", "仓库暂未发布 Release");
            finish();
            return;
        }
        if (statusCode != HTTP_STATUS_OK) {
            report("", "GitHub API 返回 HTTP " + std::to_string(statusCode));
            finish();
            return;
        }
        const std::string release(response.begin(), response.end());
        const std::string latestVersion = getStr(release, "tag_name");
        std::array<uint64_t, 3> currentParts{}, latestParts{};
        if (latestVersion.empty() || !parseVersion(currentVersion, currentParts) ||
            !parseVersion(latestVersion, latestParts)) {
            report(latestVersion, "Release 版本号格式无效");
            finish();
            return;
        }
        const int versionOrder = compareVersions(latestParts, currentParts);
        if (versionOrder == 0) {
            report(latestVersion, "当前已是最新版本");
            finish();
            return;
        }
        if (versionOrder < 0) {
            report(latestVersion, "当前版本高于最新公开 Release");
            finish();
            return;
        }

        const std::string asset = findJsonObjectByStringField(release, "name", "lanchat.zip");
        const std::string assetUrl = getStr(asset, "browser_download_url");
        const std::string digest = getStr(asset, "digest");
        constexpr char assetPrefix[] =
            "https://github.com/TengYve-Technology/TengYve_LANChat/releases/download/";
        if (asset.empty() || assetUrl.rfind(assetPrefix, 0) != 0 ||
            digest.rfind("sha256:", 0) != 0 || digest.size() != 71) {
            report(latestVersion, "Release 缺少可验证的 lanchat.zip SHA-256，已跳过自动更新");
            finish();
            return;
        }
        const std::string expectedHash = digest.substr(7);
        if (!std::all_of(expectedHash.begin(), expectedHash.end(), [](unsigned char ch) {
                return std::isxdigit(ch) != 0;
            })) {
            report(latestVersion, "Release SHA-256 格式无效，已跳过自动更新");
            finish();
            return;
        }

        g_bridge.sendToJs("{\"type\":\"updateDownloading\",\"latestVersion\":\"" +
            jsonEscape(latestVersion) + "\"}");
        std::vector<unsigned char> binary;
        DWORD assetStatus = 0;
        std::string downloadFailure;
        if (!httpGet(assetUrl, 256ull * 1024 * 1024, binary, assetStatus,
                     &downloadFailure)) {
            report(latestVersion, "更新下载请求失败：" + downloadFailure);
            finish();
            return;
        }
        if (assetStatus != HTTP_STATUS_OK) {
            report(latestVersion, "更新下载返回 HTTP " + std::to_string(assetStatus));
            finish();
            return;
        }
        if (binary.empty() ||
            _stricmp(sha256Hex(binary).c_str(), expectedHash.c_str()) != 0) {
            report(latestVersion, "更新下载或 SHA-256 校验失败");
            finish();
            return;
        }
        wchar_t currentPath[MAX_PATH]{};
        const DWORD pathLength = GetModuleFileNameW(nullptr, currentPath, MAX_PATH);
        if (!pathLength || pathLength >= MAX_PATH) {
            report(latestVersion, "无法获取应用程序路径");
            finish();
            return;
        }
        const std::filesystem::path appPath(currentPath);
        std::filesystem::path updatePath = appPath;
        updatePath += L".update.zip";
        {
            std::ofstream out(updatePath, std::ios::binary | std::ios::trunc);
            if (!out || !out.write(reinterpret_cast<const char*>(binary.data()),
                                   static_cast<std::streamsize>(binary.size()))) {
                report(latestVersion, "无法保存更新文件");
                finish();
                return;
            }
        }
        if (!launchDownloadedUpdater(updatePath, appPath)) {
            DeleteFileW(updatePath.c_str());
            report(latestVersion, "无法启动安全更新程序");
            finish();
            return;
        }
        g_bridge.sendToJs("{\"type\":\"updateRestarting\",\"latestVersion\":\"" +
            jsonEscape(latestVersion) + "\"}");
        finish();
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }).detach();
}
#endif

static bool parseUnsigned(const std::string& text, uint64_t& value);

static bool httpGetRange(const std::string& url, uint64_t start, uint64_t end,
                         uint64_t expectedTotal, std::vector<unsigned char>& output,
                         uint64_t& totalBytes, std::string& failureReason,
                         const std::function<void(size_t)>& progressCallback = {}) {
    output.clear();
    totalBytes = 0;
    const std::wstring wideUrl = utf8ToWide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (wideUrl.empty() ||
        !WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.lpszHostName ||
        parts.dwHostNameLength == 0) {
        failureReason = "更新下载 URL 无效或不是 HTTPS";
        return false;
    }

    const std::wstring agent = std::wstring(L"LANChat/") + utf8ToWide(LANCHAT_VERSION);
    HINTERNET session = WinHttpOpen(agent.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        failureReason = "无法启动更新下载请求（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        return false;
    }
    if (!WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000)) {
        failureReason = "无法设置更新下载超时（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        WinHttpCloseHandle(session);
        return false;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connection) {
        failureReason = "无法连接更新服务器（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        WinHttpCloseHandle(session);
        return false;
    }
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (path.empty()) path = L"/";
    HINTERNET request = WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
        failureReason = "无法创建更新下载请求（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }
    std::wstring headers = L"Range: bytes=" + std::to_wstring(start) + L"-" +
        std::to_wstring(end) + L"\r\nAccept-Encoding: identity\r\n";
    if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, nullptr)) {
        failureReason = "更新分块请求失败（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(request,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize,
            WINHTTP_NO_HEADER_INDEX) || statusCode != HTTP_STATUS_PARTIAL_CONTENT) {
        failureReason = statusCode == HTTP_STATUS_OK
            ? "更新服务器不支持并发分块下载"
            : "更新服务器分块请求返回 HTTP " + std::to_string(statusCode);
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }

    DWORD rangeSize = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_RANGE,
        WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &rangeSize, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || rangeSize < sizeof(wchar_t)) {
        failureReason = "更新服务器未返回有效的 Content-Range";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }
    std::vector<wchar_t> rangeHeader(rangeSize / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_RANGE,
            WINHTTP_HEADER_NAME_BY_INDEX, rangeHeader.data(), &rangeSize,
            WINHTTP_NO_HEADER_INDEX)) {
        failureReason = "无法读取更新分块范围（WinHTTP " +
            std::to_string(GetLastError()) + "）";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }
    const std::string contentRange = wideToUtf8(std::wstring(rangeHeader.data()));
    const std::string expectedPrefix = "bytes " + std::to_string(start) + "-" +
        std::to_string(end) + "/";
    const size_t totalSeparator = contentRange.find('/');
    uint64_t reportedTotal = 0;
    if (contentRange.rfind(expectedPrefix, 0) != 0 ||
        totalSeparator == std::string::npos ||
        !parseUnsigned(contentRange.substr(totalSeparator + 1), reportedTotal) ||
        reportedTotal == 0 || (expectedTotal && reportedTotal != expectedTotal)) {
        failureReason = "更新服务器返回了不匹配的分块范围";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }
    totalBytes = reportedTotal;

    const uint64_t requestedBytes = end - start + 1;
    if (requestedBytes > std::numeric_limits<size_t>::max()) {
        failureReason = "更新分块大小超出本机限制";
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }
    output.resize(static_cast<size_t>(requestedBytes));
    size_t receivedBytes = 0;
    bool ok = true;
    while (receivedBytes < output.size()) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            failureReason = "读取更新分块失败（WinHTTP " +
                std::to_string(GetLastError()) + "）";
            ok = false;
            break;
        }
        if (!available) {
            failureReason = "更新服务器提前结束了分块传输";
            ok = false;
            break;
        }
        const size_t remaining = output.size() - receivedBytes;
        const DWORD readCapacity = static_cast<DWORD>(
            std::min<size_t>(remaining, available));
        DWORD readBytes = 0;
        if (!WinHttpReadData(request, output.data() + receivedBytes,
                             readCapacity, &readBytes) || readBytes == 0) {
            failureReason = "读取更新分块失败（WinHTTP " +
                std::to_string(GetLastError()) + "）";
            ok = false;
            break;
        }
        receivedBytes += readBytes;
        if (progressCallback) progressCallback(readBytes);
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}

static void reportUpdateDownloadProgress(
    const std::string& version, uint64_t received, uint64_t total) {
    const unsigned percent = total
        ? static_cast<unsigned>(std::min<uint64_t>(100, received * 100 / total)) : 0;
    g_bridge.sendToJs("{\"type\":\"updateDownloadProgress\",\"latestVersion\":\"" +
        jsonEscape(version) + "\",\"received\":" + std::to_string(received) +
        ",\"total\":" + std::to_string(total) +
        ",\"percent\":" + std::to_string(percent) + "}");
}

static bool downloadUpdateRanges(
    const std::string& url, const std::string& version,
    std::vector<unsigned char>& binary, std::string& failureReason) {
    std::vector<unsigned char> probe;
    uint64_t totalSize = 0;
    if (!httpGetRange(url, 0, 0, 0, probe, totalSize, failureReason) ||
        probe.size() != 1 || totalSize < 22 || totalSize > 256ull * 1024 * 1024) {
        if (failureReason.empty()) failureReason = "更新文件大小无效或超过 256 MB";
        return false;
    }

    constexpr size_t WORKER_COUNT = 4;
    binary.resize(static_cast<size_t>(totalSize));
    reportUpdateDownloadProgress(version, 0, totalSize);
    std::atomic<uint64_t> downloaded{0};
    std::atomic<uint64_t> lastProgressAt{GetTickCount64()};
    std::atomic<bool> failed{false};
    std::mutex failureMutex;
    std::string workerFailure;
    std::vector<std::thread> workers;
    workers.reserve(WORKER_COUNT);
    for (size_t worker = 0; worker < WORKER_COUNT; ++worker) {
        const uint64_t begin = totalSize * worker / WORKER_COUNT;
        const uint64_t end = totalSize * (worker + 1) / WORKER_COUNT - 1;
        workers.emplace_back([&, begin, end]() {
            if (failed.load()) return;
            std::vector<unsigned char> chunk;
            uint64_t responseTotal = 0;
            std::string workerError;
            if (!httpGetRange(url, begin, end, totalSize, chunk,
                              responseTotal, workerError, [&](size_t bytesRead) {
                const uint64_t current = downloaded.fetch_add(bytesRead) + bytesRead;
                const uint64_t now = GetTickCount64();
                uint64_t previous = lastProgressAt.load();
                if (now - previous >= 150 &&
                    lastProgressAt.compare_exchange_strong(previous, now)) {
                    reportUpdateDownloadProgress(version, current, totalSize);
                }
            })) {
                if (!failed.exchange(true)) {
                    std::lock_guard<std::mutex> lock(failureMutex);
                    workerFailure = workerError;
                }
                return;
            }
            if (chunk.size() != end - begin + 1 || responseTotal != totalSize) {
                if (!failed.exchange(true)) {
                    std::lock_guard<std::mutex> lock(failureMutex);
                    workerFailure = "更新服务器返回了不完整的下载分块";
                }
                return;
            }
            std::copy(chunk.begin(), chunk.end(), binary.begin() +
                static_cast<std::ptrdiff_t>(begin));
        });
    }
    for (auto& worker : workers) worker.join();
    if (failed.load()) {
        binary.clear();
        failureReason = workerFailure.empty() ? "更新分块下载失败" : workerFailure;
        return false;
    }
    if (downloaded.load() != totalSize) {
        binary.clear();
        failureReason = "更新分块字节数与文件大小不一致";
        return false;
    }
    reportUpdateDownloadProgress(version, totalSize, totalSize);
    return true;
}

static bool downloadVerifiedUpdate(const std::string& latestVersion,
                                  const std::string& feedUrl,
                                  const std::string& releaseAssetUrl,
                                  std::vector<unsigned char>& binary,
                                  std::string& failureReason) {
    const std::string apiUrl =
        "https://api.github.com/repos/TengYve-Technology/TengYve_LANChat/releases/tags/" +
        latestVersion;
    std::vector<unsigned char> metadataBytes;
    DWORD metadataStatus = 0;
    std::string requestFailure;
    if (!httpGet(apiUrl, 4 * 1024 * 1024, metadataBytes, metadataStatus,
                 &requestFailure) || metadataStatus != HTTP_STATUS_OK) {
        failureReason = requestFailure.empty()
            ? "GitHub Release API 返回 HTTP " + std::to_string(metadataStatus)
            : "无法获取 Release 校验信息：" + requestFailure;
        return false;
    }

    const std::string metadata(metadataBytes.begin(), metadataBytes.end());
    const std::string apiTag = getStr(metadata, "tag_name");
    std::array<uint64_t, 3> requestedParts{}, apiParts{};
    if (!parseVersion(apiTag, apiParts) || !parseVersion(latestVersion, requestedParts) ||
        compareVersions(apiParts, requestedParts) != 0) {
        failureReason = "GitHub Release 校验信息与下载版本不匹配";
        return false;
    }
    const std::string asset =
        findJsonObjectByStringField(metadata, "name", "lanchat.zip");
    const std::string assetUrl = getStr(asset, "browser_download_url");
    const std::string digest = getStr(asset, "digest");
    std::array<uint64_t, 3> assetParts{};
    constexpr char releasePrefix[] =
        "https://github.com/TengYve-Technology/TengYve_LANChat/releases/download/";
    if (asset.empty() || assetUrl.rfind(releasePrefix, 0) != 0 ||
        !parseVersion(versionFromReleaseUrl(assetUrl), assetParts) ||
        compareVersions(assetParts, requestedParts) != 0 ||
        digest.rfind("sha256:", 0) != 0 || digest.size() != 71) {
        failureReason = "Release 未提供有效的 lanchat.zip 下载地址和 SHA-256";
        return false;
    }
    const std::string expectedHash = digest.substr(7);
    if (!std::all_of(expectedHash.begin(), expectedHash.end(), [](unsigned char ch) {
            return std::isxdigit(ch) != 0;
        })) {
        failureReason = "Release ZIP 的 SHA-256 格式无效";
        return false;
    }

    std::vector<std::string> urls;
    if (!feedUrl.empty()) urls.push_back(feedUrl);
    urls.push_back(assetUrl);
    urls.push_back("https://ghproxy.net/" + assetUrl);
    urls.push_back("https://gh-proxy.com/" + assetUrl);

    failureReason = "直链和镜像均未能下载通过 SHA-256 校验的 ZIP";
    for (size_t index = 0; index < urls.size(); ++index) {
        std::vector<unsigned char> candidate;
        std::string downloadFailure;
        if (!downloadUpdateRanges(urls[index], latestVersion, candidate, downloadFailure)) {
            failureReason = downloadFailure;
            continue;
        }
        if (candidate.size() < 22 || candidate[0] != 'P' || candidate[1] != 'K') {
            failureReason = "下载内容不是有效 ZIP 文件";
            continue;
        }
        if (_stricmp(sha256Hex(candidate).c_str(), expectedHash.c_str()) != 0) {
            failureReason = "更新 ZIP 的 SHA-256 校验失败";
            continue;
        }
        binary = std::move(candidate);
        return true;
    }
    return false;
}

static void checkForLatestUpdate() {
    bool expected = false;
    if (!g_updateCheckRunning.compare_exchange_strong(expected, true)) return;
    std::thread([] {
        const std::string currentVersion = LANCHAT_VERSION;
        auto finish = [&] { g_updateCheckRunning.store(false); };
        auto report = [&](const std::string& latest, const std::string& status,
                          bool updateAvailable = false,
                          const std::string& downloadUrl = "") {
            g_bridge.sendToJs("{\"type\":\"updateCheckResult\",\"currentVersion\":\"" +
                jsonEscape(currentVersion) + "\",\"latestVersion\":\"" +
                jsonEscape(latest) + "\",\"status\":\"" + jsonEscape(status) +
                "\",\"updateAvailable\":" + (updateAvailable ? "true" : "false") +
                ",\"downloadUrl\":\"" + jsonEscape(downloadUrl) + "\"}");
        };
        auto reportInstallFailure = [&](const std::string& latest,
                                         const std::string& reason) {
            g_bridge.sendToJs("{\"type\":\"updateInstallFailed\",\"latestVersion\":\"" +
                jsonEscape(latest) + "\",\"message\":\"" + jsonEscape(reason) +
                "\",\"downloadUrl\":\"https://tylanchatupdte.dpdns.org/\"}");
        };

        std::vector<unsigned char> response;
        DWORD statusCode = 0;
        std::string requestFailure;
        std::string redirectUrl;
        constexpr char UPDATE_FEED[] =
            "https://tylanchatupdte.dpdns.org/";
        if (!httpGet(UPDATE_FEED, 1024 * 1024, response, statusCode,
                     &requestFailure, &redirectUrl)) {
            report("", "更新服务请求失败：" + requestFailure);
            finish();
            return;
        }
        const bool isReleaseRedirect = statusCode >= 300 && statusCode < 400;
        if (statusCode != HTTP_STATUS_OK && !isReleaseRedirect) {
            report("", "更新服务返回 HTTP " + std::to_string(statusCode));
            finish();
            return;
        }

        std::string release(response.begin(), response.end());
        std::string latestVersion;
        std::string downloadUrl;
        if (isReleaseRedirect && isAllowedReleaseUrl(redirectUrl)) {
            downloadUrl = UPDATE_FEED;
            latestVersion = versionFromReleaseUrl(redirectUrl);
        }
        if (latestVersion.empty()) {
            for (const char* key : {"tag_name", "latestVersion", "latest_version",
                                    "version", "tag"}) {
                latestVersion = getStr(release, key);
                if (!latestVersion.empty()) break;
            }
        }
        if (downloadUrl.empty()) {
            for (const char* key : {"download_url", "downloadUrl",
                                    "browser_download_url", "release_url",
                                    "releaseUrl", "url"}) {
                const std::string candidate = getStr(release, key);
                if (isAllowedReleaseUrl(candidate)) {
                    downloadUrl = candidate;
                    break;
                }
            }
        }
        if (downloadUrl.empty()) {
            const size_t urlStart = release.find("https://");
            if (urlStart != std::string::npos) {
                const size_t urlEnd = release.find_first_of(" \t\r\n\"'<>", urlStart);
                const std::string candidate = release.substr(
                    urlStart, urlEnd == std::string::npos
                        ? std::string::npos : urlEnd - urlStart);
                if (isAllowedReleaseUrl(candidate)) downloadUrl = candidate;
            }
        }
        if (latestVersion.empty() && !downloadUrl.empty())
            latestVersion = versionFromReleaseUrl(downloadUrl);
        if (latestVersion.empty() && downloadUrl.empty()) {
            const size_t start = release.find_first_not_of(" \t\r\n\"");
            if (start != std::string::npos) {
                const size_t end = release.find_last_not_of(" \t\r\n\"");
                latestVersion = release.substr(start, end - start + 1);
            }
        }

        std::array<uint64_t, 3> currentParts{}, latestParts{};
        if (!parseVersion(currentVersion, currentParts)) {
            report(latestVersion, "本地版本号格式无效");
            finish();
            return;
        }
        if (latestVersion.empty() || !parseVersion(latestVersion, latestParts)) {
            if (downloadUrl.empty()) {
                report(latestVersion, "更新服务未返回有效的版本号或下载地址");
            } else {
                report("", "服务已返回下载地址，但无法从地址解析版本号", true,
                       downloadUrl);
            }
            finish();
            return;
        }

        const int versionOrder = compareVersions(latestParts, currentParts);
        if (versionOrder == 0) {
            report(latestVersion, "当前已是最新版本", false, downloadUrl);
        } else if (versionOrder < 0) {
            report(latestVersion, "当前版本高于更新服务中的版本", false, downloadUrl);
        } else if (downloadUrl.empty()) {
            report(latestVersion, "发现新版本，但更新服务未返回有效下载地址");
        } else {
            report(latestVersion, "发现新版本，正在自动下载并安装", true);
            g_bridge.sendToJs("{\"type\":\"updateDownloading\",\"latestVersion\":\"" +
                jsonEscape(latestVersion) + "\"}");

            std::vector<unsigned char> binary;
            std::string downloadFailure;
            if (!downloadVerifiedUpdate(latestVersion, UPDATE_FEED, redirectUrl,
                                        binary, downloadFailure)) {
                reportInstallFailure(latestVersion, downloadFailure);
                finish();
                return;
            }

            wchar_t currentPath[MAX_PATH]{};
            const DWORD pathLength = GetModuleFileNameW(nullptr, currentPath, MAX_PATH);
            if (!pathLength || pathLength >= MAX_PATH) {
                reportInstallFailure(latestVersion, "无法获取主程序路径");
                finish();
                return;
            }
            const std::filesystem::path appPath(currentPath);
            std::filesystem::path updatePath = appPath;
            updatePath += L".update.zip";
            {
                std::ofstream out(updatePath, std::ios::binary | std::ios::trunc);
                if (!out || !out.write(reinterpret_cast<const char*>(binary.data()),
                                       static_cast<std::streamsize>(binary.size()))) {
                    reportInstallFailure(latestVersion, "无法保存更新 ZIP 文件");
                    finish();
                    return;
                }
            }
            if (!launchDownloadedUpdater(updatePath, appPath)) {
                DeleteFileW(updatePath.c_str());
                reportInstallFailure(latestVersion, "无法启动更新服务程序");
                finish();
                return;
            }
            g_bridge.sendToJs("{\"type\":\"updateRestarting\",\"latestVersion\":\"" +
                jsonEscape(latestVersion) + "\"}");
            finish();
            PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
            return;
        }
        finish();
    }).detach();
}

static std::string peerMessageKey(const std::string& peerIp, const std::string& messageId) {
    return "peer:" + peerIp + ":" + messageId;
}

static std::string groupMessageKey(const std::string& groupId, const std::string& fromIp,
                                  const std::string& messageId) {
    return "group:" + groupId + ":" + fromIp + ":" + messageId;
}

static void rememberRetractableMessage(const std::string& key) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_retractableMessagesMutex);
    for (auto it = g_retractableMessages.begin(); it != g_retractableMessages.end();) {
        if (now - it->second > std::chrono::minutes(1)) it = g_retractableMessages.erase(it);
        else ++it;
    }
    g_retractableMessages[key] = now;
}

static bool consumeRetractableMessage(const std::string& key) {
    std::lock_guard<std::mutex> lock(g_retractableMessagesMutex);
    const auto it = g_retractableMessages.find(key);
    if (it == g_retractableMessages.end()) return false;
    const bool withinWindow =
        std::chrono::steady_clock::now() - it->second <= std::chrono::minutes(1);
    g_retractableMessages.erase(it);
    return withinWindow;
}

static bool retractableMessageExists(const std::string& key) {
    std::lock_guard<std::mutex> lock(g_retractableMessagesMutex);
    const auto it = g_retractableMessages.find(key);
    return it != g_retractableMessages.end() &&
        std::chrono::steady_clock::now() - it->second <= std::chrono::minutes(1);
}

// ---------- 本机 IP ----------
static std::vector<std::string> getLocalIps() {
    std::vector<std::string> ips;
    ULONG bufferSize = 15 * 1024;
    std::vector<unsigned char> buffer(bufferSize);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER;
    ULONG result = GetAdaptersAddresses(
        AF_INET, flags, nullptr,
        reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &bufferSize);
    if (result == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bufferSize);
        result = GetAdaptersAddresses(
            AF_INET, flags, nullptr,
            reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &bufferSize);
    }

    if (result != NO_ERROR) {
        if (result != ERROR_NO_DATA) {
            printf("[net] GetAdaptersAddresses failed: %lu\n", result);
            fflush(stdout);
        }
        return ips;
    }

    for (auto* adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data());
         adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp ||
            adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* address = adapter->FirstUnicastAddress;
             address; address = address->Next) {
            if (!address->Address.lpSockaddr ||
                address->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* ipv4 = reinterpret_cast<sockaddr_in*>(address->Address.lpSockaddr);
            char ip[INET_ADDRSTRLEN];
            if (!inet_ntop(AF_INET, &ipv4->sin_addr, ip, sizeof(ip))) continue;
            std::string value(ip);
            if (value == "127.0.0.1" || value == "0.0.0.0" ||
                std::find(ips.begin(), ips.end(), value) != ips.end()) continue;
            ips.push_back(std::move(value));
        }
    }
    return ips;
}

// ---------- UI 推送 ----------
static std::string buildStateJson() {
    auto devices = discovery_ns::get_devices();
    auto ips = getLocalIps();
    std::unordered_set<std::string> connectedIps;
    std::vector<std::shared_ptr<PeerSession>> connectedSessions;
    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        for (const auto& entry : g_sessions) {
            if (!entry.second) continue;
            connectedIps.insert(entry.second->ip);
            connectedSessions.push_back(entry.second);
        }
    }
    std::sort(connectedSessions.begin(), connectedSessions.end(),
        [](const auto& left, const auto& right) {
            if (left->ip != right->ip) return left->ip < right->ip;
            return left->name.empty() && !right->name.empty();
        });
    std::string displayName;
    {
        displayName = discovery_ns::get_name();
    }
    const auto blockedPeers = blockedPeersSnapshot();

    std::string ipsJson;
    for (size_t i = 0; i < ips.size(); ++i) {
        if (i) ipsJson += ",";
        ipsJson += "\"" + jsonEscape(ips[i]) + "\"";
    }
    std::string onlineJson;
    bool firstOnline = true;
    std::unordered_set<std::string> emittedOnlineIps;
    auto appendOnlinePeer = [&](const std::string& ip, const std::string& name,
                                int port, const std::string& id,
                                const std::string& version) {
        if (!firstOnline) onlineJson += ",";
        firstOnline = false;
        onlineJson += "{\"ip\":\"" + jsonEscape(ip) +
                      "\",\"name\":\"" + jsonEscape(name) +
                      "\",\"port\":" + std::to_string(port) +
                      ",\"id\":\"" + jsonEscape(id) +
                      "\",\"version\":\"" + jsonEscape(version) + "\"}";
    };
    for (const auto& d : devices) {
        if (connectedIps.find(d.ip) == connectedIps.end() ||
            !emittedOnlineIps.insert(d.ip).second) continue;
        appendOnlinePeer(d.ip, d.name, d.port, d.id, d.version);
    }
    for (const auto& session : connectedSessions) {
        if (!emittedOnlineIps.insert(session->ip).second) continue;
        appendOnlinePeer(session->ip,
            session->name.empty() ? session->ip : session->name,
            session->port, session->id.empty() ? session->ip : session->id,
            session->version);
    }
    std::string groupsJson;
    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        bool first = true;
        for (auto& kv : g_groups) {
            const auto& g = kv.second;
            if (!first) groupsJson += ","; first = false;
            groupsJson += "{\"groupId\":\"" + jsonEscape(g.groupId) +
                          "\",\"name\":\"" + jsonEscape(g.name) +
                          "\",\"description\":\"" + jsonEscape(g.description) +
                          "\",\"owner\":\"" + jsonEscape(g.owner) +
                          "\",\"isOwner\":" + (g.isOwner ? "true" : "false") +
                          ",\"epoch\":" + std::to_string(g.epoch) +
                          ",\"memberCount\":" + std::to_string(g.members.size()) +
                          ",\"members\":[";
            for (size_t i = 0; i < g.members.size(); ++i) {
                if (i) groupsJson += ",";
                groupsJson += "\"" + jsonEscape(g.members[i]) + "\"";
            }
            groupsJson += "]}";
        }
    }
    std::string invitesJson;
    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        bool first = true;
        for (auto& kv : g_pendingInvites) {
            const auto& iv = kv.second;
            if (!first) invitesJson += ","; first = false;
            invitesJson += "{\"inviteId\":\"" + jsonEscape(iv.inviteId) +
                           "\",\"groupId\":\"" + jsonEscape(iv.groupId) +
                           "\",\"name\":\"" + jsonEscape(iv.name) +
                           "\",\"inviter\":\"" + jsonEscape(iv.inviter) + "\"}";
        }
    }

    std::string state;
    state += "{\"type\":\"state\"";
    state += ",\"localIps\":[" + ipsJson + "]";
    state += ",\"displayName\":\"" + jsonEscape(displayName) + "\"";
    state += ",\"version\":\"" + std::string(LANCHAT_VERSION) + "\"";
    state += ",\"online\":[" + onlineJson + "]";
    state += ",\"blockedPeers\":[";
    for (size_t i = 0; i < blockedPeers.size(); ++i) {
        if (i) state += ",";
        state += "\"" + jsonEscape(blockedPeers[i]) + "\"";
    }
    state += "]";
    state += ",\"groups\":[" + groupsJson + "]";
    state += ",\"pendingInvites\":[" + invitesJson + "]}";
    return state;
}

static void pushStateToJs(bool force = false) {
    std::string state = buildStateJson();
    {
        std::lock_guard<std::mutex> lk(g_statePushMutex);
        if (!force && state == g_lastStateJson) {
            printf("[state] unchanged, skip\n");
            fflush(stdout);
            return;
        }
        g_lastStateJson = state;
    }
    printf("[state] sending: %s\n", state.c_str());
    fflush(stdout);
    g_bridge.sendToJs(state);
}

static void pushPrivateMessage(const std::string& from, const std::string& text,
                               const std::string& messageId, uint64_t sentAt) {
    g_bridge.sendToJs("{\"type\":\"privateMessage\",\"from\":\"" + jsonEscape(from) +
                      "\",\"text\":\"" + jsonEscape(text) +
                      "\",\"messageId\":\"" + jsonEscape(messageId) +
                      "\",\"sentAt\":\"" + std::to_string(sentAt) + "\"}");
}
static void pushGroupMessage(const std::string& groupId, const std::string& from,
                             const std::string& text, const std::string& messageId,
                             uint64_t sentAt, bool me) {
    g_bridge.sendToJs("{\"type\":\"groupMessage\",\"groupId\":\"" + jsonEscape(groupId) +
                      "\",\"from\":\"" + jsonEscape(from) +
                      "\",\"text\":\"" + jsonEscape(text) +
                      "\",\"messageId\":\"" + jsonEscape(messageId) +
                      "\",\"sentAt\":\"" + std::to_string(sentAt) +
                      "\",\"me\":" + (me ? "true" : "false") + "}");
}

static void pushMessageRetracted(const std::string& chatType, const std::string& chatId,
                                 const std::string& messageId) {
    g_bridge.sendToJs("{\"type\":\"messageRetracted\",\"chatType\":\"" +
                      jsonEscape(chatType) + "\",\"chatId\":\"" + jsonEscape(chatId) +
                      "\",\"messageId\":\"" + jsonEscape(messageId) + "\"}");
}

static std::string peerNotificationName(const std::string& ip) {
    for (const auto& device : discovery_ns::get_devices()) {
        if (device.ip == ip && !device.name.empty()) return device.name;
    }
    return ip;
}

// ---------- 发送到指定 ip ----------
static bool sendEncryptedToIp(const std::string& ip, uint8_t type,
                              const std::string& plain) {
    std::shared_ptr<PeerSession> target;
    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        for (auto& kv : g_sessions) {
            if (kv.second && kv.second->ip == ip) { target = kv.second; break; }
        }
    }
    if (!target) return false;
    auto cipher = crypto_ns::encryptString(target->txKey, plain);
    return sendFrame(target->sock, type, cipher.data(), cipher.size());
}

static int compareVersionStrings(const std::string& left, const std::string& right) {
    std::array<uint64_t, 3> leftParts{}, rightParts{};
    if (!parseVersion(left, leftParts)) return -1;
    if (!parseVersion(right, rightParts)) return 1;
    return compareVersions(leftParts, rightParts);
}

static int nativePeerVersionRelation(const std::string& ip) {
    for (const auto& device : discovery_ns::get_devices()) {
        if (device.ip == ip)
            return compareVersionStrings(LANCHAT_VERSION, device.version);
    }
    return 1;
}

static bool incomingPeerVersionAllowed(const std::string& ip,
                                       const std::string& senderVersion) {
    if (!senderVersion.empty())
        return compareVersionStrings(senderVersion, LANCHAT_VERSION) >= 0;
    return nativePeerVersionRelation(ip) <= 0;
}

static bool hasConnectedPeer(const std::string& ip) {
    std::lock_guard<std::mutex> lock(g_peersMutex);
    return std::any_of(g_sessions.begin(), g_sessions.end(),
        [&ip](const auto& entry) {
            return entry.second && entry.second->ip == ip;
        });
}

static void notifyVersionMismatch(const std::shared_ptr<PeerSession>& session,
                                  const std::string& remoteVersion,
                                  bool legacyPrivateMessage = false) {
    printf("[version] rejected message from %s (version %s; local %s)\n",
           session->ip.c_str(), remoteVersion.empty() ? "unknown" : remoteVersion.c_str(),
           LANCHAT_VERSION);
    fflush(stdout);
    sendEncryptedToIp(session->ip, 0x14,
        "{\"version\":\"" + std::string(LANCHAT_VERSION) + "\"}");
    if (legacyPrivateMessage && remoteVersion.empty()) {
        sendEncryptedToIp(session->ip, 0x10,
            "此设备版本较新，消息未发送。请到“设置 → 应用更新”手动检查并下载。");
    }
}

static bool sendPeerBlockedNotice(const std::string& ip) {
    static constexpr ULONGLONG NOTICE_COOLDOWN_MS = 30 * 1000;
    static std::mutex noticeMutex;
    static std::unordered_map<std::string, ULONGLONG> lastNotified;

    std::lock_guard<std::mutex> lock(noticeMutex);
    const ULONGLONG now = GetTickCount64();
    for (auto it = lastNotified.begin(); it != lastNotified.end();) {
        if (now - it->second >= NOTICE_COOLDOWN_MS) it = lastNotified.erase(it);
        else ++it;
    }
    const auto previous = lastNotified.find(ip);
    if (previous != lastNotified.end()) return true;

    const std::string payload = "{\"name\":\"" +
        jsonEscape(discovery_ns::get_name()) + "\"}";
    if (!sendEncryptedToIp(ip, 0x13, payload)) return false;
    lastNotified[ip] = now;
    return true;
}

// ---------- 广播群消息给所有成员（除自己） ----------
static void broadcastGroupMessage(const Group& g, const std::string& text,
                                  const std::string& fromIp, const std::string& messageId,
                                  uint64_t sentAt) {
    std::string payload = "{\"groupId\":\"" + jsonEscape(g.groupId) +
                          "\",\"name\":\"" + jsonEscape(g.name) +
                          "\",\"version\":\"" + std::string(LANCHAT_VERSION) +
                          "\",\"from\":\"" + jsonEscape(fromIp) +
                          "\",\"messageId\":\"" + jsonEscape(messageId) +
                          "\",\"sentAt\":\"" + std::to_string(sentAt) +
                          "\",\"text\":\"" + jsonEscape(text) + "\"}";
    auto localIps = getLocalIps();
    for (const auto& ip : g.members) {
        bool isSelf = false;
        for (auto& lip : localIps) if (lip == ip) { isSelf = true; break; }
        if (isSelf || isPeerBlocked(ip) ||
            (hasConnectedPeer(ip) && nativePeerVersionRelation(ip) < 0)) continue;
        sendEncryptedToIp(ip, 0x22, payload);
    }
}

static void broadcastGroupRetraction(const Group& group, const std::string& fromIp,
                                     const std::string& messageId) {
    const std::string payload = "{\"groupId\":\"" + jsonEscape(group.groupId) +
        "\",\"from\":\"" + jsonEscape(fromIp) +
        "\",\"messageId\":\"" + jsonEscape(messageId) + "\"}";
    const auto localIps = getLocalIps();
    for (const auto& memberIp : group.members) {
        if (std::find(localIps.begin(), localIps.end(), memberIp) != localIps.end() ||
            isPeerBlocked(memberIp)) continue;
        sendEncryptedToIp(memberIp, 0x24, payload);
    }
}

static std::string joinMembers(const std::vector<std::string>& members) {
    std::string result;
    for (const auto& member : members) {
        if (!result.empty()) result += ",";
        result += member;
    }
    return result;
}

static std::vector<std::string> splitMembers(const std::string& membersCsv) {
    std::vector<std::string> result;
    size_t start = 0;
    while (start < membersCsv.size()) {
        const size_t comma = membersCsv.find(',', start);
        std::string member = membersCsv.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!member.empty() &&
            std::find(result.begin(), result.end(), member) == result.end()) {
            result.push_back(std::move(member));
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return result;
}

static bool isLocalIp(const std::string& ip) {
    const auto ips = getLocalIps();
    return std::find(ips.begin(), ips.end(), ip) != ips.end();
}

static std::string groupUpdatePayload(const Group& group, const std::string& action) {
    return "{\"action\":\"" + jsonEscape(action) +
           "\",\"groupId\":\"" + jsonEscape(group.groupId) +
           "\",\"name\":\"" + jsonEscape(group.name) +
           "\",\"description\":\"" + jsonEscape(group.description) +
           "\",\"owner\":\"" + jsonEscape(group.owner) +
           "\",\"epoch\":\"" + std::to_string(group.epoch) +
           "\",\"members\":\"" + jsonEscape(joinMembers(group.members)) + "\"}";
}

static void broadcastGroupUpdate(const Group& group) {
    const std::string payload = groupUpdatePayload(group, "sync");
    for (const auto& member : group.members) {
        if (isLocalIp(member)) continue;
        sendEncryptedToIp(member, 0x23, payload);
    }
}

static void sendOwnedGroupUpdatesToPeer(const std::string& ip) {
    std::vector<Group> groups;
    {
        std::lock_guard<std::mutex> lock(g_groupMutex);
        for (const auto& entry : g_groups) {
            const auto& group = entry.second;
            if (group.isOwner && isLocalIp(group.owner) &&
                std::find(group.members.begin(), group.members.end(), ip) !=
                    group.members.end()) {
                groups.push_back(group);
            }
        }
    }
    for (const auto& group : groups) {
        sendEncryptedToIp(ip, 0x23, groupUpdatePayload(group, "sync"));
    }
}

static std::string sanitizeGroupName(const std::string& name) {
    std::string result;
    result.reserve(std::min<size_t>(name.size(), 256));
    for (unsigned char ch : name) {
        if (ch < 0x20 || ch == 0x7f) continue;
        if (result.size() + 1 > 256) break;
        result.push_back(static_cast<char>(ch));
    }
    return result;
}

static bool parseUnsigned(const std::string& text, uint64_t& value) {
    if (text.empty()) return false;
    for (unsigned char ch : text) if (!std::isdigit(ch)) return false;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

static uint64_t currentTimestampMillis() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

static uint64_t parseMessageTimestamp(const std::string& text) {
    uint64_t timestamp = 0;
    if (text.size() != 13 || !parseUnsigned(text, timestamp)) return 0;
    constexpr uint64_t EARLIEST_TIMESTAMP = 946684800000ull;
    constexpr uint64_t MAX_CLOCK_SKEW_MS = 24ull * 60 * 60 * 1000;
    const uint64_t now = currentTimestampMillis();
    if (timestamp < EARLIEST_TIMESTAMP || timestamp > now + MAX_CLOCK_SKEW_MS) return 0;
    return timestamp;
}

static int decodeBase64Char(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static bool decodeBase64(const std::string& text, std::vector<unsigned char>& output) {
    if (text.size() % 4 != 0) return false;
    output.clear();
    output.reserve((text.size() / 4) * 3);
    for (size_t i = 0; i < text.size(); i += 4) {
        const bool last = i + 4 == text.size();
        const int a = decodeBase64Char(text[i]);
        const int b = decodeBase64Char(text[i + 1]);
        const bool padC = text[i + 2] == '=';
        const bool padD = text[i + 3] == '=';
        const int c = padC ? 0 : decodeBase64Char(text[i + 2]);
        const int d = padD ? 0 : decodeBase64Char(text[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0 ||
            (padC && (!padD || !last)) || (padD && !last)) return false;
        const uint32_t bits = (static_cast<uint32_t>(a) << 18) |
                              (static_cast<uint32_t>(b) << 12) |
                              (static_cast<uint32_t>(c) << 6) |
                              static_cast<uint32_t>(d);
        output.push_back(static_cast<unsigned char>((bits >> 16) & 0xff));
        if (!padC) output.push_back(static_cast<unsigned char>((bits >> 8) & 0xff));
        if (!padD) output.push_back(static_cast<unsigned char>(bits & 0xff));
    }
    return true;
}

static constexpr size_t BUBBLE_PROFILE_MAX_BYTES = 30u * 1024u * 1024u;
static constexpr size_t BUBBLE_PROFILE_IMAGE_MAX_BYTES = 8u * 1024u * 1024u;
static constexpr size_t BUBBLE_PROFILE_VIDEO_OUTPUT_MAX_BYTES = 8u * 1024u * 1024u;
static constexpr size_t BUBBLE_PROFILE_CHUNK_BYTES = 48u * 1024u;
static constexpr size_t BUBBLE_PROFILE_MAX_CHUNKS =
    (BUBBLE_PROFILE_MAX_BYTES + BUBBLE_PROFILE_CHUNK_BYTES - 1) /
    BUBBLE_PROFILE_CHUNK_BYTES;
static bool isSafeFileId(const std::string& fileId);

static std::string encodeBase64(const unsigned char* data, size_t size) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve(((size + 2) / 3) * 4);
    for (size_t index = 0; index < size; index += 3) {
        const uint32_t first = data[index];
        const uint32_t second = index + 1 < size ? data[index + 1] : 0;
        const uint32_t third = index + 2 < size ? data[index + 2] : 0;
        const uint32_t value = (first << 16) | (second << 8) | third;
        encoded.push_back(alphabet[(value >> 18) & 0x3f]);
        encoded.push_back(alphabet[(value >> 12) & 0x3f]);
        encoded.push_back(index + 1 < size ? alphabet[(value >> 6) & 0x3f] : '=');
        encoded.push_back(index + 2 < size ? alphabet[value & 0x3f] : '=');
    }
    return encoded;
}

static bool isBubbleProfileExtension(const std::string& extension) {
    return extension == "png" || extension == "jpg" || extension == "webp" ||
        extension == "gif" || extension == "bmp" || extension == "avif" ||
        extension == "mp4" || extension == "webm";
}

static size_t bubbleProfileMaximumBytes(const std::string& extension) {
    return extension == "mp4" || extension == "webm"
        ? BUBBLE_PROFILE_VIDEO_OUTPUT_MAX_BYTES : BUBBLE_PROFILE_IMAGE_MAX_BYTES;
}

static size_t bubbleProfileInputMaximumBytes(const std::string& extension) {
    return extension == "mp4" || extension == "webm"
        ? BUBBLE_PROFILE_MAX_BYTES : BUBBLE_PROFILE_IMAGE_MAX_BYTES;
}

static bool isValidBubbleTextColor(const std::string& color) {
    return color.size() == 7 && color[0] == '#' &&
        std::all_of(color.begin() + 1, color.end(), [](unsigned char ch) {
            return std::isxdigit(ch) != 0;
        });
}

static bool isValidProfileBio(const std::string& bio) {
    if (bio.size() > 240) return false;
    if (bio.empty()) return true;
    const int wideLength = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, bio.data(), static_cast<int>(bio.size()),
        nullptr, 0);
    if (wideLength <= 0) return false;
    std::wstring wide(static_cast<size_t>(wideLength), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bio.data(),
            static_cast<int>(bio.size()), &wide[0], wideLength) != wideLength) return false;
    size_t codePointCount = 0;
    for (size_t index = 0; index < wide.size(); ++index) {
        const uint32_t codePoint = wide[index];
        if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
            if (++index >= wide.size() || wide[index] < 0xdc00 || wide[index] > 0xdfff)
                return false;
        } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
            return false;
        } else if (codePoint < 0x20 && codePoint != '\n' &&
                   codePoint != '\r' && codePoint != '\t') {
            return false;
        }
        if (++codePointCount > 60) return false;
    }
    return true;
}

static bool isValidLuoguId(const std::string& id) {
    return id.size() <= 12 &&
        std::all_of(id.begin(), id.end(), [](unsigned char ch) {
            return std::isdigit(ch) != 0;
        });
}

static bool fetchLuoguAwardInfo(const std::string& id, LuoguAwardInfo& info,
                                std::string& failureReason) {
    if (id.empty() || !isValidLuoguId(id)) {
        failureReason = "洛谷用户 ID 无效";
        return false;
    }
    std::vector<unsigned char> response;
    DWORD statusCode = 0;
    if (!httpGet("https://www.luogu.com.cn/user/" + id + "?_contentOnly=1",
                 1024 * 1024, response, statusCode, &failureReason)) return false;
    if (statusCode != HTTP_STATUS_OK) {
        failureReason = "洛谷资料请求返回 HTTP " + std::to_string(statusCode);
        return false;
    }
    const std::string html(response.begin(), response.end());
    const size_t marker = html.find("id=\"lentille-context\"");
    const size_t scriptStart = marker == std::string::npos
        ? std::string::npos : html.find('>', marker);
    const size_t contextStart = scriptStart == std::string::npos
        ? std::string::npos : scriptStart + 1;
    const size_t contextEnd = contextStart == std::string::npos
        ? std::string::npos : html.find("</script>", contextStart);
    if (contextEnd == std::string::npos) {
        failureReason = "洛谷资料响应格式无效";
        return false;
    }
    const std::string context = html.substr(contextStart, contextEnd - contextStart);
    const std::string user = getJsonObject(context, "user");
    if (user.empty() || getJsonScalar(user, "uid") != id) {
        failureReason = "洛谷资料中未找到匹配的用户";
        return false;
    }
    uint64_t ccfLevel = 0;
    const std::string levelText = getJsonScalar(user, "ccfLevel");
    if (!levelText.empty() && !parseUnsigned(levelText, ccfLevel)) {
        failureReason = "洛谷 CCF 等级格式无效";
        return false;
    }
    const std::string prizesToken = "\"prizes\"";
    const size_t prizesKey = context.find(prizesToken);
    size_t prizesStart = prizesKey == std::string::npos
        ? std::string::npos : context.find(':', prizesKey + prizesToken.size());
    if (prizesStart != std::string::npos) {
        ++prizesStart;
        while (prizesStart < context.size() &&
               std::isspace(static_cast<unsigned char>(context[prizesStart]))) ++prizesStart;
    }
    if (prizesStart == std::string::npos || prizesStart >= context.size() ||
        context[prizesStart] != '[') {
        failureReason = "洛谷奖项资料格式无效";
        return false;
    }
    ++prizesStart;
    while (prizesStart < context.size() &&
           std::isspace(static_cast<unsigned char>(context[prizesStart]))) ++prizesStart;
    if (context.find(']', prizesStart) == std::string::npos) {
        failureReason = "洛谷奖项资料未完整返回";
        return false;
    }
    info.ccfLevel = ccfLevel;
    info.hasAwards = context[prizesStart] != ']';
    return true;
}

static void startCpoauthAuthorization(std::string clientSecret) {
    if (clientSecret.size() > 2048) {
        clearSensitiveString(clientSecret);
        g_bridge.sendToJs("{\"type\":\"cpoauthResult\",\"success\":false,"
                          "\"message\":\"CP OAuth 客户端密钥过长\"}");
        return;
    }
    bool expected = false;
    if (!g_cpoauthRunning.compare_exchange_strong(expected, true)) {
        clearSensitiveString(clientSecret);
        g_bridge.sendToJs("{\"type\":\"cpoauthResult\",\"success\":false,"
                          "\"message\":\"CP OAuth 授权正在进行中\"}");
        return;
    }
    g_cpoauthCancelled.store(false);
    const std::string clientId = CPOAUTH_CLIENT_ID;
    std::thread([clientId,
                 secret = std::move(clientSecret)]() mutable {
        auto finish = [&] {
            clearSensitiveString(secret);
            g_cpoauthRunning.store(false);
        };
        auto reportFailure = [](const std::string& message) {
            g_bridge.sendToJs("{\"type\":\"cpoauthResult\",\"success\":false,"
                "\"message\":\"" + jsonEscape(message) + "\"}");
        };
        constexpr char redirectUri[] = "http://127.0.0.1:45680/callback";
        const std::string state = randomOAuthValue(32);
        const std::string codeVerifier = randomOAuthValue(48);
        std::array<unsigned char, crypto_hash_sha256_BYTES> challengeBytes{};
        crypto_hash_sha256(challengeBytes.data(),
            reinterpret_cast<const unsigned char*>(codeVerifier.data()),
            static_cast<unsigned long long>(codeVerifier.size()));
        const std::string codeChallenge = base64UrlEncode(
            challengeBytes.data(), challengeBytes.size());
        const std::string authorizationUrl =
            "https://www.cpoauth.com/oauth/authorize?client_id=" +
            formUrlEncode(clientId) + "&redirect_uri=" + formUrlEncode(redirectUri) +
            "&response_type=code&scope=openid%20profile%20link%3Aluogu&state=" +
            formUrlEncode(state) + "&code_challenge=" + formUrlEncode(codeChallenge) +
            "&code_challenge_method=S256";
        std::string code;
        std::string failureReason;
        const std::wstring wideAuthorizationUrl = utf8ToWide(authorizationUrl);
        if (!waitForOAuthCallback(state, code, failureReason, [&] {
                return g_bridge.requestOAuthWindow(wideAuthorizationUrl);
            })) {
            reportFailure(failureReason);
            finish();
            return;
        }
        std::string tokenForm =
            "grant_type=authorization_code&client_id=" + formUrlEncode(clientId) +
            "&redirect_uri=" + formUrlEncode(redirectUri) +
            "&code=" + formUrlEncode(code) +
            "&code_verifier=" + formUrlEncode(codeVerifier);
        if (!secret.empty()) {
            tokenForm += "&client_secret=" + formUrlEncode(secret);
        }
        std::vector<unsigned char> tokenBytes;
        DWORD tokenStatus = 0;
        if (!httpPostForm("https://www.cpoauth.com/api/oauth/token",
                          tokenForm, tokenBytes, tokenStatus, failureReason)) {
            SecureZeroMemory(tokenForm.data(), tokenForm.size());
            reportFailure("CP OAuth token 请求失败：" + failureReason);
            finish();
            return;
        }
        SecureZeroMemory(tokenForm.data(), tokenForm.size());
        std::string tokenResponse(tokenBytes.begin(), tokenBytes.end());
        std::string accessToken = getStr(tokenResponse, "access_token");
        if (tokenStatus != HTTP_STATUS_OK || accessToken.empty()) {
            std::string detail = getStr(tokenResponse, "error_description");
            if (detail.empty()) detail = getStr(tokenResponse, "error");
            clearSensitiveString(accessToken);
            clearSensitiveString(tokenResponse);
            if (!tokenBytes.empty()) SecureZeroMemory(tokenBytes.data(), tokenBytes.size());
            reportFailure(detail.empty()
                ? "CP OAuth token 交换失败（HTTP " + std::to_string(tokenStatus) +
                    "）；请检查客户端认证方式和密钥是否匹配"
                : "CP OAuth token 交换失败：" + detail);
            finish();
            return;
        }

        std::vector<unsigned char> userInfoBytes;
        DWORD userInfoStatus = 0;
        if (!httpGet("https://www.cpoauth.com/api/oauth/userinfo", 1024 * 1024,
                     userInfoBytes, userInfoStatus, &failureReason, nullptr, &accessToken) ||
            userInfoStatus != HTTP_STATUS_OK) {
            clearSensitiveString(accessToken);
            clearSensitiveString(tokenResponse);
            if (!tokenBytes.empty()) SecureZeroMemory(tokenBytes.data(), tokenBytes.size());
            reportFailure(failureReason.empty()
                ? "CP OAuth userinfo 返回 HTTP " + std::to_string(userInfoStatus)
                : "读取 CP OAuth 用户资料失败：" + failureReason);
            finish();
            return;
        }
        clearSensitiveString(accessToken);
        clearSensitiveString(tokenResponse);
        if (!tokenBytes.empty()) SecureZeroMemory(tokenBytes.data(), tokenBytes.size());
        const std::string userInfo(userInfoBytes.begin(), userInfoBytes.end());
        const std::string linkedAccount = getLinkedLuoguAccount(userInfo);
        std::string luoguId;
        for (const char* key : {
                 "platformUid", "uid", "id", "user_id", "userId"}) {
            luoguId = getJsonScalar(linkedAccount, key);
            if (!luoguId.empty()) break;
        }
        if (luoguId.empty()) {
            for (const char* key : {"luogu_uid", "luogu_id"}) {
                luoguId = getJsonScalar(userInfo, key);
                if (!luoguId.empty()) break;
            }
        }
        std::string displayName = getStr(linkedAccount, "platformUsername");
        if (displayName.empty()) displayName = getStr(linkedAccount, "username");
        if (displayName.empty()) displayName = getStr(linkedAccount, "displayName");
        if (displayName.empty()) displayName = getStr(linkedAccount, "name");
        if (displayName.empty()) displayName = getStr(userInfo, "luogu_username");
        if (displayName.empty()) displayName = getStr(userInfo, "preferred_username");
        if (displayName.empty()) displayName = getStr(userInfo, "display_name");
        if (displayName.empty()) displayName = getStr(userInfo, "name");
        if (!isValidLuoguId(luoguId) || luoguId.empty() || displayName.empty()) {
            reportFailure(linkedAccount.empty()
                ? "CP OAuth 未返回已绑定的洛谷账号；请确认授权了 link:luogu 且账号已绑定"
                : "CP OAuth 返回的洛谷账号资料格式无效");
            finish();
            return;
        }
        g_bridge.sendToJs("{\"type\":\"cpoauthResult\",\"success\":true,\"id\":\"" +
            jsonEscape(luoguId) + "\",\"name\":\"" + jsonEscape(displayName) + "\"}");
        finish();
    }).detach();
}

static void sendBubbleAppearanceToPeer(
    const std::string& ip, bool showCard,
    const std::string& textColor, const std::string& luoguId,
    const std::string& bio);

static bool isValidBubbleProfileData(
    const std::string& extension, const std::vector<unsigned char>& bytes) {
    const auto startsWith = [&bytes](std::initializer_list<unsigned char> signature) {
        return bytes.size() >= signature.size() &&
            std::equal(signature.begin(), signature.end(), bytes.begin());
    };
    if (extension == "png")
        return startsWith({0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a});
    if (extension == "jpg") return startsWith({0xff, 0xd8, 0xff});
    if (extension == "webp")
        return bytes.size() >= 12 && startsWith({'R', 'I', 'F', 'F'}) &&
            std::equal(bytes.begin() + 8, bytes.begin() + 12, "WEBP");
    if (extension == "gif")
        return startsWith({'G', 'I', 'F', '8'}) && bytes.size() >= 6 &&
            (bytes[4] == '7' || bytes[4] == '9') && bytes[5] == 'a';
    if (extension == "bmp") return startsWith({'B', 'M'});
    if (extension == "mp4")
        return bytes.size() >= 12 && std::equal(bytes.begin() + 4, bytes.begin() + 8, "ftyp");
    if (extension == "avif") {
        const bool hasAvifHeader = bytes.size() >= 12 &&
            std::equal(bytes.begin() + 4, bytes.begin() + 8, "ftyp");
        return hasAvifHeader &&
            (std::equal(bytes.begin() + 8, bytes.begin() + 12, "avif") ||
             std::equal(bytes.begin() + 8, bytes.begin() + 12, "avis") ||
             std::equal(bytes.begin() + 8, bytes.begin() + 12, "mif1"));
    }
    if (extension == "webm") return startsWith({0x1a, 0x45, 0xdf, 0xa3});
    return false;
}

static std::filesystem::path bubbleProfileDirectory() {
    return std::filesystem::path(getExeDirW()) / L"webview_data" / L"bubble-profiles";
}

static std::string bubblePeerSlug(const std::string& ip) {
    std::string slug;
    slug.reserve(std::min<size_t>(ip.size(), 64));
    for (const unsigned char ch : ip) {
        if (slug.size() >= 64) break;
        slug.push_back(std::isalnum(ch) ? static_cast<char>(ch) : '_');
    }
    return slug.empty() ? "peer" : slug;
}

static std::filesystem::path bubbleProfilePath(
    const std::string& owner, const std::string& extension) {
    return bubbleProfileDirectory() /
        (utf8ToWide(owner) + L"." + utf8ToWide(extension));
}

static bool removeBubbleProfileFiles(const std::string& owner) {
    std::error_code error;
    for (const char* extension : {"png", "jpg", "webp", "gif", "bmp", "avif", "mp4", "webm"}) {
        std::filesystem::remove(bubbleProfilePath(owner, extension), error);
        if (error) return false;
    }
    return true;
}

static bool removeLegacyBubbleFiles() {
    const auto directory = std::filesystem::path(getExeDirW()) /
        L"webview_data" / L"chat-background";
    std::error_code error;
    for (const char* extension : {"png", "jpg", "webp", "gif", "bmp", "avif", "mp4", "webm"}) {
        std::filesystem::remove(directory / (L"background." + utf8ToWide(extension)), error);
        if (error) return false;
    }
    return true;
}

static bool saveBubbleProfileFile(
    const std::string& owner, const std::string& extension,
    const std::vector<unsigned char>& bytes, std::filesystem::path& savedPath) {
    if (!isBubbleProfileExtension(extension) || bytes.empty() ||
        bytes.size() > bubbleProfileMaximumBytes(extension) ||
        !isValidBubbleProfileData(extension, bytes)) return false;
    const std::filesystem::path directory = bubbleProfileDirectory();
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return false;
    savedPath = bubbleProfilePath(owner, extension);
    std::filesystem::path temporary = savedPath;
    temporary += L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output || !output.write(reinterpret_cast<const char*>(bytes.data()),
                                     static_cast<std::streamsize>(bytes.size()))) {
            output.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    if (!MoveFileExW(temporary.c_str(), savedPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    for (const char* oldExtension : {"png", "jpg", "webp", "gif", "bmp", "avif", "mp4", "webm"}) {
        if (extension == oldExtension) continue;
        std::filesystem::remove(bubbleProfilePath(owner, oldExtension), error);
        error.clear();
    }
    return true;
}

static std::filesystem::path findBubbleFfmpegExecutable() {
    const std::filesystem::path executableDirectory(getExeDirW());
    std::error_code error;
    const auto directPath = executableDirectory / L"ffmpeg.exe";
    if (std::filesystem::is_regular_file(directPath, error) && !error) return directPath;

    error.clear();
    std::filesystem::directory_iterator current(executableDirectory, error);
    const std::filesystem::directory_iterator end;
    while (!error && current != end) {
        const auto directoryName = current->path().filename().wstring();
        if (directoryName.rfind(L"ffmpeg-", 0) == 0) {
            const auto candidate = current->path() / L"bin" / L"ffmpeg.exe";
            std::error_code candidateError;
            if (std::filesystem::is_regular_file(candidate, candidateError) &&
                !candidateError) return candidate;
        }
        current.increment(error);
    }

    wchar_t searchPath[MAX_PATH]{};
    const DWORD pathLength = SearchPathW(
        nullptr, L"ffmpeg.exe", nullptr, MAX_PATH, searchPath, nullptr);
    if (pathLength > 0 && pathLength < MAX_PATH) return searchPath;
    return {};
}

static std::wstring quoteProcessArgument(const std::wstring& argument) {
    std::wstring quoted = L"\"";
    size_t backslashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(character);
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            backslashes = 0;
            quoted.push_back(character);
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

static bool compressBubbleProfileVideo(
    const std::string& inputExtension,
    const std::vector<unsigned char>& inputBytes,
    uint64_t durationMs,
    std::vector<unsigned char>& outputBytes,
    std::string& failureReason) {
    if (durationMs == 0 || durationMs > 60000) {
        failureReason = "气泡视频时长无效或超过 1 分钟";
        return false;
    }

    const auto ffmpegPath = findBubbleFfmpegExecutable();
    if (ffmpegPath.empty()) {
        failureReason = "找不到 FFmpeg；请将 FFmpeg 放在程序目录或加入 PATH";
        return false;
    }

    std::error_code error;
    const auto temporaryDirectory = std::filesystem::temp_directory_path(error);
    if (error) {
        failureReason = "无法访问临时目录";
        return false;
    }
    static std::atomic<uint64_t> sequence{0};
    const std::string stem = "LANChat-bubble-" +
        std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(currentTimestampMillis()) + "-" +
        std::to_string(sequence.fetch_add(1));
    const auto inputPath = temporaryDirectory / (stem + "." + inputExtension);
    const auto outputPath = temporaryDirectory / (stem + "-compressed.mp4");
    const auto cleanup = [&inputPath, &outputPath]() {
        std::error_code ignored;
        std::filesystem::remove(inputPath, ignored);
        std::filesystem::remove(outputPath, ignored);
    };
    {
        std::ofstream input(inputPath, std::ios::binary | std::ios::trunc);
        if (!input || !input.write(reinterpret_cast<const char*>(inputBytes.data()),
                                   static_cast<std::streamsize>(inputBytes.size()))) {
            failureReason = "无法写入视频临时文件";
            cleanup();
            return false;
        }
    }

    const uint64_t encodedDurationMs = std::min<uint64_t>(durationMs, 17000);
    const uint64_t bitrateBudget =
        (BUBBLE_PROFILE_VIDEO_OUTPUT_MAX_BYTES - 256 * 1024) * 8;
    const int primaryBitrate = static_cast<int>(std::min<uint64_t>(
        8000000, bitrateBudget * 1000 / encodedDurationMs));
    const std::array<int, 3> videoBitrates{
        primaryBitrate, primaryBitrate * 9 / 10, primaryBitrate * 8 / 10};
    const auto formatDuration = [](uint64_t millis) {
        std::wstring result = std::to_wstring(millis / 1000) + L".";
        const uint64_t fraction = millis % 1000;
        if (fraction < 100) result += L"0";
        if (fraction < 10) result += L"0";
        result += std::to_wstring(fraction);
        return result;
    };
    const std::wstring scaleAndFrameRate =
        L"scale=960:960:force_original_aspect_ratio=decrease:"
        L"force_divisible_by=2,fps=30";
    std::wstring filterArgument;
    std::wstring mapArgument;
    if (durationMs > 17000) {
        const std::wstring filter =
            L"[0:v]setpts=PTS-STARTPTS,split=2[headsrc][tailsrc];"
            L"[headsrc]trim=start=0:duration=7,setpts=PTS-STARTPTS[head];"
            L"[tailsrc]trim=start=" + formatDuration(durationMs - 10000) +
            L":duration=10,setpts=PTS-STARTPTS[tail];"
            L"[head][tail]concat=n=2:v=1:a=0," + scaleAndFrameRate + L"[outv]";
        filterArgument = L" -filter_complex " + quoteProcessArgument(filter);
        mapArgument = L" -map " + quoteProcessArgument(L"[outv]");
    } else {
        filterArgument = L" -vf " + quoteProcessArgument(scaleAndFrameRate);
        mapArgument = L" -map 0:v:0 -t " + formatDuration(encodedDurationMs);
    }

    for (const int videoBitrate : videoBitrates) {
        std::filesystem::remove(outputPath, error);
        error.clear();
        std::wstring commandLine = quoteProcessArgument(ffmpegPath.wstring()) +
            L" -hide_banner -loglevel error -nostdin -y -i " +
            quoteProcessArgument(inputPath.wstring()) + filterArgument +
            mapArgument + L" -an" +
            L" -c:v libx264 -preset veryfast"
            L" -profile:v high -level 3.1 -b:v " +
            std::to_wstring(videoBitrate) + L" -maxrate " +
            std::to_wstring(videoBitrate) + L" -bufsize " +
            std::to_wstring(videoBitrate * 2) +
            L" -pix_fmt yuv420p -movflags +faststart -threads 0 -f mp4 " +
            quoteProcessArgument(outputPath.wstring());
        std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
        mutableCommand.push_back(L'\0');

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(ffmpegPath.c_str(), mutableCommand.data(), nullptr, nullptr,
                            FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                            &startup, &process)) {
            failureReason = "启动 FFmpeg 失败（Windows " +
                std::to_string(GetLastError()) + "）";
            cleanup();
            return false;
        }
        CloseHandle(process.hThread);
        const DWORD waitResult = WaitForSingleObject(process.hProcess, 120000);
        if (waitResult != WAIT_OBJECT_0) {
            if (waitResult == WAIT_TIMEOUT) {
                TerminateProcess(process.hProcess, ERROR_TIMEOUT);
                WaitForSingleObject(process.hProcess, INFINITE);
                failureReason = "FFmpeg 压缩超时";
            } else {
                failureReason = "等待 FFmpeg 完成失败（Windows " +
                    std::to_string(GetLastError()) + "）";
            }
            CloseHandle(process.hProcess);
            cleanup();
            return false;
        }
        DWORD exitCode = 1;
        const bool gotExitCode = GetExitCodeProcess(process.hProcess, &exitCode) != FALSE;
        CloseHandle(process.hProcess);
        if (!gotExitCode || exitCode != 0) {
            failureReason = "FFmpeg 无法解码或压缩此视频";
            cleanup();
            return false;
        }

        const uintmax_t outputSize = std::filesystem::file_size(outputPath, error);
        if (error || outputSize == 0) {
            failureReason = "FFmpeg 未生成有效视频";
            cleanup();
            return false;
        }
        if (outputSize > BUBBLE_PROFILE_VIDEO_OUTPUT_MAX_BYTES) continue;

        outputBytes.resize(static_cast<size_t>(outputSize));
        std::ifstream output(outputPath, std::ios::binary);
        if (!output || !output.read(reinterpret_cast<char*>(outputBytes.data()),
                                    static_cast<std::streamsize>(outputBytes.size())) ||
            !isValidBubbleProfileData("mp4", outputBytes)) {
            outputBytes.clear();
            failureReason = "FFmpeg 输出的视频无效";
            cleanup();
            return false;
        }
        cleanup();
        return true;
    }
    failureReason = "视频压缩后仍超过 8 MB";
    cleanup();
    return false;
}

static std::string bubbleProfileTransferId() {
    return std::to_string(currentTimestampMillis()) + "-" +
        std::to_string(g_bubbleTransferSequence.fetch_add(1));
}

static void sendBubbleProfileToPeer(const std::string& ip) {
    if (ip.empty() || isPeerBlocked(ip) || !hasConnectedPeer(ip)) return;
    std::lock_guard<std::mutex> sendLock(g_bubbleSendMutex);
    std::string extension;
    std::vector<unsigned char> bytes;
    const auto loadProfile = [&](const std::filesystem::path& path, const char* candidate) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error) return false;
        const uintmax_t size = std::filesystem::file_size(path, error);
        if (error || size == 0 || size > bubbleProfileMaximumBytes(candidate)) return false;
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        bytes.resize(static_cast<size_t>(size));
        if (!input.read(reinterpret_cast<char*>(bytes.data()),
                        static_cast<std::streamsize>(bytes.size())) ||
            !isValidBubbleProfileData(candidate, bytes)) {
            bytes.clear();
            return false;
        }
        extension = candidate;
        return true;
    };
    for (const char* candidate : {"png", "jpg", "webp", "gif", "bmp", "avif", "mp4", "webm"}) {
        if (loadProfile(bubbleProfilePath("self", candidate), candidate)) break;
    }
    if (bytes.empty()) {
        const auto legacyDirectory = std::filesystem::path(getExeDirW()) /
            L"webview_data" / L"chat-background";
        for (const char* candidate : {"png", "jpg", "webp", "gif", "bmp", "avif", "mp4", "webm"}) {
            if (loadProfile(legacyDirectory / (L"background." + utf8ToWide(candidate)), candidate))
                break;
        }
    }

    if (bytes.empty()) {
        const std::string payload = "{\"version\":\"" + std::string(LANCHAT_VERSION) +
            "\",\"action\":\"clear\"}";
        sendEncryptedToIp(ip, 0x15, payload);
        return;
    }

    const std::string transferId = bubbleProfileTransferId();
    const size_t chunkCount =
        (bytes.size() + BUBBLE_PROFILE_CHUNK_BYTES - 1) / BUBBLE_PROFILE_CHUNK_BYTES;
    const std::string offer = "{\"version\":\"" + std::string(LANCHAT_VERSION) +
        "\",\"action\":\"set\",\"transferId\":\"" + transferId +
        "\",\"extension\":\"" + extension +
        "\",\"fileSize\":\"" + std::to_string(bytes.size()) +
        "\",\"chunkCount\":\"" + std::to_string(chunkCount) + "\"}";
    if (!sendEncryptedToIp(ip, 0x15, offer)) return;
    for (size_t index = 0; index < chunkCount; ++index) {
        const size_t offset = index * BUBBLE_PROFILE_CHUNK_BYTES;
        const size_t count = std::min(BUBBLE_PROFILE_CHUNK_BYTES, bytes.size() - offset);
        const std::string data = encodeBase64(bytes.data() + offset, count);
        const std::string chunk = "{\"transferId\":\"" + transferId +
            "\",\"chunkIndex\":\"" + std::to_string(index) +
            "\",\"data\":\"" + data + "\"}";
        if (!sendEncryptedToIp(ip, 0x16, chunk)) {
            printf("[bubble] sync to %s failed at chunk %zu\n", ip.c_str(), index);
            fflush(stdout);
            return;
        }
    }
    printf("[bubble] shared profile with %s (%zu bytes)\n", ip.c_str(), bytes.size());
    fflush(stdout);
}

static void broadcastBubbleProfile() {
    std::vector<std::string> peers;
    {
        std::lock_guard<std::mutex> lock(g_peersMutex);
        for (const auto& entry : g_sessions) {
            if (entry.second && std::find(peers.begin(), peers.end(), entry.second->ip) == peers.end())
                peers.push_back(entry.second->ip);
        }
    }
    for (const auto& ip : peers) sendBubbleProfileToPeer(ip);
}

static void handleBubbleProfileOffer(
    const std::shared_ptr<PeerSession>& session, const std::string& plain) {
    const std::string version = getStr(plain, "version");
    if (!incomingPeerVersionAllowed(session->ip, version)) return;
    const std::string action = getStr(plain, "action");
    const std::string owner = bubblePeerSlug(session->ip);
    if (action == "clear") {
        {
            const std::string prefix = session->ip + "|";
            std::lock_guard<std::mutex> lock(g_bubbleTransferMutex);
            for (auto it = g_incomingBubbleProfiles.begin();
                 it != g_incomingBubbleProfiles.end();) {
                if (it->first.rfind(prefix, 0) == 0)
                    it = g_incomingBubbleProfiles.erase(it);
                else
                    ++it;
            }
        }
        if (!removeBubbleProfileFiles(owner)) {
            g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"删除对方气泡样式失败\"}");
            return;
        }
        g_bridge.sendToJs("{\"type\":\"bubbleProfileCleared\",\"from\":\"" +
                          jsonEscape(session->ip) + "\"}");
        return;
    }
    const std::string transferId = getStr(plain, "transferId");
    const std::string extension = getStr(plain, "extension");
    uint64_t fileSize = 0;
    uint64_t chunkCount = 0;
    if (action != "set" || !isSafeFileId(transferId) ||
        !isBubbleProfileExtension(extension) ||
        !parseUnsigned(getStr(plain, "fileSize"), fileSize) ||
        !parseUnsigned(getStr(plain, "chunkCount"), chunkCount) ||
        fileSize == 0 || fileSize > bubbleProfileMaximumBytes(extension)) return;
    const uint64_t expectedChunks =
        (fileSize + BUBBLE_PROFILE_CHUNK_BYTES - 1) / BUBBLE_PROFILE_CHUNK_BYTES;
    if (chunkCount != expectedChunks || chunkCount > BUBBLE_PROFILE_MAX_CHUNKS) return;

    IncomingBubbleProfile transfer;
    transfer.extension = extension;
    transfer.data.resize(static_cast<size_t>(fileSize));
    transfer.receivedChunks.resize(static_cast<size_t>(chunkCount), false);
    transfer.createdAt = std::chrono::steady_clock::now();
    const std::string key = session->ip + "|" + transferId;
    {
        std::lock_guard<std::mutex> lock(g_bubbleTransferMutex);
        const auto now = std::chrono::steady_clock::now();
        for (auto it = g_incomingBubbleProfiles.begin(); it != g_incomingBubbleProfiles.end();) {
            if (now - it->second.createdAt > std::chrono::minutes(1))
                it = g_incomingBubbleProfiles.erase(it);
            else
                ++it;
        }
        if (g_incomingBubbleProfiles.size() >= 8 &&
            g_incomingBubbleProfiles.find(key) == g_incomingBubbleProfiles.end()) return;
        g_incomingBubbleProfiles[key] = std::move(transfer);
    }
}

static void handleBubbleProfileChunk(
    const std::shared_ptr<PeerSession>& session, const std::string& plain) {
    const std::string transferId = getStr(plain, "transferId");
    uint64_t chunkIndex = 0;
    if (!isSafeFileId(transferId) ||
        !parseUnsigned(getStr(plain, "chunkIndex"), chunkIndex)) return;
    std::vector<unsigned char> decoded;
    if (!decodeBase64(getStr(plain, "data"), decoded)) return;
    const std::string key = session->ip + "|" + transferId;
    std::string extension;
    std::vector<unsigned char> completed;
    {
        std::lock_guard<std::mutex> lock(g_bubbleTransferMutex);
        auto transfer = g_incomingBubbleProfiles.find(key);
        if (transfer == g_incomingBubbleProfiles.end() ||
            chunkIndex >= transfer->second.receivedChunks.size()) return;
        auto& current = transfer->second;
        if (current.receivedChunks[static_cast<size_t>(chunkIndex)]) return;
        const size_t offset = static_cast<size_t>(chunkIndex) * BUBBLE_PROFILE_CHUNK_BYTES;
        const size_t expectedBytes = std::min(
            BUBBLE_PROFILE_CHUNK_BYTES, current.data.size() - offset);
        if (decoded.size() != expectedBytes) {
            g_incomingBubbleProfiles.erase(transfer);
            return;
        }
        std::copy(decoded.begin(), decoded.end(), current.data.begin() + offset);
        current.receivedChunks[static_cast<size_t>(chunkIndex)] = true;
        current.receivedBytes += decoded.size();
        if (current.receivedBytes == current.data.size()) {
            extension = current.extension;
            completed = std::move(current.data);
            g_incomingBubbleProfiles.erase(transfer);
        }
    }
    if (completed.empty()) return;
    std::filesystem::path savedPath;
    if (!saveBubbleProfileFile(bubblePeerSlug(session->ip), extension, completed, savedPath)) {
        g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"收到的聊天气泡样式无效或无法保存\"}");
        return;
    }
    g_bridge.sendToJs("{\"type\":\"bubbleProfileReceived\",\"from\":\"" +
        jsonEscape(session->ip) + "\",\"path\":\"" +
        jsonEscape(wideToUtf8(savedPath.wstring())) + "\"}");
}

static void handleBubbleAppearance(
    const std::shared_ptr<PeerSession>& session, const std::string& plain) {
    if (!incomingPeerVersionAllowed(session->ip, getStr(plain, "version"))) return;
    const std::string action = getStr(plain, "action");
    if (action == "request") {
        g_bridge.sendToJs("{\"type\":\"bubbleAppearanceRequest\",\"from\":\"" +
            jsonEscape(session->ip) + "\"}");
        return;
    }
    if (action != "set") return;
    const std::string textColor = getStr(plain, "textColor");
    const std::string bio = getStr(plain, "bio");
    const bool cpoauthVerified = getBool(plain, "cpoauthVerified");
    const std::string luoguId = cpoauthVerified ? getStr(plain, "luoguId") : "";
    if (!isValidBubbleTextColor(textColor) || !isValidLuoguId(luoguId) ||
        !isValidProfileBio(bio)) return;
    g_bridge.sendToJs("{\"type\":\"bubbleAppearanceReceived\",\"from\":\"" +
        jsonEscape(session->ip) + "\",\"showCard\":" +
        (getBool(plain, "showCard") ? "true" : "false") +
        ",\"textColor\":\"" + textColor + "\",\"cpoauthVerified\":" +
        (cpoauthVerified && !luoguId.empty() ? "true" : "false") +
        ",\"luoguId\":\"" + luoguId + "\",\"bio\":\"" +
        jsonEscape(bio) + "\"}");
}

static void sendBubbleAppearanceToPeer(
    const std::string& ip, bool showCard,
    const std::string& textColor, const std::string& luoguId,
    const std::string& bio) {
    if (ip.empty() || isPeerBlocked(ip) || !hasConnectedPeer(ip) ||
        !isValidBubbleTextColor(textColor) || !isValidLuoguId(luoguId) ||
        !isValidProfileBio(bio)) return;
    const std::string payload = "{\"version\":\"" + std::string(LANCHAT_VERSION) +
        "\",\"action\":\"set\",\"showCard\":" + (showCard ? "true" : "false") +
        ",\"textColor\":\"" + textColor +
        "\",\"cpoauthVerified\":" + (!luoguId.empty() ? "true" : "false") +
        ",\"luoguId\":\"" + luoguId + "\",\"bio\":\"" +
        jsonEscape(bio) + "\"}";
    sendEncryptedToIp(ip, 0x17, payload);
}

static bool isSafeFileId(const std::string& fileId) {
    if (fileId.empty() || fileId.size() > 64) return false;
    return std::all_of(fileId.begin(), fileId.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '-' || ch == '_';
    });
}

static std::string incomingFileOfferKey(
    const std::string& ip, const std::string& groupId, const std::string& fileId) {
    return ip + "|" + groupId + "|" + fileId;
}

static std::string outgoingFileOfferKey(
    const std::string& chatType, const std::string& chatId, const std::string& fileId) {
    return chatType + "|" + chatId + "|" + fileId;
}

static std::string fileOfferResponsePayload(
    const std::string& fileId, const std::string& groupId, bool accepted) {
    return "{\"fileId\":\"" + jsonEscape(fileId) +
        "\",\"groupId\":\"" + jsonEscape(groupId) +
        "\",\"accepted\":" + (accepted ? "true}" : "false}");
}

static void notifyFileOfferReady(const std::string& fileId, size_t acceptedCount) {
    g_bridge.sendToJs("{\"type\":\"fileOfferReady\",\"fileId\":\"" +
        jsonEscape(fileId) + "\",\"acceptedCount\":" +
        std::to_string(acceptedCount) + "}");
}

static void recordOutgoingFileOfferResponse(
    const std::string& key, const std::string& from, bool accepted) {
    std::string fileId;
    size_t acceptedCount = 0;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        auto it = g_outgoingFileOffers.find(key);
        if (it == g_outgoingFileOffers.end() || it->second.ready ||
            std::find(it->second.targets.begin(), it->second.targets.end(), from) ==
                it->second.targets.end()) return;
        const bool firstResponse = it->second.responded.insert(from).second;
        if (firstResponse && accepted) it->second.accepted.insert(from);
        if (it->second.responded.size() == it->second.targets.size()) {
            it->second.ready = true;
            it->second.expiresAt = GetTickCount64() + FILE_OFFER_RETENTION_MS;
        }
        ready = it->second.ready;
        fileId = it->second.fileId;
        acceptedCount = it->second.accepted.size();
    }
    if (ready) notifyFileOfferReady(fileId, acceptedCount);
}

static void expireFileOffers(ULONGLONG now) {
    std::vector<std::pair<std::string, size_t>> readyOffers;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        for (auto it = g_incomingFileOffers.begin(); it != g_incomingFileOffers.end();) {
            if (now >= it->second.expiresAt) it = g_incomingFileOffers.erase(it);
            else ++it;
        }
        for (auto it = g_outgoingFileOffers.begin(); it != g_outgoingFileOffers.end();) {
            OutgoingFileOffer& offer = it->second;
            if (!offer.ready && now >= offer.expiresAt) {
                offer.ready = true;
                offer.expiresAt = now + FILE_OFFER_RETENTION_MS;
                readyOffers.emplace_back(offer.fileId, offer.accepted.size());
                ++it;
            } else if (offer.ready && now >= offer.expiresAt) {
                it = g_outgoingFileOffers.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& offer : readyOffers) notifyFileOfferReady(offer.first, offer.second);
}

static std::filesystem::path downloadDirectory() {
    wchar_t profile[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (!length || length >= MAX_PATH) return {};
    return std::filesystem::path(profile) / L"Downloads" / L"LANChat";
}

static std::wstring safeFileName(const std::string& utf8Name) {
    if (utf8Name.empty()) return L"file";
    const int wideLength = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8Name.data(),
        static_cast<int>(utf8Name.size()), nullptr, 0);
    if (wideLength <= 0) return L"file";
    std::wstring name(static_cast<size_t>(wideLength), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8Name.data(),
                        static_cast<int>(utf8Name.size()), &name[0], wideLength);
    for (wchar_t& ch : name) {
        if (ch < 32 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
            ch = L'_';
        }
    }
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    if (name.empty()) name = L"file";
    if (name.size() > 120) {
        const std::filesystem::path original(name);
        const std::wstring extension = original.extension().wstring();
        const size_t maxStem = extension.size() < 40 ? 120 - extension.size() : 80;
        name = original.stem().wstring().substr(0, maxStem) + extension;
    }
    const std::wstring stem = std::filesystem::path(name).stem().wstring();
    const std::wstring upperStem = [&stem] {
        std::wstring upper = stem;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towupper(ch));
        });
        return upper;
    }();
    if (upperStem == L"CON" || upperStem == L"PRN" || upperStem == L"AUX" ||
        upperStem == L"NUL" || upperStem == L"COM1" || upperStem == L"COM2" ||
        upperStem == L"COM3" || upperStem == L"COM4" || upperStem == L"COM5" ||
        upperStem == L"COM6" || upperStem == L"COM7" || upperStem == L"COM8" ||
        upperStem == L"COM9" || upperStem == L"LPT1" || upperStem == L"LPT2" ||
        upperStem == L"LPT3" || upperStem == L"LPT4" || upperStem == L"LPT5" ||
        upperStem == L"LPT6" || upperStem == L"LPT7" || upperStem == L"LPT8" ||
        upperStem == L"LPT9") name.insert(name.begin(), L'_');
    return name;
}

static std::string wideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        &result[0], size, nullptr, nullptr);
    return result;
}

static std::filesystem::path uniqueDownloadPath(
    const std::filesystem::path& directory, const std::wstring& fileName) {
    const std::filesystem::path desired = directory / fileName;
    std::error_code error;
    if (!std::filesystem::exists(desired, error)) return desired;
    const std::filesystem::path stem = desired.stem();
    const std::filesystem::path extension = desired.extension();
    for (unsigned int index = 1; index < 10000; ++index) {
        const auto candidate = directory /
            (stem.wstring() + L" (" + std::to_wstring(index) + L")" + extension.wstring());
        error.clear();
        if (!std::filesystem::exists(candidate, error)) return candidate;
    }
    return {};
}

static void pushFileReceiveFailed(const std::string& name) {
    g_bridge.sendToJs("{\"type\":\"fileReceiveFailed\",\"name\":\"" +
                      jsonEscape(name) + "\"}");
}

static void handleIncomingFileOffer(const std::shared_ptr<PeerSession>& session,
                                    const std::string& plain) {
    const std::string fileId = getStr(plain, "fileId");
    const std::string groupId = getStr(plain, "groupId");
    const std::string fileName = getStr(plain, "fileName");
    uint64_t fileSize = 0;
    if (!isSafeFileId(fileId) || fileName.empty() || fileName.size() > 1024 ||
        !parseUnsigned(getStr(plain, "fileSize"), fileSize) ||
        fileSize > MAX_TRANSFER_BYTES) {
        sendEncryptedToIp(session->ip, 0x32,
                          fileOfferResponsePayload(fileId, groupId, false));
        return;
    }
    if (!groupId.empty()) {
        bool authorized = false;
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto group = g_groups.find(groupId);
            if (group != g_groups.end()) {
                authorized = std::find(group->second.members.begin(),
                                       group->second.members.end(),
                                       session->ip) != group->second.members.end();
            }
        }
        if (!authorized) {
            sendEncryptedToIp(session->ip, 0x32,
                              fileOfferResponsePayload(fileId, groupId, false));
            return;
        }
    }

    const std::string offerKey = incomingFileOfferKey(session->ip, groupId, fileId);
    const ULONGLONG now = GetTickCount64();
    bool accepted = fileSize <= AUTO_ACCEPT_FILE_BYTES;
    bool alreadyPending = false;
    bool metadataMismatch = false;
    bool atCapacity = false;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        for (auto it = g_incomingFileOffers.begin(); it != g_incomingFileOffers.end();) {
            if (now >= it->second.expiresAt) it = g_incomingFileOffers.erase(it);
            else ++it;
        }
        auto existing = g_incomingFileOffers.find(offerKey);
        if (existing != g_incomingFileOffers.end()) {
            metadataMismatch = existing->second.fileName != fileName ||
                               existing->second.size != fileSize;
            if (!metadataMismatch) {
                accepted = existing->second.accepted;
                alreadyPending = !accepted;
            }
        } else if (g_incomingFileOffers.size() >= MAX_ACTIVE_TRANSFERS) {
            atCapacity = true;
        } else {
            IncomingFileOffer offer;
            offer.fileId = fileId;
            offer.groupId = groupId;
            offer.fileName = fileName;
            offer.size = fileSize;
            offer.accepted = accepted;
            offer.expiresAt = now + (accepted ? FILE_OFFER_RETENTION_MS : FILE_OFFER_TIMEOUT_MS);
            g_incomingFileOffers.emplace(offerKey, std::move(offer));
        }
    }
    if (metadataMismatch) {
        sendEncryptedToIp(session->ip, 0x32,
                          fileOfferResponsePayload(fileId, groupId, false));
        return;
    }
    if (atCapacity) {
        sendEncryptedToIp(session->ip, 0x32,
                          fileOfferResponsePayload(fileId, groupId, false));
        return;
    }
    if (alreadyPending) return;
    if (accepted) {
        if (!sendEncryptedToIp(session->ip, 0x32,
                               fileOfferResponsePayload(fileId, groupId, true))) {
            std::lock_guard<std::mutex> lk(g_fileTransferMutex);
            g_incomingFileOffers.erase(offerKey);
        }
        return;
    }

    g_bridge.sendToJs("{\"type\":\"fileOffer\",\"fileId\":\"" +
        jsonEscape(fileId) + "\",\"groupId\":\"" + jsonEscape(groupId) +
        "\",\"from\":\"" + jsonEscape(session->ip) +
        "\",\"name\":\"" + jsonEscape(fileName) +
        "\",\"size\":\"" + std::to_string(fileSize) + "\"}");
}

static void respondToIncomingFileOffer(const std::string& from,
                                       const std::string& groupId,
                                       const std::string& fileId,
                                       bool accepted) {
    const std::string offerKey = incomingFileOfferKey(from, groupId, fileId);
    bool offerUnavailable = false;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        auto it = g_incomingFileOffers.find(offerKey);
        if (it == g_incomingFileOffers.end() || it->second.accepted ||
            GetTickCount64() >= it->second.expiresAt) {
            offerUnavailable = true;
        } else if (accepted) {
            it->second.accepted = true;
            it->second.expiresAt = GetTickCount64() + FILE_OFFER_RETENTION_MS;
        } else {
            g_incomingFileOffers.erase(it);
        }
    }
    if (offerUnavailable) {
        g_bridge.sendToJs("{\"type\":\"fileOfferResponseFailed\",\"fileId\":\"" +
            jsonEscape(fileId) + "\"}");
        return;
    }
    if (!sendEncryptedToIp(from, 0x32,
                           fileOfferResponsePayload(fileId, groupId, accepted))) {
        if (accepted) {
            std::lock_guard<std::mutex> lk(g_fileTransferMutex);
            g_incomingFileOffers.erase(offerKey);
        }
        g_bridge.sendToJs("{\"type\":\"fileOfferResponseFailed\",\"fileId\":\"" +
            jsonEscape(fileId) + "\"}");
    }
}

static void handleIncomingFileOfferResponse(const std::shared_ptr<PeerSession>& session,
                                            const std::string& plain) {
    const std::string fileId = getStr(plain, "fileId");
    const std::string groupId = getStr(plain, "groupId");
    const std::string key = groupId.empty()
        ? outgoingFileOfferKey("peer", session->ip, fileId)
        : outgoingFileOfferKey("group", groupId, fileId);
    recordOutgoingFileOfferResponse(key, session->ip, getBool(plain, "accepted"));
}

static void handleIncomingFileChunk(const std::shared_ptr<PeerSession>& session,
                                    const std::string& plain) {
    const std::string fileId = getStr(plain, "fileId");
    const std::string groupId = getStr(plain, "groupId");
    const std::string fileName = getStr(plain, "fileName");
    const std::string data = getStr(plain, "data");
    uint64_t fileSize = 0, chunkIndex = 0, chunkCount = 0;
    if (!isSafeFileId(fileId) || fileName.empty() || fileName.size() > 1024 ||
        !parseUnsigned(getStr(plain, "fileSize"), fileSize) ||
        !parseUnsigned(getStr(plain, "chunkIndex"), chunkIndex) ||
        !parseUnsigned(getStr(plain, "chunkCount"), chunkCount) ||
        fileSize > MAX_TRANSFER_BYTES) {
        printf("[file] rejected invalid transfer metadata from %s\n", session->ip.c_str());
        fflush(stdout);
        pushFileReceiveFailed(fileName);
        return;
    }
    const uint64_t expectedCount = fileSize == 0 ? 1 :
        (fileSize + FILE_CHUNK_BYTES - 1) / FILE_CHUNK_BYTES;
    if (chunkCount != expectedCount || chunkIndex >= chunkCount ||
        chunkCount > MAX_TRANSFER_BYTES / FILE_CHUNK_BYTES + 1) {
        pushFileReceiveFailed(fileName);
        return;
    }
    if (!groupId.empty()) {
        bool authorized = false;
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto group = g_groups.find(groupId);
            if (group != g_groups.end()) {
                authorized = std::find(group->second.members.begin(),
                                       group->second.members.end(),
                                       session->ip) != group->second.members.end();
            }
        }
        if (!authorized) {
            printf("[file] rejected group transfer from non-member %s\n", session->ip.c_str());
            fflush(stdout);
            return;
        }
    }

    const std::string offerKey = incomingFileOfferKey(session->ip, groupId, fileId);
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        auto offer = g_incomingFileOffers.find(offerKey);
        if (offer == g_incomingFileOffers.end() || !offer->second.accepted ||
            offer->second.fileName != fileName || offer->second.size != fileSize ||
            GetTickCount64() >= offer->second.expiresAt) {
            pushFileReceiveFailed(fileName);
            return;
        }
        offer->second.expiresAt = GetTickCount64() + FILE_OFFER_RETENTION_MS;
    }

    std::vector<unsigned char> decoded;
    const size_t offset = static_cast<size_t>(chunkIndex) * FILE_CHUNK_BYTES;
    const size_t expectedBytes = fileSize == 0 ? 0 :
        static_cast<size_t>(std::min<uint64_t>(FILE_CHUNK_BYTES, fileSize - offset));
    if (!decodeBase64(data, decoded) || decoded.size() != expectedBytes) {
        pushFileReceiveFailed(fileName);
        return;
    }

    const std::string transferKey = session->ip + "|" + groupId + "|" + fileId;
    bool complete = false;
    bool failed = false;
    std::shared_ptr<IncomingFileTransfer> transfer;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        const ULONGLONG now = GetTickCount64();
        for (auto it = g_incomingTransfers.begin(); it != g_incomingTransfers.end();) {
            if (now - it->second->lastActivity > 5 * 60 * 1000) {
                it->second->stream.close();
                std::error_code ignored;
                std::filesystem::remove(it->second->temporaryPath, ignored);
                it = g_incomingTransfers.erase(it);
            } else {
                ++it;
            }
        }
        auto it = g_incomingTransfers.find(transferKey);
        if (it == g_incomingTransfers.end()) {
            if (g_incomingTransfers.size() >= MAX_ACTIVE_TRANSFERS) {
                failed = true;
            } else {
                const std::filesystem::path directory = downloadDirectory();
                std::error_code error;
                std::filesystem::create_directories(directory, error);
                if (directory.empty() || error) {
                    failed = true;
                } else {
                    transfer = std::make_shared<IncomingFileTransfer>();
                    transfer->fileId = fileId;
                    transfer->groupId = groupId;
                    transfer->name = safeFileName(fileName);
                    transfer->size = fileSize;
                    transfer->chunkCount = static_cast<size_t>(chunkCount);
                    transfer->lastActivity = now;
                    transfer->received.resize(transfer->chunkCount, false);
                    const size_t suffix = std::hash<std::string>{}(transferKey);
                    transfer->temporaryPath = directory /
                        (L".lanchat-" + std::wstring(fileId.begin(), fileId.end()) +
                         L"-" + std::to_wstring(suffix) + L".part");
                    transfer->finalPath = uniqueDownloadPath(directory, transfer->name);
                    if (transfer->finalPath.empty()) {
                        failed = true;
                    } else {
                        transfer->stream.open(transfer->temporaryPath,
                            std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
                        if (!transfer->stream) {
                            failed = true;
                        } else {
                            g_incomingTransfers.emplace(transferKey, transfer);
                        }
                    }
                }
            }
        } else {
            transfer = it->second;
            if (transfer->size != fileSize || transfer->chunkCount != chunkCount ||
                transfer->groupId != groupId || transfer->name != safeFileName(fileName))
                failed = true;
            transfer->lastActivity = now;
        }

        if (!failed && transfer) {
            if (!decoded.empty()) {
                transfer->stream.clear();
                transfer->stream.seekp(static_cast<std::streamoff>(offset));
                transfer->stream.write(reinterpret_cast<const char*>(decoded.data()),
                                       static_cast<std::streamsize>(decoded.size()));
                if (!transfer->stream) failed = true;
            }
            if (!failed && !transfer->received[static_cast<size_t>(chunkIndex)]) {
                transfer->received[static_cast<size_t>(chunkIndex)] = true;
                ++transfer->chunksReceived;
            }
            if (!failed && transfer->chunksReceived == transfer->chunkCount) {
                transfer->stream.flush();
                if (!transfer->stream) {
                    failed = true;
                } else {
                    transfer->stream.close();
                    std::error_code error;
                    std::filesystem::rename(transfer->temporaryPath, transfer->finalPath, error);
                    if (error) failed = true;
                    else complete = true;
                }
            }
        }

        if (failed || complete) {
            auto it = g_incomingTransfers.find(transferKey);
            if (it != g_incomingTransfers.end()) g_incomingTransfers.erase(it);
            g_incomingFileOffers.erase(offerKey);
            if (failed && transfer) {
                transfer->stream.close();
                std::error_code ignored;
                std::filesystem::remove(transfer->temporaryPath, ignored);
            }
        }
    }

    if (failed) {
        printf("[file] receive failed for %s from %s\n", fileName.c_str(), session->ip.c_str());
        fflush(stdout);
        pushFileReceiveFailed(fileName);
    } else if (complete) {
        const std::string path = wideToUtf8(transfer->finalPath.wstring());
        g_bridge.sendToJs("{\"type\":\"fileReceived\",\"fileId\":\"" + jsonEscape(fileId) +
            "\",\"groupId\":\"" + jsonEscape(groupId) +
            "\",\"from\":\"" + jsonEscape(session->ip) +
            "\",\"name\":\"" + jsonEscape(fileName) +
            "\",\"size\":\"" + std::to_string(fileSize) +
            "\",\"path\":\"" + jsonEscape(path) + "\"}");
        queueDesktopNotification("收到文件", fileName,
            (groupId.empty() ? "peer:" + session->ip : "group:" + groupId));
    }
}

static void sendFileSendFailed(const std::string& fileId) {
    g_bridge.sendToJs("{\"type\":\"fileSendFailed\",\"fileId\":\"" +
                      jsonEscape(fileId) + "\"}");
}

static void handleSendFileOffer(const std::string& json) {
    const std::string chatType = getStr(json, "chatType");
    const std::string chatId = getStr(json, "chatId");
    const std::string fileId = getStr(json, "fileId");
    const std::string fileName = getStr(json, "fileName");
    uint64_t fileSize = 0;
    if ((chatType != "peer" && chatType != "group") || chatId.empty() ||
        !isSafeFileId(fileId) || fileName.empty() || fileName.size() > 1024 ||
        !parseUnsigned(getStr(json, "fileSize"), fileSize) ||
        fileSize > MAX_TRANSFER_BYTES) {
        notifyFileOfferReady(fileId, 0);
        return;
    }

    std::vector<std::string> targets;
    if (chatType == "peer") {
        if (isPeerBlocked(chatId)) {
            notifyFileOfferReady(fileId, 0);
            return;
        }
        targets.push_back(chatId);
    } else {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        auto group = g_groups.find(chatId);
        if (group != g_groups.end()) {
            const auto localIps = getLocalIps();
            const bool member = std::any_of(group->second.members.begin(),
                group->second.members.end(), [&localIps](const std::string& ip) {
                    return std::find(localIps.begin(), localIps.end(), ip) != localIps.end();
                });
            if (member) {
                for (const auto& ip : group->second.members) {
                    if (std::find(localIps.begin(), localIps.end(), ip) == localIps.end() &&
                        !isPeerBlocked(ip) &&
                        std::find(targets.begin(), targets.end(), ip) == targets.end()) {
                        targets.push_back(ip);
                    }
                }
            }
        }
    }

    const std::string key = outgoingFileOfferKey(chatType, chatId, fileId);
    if (targets.empty()) {
        notifyFileOfferReady(fileId, 0);
        return;
    }
    bool duplicateOffer = false;
    {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        if (g_outgoingFileOffers.find(key) != g_outgoingFileOffers.end()) {
            duplicateOffer = true;
        } else {
            OutgoingFileOffer offer;
            offer.fileId = fileId;
            offer.chatType = chatType;
            offer.chatId = chatId;
            offer.fileName = fileName;
            offer.size = fileSize;
            offer.targets = targets;
            offer.expiresAt = GetTickCount64() + FILE_OFFER_TIMEOUT_MS;
            g_outgoingFileOffers.emplace(key, std::move(offer));
        }
    }
    if (duplicateOffer) {
        notifyFileOfferReady(fileId, 0);
        return;
    }

    const std::string groupId = chatType == "group" ? chatId : "";
    const std::string payload = "{\"fileId\":\"" + jsonEscape(fileId) +
        "\",\"groupId\":\"" + jsonEscape(groupId) +
        "\",\"fileName\":\"" + jsonEscape(fileName) +
        "\",\"fileSize\":\"" + std::to_string(fileSize) + "\"}";
    for (const auto& target : targets) {
        if (!sendEncryptedToIp(target, 0x31, payload))
            recordOutgoingFileOfferResponse(key, target, false);
    }
}

static void handleSendFileChunk(const std::string& json) {
    const std::string chatType = getStr(json, "chatType");
    const std::string chatId = getStr(json, "chatId");
    const std::string fileId = getStr(json, "fileId");
    const std::string fileName = getStr(json, "fileName");
    const std::string data = getStr(json, "data");
    uint64_t fileSize = 0, chunkIndex = 0, chunkCount = 0;
    bool valid = isSafeFileId(fileId) && !fileName.empty() && fileName.size() <= 1024 &&
        parseUnsigned(getStr(json, "fileSize"), fileSize) &&
        parseUnsigned(getStr(json, "chunkIndex"), chunkIndex) &&
        parseUnsigned(getStr(json, "chunkCount"), chunkCount) &&
        fileSize <= MAX_TRANSFER_BYTES;
    const uint64_t expectedCount = fileSize == 0 ? 1 :
        (fileSize + FILE_CHUNK_BYTES - 1) / FILE_CHUNK_BYTES;
    valid = valid && chunkCount == expectedCount && chunkIndex < chunkCount;

    const std::string transferKey = outgoingFileOfferKey(chatType, chatId, fileId);
    std::vector<std::string> targets;
    if (valid) {
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        auto offer = g_outgoingFileOffers.find(transferKey);
        if (offer != g_outgoingFileOffers.end() && offer->second.ready &&
            offer->second.fileName == fileName && offer->second.size == fileSize) {
            targets.assign(offer->second.accepted.begin(), offer->second.accepted.end());
            offer->second.expiresAt = GetTickCount64() + FILE_OFFER_RETENTION_MS;
        }
    }
    targets.erase(std::remove_if(targets.begin(), targets.end(),
        [](const std::string& ip) { return isPeerBlocked(ip); }), targets.end());
    valid = valid && !targets.empty();

    std::vector<unsigned char> decoded;
    const size_t expectedBytes = !valid || fileSize == 0 ? 0 :
        static_cast<size_t>(std::min<uint64_t>(
            FILE_CHUNK_BYTES, fileSize - chunkIndex * FILE_CHUNK_BYTES));
    valid = valid && decodeBase64(data, decoded) && decoded.size() == expectedBytes;

    if (chunkIndex == 0) g_failedOutgoingTransfers.erase(transferKey);
    if (!valid) {
        if (g_failedOutgoingTransfers.insert(transferKey).second) sendFileSendFailed(fileId);
        if (chunkCount && chunkIndex + 1 == chunkCount) {
            g_failedOutgoingTransfers.erase(transferKey);
            std::lock_guard<std::mutex> lk(g_fileTransferMutex);
            g_outgoingFileOffers.erase(transferKey);
        }
        return;
    }

    bool sent = !targets.empty();
    const std::string groupId = chatType == "group" ? chatId : "";
    const std::string payload = "{\"fileId\":\"" + jsonEscape(fileId) +
        "\",\"groupId\":\"" + jsonEscape(groupId) +
        "\",\"fileName\":\"" + jsonEscape(fileName) +
        "\",\"fileSize\":\"" + std::to_string(fileSize) +
        "\",\"chunkIndex\":\"" + std::to_string(chunkIndex) +
        "\",\"chunkCount\":\"" + std::to_string(chunkCount) +
        "\",\"data\":\"" + data + "\"}";
    for (const auto& target : targets) {
        if (!sendEncryptedToIp(target, 0x30, payload)) sent = false;
    }

    if (!sent) {
        if (g_failedOutgoingTransfers.insert(transferKey).second) sendFileSendFailed(fileId);
        if (chunkIndex + 1 == chunkCount) {
            g_failedOutgoingTransfers.erase(transferKey);
            std::lock_guard<std::mutex> lk(g_fileTransferMutex);
            g_outgoingFileOffers.erase(transferKey);
        }
        return;
    }
    if (chunkIndex + 1 == chunkCount) {
        if (g_failedOutgoingTransfers.erase(transferKey) == 0)
            g_bridge.sendToJs("{\"type\":\"fileSent\",\"fileId\":\"" +
                              jsonEscape(fileId) + "\"}");
        std::lock_guard<std::mutex> lk(g_fileTransferMutex);
        g_outgoingFileOffers.erase(transferKey);
    }
}

// ---------- 读线程 ----------
static void handleGroupJoinRequest(const std::shared_ptr<PeerSession>& session,
                                   const std::string& payload);
static void handleGroupJoinResponse(const std::shared_ptr<PeerSession>& session,
                                    const std::string& payload);

static void readerLoop(std::shared_ptr<PeerSession> session) {
    SOCKET s = session->sock;
    std::vector<unsigned char> payload;
    sendOwnedGroupUpdatesToPeer(session->ip);
    sendEncryptedToIp(session->ip, 0x17,
        "{\"version\":\"" + std::string(LANCHAT_VERSION) + "\",\"action\":\"request\"}");

    while (g_running.load()) {
        uint8_t type = 0;
        if (!recvFrame(s, type, payload)) break;

        std::string plain;
        try {
            plain = crypto_ns::decryptToString(session->rxKey, payload.data(), payload.size());
        } catch (const std::exception& e) {
            printf("[%s] decrypt failed: %s\n", session->ip.c_str(), e.what());
            fflush(stdout);
            break;
        }
        if (type == 0x15 || type == 0x16 || type == 0x17) {
            printf("[%s] type=0x%02x <bubble profile/appearance data redacted; %zu bytes>\n",
                   session->ip.c_str(), type, plain.size());
        } else {
            printf("[%s] type=0x%02x %s\n", session->ip.c_str(), type, plain.c_str());
        }
        fflush(stdout);

        if (isPeerBlocked(session->ip)) continue;
        if (type == 0x15) {
            handleBubbleProfileOffer(session, plain);
        } else if (type == 0x16) {
            handleBubbleProfileChunk(session, plain);
        } else if (type == 0x17) {
            handleBubbleAppearance(session, plain);
        } else if (type == 0x13) {
            const std::string name = getStr(plain, "name");
            g_bridge.sendToJs("{\"type\":\"peerBlockedNotice\",\"ip\":\"" +
                jsonEscape(session->ip) + "\",\"name\":\"" +
                jsonEscape(name.empty() ? session->ip : name) + "\"}");
        } else if (type == 0x14) {
            const std::string remoteVersion = getStr(plain, "version");
            const bool remoteIsNewer =
                compareVersionStrings(remoteVersion, LANCHAT_VERSION) > 0;
            g_bridge.sendToJs("{\"type\":\"versionMismatch\",\"ip\":\"" +
                jsonEscape(session->ip) + "\",\"remoteVersion\":\"" +
                jsonEscape(remoteVersion) + "\",\"message\":\"" +
                (remoteIsNewer
                    ? "对方版本较新，消息未发送。请到“设置 → 应用更新”手动检查并下载"
                    : "应用版本不兼容，消息未发送") + "\"}");
        } else if (type == 0x10) {
            const std::string senderVersion = getStr(plain, "version");
            if (!incomingPeerVersionAllowed(session->ip, senderVersion)) {
                notifyVersionMismatch(session, senderVersion, true);
                continue;
            }
            const std::string text = senderVersion.empty()
                ? plain : getStr(plain, "text");
            if (text.empty()) continue;
            const std::string messageId = getStr(plain, "messageId");
            const uint64_t sentAt = parseMessageTimestamp(getStr(plain, "sentAt"));
            pushPrivateMessage(session->ip, text, messageId, sentAt);
            queueDesktopNotification(peerNotificationName(session->ip), text,
                                     "peer:" + session->ip);
        } else if (type == 0x12) {
            const std::string senderVersion = getStr(plain, "version");
            if (!incomingPeerVersionAllowed(session->ip, senderVersion)) {
                notifyVersionMismatch(session, senderVersion);
                continue;
            }
            const std::string messageId = getStr(plain, "messageId");
            if (!messageId.empty()) {
                const uint64_t sentAt = parseMessageTimestamp(getStr(plain, "sentAt"));
                rememberRetractableMessage(peerMessageKey(session->ip, messageId));
                g_bridge.sendToJs("{\"type\":\"privateMessageId\",\"from\":\"" +
                    jsonEscape(session->ip) + "\",\"messageId\":\"" +
                    jsonEscape(messageId) + "\",\"sentAt\":\"" +
                    std::to_string(sentAt) + "\"}");
            }
        } else if (type == 0x11) {
            const std::string messageId = getStr(plain, "messageId");
            if (!messageId.empty() &&
                consumeRetractableMessage(peerMessageKey(session->ip, messageId))) {
                pushMessageRetracted("peer", session->ip, messageId);
            }
        } else if (type == 0x20) {
            // 群邀请
            PendingInvite iv;
            iv.inviteId = getStr(plain, "inviteId");
            iv.groupId  = getStr(plain, "groupId");
            iv.name     = getStr(plain, "name");
            iv.inviter  = session->ip;
            if (!iv.inviteId.empty()) {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                g_pendingInvites[iv.inviteId] = iv;
                g_inviteToGroup[iv.inviteId] = iv.groupId;
            }
            pushStateToJs();
        } else if (type == 0x21) {
            // 邀请响应
            std::string inviteId = getStr(plain, "inviteId");
            bool accept = getBool(plain, "accept");
            std::string groupId;
            {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                auto it = g_inviteToGroup.find(inviteId);
                if (it != g_inviteToGroup.end()) groupId = it->second;
            }
            if (!groupId.empty()) {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                auto git = g_groups.find(groupId);
                if (git != g_groups.end()) {
                    if (accept) {
                        auto& members = git->second.members;
                        if (std::find(members.begin(), members.end(), session->ip) == members.end()) {
                            members.push_back(session->ip);
                            ++git->second.epoch;
                        }
                    }
                }
                g_inviteToGroup.erase(inviteId);
            }
            if (accept && !groupId.empty()) {
                Group updated;
                {
                    std::lock_guard<std::mutex> lk(g_groupMutex);
                    auto it = g_groups.find(groupId);
                    if (it != g_groups.end()) updated = it->second;
                }
                persistGroups();
                if (!updated.groupId.empty()) broadcastGroupUpdate(updated);
            }
            pushStateToJs();
        } else if (type == 0x25) {
            if (!incomingPeerVersionAllowed(session->ip, getStr(plain, "version"))) {
                notifyVersionMismatch(session, getStr(plain, "version"));
                continue;
            }
            handleGroupJoinRequest(session, plain);
        } else if (type == 0x26) {
            handleGroupJoinResponse(session, plain);
        } else if (type == 0x22) {
            const std::string senderVersion = getStr(plain, "version");
            if (!incomingPeerVersionAllowed(session->ip, senderVersion)) {
                notifyVersionMismatch(session, senderVersion, true);
                continue;
            }
            // 群消息
            std::string groupId = getStr(plain, "groupId");
            std::string from    = getStr(plain, "from");
            std::string text    = getStr(plain, "text");
            const std::string messageId = getStr(plain, "messageId");
            const uint64_t sentAt = parseMessageTimestamp(getStr(plain, "sentAt"));
            if (from.empty()) from = session->ip;
            if (!messageId.empty() && from != session->ip) continue;
            if (!messageId.empty()) {
                bool isMember = false;
                {
                    std::lock_guard<std::mutex> lk(g_groupMutex);
                    const auto group = g_groups.find(groupId);
                    isMember = group != g_groups.end() &&
                        std::find(group->second.members.begin(), group->second.members.end(),
                                  session->ip) != group->second.members.end();
                }
                if (!isMember) continue;
                rememberRetractableMessage(groupMessageKey(groupId, from, messageId));
            }
            pushGroupMessage(groupId, from, text, messageId, sentAt, false);
            std::string groupName = groupId;
            {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                auto it = g_groups.find(groupId);
                if (it != g_groups.end()) groupName = it->second.name;
            }
            queueDesktopNotification("群聊 · " + groupName, text, "group:" + groupId);
        } else if (type == 0x24) {
            const std::string groupId = getStr(plain, "groupId");
            const std::string from = getStr(plain, "from");
            const std::string messageId = getStr(plain, "messageId");
            if (groupId.empty() || messageId.empty() || from != session->ip) continue;
            bool isMember = false;
            {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                const auto group = g_groups.find(groupId);
                isMember = group != g_groups.end() &&
                    std::find(group->second.members.begin(), group->second.members.end(),
                              session->ip) != group->second.members.end();
            }
            if (isMember && consumeRetractableMessage(
                    groupMessageKey(groupId, from, messageId))) {
                pushMessageRetracted("group", groupId, messageId);
            }
        } else if (type == 0x23) {
            const std::string action = getStr(plain, "action");
            const std::string groupId = getStr(plain, "groupId");
            bool changed = false;
            Group updated;
            if (action == "sync") {
                Group incoming;
                incoming.groupId = groupId;
                incoming.name = sanitizeGroupName(getStr(plain, "name"));
                incoming.description = getStr(plain, "description");
                incoming.owner = getStr(plain, "owner");
                incoming.members = splitMembers(getStr(plain, "members"));
                incoming.isOwner = isLocalIp(incoming.owner);
                incoming.epoch = 1;
                const std::string epochText = getStr(plain, "epoch");
                if (!epochText.empty()) incoming.epoch = std::max(1, std::atoi(epochText.c_str()));

                const bool includesSelf = std::any_of(
                    incoming.members.begin(), incoming.members.end(),
                    [](const std::string& member) { return isLocalIp(member); });
                if (!groupId.empty() && !incoming.name.empty() &&
                    isValidProfileBio(incoming.description) &&
                    !incoming.owner.empty() && includesSelf &&
                    session->ip == incoming.owner) {
                    std::lock_guard<std::mutex> lk(g_groupMutex);
                    auto existing = g_groups.find(groupId);
                    if (existing == g_groups.end() ||
                        (existing->second.owner == session->ip &&
                         incoming.epoch >= existing->second.epoch)) {
                        g_groups[groupId] = incoming;
                        updated = incoming;
                        changed = true;
                    }
                }
            } else if (action == "removed" || action == "dissolved") {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                auto existing = g_groups.find(groupId);
                if (existing != g_groups.end() && existing->second.owner == session->ip) {
                    g_groups.erase(existing);
                    changed = true;
                }
            } else if (action == "leave") {
                {
                    std::lock_guard<std::mutex> lk(g_groupMutex);
                    auto existing = g_groups.find(groupId);
                    if (existing != g_groups.end() && existing->second.isOwner &&
                        existing->second.owner != session->ip) {
                        auto& members = existing->second.members;
                        auto member = std::find(members.begin(), members.end(), session->ip);
                        if (member != members.end()) {
                            members.erase(member);
                            existing->second.epoch++;
                            updated = existing->second;
                            changed = true;
                        }
                    }
                }
                if (changed) broadcastGroupUpdate(updated);
            }
            if (changed) {
                persistGroups();
                pushStateToJs();
            }
        } else if (type == 0x30) {
            handleIncomingFileChunk(session, plain);
        } else if (type == 0x31) {
            handleIncomingFileOffer(session, plain);
        } else if (type == 0x32) {
            handleIncomingFileOfferResponse(session, plain);
        } else {
            printf("[%s] unknown frame type 0x%02x\n", session->ip.c_str(), type);
            fflush(stdout);
        }
    }

    printf("[%s] disconnected\n", session->ip.c_str());
    fflush(stdout);
    closesocket(s);
    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        g_peers.erase(s);
        g_sessions.erase(s);
    }
    if (g_running.load()) pushStateToJs();
}

static void registerSession(SOCKET s, const std::string& ip,
                            const crypto_ns::SessionKeys& keys,
                            const discovery_ns::Device* discovered = nullptr) {
    auto session = std::make_shared<PeerSession>();
    session->sock = s;
    session->ip = ip;
    if (discovered && discovered->ip == ip) {
        session->name = discovered->name;
        session->id = discovered->id;
        session->version = discovered->version;
        session->port = discovered->port;
    } else {
        for (const auto& device : discovery_ns::get_devices()) {
            if (device.ip != ip) continue;
            session->name = device.name;
            session->id = device.id;
            session->version = device.version;
            session->port = device.port;
            break;
        }
    }
    session->rxKey = keys.rxKey;
    session->txKey = keys.txKey;
    {
        std::lock_guard<std::mutex> lk(g_peersMutex);
        g_peers[s] = ip;
        g_sessions[s] = session;
    }
    std::thread(readerLoop, session).detach();
    std::thread([ip] { sendBubbleProfileToPeer(ip); }).detach();
}

// ---------- 群组操作 ----------
static std::string genId(const char* prefix) {
    static std::atomic<uint64_t> seq{1};
    char buf[64];
    snprintf(buf, sizeof(buf), "%s-%llu-%llu", prefix,
             (unsigned long long)GetTickCount64(),
             (unsigned long long)seq++);
    return buf;
}

static void handleCreateGroup(const std::string& name, const std::string& inviteesCsv) {
    const std::string safeName = sanitizeGroupName(name);
    if (safeName.empty()) {
        g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"群名称不能为空\"}");
        return;
    }
    std::string groupId = genId("grp");
    auto localIps = getLocalIps();
    std::string owner = localIps.empty() ? "" : localIps[0];

    Group g;
    g.groupId = groupId;
    g.name = safeName;
    g.owner = owner;
    g.isOwner = true;
    g.epoch = 1;
    if (!owner.empty()) g.members.push_back(owner);

    // 解析逗号分隔的 invitees
    std::vector<std::string> invitees;
    size_t start = 0;
    while (start < inviteesCsv.size()) {
        auto comma = inviteesCsv.find(',', start);
        std::string ip = (comma == std::string::npos)
            ? inviteesCsv.substr(start)
            : inviteesCsv.substr(start, comma - start);
        if (!ip.empty()) invitees.push_back(ip);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }

    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        g_groups[groupId] = g;
    }
    persistGroups();

    // 给每个邀请人发 0x20
    for (const auto& ip : invitees) {
        std::string inviteId = genId("inv");
        std::string payload = "{\"inviteId\":\"" + jsonEscape(inviteId) +
                              "\",\"groupId\":\"" + jsonEscape(groupId) +
                              "\",\"name\":\"" + jsonEscape(safeName) +
                              "\",\"inviter\":\"" + jsonEscape(owner) + "\"}";
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            g_inviteToGroup[inviteId] = groupId;
        }
        bool ok = sendEncryptedToIp(ip, 0x20, payload);
        printf("[group] invite %s -> %s (%s)\n",
               ip.c_str(), safeName.c_str(), ok ? "sent" : "no session");
        fflush(stdout);
        if (!ok) g_bridge.sendToJs("{\"type\":\"inviteFailed\"}");
    }
    pushStateToJs();
}

static void handleRespondInvite(const std::string& inviteId, bool accept) {
    PendingInvite iv;
    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        auto it = g_pendingInvites.find(inviteId);
        if (it == g_pendingInvites.end()) return;
        iv = it->second;
        g_pendingInvites.erase(it);
    }
    auto localIps = getLocalIps();
    std::string myIp = localIps.empty() ? "" : localIps[0];

    Group previousGroup;
    bool hadPreviousGroup = false;
    if (accept) {
        Group group;
        group.groupId = iv.groupId;
        group.name = sanitizeGroupName(iv.name);
        group.owner = iv.inviter;
        group.isOwner = false;
        group.epoch = 1;
        if (!iv.inviter.empty()) group.members.push_back(iv.inviter);
        if (!myIp.empty() && std::find(group.members.begin(), group.members.end(), myIp) == group.members.end())
            group.members.push_back(myIp);
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto existing = g_groups.find(group.groupId);
            if (existing != g_groups.end() && existing->second.owner == iv.inviter) {
                previousGroup = existing->second;
                hadPreviousGroup = true;
                group = existing->second;
                group.name = sanitizeGroupName(iv.name);
                group.isOwner = false;
                if (!iv.inviter.empty() &&
                    std::find(group.members.begin(), group.members.end(), iv.inviter) == group.members.end())
                    group.members.push_back(iv.inviter);
                if (!myIp.empty() &&
                    std::find(group.members.begin(), group.members.end(), myIp) == group.members.end())
                    group.members.push_back(myIp);
            }
            g_groups[group.groupId] = group;
        }
        persistGroups();
    }

    std::string payload = "{\"inviteId\":\"" + jsonEscape(inviteId) +
                          "\",\"groupId\":\"" + jsonEscape(iv.groupId) +
                          "\",\"accept\":" + (accept ? "true" : "false") + "}";
    bool ok = sendEncryptedToIp(iv.inviter, 0x21, payload);
    printf("[group] respond invite %s -> %s (%s) accept=%d\n",
           inviteId.c_str(), iv.inviter.c_str(), ok ? "sent" : "no session", accept);
    fflush(stdout);
    if (!ok) g_bridge.sendToJs("{\"type\":\"respondFailed\"}");

    if (accept && !ok) {
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            if (hadPreviousGroup) g_groups[iv.groupId] = previousGroup;
            else g_groups.erase(iv.groupId);
        }
        persistGroups();
    }
    pushStateToJs();
}

static void handleGroupJoinRequest(const std::shared_ptr<PeerSession>& session,
                                   const std::string& payload) {
    const std::string groupId = getStr(payload, "groupId");
    if (!isSafeFileId(groupId) || isPeerBlocked(session->ip)) return;
    Group group;
    {
        std::lock_guard<std::mutex> lock(g_groupMutex);
        const auto found = g_groups.find(groupId);
        if (found == g_groups.end() || !found->second.isOwner ||
            !isLocalIp(found->second.owner) ||
            std::find(found->second.members.begin(), found->second.members.end(),
                      session->ip) != found->second.members.end()) return;
        group = found->second;
    }
    g_bridge.sendToJs("{\"type\":\"groupJoinRequest\",\"groupId\":\"" +
        jsonEscape(group.groupId) + "\",\"name\":\"" + jsonEscape(group.name) +
        "\",\"requester\":\"" + jsonEscape(session->ip) + "\"}");
}

static void handleGroupJoinResponse(const std::shared_ptr<PeerSession>& session,
                                    const std::string& payload) {
    const std::string groupId = getStr(payload, "groupId");
    if (!isSafeFileId(groupId)) return;
    g_bridge.sendToJs("{\"type\":\"groupJoinResult\",\"groupId\":\"" +
        jsonEscape(groupId) + "\",\"accepted\":" +
        (getBool(payload, "accepted") ? "true" : "false") +
        ",\"name\":\"" + jsonEscape(getStr(payload, "name")) + "\"}");
}

static void answerGroupJoinRequest(const std::string& groupId,
                                   const std::string& requester, bool accepted) {
    IN_ADDR address{};
    if (!isSafeFileId(groupId) ||
        inet_pton(AF_INET, requester.c_str(), &address) != 1) {
        g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"群聊申请无效\"}");
        return;
    }
    Group group;
    {
        std::lock_guard<std::mutex> lock(g_groupMutex);
        const auto found = g_groups.find(groupId);
        if (found == g_groups.end() || !found->second.isOwner ||
            !isLocalIp(found->second.owner)) {
            g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"只有群主可以处理加入申请\"}");
            return;
        }
        group = found->second;
    }
    if (!hasConnectedPeer(requester) || isPeerBlocked(requester)) {
        g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"申请人已离线或被拉黑\"}");
        return;
    }
    bool addedRequester = false;
    if (accepted) {
        {
            std::lock_guard<std::mutex> lock(g_groupMutex);
            auto found = g_groups.find(groupId);
            if (found == g_groups.end() || !found->second.isOwner) return;
            if (std::find(found->second.members.begin(), found->second.members.end(),
                          requester) == found->second.members.end()) {
                found->second.members.push_back(requester);
                ++found->second.epoch;
                addedRequester = true;
            }
            group = found->second;
        }
        persistGroups();
    }
    const std::string response = "{\"groupId\":\"" + jsonEscape(groupId) +
        "\",\"name\":\"" + jsonEscape(group.name) + "\",\"accepted\":" +
        (accepted ? "true}" : "false}");
    if (!sendEncryptedToIp(requester, 0x26, response)) {
        if (addedRequester) {
            bool rolledBack = false;
            {
                std::lock_guard<std::mutex> lock(g_groupMutex);
                auto found = g_groups.find(groupId);
                if (found != g_groups.end() && found->second.isOwner) {
                    auto& members = found->second.members;
                    const auto member = std::find(members.begin(), members.end(), requester);
                    if (member != members.end()) {
                        members.erase(member);
                        ++found->second.epoch;
                        group = found->second;
                        rolledBack = true;
                    }
                }
            }
            if (rolledBack) {
                persistGroups();
                broadcastGroupUpdate(group);
                pushStateToJs();
            }
        }
        g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"无法通知申请人\"}");
        return;
    }
    if (accepted) {
        broadcastGroupUpdate(group);
        pushStateToJs();
    }
}

static void handleManageGroup(const std::string& action, const std::string& groupId,
                              const std::string& name, const std::string& description,
                              const std::string& memberIpsCsv, const std::string& memberIp) {
    Group group;
    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        auto it = g_groups.find(groupId);
        if (it == g_groups.end()) {
            g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"找不到群聊\"}");
            return;
        }
        group = it->second;
    }

    const bool owner = group.isOwner && isLocalIp(group.owner);
    if (action == "rename" && owner) {
        const std::string safeName = sanitizeGroupName(name);
        if (safeName.empty()) {
            g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"群名称不能为空\"}");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto it = g_groups.find(groupId);
            if (it == g_groups.end()) return;
            it->second.name = safeName;
            ++it->second.epoch;
            group = it->second;
        }
        persistGroups();
        broadcastGroupUpdate(group);
        pushStateToJs();
        return;
    }

    if (action == "description" && owner) {
        if (!isValidProfileBio(description)) {
            g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"群简介不能超过 60 字或包含非法字符\"}");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto it = g_groups.find(groupId);
            if (it == g_groups.end() || !it->second.isOwner) return;
            it->second.description = description;
            ++it->second.epoch;
            group = it->second;
        }
        persistGroups();
        broadcastGroupUpdate(group);
        pushStateToJs();
        return;
    }

    if (action == "invite" && owner) {
        for (const auto& ip : splitMembers(memberIpsCsv)) {
            if (std::find(group.members.begin(), group.members.end(), ip) != group.members.end())
                continue;
            const std::string inviteId = genId("inv");
            const std::string payload = "{\"inviteId\":\"" + jsonEscape(inviteId) +
                "\",\"groupId\":\"" + jsonEscape(group.groupId) +
                "\",\"name\":\"" + jsonEscape(group.name) +
                "\",\"inviter\":\"" + jsonEscape(group.owner) + "\"}";
            {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                g_inviteToGroup[inviteId] = groupId;
            }
            if (!sendEncryptedToIp(ip, 0x20, payload)) {
                g_bridge.sendToJs("{\"type\":\"inviteFailed\"}");
            }
        }
        return;
    }
    if (action == "remove" && owner) {
        if (memberIp.empty() || memberIp == group.owner ||
            std::find(group.members.begin(), group.members.end(), memberIp) == group.members.end()) {
            g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"无法移除此成员\"}");
            return;
        }
        sendEncryptedToIp(memberIp, 0x23, groupUpdatePayload(group, "removed"));
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto it = g_groups.find(groupId);
            if (it == g_groups.end()) return;
            auto& members = it->second.members;
            members.erase(std::remove(members.begin(), members.end(), memberIp), members.end());
            ++it->second.epoch;
            group = it->second;
        }
        persistGroups();
        broadcastGroupUpdate(group);
        pushStateToJs();
        return;
    }

    if (action == "leave" && !owner) {
        sendEncryptedToIp(group.owner, 0x23, groupUpdatePayload(group, "leave"));
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            g_groups.erase(groupId);
        }
        persistGroups();
        pushStateToJs();
        return;
    }

    if (action == "dissolve" && owner) {
        const std::string payload = groupUpdatePayload(group, "dissolved");
        std::vector<std::string> remoteMembers;
        const auto localIps = getLocalIps();
        for (const auto& member : group.members) {
            if (std::find(localIps.begin(), localIps.end(), member) == localIps.end()) {
                remoteMembers.push_back(member);
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            g_groups.erase(groupId);
        }
        persistGroups();
        pushStateToJs();
        std::thread([members = std::move(remoteMembers), payload] {
            for (const auto& member : members) {
                sendEncryptedToIp(member, 0x23, payload);
            }
        }).detach();
        return;
    }

    g_bridge.sendToJs("{\"type\":\"groupActionFailed\",\"message\":\"无权执行此操作\"}");
}

// ---------- JS -> C++ ----------
static void handleJsMessage(const std::string& json) {
    const std::string type = getStr(json, "type");
    if (type == "unlockApp" || type == "setAppLock" || type == "saveChatHistory" ||
        type == "sendPrivate" || type == "sendGroup" ||
        type == "sendFileOffer" || type == "sendFileChunk" ||
        type == "respondFileOffer" || type == "setBubbleProfile") {
        printf("[js->cpp] %s <redacted>\n", type.c_str());
    } else {
        printf("[js->cpp] %s\n", json.c_str());
    }
    fflush(stdout);

    if (type == "ready") {
        if (!g_appLockEnabled.load() && !g_appLockConfigError) g_appLocked.store(false);
        sendAppLockState();
        if (!g_appLocked.load() && !g_appLockConfigError) sendChatHistory();
        return;
    }
    if (type == "unlockApp") {
        if (!g_appLockEnabled.load() || g_appLockConfigError ||
            !verifyAppPassword(getStr(json, "password"))) {
            g_bridge.sendToJs("{\"type\":\"appUnlockFailed\",\"message\":\"密码错误，请重试\"}");
            return;
        }
        g_appLocked.store(false);
        sendAppLockState();
        sendChatHistory();
        return;
    }
    if (type == "historyReady") {
        if (!g_appLocked.load() && !g_appLockConfigError) {
            if (!startNetworking()) {
                g_bridge.sendToJs("{\"type\":\"networkFailed\",\"message\":\"网络服务启动失败\"}");
            } else {
                pushStateToJs(true);
            }
        }
        return;
    }
    if (g_appLocked.load() || g_appLockConfigError) return;

    if (type == "setAppLock") {
        const bool enabled = getBool(json, "enabled");
        std::string currentPassword = getStr(json, "currentPassword");
        std::string password = getStr(json, "password");
        const bool currentPasswordValid = !g_appLockEnabled.load() ||
            (!currentPassword.empty() && verifyAppPassword(currentPassword));
        if (!currentPassword.empty()) sodium_memzero(currentPassword.data(), currentPassword.size());
        if (!currentPasswordValid) {
            g_bridge.sendToJs("{\"type\":\"appLockSettingsFailed\",\"message\":\"当前密码不正确\"}");
            return;
        }
        if (enabled) {
            if (password.size() < 6 || password.size() > 256) {
                if (!password.empty()) sodium_memzero(password.data(), password.size());
                g_bridge.sendToJs("{\"type\":\"appLockSettingsFailed\",\"message\":\"新密码至少需要 6 个字符\"}");
                return;
            }
            char hash[crypto_pwhash_STRBYTES]{};
            const int hashResult = crypto_pwhash_str(hash, password.c_str(), password.size(),
                                  crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                  crypto_pwhash_MEMLIMIT_INTERACTIVE);
            if (!password.empty()) sodium_memzero(password.data(), password.size());
            if (hashResult != 0) {
                g_bridge.sendToJs("{\"type\":\"appLockSettingsFailed\",\"message\":\"密码加密失败，请稍后重试\"}");
                return;
            }
            if (!persistAppLock(hash)) {
                sodium_memzero(hash, sizeof(hash));
                g_bridge.sendToJs("{\"type\":\"appLockSettingsFailed\",\"message\":\"应用锁配置保存失败\"}");
                return;
            }
            g_appLockHash = hash;
            sodium_memzero(hash, sizeof(hash));
            g_appLockEnabled.store(true);
        } else {
            if (!g_appLockEnabled.load() || !persistAppLock("")) {
                g_bridge.sendToJs("{\"type\":\"appLockSettingsFailed\",\"message\":\"关闭应用锁失败\"}");
                return;
            }
            g_appLockHash.clear();
            g_appLockEnabled.store(false);
        }
        g_bridge.sendToJs(std::string("{\"type\":\"appLockSettingsChanged\",\"enabled\":") +
                          (g_appLockEnabled.load() ? "true}" : "false}"));
        return;
    }
    if (type == "saveChatHistory") {
        if (!persistChatHistory(getStr(json, "data"))) {
            g_bridge.sendToJs("{\"type\":\"chatHistorySaveFailed\"}");
        } else {
            g_bridge.sendToJs("{\"type\":\"chatHistorySaved\"}");
        }
        return;
    }
    if (type == "setAnimationSpeed") {
        uint64_t speed = 0;
        if (!parseUnsigned(getStr(json, "speed"), speed) || speed < 50 || speed > 200) {
            g_bridge.sendToJs("{\"type\":\"animationSpeedFailed\"}");
            return;
        }
        g_animationSpeedPercent.store(static_cast<int>(speed));
        if (g_toastWebView && g_toastPageReady) {
            const std::string script = "window.setAnimationSpeed(" + std::to_string(speed) + ")";
            g_toastWebView->ExecuteScript(utf8ToWide(script).c_str(), nullptr);
        }
        return;
    }
    if (type == "getState" || type == "refreshPeers") {
        pushStateToJs(true);
        return;
    }
    if (type == "checkForUpdates") {
        checkForLatestUpdate();
        return;
    }
    if (type == "openUpdatePage") {
        const std::string url = getStr(json, "url");
        if (!isAllowedReleaseUrl(url)) {
            g_bridge.sendToJs("{\"type\":\"updatePageOpenFailed\"}");
            return;
        }
        const std::wstring updateUrl = utf8ToWide(url);
        const HINSTANCE result = ShellExecuteW(
            nullptr, L"open", updateUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) <= 32) {
            g_bridge.sendToJs("{\"type\":\"updatePageOpenFailed\"}");
        }
        return;
    }
    if (type == "openExternalUrl") {
        const std::string url = getStr(json, "url");
        const bool allowed = url.size() <= 4096 &&
            (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) &&
            std::none_of(url.begin(), url.end(), [](unsigned char ch) {
                return ch < 0x20 || ch == 0x7f;
            });
        if (!allowed) {
            g_bridge.sendToJs("{\"type\":\"externalLinkOpenFailed\"}");
            return;
        }
        const std::wstring externalUrl = utf8ToWide(url);
        const HINSTANCE result = ShellExecuteW(
            nullptr, L"open", externalUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(result) <= 32) {
            g_bridge.sendToJs("{\"type\":\"externalLinkOpenFailed\"}");
        }
        return;
    }
    if (type == "setProfile") {
        std::string name = getStr(json, "name");
        if (!name.empty()) {
            if (!discovery_ns::set_name(name)) {
                const bool conflict = discovery_ns::isValidName(name) &&
                    !discovery_ns::nameAvailable(name);
                if (conflict) {
                    g_bridge.sendToJs("{\"type\":\"profileNameConflict\",\"displayName\":\"" +
                        jsonEscape(discovery_ns::get_name()) + "\"}");
                } else {
                    g_bridge.sendToJs("{\"type\":\"profileFailed\"}");
                }
                return;
            }
            std::lock_guard<std::mutex> lk(g_uiMutex);
            g_displayName = name;
            printf("[main] displayName -> %s\n", name.c_str());
            fflush(stdout);
        }
        pushStateToJs();
        return;
    }
    if (type == "startCpoauth") {
        startCpoauthAuthorization(getStr(json, "clientSecret"));
        return;
    }
    if (type == "getLuoguAwardInfo") {
        const std::string id = getStr(json, "id");
        if (id.empty() || !isValidLuoguId(id)) {
            g_bridge.sendToJs("{\"type\":\"luoguAwardInfo\",\"success\":false,"
                              "\"message\":\"洛谷用户 ID 无效\"}");
            return;
        }
        {
            std::lock_guard<std::mutex> lock(g_luoguAwardMutex);
            const auto cached = g_luoguAwardCache.find(id);
            if (cached != g_luoguAwardCache.end()) {
                g_bridge.sendToJs("{\"type\":\"luoguAwardInfo\",\"success\":true,"
                    "\"id\":\"" + jsonEscape(id) + "\",\"ccfLevel\":" +
                    std::to_string(cached->second.ccfLevel) + ",\"hasAwards\":" +
                    (cached->second.hasAwards ? "true}" : "false}"));
                return;
            }
            if (!g_luoguAwardPending.insert(id).second) return;
        }
        std::thread([id] {
            LuoguAwardInfo info;
            std::string failureReason;
            const bool success = fetchLuoguAwardInfo(id, info, failureReason);
            {
                std::lock_guard<std::mutex> lock(g_luoguAwardMutex);
                g_luoguAwardPending.erase(id);
                if (success) g_luoguAwardCache[id] = info;
            }
            if (!success) {
                printf("[luogu] award profile lookup failed for %s: %s\n",
                       id.c_str(), failureReason.c_str());
                fflush(stdout);
                g_bridge.sendToJs("{\"type\":\"luoguAwardInfo\",\"success\":false,"
                    "\"id\":\"" + jsonEscape(id) + "\",\"message\":\"" +
                    jsonEscape(failureReason) + "\"}");
                return;
            }
            g_bridge.sendToJs("{\"type\":\"luoguAwardInfo\",\"success\":true,"
                "\"id\":\"" + jsonEscape(id) + "\",\"ccfLevel\":" +
                std::to_string(info.ccfLevel) + ",\"hasAwards\":" +
                (info.hasAwards ? "true}" : "false}"));
        }).detach();
        return;
    }
    if (type == "setBubbleAppearance" || type == "sendBubbleAppearance") {
        const bool showCard = getBool(json, "showCard");
        const std::string textColor = getStr(json, "textColor");
        const std::string bio = getStr(json, "bio");
        const bool cpoauthVerified = getBool(json, "cpoauthVerified");
        const std::string luoguId = cpoauthVerified ? getStr(json, "luoguId") : "";
        if (!isValidBubbleTextColor(textColor) || !isValidLuoguId(luoguId) ||
            !isValidProfileBio(bio)) {
            g_bridge.sendToJs("{\"type\":\"bubbleAppearanceFailed\"}");
            return;
        }
        if (type == "sendBubbleAppearance") {
            sendBubbleAppearanceToPeer(getStr(json, "to"), showCard, textColor,
                                       luoguId, bio);
        } else {
            std::vector<std::string> peers;
            {
                std::lock_guard<std::mutex> lock(g_peersMutex);
                for (const auto& entry : g_sessions) {
                    if (entry.second &&
                        std::find(peers.begin(), peers.end(), entry.second->ip) == peers.end()) {
                        peers.push_back(entry.second->ip);
                    }
                }
            }
            for (const auto& ip : peers) {
                sendBubbleAppearanceToPeer(ip, showCard, textColor, luoguId, bio);
            }
        }
        return;
    }
    if (type == "setPeerBlocked") {
        const std::string ip = getStr(json, "ip");
        const bool blocked = getBool(json, "blocked");
        IN_ADDR address{};
        if (inet_pton(AF_INET, ip.c_str(), &address) != 1) {
            g_bridge.sendToJs("{\"type\":\"peerBlockResult\",\"ip\":\"" +
                jsonEscape(ip) + "\",\"blocked\":" + (blocked ? "true" : "false") +
                ",\"ok\":false}");
            return;
        }
        bool wasBlocked = false;
        {
            std::lock_guard<std::mutex> lock(g_blockedPeersMutex);
            wasBlocked = g_blockedPeers.find(ip) != g_blockedPeers.end();
            if (blocked) g_blockedPeers.insert(ip);
            else g_blockedPeers.erase(ip);
        }
        const bool persisted = persistBlockedPeers();
        if (!persisted) {
            std::lock_guard<std::mutex> lock(g_blockedPeersMutex);
            if (wasBlocked) g_blockedPeers.insert(ip);
            else g_blockedPeers.erase(ip);
        }
        const bool noticeSent = persisted && blocked && !wasBlocked &&
            sendPeerBlockedNotice(ip);
        g_bridge.sendToJs("{\"type\":\"peerBlockResult\",\"ip\":\"" +
            jsonEscape(ip) + "\",\"blocked\":" + (blocked ? "true" : "false") +
            ",\"noticeSent\":" + (noticeSent ? "true" : "false") +
            ",\"ok\":" + (persisted ? "true}" : "false}"));
        if (persisted) pushStateToJs(true);
        return;
    }
    if (type == "setNotificationPreference") {
        const bool enabled = getBool(json, "enabled");
        g_desktopNotificationsEnabled.store(enabled);
        if (!persistNotificationPreference(enabled)) {
            g_bridge.sendToJs("{\"type\":\"notificationPreferenceFailed\"}");
        }
        if (!enabled) {
            g_pendingNotificationCount = 0;
            g_pendingNotificationForce = false;
            KillTimer(g_hwnd, DESKTOP_NOTIFICATION_TIMER);
            if (g_toastWindow) {
                KillTimer(g_toastWindow, TOAST_ANIMATION_TIMER);
                ShowWindow(g_toastWindow, SW_HIDE);
            }
        }
        return;
    }
    if (type == "setNotificationPosition") {
        const std::string position = getStr(json, "position");
        if (!isValidNotificationPosition(position)) {
            g_bridge.sendToJs("{\"type\":\"notificationPositionFailed\"}");
            return;
        }
        g_notificationPosition = position;
        if (!persistNotificationPreference(g_desktopNotificationsEnabled.load())) {
            g_bridge.sendToJs("{\"type\":\"notificationPositionFailed\"}");
        }
        return;
    }
    if (type == "setNotificationTheme") {
        const std::string theme = getStr(json, "theme");
        if (!isValidNotificationTheme(theme)) {
            g_bridge.sendToJs("{\"type\":\"notificationThemeFailed\"}");
            return;
        }
        g_notificationTheme = theme;
        if (g_toastWebView && g_toastPageReady) {
            const std::string script = "window.setTheme(" + jsString(theme) + ")";
            g_toastWebView->ExecuteScript(utf8ToWide(script).c_str(), nullptr);
        }
        return;
    }
    if (type == "setChatNotificationPreference") {
        const std::string chatKey = getStr(json, "chatKey");
        if (chatKey.size() < 6 || chatKey.size() > 134 ||
            (chatKey.rfind("peer:", 0) != 0 && chatKey.rfind("group:", 0) != 0)) {
            g_bridge.sendToJs("{\"type\":\"chatNotificationPreferenceFailed\"}");
            return;
        }
        const bool enabled = getBool(json, "enabled");
        {
            std::lock_guard<std::mutex> lock(g_chatNotificationMutex);
            if (enabled) g_mutedChatNotifications.erase(chatKey);
            else g_mutedChatNotifications.insert(chatKey);
        }
        return;
    }
    if (type == "testNotification") {
        queueDesktopNotification("测试通知", "桌面通知工作正常。", "", true);
        return;
    }
    if (type == "setBubbleProfile") {
        const std::string extension = getStr(json, "extension");
        std::string encodedData = getStr(json, "data");
        uint64_t durationMs = 0;
        if ((extension == "mp4" || extension == "webm") &&
            (!parseUnsigned(getStr(json, "durationMs"), durationMs) ||
             durationMs == 0 || durationMs > 60000)) {
            g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"气泡视频时长无效或超过 1 分钟\"}");
            return;
        }
        const size_t maximumInputBytes = bubbleProfileInputMaximumBytes(extension);
        const size_t maximumEncodedSize = ((maximumInputBytes + 2) / 3) * 4;
        if (!isBubbleProfileExtension(extension) || encodedData.empty() ||
            encodedData.size() > maximumEncodedSize) {
            g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"气泡文件无效或超过大小限制\"}");
            return;
        }
        std::thread([extension, durationMs, encoded = std::move(encodedData)]() mutable {
            std::vector<unsigned char> bytes;
            if (!decodeBase64(encoded, bytes) || bytes.empty() ||
                bytes.size() > bubbleProfileInputMaximumBytes(extension) ||
                !isValidBubbleProfileData(extension, bytes)) {
                g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"气泡文件无效或超过大小限制\"}");
                return;
            }
            std::string outputExtension = extension;
            if (extension == "mp4" || extension == "webm") {
                std::vector<unsigned char> compressedBytes;
                std::string failureReason;
                if (!compressBubbleProfileVideo(
                        extension, bytes, durationMs, compressedBytes, failureReason)) {
                    g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"" +
                        jsonEscape(failureReason) + "\"}");
                    return;
                }
                bytes = std::move(compressedBytes);
                outputExtension = "mp4";
            }
            std::filesystem::path savedPath;
            if (!saveBubbleProfileFile("self", outputExtension, bytes, savedPath)) {
                g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"无法保存聊天气泡样式\"}");
                return;
            }
            g_bridge.sendToJs("{\"type\":\"bubbleProfileSaved\",\"path\":\"" +
                              jsonEscape(wideToUtf8(savedPath.wstring())) + "\"}");
            std::thread(broadcastBubbleProfile).detach();
        }).detach();
        return;
    }
    if (type == "clearBubbleProfile") {
        if (!removeBubbleProfileFiles("self") || !removeLegacyBubbleFiles()) {
            g_bridge.sendToJs("{\"type\":\"bubbleProfileFailed\",\"message\":\"清除聊天气泡样式失败\"}");
            return;
        }
        g_bridge.sendToJs("{\"type\":\"bubbleProfileCleared\"}");
        std::thread(broadcastBubbleProfile).detach();
        return;
    }
    if (type == "manageGroup") {
        handleManageGroup(getStr(json, "action"), getStr(json, "groupId"),
                          getStr(json, "name"), getStr(json, "description"),
                          getStr(json, "memberIps"), getStr(json, "memberIp"));
        return;
    }
    if (type == "sendFileChunk") {
        handleSendFileChunk(json);
        return;
    }
    if (type == "sendFileOffer") {
        handleSendFileOffer(json);
        return;
    }
    if (type == "respondFileOffer") {
        respondToIncomingFileOffer(getStr(json, "from"), getStr(json, "groupId"),
                                   getStr(json, "fileId"), getBool(json, "accept"));
        return;
    }
    if (type == "retractMessage") {
        const std::string chatType = getStr(json, "chatType");
        const std::string chatId = getStr(json, "chatId");
        const std::string messageId = getStr(json, "messageId");
        bool ok = false;
        if (chatType == "peer" && !chatId.empty() && !messageId.empty()) {
            const std::string key = peerMessageKey(chatId, messageId);
            if (retractableMessageExists(key)) {
                const std::string payload = "{\"messageId\":\"" +
                    jsonEscape(messageId) + "\"}";
                ok = sendEncryptedToIp(chatId, 0x11, payload);
                if (ok) consumeRetractableMessage(key);
            }
        } else if (chatType == "group" && !chatId.empty() && !messageId.empty()) {
            Group group;
            bool found = false;
            {
                std::lock_guard<std::mutex> lk(g_groupMutex);
                const auto it = g_groups.find(chatId);
                if (it != g_groups.end()) {
                    group = it->second;
                    found = true;
                }
            }
            const auto localIps = getLocalIps();
            const std::string myIp = localIps.empty() ? "" : localIps[0];
            const std::string key = groupMessageKey(chatId, myIp, messageId);
            if (found && !myIp.empty() &&
                std::find(group.members.begin(), group.members.end(), myIp) != group.members.end() &&
                consumeRetractableMessage(key)) {
                broadcastGroupRetraction(group, myIp, messageId);
                ok = true;
            }
        }
        if (ok && chatType == "group") {
            g_bridge.sendToJs("{\"type\":\"messageRetractResult\",\"chatType\":\"group\",\"chatId\":\"" +
                jsonEscape(chatId) + "\",\"messageId\":\"" + jsonEscape(messageId) +
                "\",\"ok\":true}");
        } else {
            g_bridge.sendToJs("{\"type\":\"messageRetractResult\",\"chatType\":\"" +
                jsonEscape(chatType) + "\",\"chatId\":\"" + jsonEscape(chatId) +
                "\",\"messageId\":\"" + jsonEscape(messageId) +
                "\",\"ok\":" + (ok ? "true}" : "false}"));
        }
        return;
    }
    if (type == "sendPrivate") {
        std::string to = getStr(json, "to");
        std::string text = getStr(json, "text");
        const std::string messageId = getStr(json, "messageId");
        if (to.empty() || isLocalIp(to)) {
            g_bridge.sendToJs("{\"type\":\"sendFailed\",\"messageId\":\"" +
                jsonEscape(messageId) + "\",\"message\":\"不能给自己发送私聊\"}");
            return;
        }
        uint64_t sentAt = parseMessageTimestamp(getStr(json, "sentAt"));
        if (!sentAt) sentAt = currentTimestampMillis();
        const int versionRelation = nativePeerVersionRelation(to);
        if (versionRelation < 0) {
            g_bridge.sendToJs("{\"type\":\"versionMismatch\",\"ip\":\"" +
                jsonEscape(to) + "\",\"chatType\":\"peer\",\"chatId\":\"" +
                jsonEscape(to) + "\",\"messageId\":\"" +
                jsonEscape(messageId) + "\",\"text\":\"" + jsonEscape(text) +
                "\",\"message\":\"对方版本较新，消息未发送。请到设置中的应用更新手动检查并下载\"}");
            return;
        }
        const std::string key = peerMessageKey(to, messageId);
        const std::string payload = versionRelation > 0 ? text :
            "{\"version\":\"" + std::string(LANCHAT_VERSION) + "\",\"text\":\"" +
            jsonEscape(text) + "\",\"messageId\":\"" + jsonEscape(messageId) +
            "\",\"sentAt\":\"" + std::to_string(sentAt) + "\"}";
        const bool messageSent = !to.empty() && !isPeerBlocked(to) && !text.empty() &&
            sendEncryptedToIp(to, 0x10, payload);
        const bool retractable = messageSent && versionRelation == 0 && !messageId.empty() &&
            sendEncryptedToIp(to, 0x12,
                "{\"version\":\"" + std::string(LANCHAT_VERSION) +
                "\",\"messageId\":\"" + jsonEscape(messageId) +
                "\",\"sentAt\":\"" + std::to_string(sentAt) + "\"}");
        if (retractable) rememberRetractableMessage(key);
        const bool ok = messageSent;
        if (ok) {
            g_bridge.sendToJs("{\"type\":\"privateMessageSent\",\"to\":\"" +
                              jsonEscape(to) + "\",\"text\":\"" + jsonEscape(text) +
                              "\",\"messageId\":\"" + jsonEscape(messageId) +
                              "\",\"sentAt\":\"" + std::to_string(sentAt) +
                              "\",\"retractable\":" + (retractable ? "true}" : "false}"));
        } else {
            g_bridge.sendToJs("{\"type\":\"sendFailed\",\"messageId\":\"" +
                              jsonEscape(messageId) + "\"}");
        }
        printf("[main] sendPrivate to %s -> %s\n", to.c_str(), ok ? "ok" : "failed");
        fflush(stdout);
        return;
    }
    if (type == "sendGroup") {
        std::string groupId = getStr(json, "groupId");
        std::string text = getStr(json, "text");
        const std::string messageId = getStr(json, "messageId");
        uint64_t sentAt = parseMessageTimestamp(getStr(json, "sentAt"));
        if (!sentAt) sentAt = currentTimestampMillis();
        Group g;
        bool found = false;
        {
            std::lock_guard<std::mutex> lk(g_groupMutex);
            auto it = g_groups.find(groupId);
            if (it != g_groups.end()) { g = it->second; found = true; }
        }
        if (!found || text.empty() || messageId.empty()) {
            g_bridge.sendToJs("{\"type\":\"groupMessageFailed\",\"messageId\":\"" +
                jsonEscape(messageId) + "\"}");
            printf("[group] send: invalid group or message %s\n", groupId.c_str());
            return;
        }
        auto localIps = getLocalIps();
        std::string myIp = localIps.empty() ? "" : localIps[0];
        if (myIp.empty()) {
            g_bridge.sendToJs("{\"type\":\"groupMessageFailed\",\"messageId\":\"" +
                jsonEscape(messageId) + "\"}");
            return;
        }
        for (const auto& member : g.members) {
            if (isLocalIp(member) || isPeerBlocked(member) ||
                !hasConnectedPeer(member) || nativePeerVersionRelation(member) >= 0) continue;
            g_bridge.sendToJs("{\"type\":\"versionMismatch\",\"ip\":\"" +
                jsonEscape(member) + "\",\"chatType\":\"group\",\"chatId\":\"" +
                jsonEscape(groupId) + "\",\"messageId\":\"" +
                jsonEscape(messageId) + "\",\"text\":\"" + jsonEscape(text) +
                "\",\"message\":\"群聊中存在更高版本设备，消息未发送。请到设置中的应用更新手动检查并下载\"}");
            return;
        }
        rememberRetractableMessage(groupMessageKey(groupId, myIp, messageId));
        broadcastGroupMessage(g, text, myIp, messageId, sentAt);
        pushGroupMessage(groupId, myIp, text, messageId, sentAt, true);
        g_bridge.sendToJs("{\"type\":\"groupMessageSent\",\"groupId\":\"" +
            jsonEscape(groupId) + "\",\"messageId\":\"" + jsonEscape(messageId) + "\"}");
        printf("[group] broadcast to %zu members\n", g.members.size());
        fflush(stdout);
        return;
    }
    if (type == "createGroup") {
        std::string name = getStr(json, "name");
        std::string invitees = getStr(json, "invitees");
        handleCreateGroup(name, invitees);
        return;
    }
    if (type == "joinGroup") {
        const std::string groupId = getStr(json, "groupId");
        if (!isSafeFileId(groupId)) {
            g_bridge.sendToJs("{\"type\":\"groupJoinSendFailed\",\"message\":\"群聊 ID 格式无效\"}");
            return;
        }
        std::unordered_set<std::string> peers;
        {
            std::lock_guard<std::mutex> lock(g_peersMutex);
            for (const auto& entry : g_sessions) {
                if (entry.second && !isLocalIp(entry.second->ip) &&
                    !isPeerBlocked(entry.second->ip)) peers.insert(entry.second->ip);
            }
        }
        size_t sentCount = 0;
        const std::string payload = "{\"version\":\"" +
            std::string(LANCHAT_VERSION) + "\",\"groupId\":\"" +
            jsonEscape(groupId) + "\"}";
        for (const auto& ip : peers) {
            if (sendEncryptedToIp(ip, 0x25, payload)) ++sentCount;
        }
        if (!sentCount) {
            g_bridge.sendToJs("{\"type\":\"groupJoinSendFailed\",\"message\":\"没有可联系的在线设备；请先连接群主或群成员\"}");
        } else {
            g_bridge.sendToJs("{\"type\":\"groupJoinPending\",\"groupId\":\"" +
                jsonEscape(groupId) + "\"}");
        }
        return;
    }
    if (type == "answerGroupJoin") {
        answerGroupJoinRequest(getStr(json, "groupId"), getStr(json, "requester"),
                               getBool(json, "accepted"));
        return;
    }
    if (type == "respondInvite") {
        std::string inviteId = getStr(json, "inviteId");
        bool accept = getBool(json, "accept");
        handleRespondInvite(inviteId, accept);
        return;
    }
}

// ---------- 窗口过程 ----------
static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SIZE) { g_bridge.resize(); return 0; }
    if (m == WM_APP + 1) { g_bridge.handlePostedMessage(l); return 0; }  // 新增
    if (m == WM_APP + 3) { g_bridge.handleOAuthWindowRequest(l); return 0; }
    if (m == WM_APP + 4) { g_bridge.closeOAuthWindowOnUiThread(); return 0; }
    if (m == WM_APP + 5) { g_cpoauthCancelled.store(true); return 0; }
    if (m == WM_APP_NATIVE_NOTIFICATION) {
        std::unique_ptr<NativeNotification> notice(
            reinterpret_cast<NativeNotification*>(l));
        if (notice && (g_desktopNotificationsEnabled.load() || notice->force) &&
            !g_appLocked.load() &&
            !isChatNotificationMuted(notice->chatKey)) {
            ++g_pendingNotificationCount;
            g_pendingNotificationTitle = std::move(notice->title);
            g_pendingNotificationBody = std::move(notice->body);
            g_pendingNotificationForce = notice->force;
            showNextDesktopNotification(h);
        }
        return 0;
    }
    if (m == WM_TIMER && w == DESKTOP_NOTIFICATION_TIMER) {
        KillTimer(h, DESKTOP_NOTIFICATION_TIMER);
        showNextDesktopNotification(h);
        return 0;
    }
    if (m == WM_DESTROY) {
        g_bridge.closeOAuthWindowOnUiThread();
        g_running.store(false);
        KillTimer(h, DESKTOP_NOTIFICATION_TIMER);
        if (g_toastWindow && IsWindow(g_toastWindow)) DestroyWindow(g_toastWindow);
        g_toastWindow = nullptr;
        g_hwnd = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static std::wstring getExeDirW() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    return buf;
}

static std::filesystem::path groupsFilePath() {
    return std::filesystem::path(getExeDirW()) / L"groups.dat";
}

static bool persistGroups() {
    std::lock_guard<std::mutex> persistLock(g_groupPersistMutex);
    std::vector<Group> groups;
    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        groups.reserve(g_groups.size());
        for (const auto& entry : g_groups) groups.push_back(entry.second);
    }

    const std::filesystem::path path = groupsFilePath();
    std::filesystem::path temporaryPath = path;
    temporaryPath += L".tmp";
    std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        printf("[groups] could not open persistence file for writing\n");
        fflush(stdout);
        return false;
    }
    out << "LANCHAT_GROUPS_V2\n" << groups.size() << '\n';
    for (const auto& group : groups) {
        out << std::quoted(group.groupId) << ' '
            << std::quoted(group.name) << ' '
            << std::quoted(group.description) << ' '
            << std::quoted(group.owner) << ' '
            << group.isOwner << ' ' << group.epoch << ' '
            << group.members.size();
        for (const auto& member : group.members) out << ' ' << std::quoted(member);
        out << '\n';
    }
    out.flush();
    if (!out) {
        printf("[groups] failed writing persistence file\n");
        fflush(stdout);
        return false;
    }
    out.close();
    if (!MoveFileExW(temporaryPath.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        printf("[groups] could not replace persistence file: %lu\n", GetLastError());
        fflush(stdout);
        return false;
    }
    return true;
}

static bool loadGroups() {
    const std::filesystem::path path = groupsFilePath();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::error_code error;
        if (std::filesystem::exists(path, error) || error) {
            printf("[groups] could not open persistence file for reading\n");
            fflush(stdout);
            return false;
        }
        return true;
    }

    std::string magic;
    size_t count = 0;
    if (!(in >> magic >> count) ||
        (magic != "LANCHAT_GROUPS_V1" && magic != "LANCHAT_GROUPS_V2") ||
        count > 10000) {
        printf("[groups] persistence file has an invalid header\n");
        fflush(stdout);
        return false;
    }
    const bool hasDescription = magic == "LANCHAT_GROUPS_V2";

    std::unordered_map<std::string, Group> restored;
    for (size_t i = 0; i < count; ++i) {
        Group group;
        bool wasOwner = false;
        size_t memberCount = 0;
        if (!(in >> std::quoted(group.groupId) >> std::quoted(group.name)) ||
            (hasDescription && !(in >> std::quoted(group.description))) ||
            !(in >> std::quoted(group.owner) >> wasOwner >> group.epoch >> memberCount) ||
            group.groupId.empty() || group.name.empty() || memberCount > 256) {
            printf("[groups] persistence file contains an invalid group record\n");
            fflush(stdout);
            return false;
        }
        group.name = sanitizeGroupName(group.name);
        if (!isValidProfileBio(group.description)) {
            printf("[groups] persistence file contains an invalid group description\n");
            fflush(stdout);
            return false;
        }
        group.isOwner = wasOwner && isLocalIp(group.owner);
        for (size_t member = 0; member < memberCount; ++member) {
            std::string ip;
            if (!(in >> std::quoted(ip)) || ip.empty()) {
                printf("[groups] persistence file contains an invalid member\n");
                fflush(stdout);
                return false;
            }
            group.members.push_back(std::move(ip));
        }
        restored[group.groupId] = std::move(group);
    }

    {
        std::lock_guard<std::mutex> lk(g_groupMutex);
        g_groups = std::move(restored);
    }
    printf("[groups] restored %zu group(s)\n", count);
    fflush(stdout);
    return true;
}

static std::filesystem::path blockedPeersFilePath() {
    return std::filesystem::path(getExeDirW()) / L"blocked-peers.dat";
}

static bool persistBlockedPeers() {
    const auto peers = blockedPeersSnapshot();
    const auto path = blockedPeersFilePath();
    auto temporaryPath = path;
    temporaryPath += L".tmp";
    std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << "LANCHAT_BLOCKED_PEERS_V1\n" << peers.size() << '\n';
    for (const auto& ip : peers) out << std::quoted(ip) << '\n';
    out.flush();
    if (!out) return false;
    out.close();
    return MoveFileExW(temporaryPath.c_str(), path.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

static bool loadBlockedPeers() {
    std::ifstream in(blockedPeersFilePath(), std::ios::binary);
    if (!in) return true;
    std::string magic;
    size_t count = 0;
    if (!(in >> magic >> count) || magic != "LANCHAT_BLOCKED_PEERS_V1" || count > 10000) {
        printf("[blocklist] invalid persistence file\n");
        fflush(stdout);
        return false;
    }
    std::unordered_set<std::string> restored;
    for (size_t i = 0; i < count; ++i) {
        std::string ip;
        in >> std::quoted(ip);
        IN_ADDR address{};
        if (!in || inet_pton(AF_INET, ip.c_str(), &address) != 1) {
            printf("[blocklist] invalid peer entry\n");
            fflush(stdout);
            return false;
        }
        restored.insert(std::move(ip));
    }
    {
        std::lock_guard<std::mutex> lock(g_blockedPeersMutex);
        g_blockedPeers = std::move(restored);
    }
    return true;
}

static std::filesystem::path notificationPreferencePath() {
    return std::filesystem::path(getExeDirW()) / L"notifications.dat";
}

static bool persistNotificationPreference(bool enabled) {
    const std::filesystem::path path = notificationPreferencePath();
    std::filesystem::path temporaryPath = path;
    temporaryPath += L".tmp";
    std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        printf("[notification] could not open preference file for writing\n");
        fflush(stdout);
        return false;
    }
    out << (enabled ? 1 : 0) << '\n' << g_notificationPosition << '\n';
    out.flush();
    if (!out) {
        printf("[notification] failed writing preference file\n");
        fflush(stdout);
        return false;
    }
    out.close();
    if (!MoveFileExW(temporaryPath.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        printf("[notification] could not replace preference file: %lu\n", GetLastError());
        fflush(stdout);
        return false;
    }
    return true;
}

static bool loadNotificationPreference() {
    const std::filesystem::path path = notificationPreferencePath();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::error_code error;
        if (std::filesystem::exists(path, error) || error) {
            printf("[notification] could not read preference file\n");
            fflush(stdout);
            return false;
        }
        return true;
    }
    int enabled = 1;
    if (!(in >> enabled) || (enabled != 0 && enabled != 1)) {
        printf("[notification] preference file is invalid; keeping notifications enabled\n");
        fflush(stdout);
        return false;
    }
    g_desktopNotificationsEnabled.store(enabled == 1);
    std::string position;
    if (in >> position) {
        if (isValidNotificationPosition(position)) {
            g_notificationPosition = position;
        } else {
            printf("[notification] invalid position in preference file; keeping top-right\n");
            fflush(stdout);
        }
    }
    return true;
}

static std::filesystem::path appLockPath() {
    return std::filesystem::path(getExeDirW()) / L"app-lock.dat";
}

static std::filesystem::path chatHistoryPath() {
    return std::filesystem::path(getExeDirW()) / L"chat-history.dat";
}

static bool persistAppLock(const std::string& hash) {
    const auto path = appLockPath();
    if (hash.empty()) {
        if (DeleteFileW(path.c_str())) return true;
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    auto temporaryPath = path;
    temporaryPath += L".tmp";
    std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(hash.data(), static_cast<std::streamsize>(hash.size()));
    out.put('\n');
    out.flush();
    if (!out) {
        out.close();
        DeleteFileW(temporaryPath.c_str());
        return false;
    }
    out.close();
    if (MoveFileExW(temporaryPath.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporaryPath.c_str());
    return false;
}

static bool loadAppLock() {
    const auto path = appLockPath();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::error_code error;
        if (std::filesystem::exists(path, error) || error) {
            g_appLockConfigError = true;
            g_appLocked.store(true);
            return false;
        }
        g_appLockEnabled.store(false);
        g_appLocked.store(false);
        return true;
    }
    std::getline(in, g_appLockHash);
    const int validHash = g_appLockHash.empty() ||
        g_appLockHash.size() >= crypto_pwhash_STRBYTES
        ? -1
        : crypto_pwhash_str_needs_rehash(g_appLockHash.c_str(),
                                         crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                         crypto_pwhash_MEMLIMIT_INTERACTIVE);
    if (validHash < 0) {
        g_appLockConfigError = true;
        g_appLocked.store(true);
        printf("[security] app lock configuration is invalid; staying locked\n");
        fflush(stdout);
        return false;
    }
    g_appLockEnabled.store(true);
    g_appLocked.store(true);
    return true;
}

static bool verifyAppPassword(std::string password) {
    const bool valid = !g_appLockConfigError && g_appLockEnabled.load() &&
        !password.empty() &&
        crypto_pwhash_str_verify(g_appLockHash.c_str(), password.c_str(),
                                 password.size()) == 0;
    if (!password.empty()) sodium_memzero(password.data(), password.size());
    return valid;
}

static void sendAppLockState() {
    const std::string status = std::string("{\"type\":\"appLockState\",\"enabled\":") +
        (g_appLockEnabled.load() ? "true" : "false") +
        ",\"locked\":" + (g_appLocked.load() ? "true" : "false") +
        ",\"configError\":" + (g_appLockConfigError ? "true}" : "false}");
    g_bridge.sendToJs(status);
}

static bool persistChatHistory(const std::string& json) {
    static constexpr char magic[] = "LANCHAT_HISTORY_DPAPI_1\n";
    if (json.size() > std::numeric_limits<DWORD>::max() || g_appLocked.load()) return false;
    std::lock_guard<std::mutex> lock(g_historyPersistMutex);
    DATA_BLOB input{};
    input.cbData = static_cast<DWORD>(json.size());
    input.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(json.data()));
    DATA_BLOB encrypted{};
    if (!CryptProtectData(&input, L"LANChat chat history", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &encrypted)) {
        printf("[history] CryptProtectData failed: %lu\n", GetLastError());
        fflush(stdout);
        return false;
    }

    const auto path = chatHistoryPath();
    auto temporaryPath = path;
    temporaryPath += L".tmp";
    std::ofstream out(temporaryPath, std::ios::binary | std::ios::trunc);
    bool written = false;
    if (out) {
        out.write(magic, sizeof(magic) - 1);
        out.write(reinterpret_cast<const char*>(encrypted.pbData),
                  static_cast<std::streamsize>(encrypted.cbData));
        out.flush();
        written = static_cast<bool>(out);
        out.close();
    }
    LocalFree(encrypted.pbData);
    if (!written || !MoveFileExW(temporaryPath.c_str(), path.c_str(),
                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporaryPath.c_str());
        printf("[history] encrypted chat history could not be saved\n");
        fflush(stdout);
        return false;
    }
    return true;
}

static void sendChatHistory() {
    static constexpr char magic[] = "LANCHAT_HISTORY_DPAPI_1\n";
    if (g_appLocked.load()) return;
    const auto path = chatHistoryPath();
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::error_code error;
        if (std::filesystem::exists(path, error) || error) {
            g_bridge.sendToJs("{\"type\":\"chatHistoryLoadFailed\"}");
        } else {
            g_bridge.sendToJs("{\"type\":\"chatHistory\",\"data\":\"\"}");
        }
        return;
    }
    std::error_code fileError;
    const auto fileSize = std::filesystem::file_size(path, fileError);
    if (fileError || fileSize > static_cast<uint64_t>(std::numeric_limits<DWORD>::max()) +
                                  (sizeof(magic) - 1)) {
        g_bridge.sendToJs("{\"type\":\"chatHistoryLoadFailed\"}");
        return;
    }
    std::string file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t headerSize = sizeof(magic) - 1;
    if (file.size() <= headerSize ||
        file.compare(0, headerSize, magic) != 0) {
        g_bridge.sendToJs("{\"type\":\"chatHistoryLoadFailed\"}");
        return;
    }
    DATA_BLOB encrypted{};
    encrypted.cbData = static_cast<DWORD>(file.size() - headerSize);
    encrypted.pbData = reinterpret_cast<BYTE*>(file.data() + headerSize);
    DATA_BLOB plain{};
    if (!CryptUnprotectData(&encrypted, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
        if (plain.pbData) LocalFree(plain.pbData);
        printf("[history] CryptUnprotectData failed: %lu\n", GetLastError());
        fflush(stdout);
        g_bridge.sendToJs("{\"type\":\"chatHistoryLoadFailed\"}");
        return;
    }
    const std::string json(reinterpret_cast<const char*>(plain.pbData), plain.cbData);
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    g_bridge.sendToJs("{\"type\":\"chatHistory\",\"data\":\"" + jsonEscape(json) + "\"}");
}

static bool startNetworking() {
    if (g_appLocked.load() || g_appLockConfigError) return false;
    bool expected = false;
    if (!g_networkStarted.compare_exchange_strong(expected, true)) return true;

    constexpr int tcpPort = 45679;
    g_listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listenSock == INVALID_SOCKET) {
        g_networkStarted.store(false);
        printf("[net] socket failed: %d\n", WSAGetLastError());
        fflush(stdout);
        return false;
    }
    int option = 1;
    setsockopt(g_listenSock, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&option), sizeof(option));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(static_cast<u_short>(tcpPort));
    if (bind(g_listenSock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
        listen(g_listenSock, SOMAXCONN) == SOCKET_ERROR) {
        printf("[net] bind/listen %d failed: %d\n", tcpPort, WSAGetLastError());
        fflush(stdout);
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
        g_networkStarted.store(false);
        return false;
    }
    discovery_ns::set_name(g_displayName);
    discovery_ns::set_version(LANCHAT_VERSION);
    discovery_ns::start(tcpPort);
    discovery_ns::set_listening(true);
    g_acceptThread = std::thread([] {
        while (g_running.load()) {
            sockaddr_in peer{};
            int peerLength = sizeof(peer);
            SOCKET socket = accept(g_listenSock,
                                   reinterpret_cast<sockaddr*>(&peer), &peerLength);
            if (socket == INVALID_SOCKET) {
                if (!g_running.load()) break;
                Sleep(50);
                continue;
            }
            char ip[64]{};
            inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
            printf("[accept] %s\n", ip);
            fflush(stdout);
            crypto_ns::SessionKeys keys;
            if (!doHandshake(socket, true, keys)) {
                printf("[handshake] incoming session from %s failed\n", ip);
                fflush(stdout);
                closesocket(socket);
                continue;
            }
            registerSession(socket, ip, keys);
            pushStateToJs();
        }
    });
    printf("[net] TCP listening on %d\n", tcpPort);
    fflush(stdout);
    return true;
}

static void connectDiscoveredDevice(discovery_ns::Device device) {
    struct PendingConnectGuard {
        ~PendingConnectGuard() { g_pendingDiscoveryConnects.fetch_sub(1); }
    } pendingConnectGuard;
    if (!g_running.load() || !g_networkStarted.load()) return;
    {
        std::lock_guard<std::mutex> lock(g_peersMutex);
        for (const auto& peer : g_peers) {
            if (peer.second == device.ip) return;
        }
    }

    SOCKET connection = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connection == INVALID_SOCKET) {
        printf("[connect] socket for %s failed: %d\n",
               device.ip.c_str(), WSAGetLastError());
        fflush(stdout);
        return;
    }
    sockaddr_in destination{};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(static_cast<u_short>(device.port));
    if (inet_pton(AF_INET, device.ip.c_str(), &destination.sin_addr) != 1) {
        closesocket(connection);
        return;
    }

    u_long nonblocking = 1;
    if (ioctlsocket(connection, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(connection);
        printf("[connect] nonblocking setup for %s failed: %d\n",
               device.ip.c_str(), error);
        fflush(stdout);
        return;
    }
    int connectionError = 0;
    if (connect(connection, reinterpret_cast<sockaddr*>(&destination),
                sizeof(destination)) == SOCKET_ERROR) {
        connectionError = WSAGetLastError();
        if (connectionError == WSAEWOULDBLOCK ||
            connectionError == WSAEINPROGRESS) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(connection, &writable);
            timeval timeout{0, 500000};
            const int ready = select(0, nullptr, &writable, nullptr, &timeout);
            if (ready <= 0) {
                connectionError = ready == 0 ? WSAETIMEDOUT : WSAGetLastError();
            } else {
                int socketError = 0;
                int socketErrorLength = sizeof(socketError);
                connectionError = getsockopt(
                    connection, SOL_SOCKET, SO_ERROR,
                    reinterpret_cast<char*>(&socketError), &socketErrorLength) ==
                    SOCKET_ERROR ? WSAGetLastError() : socketError;
            }
        }
    }
    if (connectionError != 0) {
        closesocket(connection);
        printf("[connect] %s:%d failed: %d\n",
               device.ip.c_str(), device.port, connectionError);
        fflush(stdout);
        return;
    }
    u_long blocking = 0;
    if (ioctlsocket(connection, FIONBIO, &blocking) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(connection);
        printf("[connect] blocking setup for %s failed: %d\n",
               device.ip.c_str(), error);
        fflush(stdout);
        return;
    }
    const DWORD ioTimeout = 3000;
    if (setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&ioTimeout),
                   sizeof(ioTimeout)) == SOCKET_ERROR ||
        setsockopt(connection, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&ioTimeout),
                   sizeof(ioTimeout)) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(connection);
        printf("[connect] timeout setup for %s failed: %d\n",
               device.ip.c_str(), error);
        fflush(stdout);
        return;
    }

    printf("[connect] %s:%d ok\n", device.ip.c_str(), device.port);
    fflush(stdout);
    crypto_ns::SessionKeys keys;
    if (!doHandshake(connection, false, keys)) {
        printf("[handshake] outgoing session to %s failed\n", device.ip.c_str());
        fflush(stdout);
        closesocket(connection);
        return;
    }
    const DWORD noReceiveTimeout = 0;
    if (setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&noReceiveTimeout),
                   sizeof(noReceiveTimeout)) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(connection);
        printf("[connect] receive timeout reset for %s failed: %d\n",
               device.ip.c_str(), error);
        fflush(stdout);
        return;
    }
    if (!g_running.load() || !g_networkStarted.load()) {
        closesocket(connection);
        return;
    }
    registerSession(connection, device.ip, keys, &device);
    pushStateToJs();
}

// ---------- 主函数（启动器） ----------
static bool acquireSingleInstance() {
    static constexpr wchar_t MUTEX_NAME[] = L"Global\\TengYve.LANChat.SingleInstance.v1";
    PSECURITY_DESCRIPTOR securityDescriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;0x00100001;;;AU)", SDDL_REVISION_1,
            &securityDescriptor, nullptr)) {
        MessageBoxW(nullptr, L"无法创建应用单实例锁，LAN Chat 将退出。",
                    L"LAN Chat", MB_OK | MB_ICONERROR);
        return false;
    }

    SECURITY_ATTRIBUTES securityAttributes{};
    securityAttributes.nLength = sizeof(securityAttributes);
    securityAttributes.lpSecurityDescriptor = securityDescriptor;
    SetLastError(ERROR_SUCCESS);
    HANDLE mutex = CreateMutexExW(&securityAttributes, MUTEX_NAME,
                                  CREATE_MUTEX_INITIAL_OWNER,
                                  SYNCHRONIZE | MUTEX_MODIFY_STATE);
    const DWORD error = GetLastError();
    LocalFree(securityDescriptor);

    if (!mutex) {
        MessageBoxW(nullptr, L"无法确认 LAN Chat 是否已运行，应用将退出。",
                    L"LAN Chat", MB_OK | MB_ICONERROR);
        return false;
    }
    if (error == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        MessageBoxW(nullptr, L"LAN Chat 已在这台电脑上运行。",
                    L"LAN Chat", MB_OK | MB_ICONINFORMATION);
        return false;
    }

    g_singleInstanceMutex = mutex;
    return true;
}

static int runApplication() {
    if (!acquireSingleInstance()) return 1;
    if (GetConsoleWindow()) SetConsoleOutputCP(CP_UTF8);

    if (!crypto_ns::init()) { printf("[crypto] sodium_init failed\n"); return 1; }
    loadAppLock();
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("[net] WSAStartup failed\n"); return 1; }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    loadGroups();
    loadBlockedPeers();
    loadNotificationPreference();

    // 窗口 + WebView
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LanChatWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    RegisterClassW(&wc);

    g_hwnd = CreateWindowW(L"LanChatWindow", L"LAN Chat",
                           WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           1100, 720, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_hwnd) { printf("[main] CreateWindow failed\n"); return 1; }
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    std::wstring userData = getExeDirW() + L"\\webview_data";
    std::wstring webRoot = getExeDirW() + L"\\web";
    std::wstring url = L"file:///"+getExeDirW()+L"/web/index.html";
    printf("[main] loading %ls\n", url.c_str());
    fflush(stdout);

    g_bridge.onMessage = handleJsMessage;
    if (!g_bridge.init(g_hwnd, userData, url, webRoot)) {
        printf("[main] WebView2 init failed\n");
        return 1;
    }
    prepareDesktopToast();

    std::unordered_map<std::string, ULONGLONG> lastTry;
    ULONGLONG lastScan = 0;
    ULONGLONG lastFileOfferCleanup = 0;

    while (g_running.load()) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        ULONGLONG now = GetTickCount64();
        if (now - lastFileOfferCleanup >= 1000) {
            lastFileOfferCleanup = now;
            expireFileOffers(now);
        }
        if (g_networkStarted.load() && now - lastScan >= 1000) {
            lastScan = now;
            auto devices = discovery_ns::get_devices();
            for (const auto& d : devices) {
                auto it = lastTry.find(d.id);
                if (it != lastTry.end() && now - it->second < 5000) continue;

                bool alreadyConnected = false;
                {
                    std::lock_guard<std::mutex> lk(g_peersMutex);
                    for (const auto& kv : g_peers) {
                        if (kv.second == d.ip) { alreadyConnected = true; break; }
                    }
                }
                if (alreadyConnected) continue;
                if (g_pendingDiscoveryConnects.load() >=
                    MAX_PENDING_DISCOVERY_CONNECTS) continue;
                lastTry[d.id] = now;
                g_pendingDiscoveryConnects.fetch_add(1);
                std::thread worker;
                try {
                    worker = std::thread(connectDiscoveredDevice, d);
                } catch (const std::system_error& error) {
                    g_pendingDiscoveryConnects.fetch_sub(1);
                    printf("[connect] worker creation failed: %s\n", error.what());
                    fflush(stdout);
                    continue;
                }
                worker.detach();
            }
            pushStateToJs();
        }

        MsgWaitForMultipleObjectsEx(
            0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    g_running.store(false);
    while (g_pendingDiscoveryConnects.load() > 0) Sleep(10);
    if (g_networkStarted.exchange(false)) {
        discovery_ns::set_listening(false);
        discovery_ns::stop();
    }
    if (g_listenSock != INVALID_SOCKET) {
        shutdown(g_listenSock, SD_BOTH);
        closesocket(g_listenSock);
        g_listenSock = INVALID_SOCKET;
    }
    if (g_acceptThread.joinable()) g_acceptThread.join();
    if (g_toastController) {
        g_toastController->Close();
        g_toastController->Release();
        g_toastController = nullptr;
    }
    if (g_toastWebView) {
        g_toastWebView->Release();
        g_toastWebView = nullptr;
    }
    if (g_toastEnvironment) {
        g_toastEnvironment->Release();
        g_toastEnvironment = nullptr;
    }
    CoUninitialize();
    WSACleanup();
    return 0;
}

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    return runApplication();
}