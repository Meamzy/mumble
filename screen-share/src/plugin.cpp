// Native Mumble plugin. UI and media are hosted in WebView2; Mumble carries signalling only.
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <MumblePlugin.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>
#include <cstring>
#include <stdexcept>
#include "resources.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {
constexpr wchar_t WindowClass[] = L"MumbleScreensharePluginV1";
constexpr wchar_t AppOrigin[] = L"https://mumble-share.localhost";
constexpr wchar_t AppRoot[] = L"https://mumble-share.localhost/";
constexpr wchar_t Page[] = L"https://mumble-share.localhost/index.html";
constexpr char DataID[] = "org.mumble.screenshare.v1";
constexpr char RelayID[] = "org.mumble.screenshare.relay.v1";
constexpr size_t RelayLimit = 24576;
constexpr UINT RefreshMessage = WM_APP + 1, PacketMessage = WM_APP + 2,
               DisconnectMessage = WM_APP + 3, TrayMessage = WM_APP + 4, DockVisibilityMessage = WM_APP + 5,
               WatchMessage = WM_APP + 6, HostLayoutMessage = WM_APP + 7, VoiceMessage = WM_APP + 8,
               BrowserFailedMessage = WM_APP + 9, RequestShareMessage = WM_APP + 10;
constexpr UINT_PTR PickerFocusTimer = 2;
constexpr UINT PickerFocusIntervalMs = 50;
constexpr uint64_t PickerFocusDeadlineMs = 1500;
using ScreenShareHost = HWND(__cdecl *)(BOOL);
using SetScreenShareLive = void(__cdecl *)(const unsigned *, unsigned);
using ScreenShareDark = BOOL(__cdecl *)();
using ScreenShareFullscreen = BOOL(__cdecl *)(BOOL);
using ScreenSharePaneVisible = BOOL(__cdecl *)(BOOL);
using ScreenShareNotice = void(__cdecl *)(const wchar_t*);
using ScreenShareLocale = const char *(__cdecl *)();
constexpr size_t PacketLimit = 900;
constexpr size_t PacketQueueLimit = 64;
MumbleAPI api{};
mumble_plugin_id_t pluginID = 0;
HMODULE module = nullptr;
std::atomic<HWND> callbackWindow{ nullptr };
bool comInitialized = false;

json captureWindowGeometry(const std::string& label) {
    constexpr char prefix[] = "window:";
    if (label.size() <= sizeof(prefix) + 1 || label.size() > 32 || label.compare(0, 7, prefix) != 0 ||
        label.compare(label.size() - 2, 2, ":0") != 0) return nullptr;
    const auto start = label.data() + 7;
    const auto end = label.data() + label.size() - 2;
    uintptr_t raw = 0;
    const auto parsed = std::from_chars(start, end, raw);
    if (parsed.ec != std::errc{} || parsed.ptr != end || raw == 0) return nullptr;
    const auto window = reinterpret_cast<HWND>(raw);
    static const json unavailable = {{"state", "unavailable"}};
    if (!IsWindow(window) || GetAncestor(window, GA_ROOT) != window) return unavailable;
    DWORD process = 0;
    const auto thread = GetWindowThreadProcessId(window, &process);
    if (!thread || !process) return unavailable;
    const auto identity = std::to_string(process) + ":" + std::to_string(thread);
    if (IsIconic(window)) return {{"state", "minimized"}, {"identity", identity}};
    DWORD cloaked = 0;
    if (!IsWindowVisible(window) ||
        (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)) return unavailable;

    // DWM frame bounds are physical pixels. Read Win32 geometry in the same coordinate system.
    using SetDpiContext = DPI_AWARENESS_CONTEXT(WINAPI *)(DPI_AWARENESS_CONTEXT);
    const auto setDpi = reinterpret_cast<SetDpiContext>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    if (!setDpi) return unavailable;
    const auto oldDpi = setDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!oldDpi) return unavailable;
    RECT visible{}, outer{}, client{};
    const bool visibleValid = SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible)));
    const bool outerValid = GetWindowRect(window, &outer);
    bool clientValid = GetClientRect(window, &client);
    POINT topLeft{client.left, client.top}, bottomRight{client.right, client.bottom};
    clientValid = clientValid && ClientToScreen(window, &topLeft) && ClientToScreen(window, &bottomRight);
    setDpi(oldDpi);
    DWORD measuredProcess = 0;
    if (!clientValid || bottomRight.x <= topLeft.x || bottomRight.y <= topLeft.y ||
        GetWindowThreadProcessId(window, &measuredProcess) != thread || measuredProcess != process) return unavailable;

    const auto candidate = [&](const RECT& bounds, bool valid) -> json {
        if (!valid || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return nullptr;
        return json::array({bounds.right - bounds.left, bounds.bottom - bounds.top,
                            (std::max)(0L, topLeft.x - bounds.left), (std::max)(0L, topLeft.y - bounds.top),
                            (std::max)(0L, bounds.right - bottomRight.x), (std::max)(0L, bounds.bottom - bottomRight.y)});
    };
    return {{"identity", identity}, {"visible", candidate(visible, visibleValid)}, {"outer", candidate(outer, outerValid)},
            {"client", json::array({bottomRight.x - topLeft.x, bottomRight.y - topLeft.y})}};
}

struct Packet { mumble_connection_t connection; mumble_userid_t sender; std::string body; bool relay; };
std::mutex packetQueueMutex;
std::deque<Packet> packetQueue;
struct State {
    HWND window = nullptr;
    HWND pickerAnchor = nullptr;
    HWND pickerReturnFocus = nullptr;
    RECT pickerOwnerBounds{};
    bool alive = true, ready = false, connected = false, visible = true, stoppedAnnouncement = false;
    bool fullscreen = false;
    ScreenShareHost dockHost = nullptr;
    SetScreenShareLive setScreenShareLive = nullptr;
    ScreenShareDark screenShareDark = nullptr;
    ScreenShareFullscreen screenShareFullscreen = nullptr;
    ScreenSharePaneVisible screenSharePaneVisible = nullptr;
    ScreenShareNotice screenShareNotice = nullptr;
    std::string locale;
    bool waitingForDock = false;
    bool serverRelay = false;
    bool voiceMuted = false, voiceDeafened = false;
    RECT restoredBounds{};
    LONG_PTR restoredStyle = 0;
    mumble_connection_t connection = -1;
    mumble_userid_t user = 0;
    mumble_channelid_t channel = -1;
    uint64_t epoch = 0, browserGeneration = 0, lastSend = 0;
    uint64_t browserDeadline = 0;
    uint64_t shareRequestDeadline = 0;
    uint64_t pickerFocusDeadline = 0;
    std::optional<uint64_t> pageContextEpoch;
    std::optional<uint64_t> pickerEpoch;
    uint64_t reopenBrowserAt = 0, lastBrowserRecovery = 0;
    bool relayPublishing = false;
    std::set<mumble_userid_t> relayWatching;

    bool hasRelayActivity() const { return relayPublishing || !relayWatching.empty(); }
    void clearRelayActivity() {
        relayPublishing = false;
        relayWatching.clear();
    }

    bool recoveringBrowser = false;
    std::optional<mumble_userid_t> pendingWatch;
    std::map<mumble_userid_t, mumble_talking_state_t> speakers;
    json peers = json::array();
    json rtc = { {"iceServers", json::array({ {{"urls", json::array({"stun:stun.l.google.com:19302", "stun:stun.cloudflare.com:3478"})}} }) }, {"iceTransportPolicy", "all"} };
    fs::path directory;
    std::wstring error;
    ComPtr<ICoreWebView2Environment> environment;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> web;
    NOTIFYICONDATAW tray{};
};
std::shared_ptr<State> state;
void trace(const std::string& message) {
    wchar_t path[32768]{};
    const auto length = GetEnvironmentVariableW(L"MUMBLE_SCREENSHARE_TRACE_FILE", path, 32768);
    if (length && length < 32768) std::ofstream(fs::path(path), std::ios::app) << GetTickCount64() << " " << message << '\n';
}
struct EmbeddedPage { const wchar_t* path; int id; const wchar_t* contentType; };
constexpr EmbeddedPage embeddedPages[] = {
    {L"index.html", IDR_INDEX, L"text/html; charset=utf-8"},
    {L"style.css", IDR_STYLE, L"text/css; charset=utf-8"},
    {L"app.mjs", IDR_APP, L"text/javascript; charset=utf-8"},
    {L"signaling.mjs", IDR_SIGNALING, L"text/javascript; charset=utf-8"},
    {L"live-player.mjs", IDR_LIVE_PLAYER, L"text/javascript; charset=utf-8"},
    {L"rtc.mjs", IDR_RTC, L"text/javascript; charset=utf-8"},
    {L"capture.mjs", IDR_CAPTURE, L"text/javascript; charset=utf-8"},
    {L"talking_on.svg", IDR_TALKING_ON, L"image/svg+xml"},
    {L"talking_whisper.svg", IDR_TALKING_WHISPER, L"image/svg+xml"},
    {L"talking_alt.svg", IDR_TALKING_ALT, L"image/svg+xml"},
    {L"talking_muted.svg", IDR_TALKING_MUTED, L"image/svg+xml"}
};
bool isEmbeddedDocument(const wchar_t* uri) { return uri && wcscmp(uri, Page) == 0; }
bool isEmbeddedOrigin(const wchar_t* uri) {
    return uri && (wcscmp(uri, AppOrigin) == 0 || wcscmp(uri, AppRoot) == 0 || isEmbeddedDocument(uri));
}
HRESULT serveResource(ICoreWebView2WebResourceRequestedEventArgs* args, ICoreWebView2Environment* environment) {
    ComPtr<ICoreWebView2WebResourceRequest> request;
    if (FAILED(args->get_Request(&request)) || !request) return E_FAIL;
    LPWSTR uri = nullptr;
    LPWSTR method = nullptr;
    request->get_Uri(&uri);
    request->get_Method(&method);
    const std::wstring address = uri ? uri : L"";
    const bool isGet = method && wcscmp(method, L"GET") == 0;
    CoTaskMemFree(uri);
    CoTaskMemFree(method);
    const EmbeddedPage* page = nullptr;
    if (isGet && address.rfind(AppRoot, 0) == 0) {
        const auto path = address.substr(wcslen(AppRoot));
        for (const auto& candidate : embeddedPages) if (path == candidate.path) { page = &candidate; break; }
    }
    ComPtr<IStream> stream;
    if (page) {
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(page->id), RT_RCDATA);
        const auto loaded = resource ? LoadResource(module, resource) : nullptr;
        const auto bytes = loaded ? static_cast<const BYTE*>(LockResource(loaded)) : nullptr;
        const auto size = resource ? SizeofResource(module, resource) : 0;
        if (bytes && size) stream.Attach(SHCreateMemStream(bytes, size));
        if (!stream) {
            trace("Embedded resource missing " + std::to_string(page->id));
            page = nullptr;
        }
    }
    std::wstring headers = L"Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        L"Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; media-src blob:; "
        L"img-src 'self'; base-uri 'none'; form-action 'none'; frame-src 'none'; frame-ancestors 'none'\r\n"
        L"Permissions-Policy: camera=(), microphone=(), display-capture=(self)\r\nContent-Type: ";
    headers += page ? page->contentType : L"text/plain; charset=utf-8";
    ComPtr<ICoreWebView2WebResourceResponse> response;
    const auto result = environment->CreateWebResourceResponse(stream.Get(), page ? 200 : 404,
        page ? L"OK" : L"Not Found", headers.c_str(), &response);
    if (FAILED(result)) return result;
    return args->put_Response(response.Get());
}

std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!size) return {};
    std::wstring out(size, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), out.data(), size);
    return out;
}
std::string utf8(const wchar_t* value) {
    if (!value) return {};
    const size_t length = wcslen(value);
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string out(size, 0);
    if (size) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, static_cast<int>(length), out.data(), size, nullptr, nullptr);
    return out;
}
const wchar_t* screenText(const wchar_t* english, const wchar_t* russian) {
    if (state && (state->locale == "ru" || state->locale.rfind("ru-", 0) == 0)) return russian;
    return english;
}
void shareNotice(const wchar_t* message) {
    if (state && state->screenShareNotice) state->screenShareNotice(message);
}
void pickerFailureNotice() {
    shareNotice(screenText(L"The screen picker could not open. Try Share Screen again.",
                           L"Не удалось открыть окно выбора источника. Попробуйте снова нажать «Поделиться экраном»."));
}
void post(const json& message) {
    if (state && state->ready && state->web) state->web->PostWebMessageAsJson(wide(message.dump()).c_str());
}
void fail(const std::wstring& text) {
    if (!state) return;
    if (state->shareRequestDeadline) {
        state->shareRequestDeadline = 0;
        shareNotice(text.c_str());
    }
    state->error = text;
    state->browserDeadline = 0;
    trace("UI initialization failed");
    InvalidateRect(state->window, nullptr, TRUE);
    post({ {"type", "error"}, {"message", utf8(text.c_str())} });
}
void cancelPickerForScopeChange();
json context() {
    auto speakers = json::object();
    for (const auto& entry : state->speakers) speakers[std::to_string(entry.first)] = entry.second;
    return { {"type", "context"}, {"epoch", std::to_string(state->epoch)}, {"connected", state->connected},
             {"localUser", state->user}, {"channel", state->channel}, {"peers", state->peers}, {"rtcConfig", state->rtc},
             {"nativeFullscreen", !state->dockHost || state->screenShareFullscreen}, {"serverRelay", state->serverRelay},
             {"nativePane", state->setScreenShareLive != nullptr},
             {"locale", state->locale},
             {"nativeDark", state->screenShareDark && state->screenShareDark()}, {"speakers", std::move(speakers)},
             {"voiceMuted", state->voiceMuted}, {"voiceDeafened", state->voiceDeafened} };
}
void setFullscreen(bool enabled, bool notify = true);

void invalidateScope() {
    if (!state) return;
    if (state->setScreenShareLive) state->setScreenShareLive(nullptr, 0);
    state->pendingWatch.reset();
    state->shareRequestDeadline = 0;
    state->clearRelayActivity();
    setFullscreen(false);
    cancelPickerForScopeChange();
    state->pageContextEpoch.reset();
    state->speakers.clear();
    ++state->epoch; state->connected = false; state->connection = -1; state->channel = -1;
    state->peers = json::array();
    post(context());
}

bool currentPeer(mumble_userid_t id);
void updateLiveUsers(const json& message) {
    if (!state->setScreenShareLive || !state->connected || message.value("epoch", std::string{}) != std::to_string(state->epoch)) return;
    const auto& ids = message.at("users");
    if (!ids.is_array() || ids.size() > state->peers.size() + 1) return;
    std::vector<unsigned> users;
    for (const auto& id : ids) {
        if (!id.is_number_unsigned()) continue;
        const auto session = id.get<unsigned>();
        if (session == state->user || currentPeer(session)) users.push_back(session);
    }
    state->setScreenShareLive(users.data(), static_cast<unsigned>(users.size()));
}
void refresh(bool force = false, bool updateMembers = true) {
    if (!state || !state->alive) return;
    mumble_connection_t connection = -1;
    mumble_userid_t user = 0;
    mumble_channelid_t channel = -1;
    bool synced = false;
    bool connected = api.getActiveServerConnection(pluginID, &connection) == MUMBLE_STATUS_OK
        && api.isConnectionSynchronized(pluginID, connection, &synced) == MUMBLE_STATUS_OK && synced
        && api.getLocalUserID(pluginID, connection, &user) == MUMBLE_STATUS_OK
        && api.getChannelOfUser(pluginID, connection, user, &channel) == MUMBLE_STATUS_OK && channel >= 0;
    if (!connected) { connection = -1; channel = -1; user = 0; }
    const bool changedChannel = connected != state->connected || connection != state->connection
        || user != state->user || channel != state->channel;
    const bool updateRoster = updateMembers || changedChannel;
    json peers = json::array();
    if (connected && updateRoster) {
        mumble_userid_t* users = nullptr;
        size_t count = 0;
        if (api.getUsersInChannel(pluginID, connection, channel, &users, &count) == MUMBLE_STATUS_OK) {
            for (size_t i = 0; i < count; ++i) if (users[i] != user) {
                const char* name = nullptr;
                if (api.getUserName(pluginID, connection, users[i], &name) == MUMBLE_STATUS_OK) {
                    // Copy host-owned buffers before releasing them through the host allocator.
                    peers.push_back({ {"id", users[i]}, {"name", name ? name : "Unknown"} });
                    if (name) api.freeMemory(pluginID, name);
                }
            }
            if (users) api.freeMemory(pluginID, users);
        }
    }
    const bool peersChanged = updateRoster && peers != state->peers;
    if (changedChannel) {
        ++state->epoch;
        state->speakers.clear();
        state->clearRelayActivity();
        setFullscreen(false);
        state->pendingWatch.reset();
        state->shareRequestDeadline = 0;
        cancelPickerForScopeChange();
    }
    state->connected = connected; state->connection = connection; state->user = user; state->channel = channel;
    if (updateRoster) state->peers = std::move(peers);
    if (peersChanged) {
        for (auto it = state->speakers.begin(); it != state->speakers.end();) {
            if (it->first != state->user && !currentPeer(it->first)) it = state->speakers.erase(it);
            else ++it;
        }
    }
    bool muted = state->voiceMuted, deafened = state->voiceDeafened;
    api.isLocalUserMuted(pluginID, &muted);
    api.isLocalUserDeafened(pluginID, &deafened);
    const bool voiceChanged = muted != state->voiceMuted || deafened != state->voiceDeafened;
    state->voiceMuted = muted;
    state->voiceDeafened = deafened;
    if (changedChannel && connected) trace("Active Mumble connection " + std::to_string(connection));
    if (force || changedChannel || peersChanged || voiceChanged) post(context());
}
bool currentPeer(mumble_userid_t id) {
    if (!state || !state->connected || id == state->user) return false;
    mumble_channelid_t channel = -1;
    return api.getChannelOfUser(pluginID, state->connection, id, &channel) == MUMBLE_STATUS_OK && channel == state->channel;
}

void dispatchPendingWatch() {
    if (!state->ready || !state->pendingWatch) return;
    const auto peer = *state->pendingWatch;
    state->pendingWatch.reset();
    if (currentPeer(peer)) post({{"type", "watchPeer"}, {"epoch", std::to_string(state->epoch)}, {"user", peer}});
}
void sendPacket(const json& message) {
    refresh();
    if (!state->connected || !message.contains("epoch") || !message["epoch"].is_string()
        || message["epoch"] != std::to_string(state->epoch) || !message.contains("packet") || !message["packet"].is_string()) return;
    const auto body = message["packet"].get<std::string>();
    if (body.empty() || body.size() > PacketLimit || body.find('\0') != std::string::npos) return;
    std::vector<mumble_userid_t> recipients;
    if (message.contains("recipient") && message["recipient"].is_null()) {
        for (const auto& peer : state->peers) recipients.push_back(peer["id"].get<mumble_userid_t>());
    } else if (message.contains("recipient") && message["recipient"].is_number_unsigned()) {
        const auto id64 = message["recipient"].get<uint64_t>();
        if (id64 > UINT32_MAX || !currentPeer(static_cast<mumble_userid_t>(id64))) return;
        recipients.push_back(static_cast<mumble_userid_t>(id64));
    }
    if (recipients.empty()) return;
    // Independent guard at the native boundary. JS normally uses 1250 ms.
    const auto now = GetTickCount64();
    if (state->lastSend && now - state->lastSend < 1000) return;
    state->lastSend = now;
    const auto result = api.sendData(pluginID, state->connection, recipients.data(), recipients.size(),
        reinterpret_cast<const uint8_t*>(body.data()), body.size(), DataID);
    if (result != MUMBLE_STATUS_OK) post({ {"type", "error"}, {"message", utf8(screenText(
        L"Mumble could not send screen-share signalling. Check client/server plugin-data support.",
        L"Не удалось отправить данные для запуска трансляции. Проверьте поддержку обмена данными плагинов в клиенте и на сервере."))} });
}
void sendRelay(const json& message) {
    refresh(false, false);
    if (!state->connected || !state->serverRelay || !message.contains("body") || !message["body"].is_object()
        || message.value("epoch", std::string()) != std::to_string(state->epoch)) return;
    const auto &body = message["body"];
    const auto bytes = body.dump();
    if (bytes.size() > RelayLimit) return;
    const auto result = api.sendData(pluginID, state->connection, &state->user, 1,
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), RelayID);
    if (result == MUMBLE_STATUS_OK) {
        const bool hadRelayActivity = state->hasRelayActivity();
        const auto mode = body.value("mode", std::string{});
        const auto role = body.value("role", std::string{});
        if (mode == "publish") state->relayPublishing = true;
        else if (mode == "stop" && !body.contains("role")) state->clearRelayActivity();
        else if (mode == "stop" && role == "publish") state->relayPublishing = false;
        else if (mode == "watch" || (mode == "stop" && role == "watch")) {
            const auto target = body.find("publisher");
            if (target == body.end() || !target->is_number_unsigned()) return;
            const auto publisher = target->get<uint64_t>();
            if (!publisher || publisher > UINT32_MAX) return;
            const auto peer = static_cast<mumble_userid_t>(publisher);
            if (mode == "watch") state->relayWatching.insert(peer);
            else state->relayWatching.erase(peer);
        }
        if (state->pickerAnchor && state->pickerEpoch == state->epoch && hadRelayActivity != state->hasRelayActivity()) {
            post({{"type", "pickerHost"}, {"epoch", std::to_string(state->epoch)}, {"active", true},
                  {"canCancel", !state->hasRelayActivity()}});
        }
    } else {
        post({{"type", "relay"}, {"epoch", std::to_string(state->epoch)}, {"body", {{"id", body.value("id", std::string())},
            {"type", "error"}, {"error", utf8(screenText(L"Could not send the media offer through Mumble.",
                                                        L"Не удалось отправить запрос на подключение к трансляции."))}}}});
    }
}
void resizeBrowser() {
    if (state && state->controller) {
        const auto host = state->pickerAnchor ? state->pickerAnchor : state->window;
        RECT bounds{}; GetClientRect(host, &bounds);
        if (state->pickerAnchor) {
            const auto owner = GetParent(host);
            RECT ownerBounds{};
            if (GetClientRect(owner, &ownerBounds) && !IsRectEmpty(&ownerBounds) &&
                (ownerBounds.right != bounds.right || ownerBounds.bottom != bounds.bottom) &&
                SetWindowPos(host, nullptr, 0, 0, ownerBounds.right, ownerBounds.bottom, SWP_NOACTIVATE | SWP_NOZORDER)) {
                bounds = ownerBounds;
            }
            GetWindowRect(owner, &state->pickerOwnerBounds);
        }
        state->controller->put_Bounds(bounds);
        state->controller->put_IsVisible(IsWindowVisible(host));
        state->controller->NotifyParentWindowPositionChanged();
    }
}
void stopPickerFocusTimer() {
    if (state->pickerFocusDeadline) {
        KillTimer(state->window, PickerFocusTimer);
        state->pickerFocusDeadline = 0;
    }
}
void clearPickerPlacement(bool restoreFocus) {
    stopPickerFocusTimer();
    const auto anchor = state->pickerAnchor;
    const auto previousFocus = state->pickerReturnFocus;
    state->pickerAnchor = nullptr;
    state->pickerReturnFocus = nullptr;
    state->pickerOwnerBounds = {};
    if (anchor) {
        DestroyWindow(anchor);
        post({{"type", "pickerHost"}, {"epoch", std::to_string(state->epoch)}, {"active", false}});
    }
    if (!restoreFocus || !previousFocus || !IsWindowVisible(previousFocus)) return;
    const auto owner = GetAncestor(state->window, GA_ROOT);
    if (owner && GetAncestor(previousFocus, GA_ROOT) == owner &&
        GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) == owner) SetFocus(previousFocus);
}
void setFullscreen(bool enabled, bool notify) {
    if (!state || enabled == state->fullscreen) return;
    if (state->dockHost) {
        if (!state->screenShareFullscreen || !state->screenShareFullscreen(enabled)) return;
        state->fullscreen = enabled;
        resizeBrowser();
        if (notify) post({{"type", "fullscreen"}, {"enabled", enabled}});
        return;
    }
    const auto window = state->window;
    if (enabled) {
        GetWindowRect(window, &state->restoredBounds);
        state->restoredStyle = GetWindowLongPtrW(window, GWL_STYLE);
        MONITORINFO monitor{ sizeof(MONITORINFO) };
        if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return;
        state->fullscreen = true;
        SetWindowLongPtrW(window, GWL_STYLE, state->restoredStyle & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
        SetWindowPos(window, HWND_TOP, monitor.rcMonitor.left, monitor.rcMonitor.top,
            monitor.rcMonitor.right - monitor.rcMonitor.left, monitor.rcMonitor.bottom - monitor.rcMonitor.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        state->fullscreen = false;
        SetWindowLongPtrW(window, GWL_STYLE, state->restoredStyle);
        const auto& bounds = state->restoredBounds;
        SetWindowPos(window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOZORDER);
    }
    resizeBrowser();
    if (notify) post({ {"type", "fullscreen"}, {"enabled", state->fullscreen} });
}
void closeBrowser() {
    trace("closeBrowser");
    if (!state) return;
    const bool stopMedia = state->alive && state->connected && state->hasRelayActivity();
    state->clearRelayActivity();
    if (stopMedia) {
        sendRelay({{"epoch", std::to_string(state->epoch)},
            {"body", {{"id", "000000000000000000000000"}, {"mode", "stop"}}}});
    }
    if (state->setScreenShareLive) state->setScreenShareLive(nullptr, 0);
    setFullscreen(false);
    ++state->browserGeneration;
    state->browserDeadline = 0;
    state->reopenBrowserAt = 0;
    state->ready = false;
    state->shareRequestDeadline = 0;
    state->pageContextEpoch.reset();
    // Close destroys the page and its media tracks even if the script is unresponsive.
    if (state->controller) state->controller->Close();
    state->web.Reset(); state->controller.Reset();
    clearPickerPlacement(state->alive && state->pickerEpoch.has_value());
    state->pickerEpoch.reset();
    state->environment.Reset();
}
void closeBrowserWithError(const wchar_t* message) {
    const bool requested = state && (state->shareRequestDeadline || state->pickerEpoch);
    closeBrowser();
    fail(message);
    if (requested) shareNotice(message);
}

bool restorePickerPlacement(bool restoreFocus) {
    if (state->pickerAnchor && state->controller) {
        const auto result = state->controller->put_ParentWindow(state->window);
        if (FAILED(result)) {
            trace("Could not return WebView2 to the screen share pane " + std::to_string(result));
            closeBrowser();
            return false;
        }
    }
    clearPickerPlacement(restoreFocus);
    resizeBrowser();
    return true;
}

void reopenAfterPickerCancellation() {
    if (state->controller || state->environment) closeBrowser();
    if (state->screenSharePaneVisible) state->screenSharePaneVisible(FALSE);
    if (state->alive) state->reopenBrowserAt = GetTickCount64() + 250;
}

void cancelPickerForScopeChange() {
    if (!state->pickerEpoch) return;
    if (state->pickerFocusDeadline) {
        state->pickerEpoch.reset();
        if (restorePickerPlacement(true)) return;
    }
    // A dispatched picker belongs to the old channel, and WebView2 can refuse
    // reparenting while it is open. Close it before warming the new scope.
    trace("Closing stale screen picker after Mumble scope changed");
    reopenAfterPickerCancellation();
}

bool preparePickerView() {
    if (!state->controller) return false;
    state->pickerReturnFocus = GetFocus();
    // WebView2 clips the picker to the view bounds. Use the full Mumble client
    // area during source selection, even when the watch pane is already visible.
    const auto owner = GetAncestor(state->window, GA_ROOT);
    RECT bounds{};
    if (!owner || owner == state->window || !IsWindowVisible(owner) || IsIconic(owner) ||
        !GetClientRect(owner, &bounds) || IsRectEmpty(&bounds)) {
        trace("No visible Mumble window to host the source picker");
        return false;
    }
    const auto anchor = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"STATIC", nullptr,
        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, bounds.right, bounds.bottom, owner, nullptr, module, nullptr);
    if (!anchor) {
        trace("Could not create the source picker host " + std::to_string(GetLastError()));
        return false;
    }
    const auto result = state->controller->put_ParentWindow(anchor);
    if (FAILED(result)) {
        DestroyWindow(anchor);
        trace("Could not attach WebView2 to the source picker host " + std::to_string(result));
        return false;
    }
    state->pickerAnchor = anchor;
    post({{"type", "pickerHost"}, {"epoch", std::to_string(state->epoch)}, {"active", true},
          {"canCancel", state->serverRelay && !state->hasRelayActivity()}});
    if (!SetWindowPos(anchor, HWND_TOP, 0, 0, bounds.right, bounds.bottom, SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
        trace("Could not show the source picker host " + std::to_string(GetLastError()));
        return false;
    }
    trace("Native share picker host " + std::to_string(bounds.right) + "x" + std::to_string(bounds.bottom));
    resizeBrowser();
    return true;
}

void recoverBrowser(uint64_t generation) {
    if (!state || !state->alive || generation != state->browserGeneration) return;
    const bool pickerRequested = state->shareRequestDeadline || state->pickerEpoch;
    state->stoppedAnnouncement = state->connected;
    closeBrowser();
    const auto now = GetTickCount64();
    state->recoveringBrowser = true;
    if (!state->lastBrowserRecovery || now - state->lastBrowserRecovery >= 30000) {
        state->lastBrowserRecovery = now;
        state->reopenBrowserAt = now + 1000;
        fail(screenText(L"Screen sharing is restarting...", L"Перезапуск трансляции…"));
    } else {
        fail(screenText(L"Screen sharing stopped. Reopen the pane to retry.",
                        L"Трансляция остановлена. Откройте панель снова, чтобы повторить попытку."));
    }
    if (pickerRequested) pickerFailureNotice();
}

void showWindow(bool reveal);
void failPickerRequest() {
    state->pickerEpoch.reset();
    restorePickerPlacement(true);
    pickerFailureNotice();
}
bool isPickerDocumentTrusted() {
    LPWSTR source = nullptr;
    state->web->get_Source(&source);
    const bool trusted = isEmbeddedDocument(source);
    CoTaskMemFree(source);
    return trusted;
}
void dispatchFocusedPicker() {
    if (!isPickerDocumentTrusted()) {
        trace("Native share request rejected by the page origin check");
        failPickerRequest();
        return;
    }
    // Transfer only the real Qt toolbar gesture to our local document. The
    // runtime still opens its native picker and grants capture after selection.
    const std::weak_ptr<State> weak = state;
    const auto generation = state->browserGeneration;
    const auto epoch = state->epoch;
    trace("Native share picker dispatch");
    const auto result = state->web->CallDevToolsProtocolMethod(L"Runtime.evaluate",
        LR"json({"expression":"window.mumbleRequestScreenShare()","userGesture":true})json",
        Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
            [weak, generation, epoch](HRESULT error, LPCWSTR response) -> HRESULT {
                const auto active = weak.lock();
                if (!active || !active->alive || active->browserGeneration != generation || active->pickerEpoch != epoch) return S_OK;
                if (FAILED(error) || !response || wcsstr(response, L"\"exceptionDetails\"")) {
                    trace("Native share picker dispatch failed " + std::to_string(error));
                    failPickerRequest();
                } else {
                    trace("Native share picker dispatch accepted");
                }
                return S_OK;
            }).Get());
    if (FAILED(result)) {
        trace("Could not request the screen capture picker " + std::to_string(result));
        failPickerRequest();
    }
}
void tryPickerFocus() {
    const auto active = state;
    if (!active || !active->pickerFocusDeadline) return;
    if (GetTickCount64() >= active->pickerFocusDeadline) {
        trace("Native share picker focus timed out before dispatch");
        failPickerRequest();
        return;
    }
    if (!active->alive || !active->ready || !active->connected || active->pickerEpoch != active->epoch ||
        !active->controller || !active->web) return;
    const auto owner = GetAncestor(active->window, GA_ROOT);
    const auto host = active->pickerAnchor ? active->pickerAnchor : active->window;
    if (!owner || IsIconic(owner) || !IsWindowVisible(owner) || !IsWindowVisible(host)) return;
    const auto generation = active->browserGeneration;
    resizeBrowser();
    const auto focus = active->controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    if (state != active || !active->alive || active->browserGeneration != generation || !active->pickerFocusDeadline) return;
    trace("Native share focus " + std::to_string(focus) + (active->pickerAnchor ? " anchored" : " pane"));
    if (FAILED(focus)) return;
    stopPickerFocusTimer();
    dispatchFocusedPicker();
}
void dispatchPendingShare() {
    if (!state || !state->shareRequestDeadline) return;
    if (GetTickCount64() >= state->shareRequestDeadline || !state->connected) {
        state->shareRequestDeadline = 0;
        trace("Native share request expired before the picker opened");
        pickerFailureNotice();
        return;
    }
    if (!state->ready || state->pageContextEpoch != state->epoch || !state->web) return;
    state->shareRequestDeadline = 0;
    if (!isPickerDocumentTrusted()) {
        trace("Native share request rejected by the page origin check");
        pickerFailureNotice();
        return;
    }
    state->pickerEpoch = state->epoch;
    if (!preparePickerView()) {
        failPickerRequest();
        return;
    }
    // Let Windows and WebView2 process the new parent and visibility before moving focus.
    state->pickerFocusDeadline = GetTickCount64() + PickerFocusDeadlineMs;
    if (!SetTimer(state->window, PickerFocusTimer, PickerFocusIntervalMs, nullptr)) {
        trace("Could not schedule native share picker focus " + std::to_string(GetLastError()));
        failPickerRequest();
    }
}

void createController(const std::shared_ptr<State>& current) {
    trace("Create controller requested");
    const std::weak_ptr<State> weak = current;
    const auto generation = current->browserGeneration;
    const auto result = current->environment->CreateCoreWebView2Controller(current->window,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>([weak, generation](HRESULT error, ICoreWebView2Controller* controller) -> HRESULT {
            trace("Create controller callback " + std::to_string(error));
            const auto s = weak.lock();
            trace("Controller generation " + std::to_string(generation) + "/" + (s ? std::to_string(s->browserGeneration) : "expired"));
            if (!s || !s->alive || s->browserGeneration != generation) { if (controller) controller->Close(); return S_OK; }
            if (FAILED(error) || !controller) {
                fail(screenText(L"Could not create WebView2. Update the Microsoft Edge WebView2 Runtime and restart Mumble.",
                                L"Не удалось запустить WebView2. Обновите среду выполнения Microsoft Edge WebView2 и перезапустите Mumble."));
                return S_OK;
            }
            s->controller = controller;
            controller->get_CoreWebView2(&s->web);
            trace("Core webview acquired");
            UINT32 browserProcess = 0;
            if (s->web) s->web->get_BrowserProcessId(&browserProcess);
            trace("Browser PID " + std::to_string(browserProcess));
            if (!s->web) {
                closeBrowserWithError(screenText(L"Could not create the screen sharing browser.",
                                                L"Не удалось запустить браузер для трансляции."));
                return S_OK;
            }
            EventRegistrationToken resourceToken{};
            ComPtr<ICoreWebView2_22> resourceFiltering;
            const auto filter = SUCCEEDED(s->web.As(&resourceFiltering))
                ? resourceFiltering->AddWebResourceRequestedFilterWithRequestSourceKinds(L"*",
                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL)
                : s->web->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            const auto resourceGuard = s->web->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [weak, generation](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    const auto active = weak.lock();
                    if (!active || !active->alive || active->browserGeneration != generation || !active->environment) return E_ABORT;
                    return serveResource(args, active->environment.Get());
                }).Get(), &resourceToken);
            if (FAILED(filter) || FAILED(resourceGuard)) {
                closeBrowserWithError(screenText(L"Could not isolate the screen sharing page. Update WebView2 and restart Mumble.",
                                                L"Не удалось изолировать панель трансляции. Обновите WebView2 и перезапустите Mumble."));
                return S_OK;
            }
            trace("Embedded DLL resources registered");
            ComPtr<ICoreWebView2Settings> settings;
            s->web->get_Settings(&settings);
            wchar_t debugFlag[2]{};
            const bool debugging = GetEnvironmentVariableW(L"MUMBLE_SCREENSHARE_DEVTOOLS", debugFlag, 2) == 1 && debugFlag[0] == L'1';
            if (settings) {
                settings->put_AreDevToolsEnabled(debugging);
                settings->put_IsStatusBarEnabled(FALSE);
                settings->put_AreDefaultContextMenusEnabled(FALSE);
                settings->put_AreHostObjectsAllowed(FALSE);
            }
            EventRegistrationToken eventToken{};
            s->web->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
                [weak, generation](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                    const auto active = weak.lock();
                    if (!active || !active->alive || active->browserGeneration != generation) return S_OK;
                    COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                    if (SUCCEEDED(args->get_ProcessFailedKind(&kind)) &&
                        (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                         kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
                         kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE)) {
                        PostMessageW(active->window, BrowserFailedMessage, static_cast<WPARAM>(generation), 0);
                    }
                    return S_OK;
                }).Get(), &eventToken);
            s->web->add_ContainsFullScreenElementChanged(Callback<ICoreWebView2ContainsFullScreenElementChangedEventHandler>(
                [weak, generation](ICoreWebView2* view, IUnknown*) -> HRESULT {
                    const auto active = weak.lock();
                    if (!active || !active->alive || active->browserGeneration != generation) return S_OK;
                    if (active->dockHost) return S_OK;
                    BOOL fullscreen = FALSE;
                    view->get_ContainsFullScreenElement(&fullscreen);
                    setFullscreen(fullscreen != FALSE);
                    return S_OK;
                }).Get(), &eventToken);
            s->web->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [weak, generation](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                    BOOL success = FALSE; COREWEBVIEW2_WEB_ERROR_STATUS error{};
                    args->get_IsSuccess(&success); args->get_WebErrorStatus(&error);
                    trace("Navigation completed " + std::to_string(success) + " error " + std::to_string(error));
                    const auto active = weak.lock();
                    if (active && active->alive && active->browserGeneration == generation && !success)
                        fail(screenText(L"The screen sharing page could not load. Restart Mumble and check that WebView2 child processes are allowed by your sandbox or security software.",
                                        L"Не удалось загрузить панель трансляции. Перезапустите Mumble и убедитесь, что песочница или защитное ПО разрешает запуск дочерних процессов WebView2."));
                    return S_OK;
                }).Get(), &eventToken);
            const auto navigationGuard = s->web->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    LPWSTR uri = nullptr; args->get_Uri(&uri);
                    const bool trusted = isEmbeddedDocument(uri);
                    CoTaskMemFree(uri);
                    return trusted ? S_OK : args->put_Cancel(TRUE);
                }).Get(), &eventToken);
            const auto frameGuard = s->web->add_FrameNavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    return args->put_Cancel(TRUE);
                }).Get(), &eventToken);
            const auto popupGuard = s->web->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    return args->put_Handled(TRUE);
                }).Get(), &eventToken);
            const auto permissionGuard = s->web->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
                    COREWEBVIEW2_PERMISSION_KIND kind{}; args->get_PermissionKind(&kind);
                    LPWSTR uri = nullptr; args->get_Uri(&uri);
                    const bool autoplay = kind == COREWEBVIEW2_PERMISSION_KIND_AUTOPLAY && isEmbeddedOrigin(uri);
                    CoTaskMemFree(uri);
                    return args->put_State(autoplay ? COREWEBVIEW2_PERMISSION_STATE_ALLOW : COREWEBVIEW2_PERMISSION_STATE_DENY);
                }).Get(), &eventToken);
            HRESULT screenCaptureGuard = E_NOINTERFACE;
            ComPtr<ICoreWebView2_27> captureView;
            if (SUCCEEDED(s->web.As(&captureView))) {
                // This gate leaves source selection and shared audio in the runtime's picker.
                screenCaptureGuard = captureView->add_ScreenCaptureStarting(Callback<ICoreWebView2ScreenCaptureStartingEventHandler>(
                    [weak, generation](ICoreWebView2*, ICoreWebView2ScreenCaptureStartingEventArgs* args) -> HRESULT {
                        const auto active = weak.lock();
                        if (!active || !active->alive || active->browserGeneration != generation) return args->put_Cancel(TRUE);
                        ComPtr<ICoreWebView2FrameInfo> frame;
                        LPWSTR source = nullptr;
                        if (SUCCEEDED(args->get_OriginalSourceFrameInfo(&frame)) && frame) frame->get_Source(&source);
                        const bool trusted = isEmbeddedDocument(source);
                        CoTaskMemFree(source);
                        if (active->pickerEpoch) trace(trusted ? "Native share picker requested" : "Native share picker origin blocked");
                        return trusted ? S_OK : args->put_Cancel(TRUE);
                    }).Get(), &eventToken);
            }
            const auto messageBridge = s->web->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [weak, generation](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    const auto active = weak.lock();
                    if (!active || !active->alive || active->browserGeneration != generation) return S_OK;
                    LPWSTR source = nullptr; args->get_Source(&source);
                    const bool trusted = isEmbeddedDocument(source);
                    CoTaskMemFree(source);
                    if (!trusted) return S_OK;
                    LPWSTR raw = nullptr;
                    if (FAILED(args->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
                    const bool bounded = wcslen(raw) < (active->serverRelay ? 65536 : 8192);
                    const std::string text = bounded ? utf8(raw) : "";
                    CoTaskMemFree(raw);
                    try {
                        const auto message = json::parse(text);
                        if (!message.is_object() || !message.contains("type") || !message["type"].is_string()) return S_OK;
                        if (message["type"] == "ready") {
                            if (active->ready) return S_OK;
                            trace("Web page ready; native bridge active");
                            active->ready = true;
                            active->browserDeadline = 0;
                            active->error.clear();
                            InvalidateRect(active->window, nullptr, TRUE);
                            resizeBrowser();
                            refresh();
                            post(context());
                            post({{"type", "fullscreen"}, {"enabled", active->fullscreen}});
                            if (active->recoveringBrowser) {
                                active->recoveringBrowser = false;
                                post({{"type", "error"}, {"message", utf8(screenText(
                                    L"Screen sharing restarted. You can share or watch again.",
                                    L"Панель трансляции перезапущена. Можно снова начать трансляцию или присоединиться к просмотру."))}});
                            }
                            dispatchPendingWatch();
                            return S_OK;
                        }
                        if (!active->ready) return S_OK;
                        if (message["type"] == "paneReady" && message.value("epoch", std::string{}) == std::to_string(active->epoch)) {
                            trace("Screen share pane context ready");
                            active->pageContextEpoch = active->epoch;
                            dispatchPendingShare();
                        }
                        if (message["type"] == "pickerResult" && active->pickerEpoch == active->epoch &&
                            message.value("epoch", std::string{}) == std::to_string(active->epoch)) {
                            const auto outcome = message.value("outcome", std::string{});
                            if (outcome == "shown" || outcome == "closed" || outcome == "failed") {
                                trace("Native share picker settled " + outcome);
                                active->pickerEpoch.reset();
                                if (!restorePickerPlacement(outcome != "shown") || outcome == "failed") pickerFailureNotice();
                            }
                        }
                        if (message["type"] == "cancelPicker" && active->pickerAnchor && active->pickerEpoch == active->epoch &&
                            active->serverRelay && !active->hasRelayActivity() &&
                            message.value("epoch", std::string{}) == std::to_string(active->epoch)) {
                            trace("Native share picker canceled from Mumble");
                            reopenAfterPickerCancellation();
                            return S_OK;
                        }
                        if (message["type"] == "paneVisibility" && active->screenSharePaneVisible &&
                            message.value("epoch", std::string{}) == std::to_string(active->epoch)) {
                            const auto visible = message.at("visible").get<bool>();
                            if (visible && active->connected) showWindow(true);
                            if (!visible) {
                                setFullscreen(false);
                                active->screenSharePaneVisible(FALSE);
                                resizeBrowser();
                            }
                        }
                        if (message["type"] == "signal") sendPacket(message);
                        if (message["type"] == "relay") sendRelay(message);
                        if (message["type"] == "liveUsers") updateLiveUsers(message);
                        if (message["type"] == "captureGeometry" && active->connected && active->setScreenShareLive) {
                            const auto id = message.at("id").get<std::string>();
                            if (id.size() == 24 && id.find_first_not_of("0123456789abcdef") == std::string::npos)
                                post({{"type", "captureGeometry"}, {"id", id},
                                      {"geometry", captureWindowGeometry(message.at("label").get<std::string>())}});
                        }
                        if (message["type"] == "voiceControl" && active->setScreenShareLive && active->connected &&
                            message.value("epoch", std::string{}) == std::to_string(active->epoch)) {
                            const auto control = message.at("control").get<std::string>();
                            const bool enabled = message.at("enabled").get<bool>();
                            if (control == "mute") api.requestLocalUserMute(pluginID, enabled);
                            if (control == "deafen") api.requestLocalUserDeaf(pluginID, enabled);
                            refresh();
                        }
                        if (message["type"] == "fullscreen" && message.value("epoch", std::string{}) == std::to_string(active->epoch)
                            && message.contains("enabled") && message["enabled"].is_boolean()) {
                            const auto id = message.value("id", std::string{});
                            if (id.size() == 24) {
                                setFullscreen(message["enabled"].get<bool>(), false);
                                post({{"type", "fullscreenResult"}, {"epoch", std::to_string(active->epoch)}, {"id", id},
                                      {"enabled", active->fullscreen}});
                            }
                        }
                    } catch (...) { /* Invalid page messages never cross the native boundary. */ }
                    return S_OK;
                }).Get(), &eventToken);
            if (FAILED(navigationGuard) || FAILED(frameGuard) || FAILED(popupGuard) || FAILED(permissionGuard) ||
                FAILED(screenCaptureGuard) || FAILED(messageBridge)) {
                closeBrowserWithError(screenText(L"Could not isolate the screen sharing page. Update WebView2 and restart Mumble.",
                                                L"Не удалось изолировать панель трансляции. Обновите WebView2 и перезапустите Mumble."));
                return S_OK;
            }
            resizeBrowser();
            // The native Watch action is explicit user intent, but it does not
            // grant a WebView user gesture. Allow play only for the embedded origin.
            const auto openPage = [weak, generation](HRESULT permission) -> HRESULT {
                const auto active = weak.lock();
                if (!active || !active->alive || active->browserGeneration != generation || !active->web) return S_OK;
                trace("Screen share autoplay permission " + std::to_string(permission));
                if (FAILED(active->web->Navigate(Page))) fail(screenText(L"Could not open screen sharing. Reopen the pane to retry.",
                    L"Не удалось открыть трансляцию. Откройте панель снова, чтобы повторить попытку."));
                trace("Navigation requested");
                return S_OK;
            };
            ComPtr<ICoreWebView2_13> viewWithProfile;
            ComPtr<ICoreWebView2Profile> profile;
            ComPtr<ICoreWebView2Profile4> permissions;
            if (SUCCEEDED(s->web.As(&viewWithProfile)) && SUCCEEDED(viewWithProfile->get_Profile(&profile)) && profile &&
                SUCCEEDED(profile.As(&permissions))) {
                const auto permission = permissions->SetPermissionState(COREWEBVIEW2_PERMISSION_KIND_AUTOPLAY,
                    AppOrigin, COREWEBVIEW2_PERMISSION_STATE_ALLOW,
                    Callback<ICoreWebView2SetPermissionStateCompletedHandler>(openPage).Get());
                if (SUCCEEDED(permission)) return S_OK;
                return openPage(permission);
            }
            return openPage(E_NOINTERFACE);
        }).Get());
    if (FAILED(result)) fail(screenText(L"WebView2 could not start. Restart Mumble after updating the runtime.",
        L"Не удалось запустить WebView2. Обновите среду выполнения и перезапустите Mumble."));
}
void openBrowser() {
    trace("openBrowser");
    if (!state || state->ready || state->browserDeadline) return;
    state->reopenBrowserAt = 0;
    if (state->controller) {
        const auto shareRequest = state->shareRequestDeadline;
        closeBrowser();
        state->shareRequestDeadline = shareRequest;
    }
    state->error = screenText(L"Opening screen sharing...", L"Открытие панели трансляции…");
    state->browserDeadline = GetTickCount64() + 12000;
    InvalidateRect(state->window, nullptr, TRUE);
    ++state->browserGeneration;
    if (state->environment) { createController(state); return; }
    // WebView2 may retain COM callbacks after plugin shutdown. Pin the code module for
    // this process lifetime so those callbacks cannot jump into an unloaded DLL.
    // Windows releases it when Mumble exits; installation updates require a restart.
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&openBrowser), &pinned);
    trace("Module pinned");
    wchar_t overrideProfile[32768]{};
    const auto overrideLength = GetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", overrideProfile, 32768);
    fs::path profile;
    if (overrideLength && overrideLength < 32768) profile = fs::path(overrideProfile);
    else {
        wchar_t local[MAX_PATH]{};
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local))) {
            fail(screenText(L"Cannot locate local application data for WebView2.",
                            L"Не удалось найти локальную папку данных WebView2.")); return;
        }
        profile = fs::path(local) / L"MumbleScreenshare" / L"WebView2";
    }
    trace("Profile path resolved");
    const std::weak_ptr<State> weak = state;
    const auto generation = state->browserGeneration;
    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (!state->locale.empty()) options->put_Language(wide(state->locale).c_str());
    // The WebView2 loader applies its standard process-local environment overrides, including the test runner's flags.
    const auto result = CreateCoreWebView2EnvironmentWithOptions(nullptr, profile.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([weak, generation](HRESULT error, ICoreWebView2Environment* environment) -> HRESULT {
            trace("Create environment callback " + std::to_string(error));
            const auto s = weak.lock();
            if (!s || !s->alive || s->browserGeneration != generation) return S_OK;
            if (FAILED(error) || !environment) {
                fail(screenText(L"Microsoft Edge WebView2 Runtime is required. Install or update it, then restart Mumble.",
                                L"Требуется среда выполнения Microsoft Edge WebView2. Установите или обновите её и перезапустите Mumble."));
                return S_OK;
            }
            s->environment = environment;
            createController(s);
            return S_OK;
        }).Get());
    trace("Create environment request result " + std::to_string(result));
    if (FAILED(result)) fail(screenText(L"Could not initialize WebView2. Install the Microsoft Edge WebView2 Runtime.",
                                       L"Не удалось запустить WebView2. Установите среду выполнения Microsoft Edge WebView2."));
}
void showWindow(bool reveal = true) {
    if (!state) return;
    if (state->dockHost) {
        const auto host = state->dockHost(reveal || !state->setScreenShareLive);
        if (!host) return;
        state->waitingForDock = false;
        if (GetParent(state->window) != host) {
            SetWindowLongPtrW(state->window, GWL_STYLE, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
            SetParent(state->window, host);
        }
        RECT area{};
        GetClientRect(host, &area);
        SetWindowPos(state->window, nullptr, 0, 0, area.right, area.bottom, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        ShowWindow(state->window, SW_RESTORE);
        SetForegroundWindow(state->window);
    }
    state->visible = true;
    resizeBrowser();
    if (reveal || !state->web) openBrowser();
}
LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    try {
        switch (message) {
        case WM_TIMER:
            if (wParam == PickerFocusTimer) { tryPickerFocus(); return 0; }
            if (state && state->waitingForDock) showWindow(false);
            if (state && state->browserDeadline && GetTickCount64() >= state->browserDeadline) {
                closeBrowserWithError(screenText(L"Screen sharing did not open. Click Share Screen in Mumble to retry.",
                                                L"Не удалось открыть трансляцию. Нажмите «Поделиться экраном» в Mumble, чтобы повторить попытку."));
            }
            if (state && state->reopenBrowserAt && GetTickCount64() >= state->reopenBrowserAt) openBrowser();
            if (state && state->pickerAnchor) {
                RECT ownerBounds{};
                if (GetWindowRect(GetParent(state->pickerAnchor), &ownerBounds) &&
                    !EqualRect(&ownerBounds, &state->pickerOwnerBounds)) resizeBrowser();
            }
            refresh();
            dispatchPendingShare();
            if (state && state->stoppedAnnouncement && GetTickCount64() - state->lastSend >= 1000) {
                sendPacket({ {"epoch", std::to_string(state->epoch)}, {"recipient", nullptr},
                    {"packet", "{\"v\":1,\"t\":\"p\",\"s\":\"\"}"} });
                state->stoppedAnnouncement = false;
            }
            return 0;
        case RefreshMessage: refresh(wParam != 0); return 0;
        case RequestShareMessage: {
            if (!state || !state->dockHost) return 0;
            trace("Native share toolbar clicked");
            refresh();
            if (!state->connected) {
                shareNotice(screenText(L"Join a Mumble channel to share.", L"Чтобы начать трансляцию, войдите в канал Mumble."));
                return 0;
            }
            if (state->pickerEpoch || state->shareRequestDeadline) return 0;
            state->shareRequestDeadline = GetTickCount64() + 12000;
            showWindow(false);
            if (!state->ready && !state->browserDeadline && state->shareRequestDeadline) openBrowser();
            dispatchPendingShare();
            return 0;
        }
        case DisconnectMessage:
            if (state && state->connection == static_cast<mumble_connection_t>(wParam)) invalidateScope();
            return 0;
        case PacketMessage: {
            std::optional<Packet> packet;
            {
                std::lock_guard lock(packetQueueMutex);
                if (packetQueue.empty()) return 0;
                packet.emplace(std::move(packetQueue.front()));
                packetQueue.pop_front();
            }
            refresh(false, false);
            if (state && state->ready && state->connected && packet->connection == state->connection) {
                if (packet->relay && state->serverRelay && packet->sender == state->user) {
                    auto body = json::parse(packet->body, nullptr, false);
                    if (body.is_object()) post({{"type", "relay"}, {"epoch", std::to_string(state->epoch)}, {"body", std::move(body)}});
                } else if (!packet->relay && currentPeer(packet->sender))
                    post({ {"type", "packet"}, {"epoch", std::to_string(state->epoch)}, {"sender", packet->sender}, {"packet", packet->body} });
            }
            return 0;
        }
        case TrayMessage:
            if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == WM_LBUTTONDBLCLK || LOWORD(lParam) == NIN_SELECT) showWindow();
            return 0;
        case DockVisibilityMessage:
            if (state && state->dockHost) {
                if (wParam) showWindow(wParam == TRUE);
                else if (state->visible) SendMessageW(window, WM_CLOSE, 0, 0);
            }
            return 0;
        case WatchMessage:
            if (state && state->setScreenShareLive && currentPeer(static_cast<unsigned>(wParam))) {
                state->pendingWatch = static_cast<unsigned>(wParam);
                showWindow();
                dispatchPendingWatch();
            }
            return 0;
        case HostLayoutMessage:
        case WM_SIZE: resizeBrowser(); return 0;
        case BrowserFailedMessage: recoverBrowser(wParam); return 0;
        case VoiceMessage: {
            if (!state || !state->connected || static_cast<uint32_t>(state->connection) != (wParam >> 32)) return 0;
            const auto user = static_cast<mumble_userid_t>(wParam);
            if (user != state->user && !currentPeer(user)) return 0;
            if (lParam >= MUMBLE_TS_TALKING && lParam <= MUMBLE_TS_TALKING_MUTED)
                state->speakers[user] = static_cast<mumble_talking_state_t>(lParam);
            else
                state->speakers.erase(user);
            post({{"type", "speaker"}, {"epoch", std::to_string(state->epoch)}, {"user", user}, {"state", lParam}});
            return 0;
        }
        case WM_CLOSE:
            closeBrowser();
            if (state) { state->stoppedAnnouncement = true; state->visible = false; ShowWindow(window, SW_HIDE); }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{}; const auto dc = BeginPaint(window, &paint);
            RECT area{}; GetClientRect(window, &area); InflateRect(&area, -30, -30);
            SetBkMode(dc, TRANSPARENT);
            if (state) DrawTextW(dc, state->error.c_str(), -1, &area, DT_WORDBREAK);
            EndPaint(window, &paint); return 0;
        }
        }
    } catch (...) { fail(screenText(L"The screen sharing plugin encountered an error. Close this window and reopen it from the tray.",
                                   L"Ошибка трансляции. Закройте окно и откройте его снова через область уведомлений.")); }
    return DefWindowProcW(window, message, wParam, lParam);
}
MumbleStringWrapper wrap(const char* text) { return { text, strlen(text), false }; }
void notifyRefresh(bool force = false) { if (const auto window = callbackWindow.load()) PostMessageW(window, RefreshMessage, force, 0); }
} // namespace

extern "C" void __cdecl mumble_screenShareRequestShareV1() {
    if (const auto window = callbackWindow.load()) PostMessageW(window, RequestShareMessage, 0, 0);
}

MUMBLE_PLUGIN_EXPORT mumble_version_t MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getAPIVersion() { return {1, 2, 0}; }
MUMBLE_PLUGIN_EXPORT mumble_version_t MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getVersion() { return {0, 9, 12}; }
MUMBLE_PLUGIN_EXPORT MumbleStringWrapper MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getName() { return wrap("Mumble Screenshare"); }
MUMBLE_PLUGIN_EXPORT MumbleStringWrapper MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getAuthor() { return wrap("Mumble Screenshare contributors"); }
MUMBLE_PLUGIN_EXPORT MumbleStringWrapper MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getDescription() {
    return wrap("Screen sharing in an embedded plugin window. Open from its system tray icon, or press F8 while Mumble is focused (enable keyboard permission). Requires WebView2. Both sides need this plugin.");
}
MUMBLE_PLUGIN_EXPORT uint32_t MUMBLE_PLUGIN_CALLING_CONVENTION mumble_getFeatures() { return MUMBLE_FEATURE_NONE; }
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_registerAPIFunctions(void* table) { api = *static_cast<MumbleAPI*>(table); }
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_releaseResource(const void*) { /* Metadata uses static strings. */ }

MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_shutdown() {
    {
        std::lock_guard lock(packetQueueMutex);
        callbackWindow.store(nullptr);
        packetQueue.clear();
    }
    if (!state) return;
    state->alive = false;
    KillTimer(state->window, 1);
    closeBrowser();
    state->environment.Reset();
    Shell_NotifyIconW(NIM_DELETE, &state->tray);
    DestroyWindow(state->window);
    UnregisterClassW(WindowClass, module);
    state.reset();
    if (comInitialized) { CoUninitialize(); comInitialized = false; }
}
MUMBLE_PLUGIN_EXPORT mumble_error_t MUMBLE_PLUGIN_CALLING_CONVENTION mumble_init(mumble_plugin_id_t id) {
    trace("mumble_init " + std::to_string(id));
    if (state) return MUMBLE_STATUS_OK;
    try {
        pluginID = id;
        const auto result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        trace("CoInitializeEx " + std::to_string(result));
        if (FAILED(result)) return MUMBLE_EC_GENERIC_ERROR;
        comInitialized = true;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&windowProc), &module);
        wchar_t location[32768]{};
        if (!GetModuleFileNameW(module, location, 32768)) { CoUninitialize(); comInitialized = false; return MUMBLE_EC_GENERIC_ERROR; }
        state = std::make_shared<State>();
        state->dockHost = reinterpret_cast<ScreenShareHost>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareHostV1"));
        state->setScreenShareLive = reinterpret_cast<SetScreenShareLive>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareSetLiveV1"));
        state->screenShareDark = reinterpret_cast<ScreenShareDark>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareDarkV1"));
        state->screenShareFullscreen = reinterpret_cast<ScreenShareFullscreen>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareFullscreenV1"));
        state->screenSharePaneVisible = reinterpret_cast<ScreenSharePaneVisible>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareSetPaneVisibleV1"));
        state->screenShareNotice = reinterpret_cast<ScreenShareNotice>(
            GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareNoticeV1"));
        if (const auto locale = reinterpret_cast<ScreenShareLocale>(
                GetProcAddress(GetModuleHandleW(nullptr), "mumble_screenShareLocaleV1"))) {
            if (const auto name = locale(); name && *name) state->locale = name;
        }
        state->error = screenText(L"Starting the screen sharing window…", L"Запуск панели трансляции…");
#ifdef MUMBLE_SCREEN_SHARE_BUILT_IN
        state->serverRelay = true;
#else
        state->directory = fs::path(location).parent_path() / L"MumbleScreenshare";
        std::ifstream config(state->directory / L"settings.json");
        if (config) {
            const auto settings = json::parse(config);
            if (!settings.is_object()) throw std::runtime_error("Invalid settings");
            if (settings.contains("iceServers") && settings["iceServers"].is_array()) state->rtc["iceServers"] = settings["iceServers"];
            if (settings.value("iceTransportPolicy", "all") == "relay") state->rtc["iceTransportPolicy"] = "relay";
            state->serverRelay = state->dockHost && settings.value("serverRelay", false);
        }
#endif
        WNDCLASSW cls{}; cls.lpfnWndProc = windowProc; cls.hInstance = module;
        cls.lpszClassName = WindowClass; cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION); cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) throw std::runtime_error("Window class failed");
        state->window = CreateWindowExW(0, WindowClass, screenText(L"Mumble · Screen share", L"Mumble · Трансляция"), WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 1000, 800, nullptr, nullptr, module, nullptr);
        if (!state->window) throw std::runtime_error("Window creation failed");
        trace("Native window created");
        callbackWindow.store(state->window);
        if (state->dockHost) {
            state->visible = false;
            state->waitingForDock = true;
            SetTimer(state->window, 1, 1000, nullptr);
            PostMessageW(state->window, DockVisibilityMessage, 2, 0);
            return MUMBLE_STATUS_OK;
        }
        state->tray.cbSize = sizeof(NOTIFYICONDATAW); state->tray.hWnd = state->window; state->tray.uID = 1;
        state->tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        state->tray.uCallbackMessage = TrayMessage; state->tray.hIcon = cls.hIcon;
        wcscpy_s(state->tray.szTip, screenText(L"Mumble Screenshare — click to open",
                                             L"Трансляция Mumble — нажмите, чтобы открыть"));
        Shell_NotifyIconW(NIM_ADD, &state->tray);
        trace("Tray added");
        state->tray.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &state->tray);
        trace("Tray version set");
        SetTimer(state->window, 1, 1000, nullptr);
        ShowWindow(state->window, SW_SHOW);
        trace("Window shown");
        openBrowser();
        return MUMBLE_STATUS_OK;
    } catch (...) {
        trace("Native initialization exception");
        mumble_shutdown();
        if (comInitialized) { CoUninitialize(); comInitialized = false; }
        return MUMBLE_EC_GENERIC_ERROR;
    }
}
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onServerSynchronized(mumble_connection_t) { notifyRefresh(); }
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onServerDisconnected(mumble_connection_t connection) {
    // This callback runs on a different thread. Never call Mumble's blocking API here.
    if (const auto window = callbackWindow.load()) PostMessageW(window, DisconnectMessage, static_cast<WPARAM>(connection), 0);
}
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onChannelEntered(mumble_connection_t connection, mumble_userid_t user,
    mumble_channelid_t, mumble_channelid_t) {
    if (state && state->connection == connection && state->user == user) invalidateScope();
    notifyRefresh();
}
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onChannelExited(mumble_connection_t connection, mumble_userid_t user, mumble_channelid_t) {
    if (state && state->connection == connection && state->user == user) invalidateScope();
    notifyRefresh();
}
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onUserRemoved(mumble_connection_t, mumble_userid_t) { notifyRefresh(); }
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onUserTalkingStateChanged(
        mumble_connection_t connection, mumble_userid_t user, mumble_talking_state_t talking) {
    if (const auto window = callbackWindow.load()) {
        const auto source = (static_cast<WPARAM>(static_cast<uint32_t>(connection)) << 32) | user;
        PostMessageW(window, VoiceMessage, source, talking);
    }
}
MUMBLE_PLUGIN_EXPORT void MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onKeyEvent(uint32_t key, bool pressed) {
    if (pressed && key == MUMBLE_KC_F8) showWindow();
}
MUMBLE_PLUGIN_EXPORT bool MUMBLE_PLUGIN_CALLING_CONVENTION mumble_onReceiveData(mumble_connection_t connection, mumble_userid_t sender,
    const uint8_t* data, size_t length, const char* id) {
    if (!id) return false;
    const bool relay = strcmp(id, RelayID) == 0;
    if (!relay && strcmp(id, DataID) != 0) return false;
    if (!data || !length || length > (relay ? RelayLimit : PacketLimit)) return true;
    // The legacy protocol wraps messages in a printable ASCII JSON envelope.
    if (!relay && !std::all_of(data, data + length, [](uint8_t byte) { return byte >= 0x20 && byte <= 0x7e; })) return true;
    try {
        std::lock_guard lock(packetQueueMutex);
        const auto window = callbackWindow.load();
        if (!window || packetQueue.size() >= PacketQueueLimit) return true;
        packetQueue.push_back(Packet{ connection, sender, std::string(reinterpret_cast<const char*>(data), length), relay });
        if (!PostMessageW(window, PacketMessage, 0, 0)) packetQueue.pop_back();
    } catch (...) { /* Drop packets when the queue cannot accept them. */ }
    return true;
}
