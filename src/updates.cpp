#include "updates.h"
#include "window.h"

#include <shellapi.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <array>
#include <compare>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace still {
namespace {
enum class Channel { Alpha, Beta, Candidate, Stable };

struct Version {
    std::array<uint32_t, 3> core{};
    Channel channel = Channel::Stable;
    uint32_t sequence = 0;
    auto operator<=>(const Version&) const = default;
};

std::optional<uint32_t> takeNumber(std::wstring_view& text) {
    const auto length = text.find_first_not_of(L"0123456789");
    const auto digits = text.substr(0, length);
    if (digits.empty() || digits.size() > 10 || (digits.size() > 1 && digits.front() == L'0')) return {};
    uint64_t value = 0;
    for (const auto digit : digits) value = value * 10 + static_cast<unsigned>(digit - L'0');
    if (value > UINT32_MAX) return {};
    text.remove_prefix(digits.size());
    return static_cast<uint32_t>(value);
}

std::optional<Version> parseVersion(std::wstring_view text) {
    Version result;
    for (size_t i = 0; i < result.core.size(); ++i) {
        if (i != 0) {
            if (!text.starts_with(L'.')) return {};
            text.remove_prefix(1);
        }
        const auto number = takeNumber(text);
        if (!number) return {};
        result.core[i] = *number;
    }
    if (text.empty()) return result;
    constexpr std::pair<std::wstring_view, Channel> suffixes[] = {
        {L"-alpha.", Channel::Alpha}, {L"-beta.", Channel::Beta}, {L"-rc.", Channel::Candidate}
    };
    for (const auto& [prefix, channel] : suffixes) {
        if (!text.starts_with(prefix)) continue;
        text.remove_prefix(prefix.size());
        const auto sequence = takeNumber(text);
        if (!sequence || !text.empty()) return {};
        result.channel = channel;
        result.sequence = *sequence;
        return result;
    }
    return {};
}

using namespace winrt::Windows::Data::Json;

Channel minimumChannel(UpdateChannel preference, const Version& installed) {
    switch (preference) {
    case UpdateChannel::Stable: return Channel::Stable;
    case UpdateChannel::Prerelease: return Channel::Alpha;
    default: return installed.channel;
    }
}

void considerRelease(const JsonObject& release, Channel minimum,
                     std::optional<Version>& best, std::wstring& selected) {
    const auto tag = release.GetNamedValue(L"tag_name", nullptr);
    const auto draft = release.GetNamedValue(L"draft", nullptr);
    const auto preview = release.GetNamedValue(L"prerelease", nullptr);
    if (!tag || tag.ValueType() != JsonValueType::String || !draft || draft.ValueType() != JsonValueType::Boolean ||
        draft.GetBoolean() || !preview || preview.ValueType() != JsonValueType::Boolean) return;
    const auto value = tag.GetString();
    std::wstring_view name(value);
    if (!name.starts_with(L'v')) return;
    name.remove_prefix(1);
    const auto version = parseVersion(name);
    if (version && version->channel >= minimum && (!best || *version > *best) &&
        preview.GetBoolean() == (version->channel != Channel::Stable)) {
        best = version;
        selected = name;
    }
}

struct CloseInternet {
    void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
};
using Internet = std::unique_ptr<void, CloseInternet>;

std::optional<std::wstring> releaseFeed(const wchar_t* server, const wchar_t* path,
                                        const wchar_t* headers, bool* rateLimited = nullptr,
                                        bool* recentOnly = nullptr) {
    const Internet session(WinHttpOpen(L"Still Terminal Update Checker", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.get(), 4000, 4000, 4000, 4000)) return {};
    const Internet host(WinHttpConnect(session.get(), server, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!host) return {};
    const Internet request(WinHttpOpenRequest(host.get(), L"GET", path, nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD responseTimeout = 8000;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSetOption(request.get(), WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &responseTimeout, sizeof(responseTimeout)) ||
        !WinHttpSendRequest(request.get(), headers, headers ? static_cast<DWORD>(-1) : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};

    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return {};
    if (status != HTTP_STATUS_OK) {
        if (rateLimited && (status == HTTP_STATUS_FORBIDDEN || status == 429)) {
            wchar_t remaining[16]{};
            size = sizeof(remaining);
            const bool exhausted = WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"X-RateLimit-Remaining",
                                                        remaining, &size, WINHTTP_NO_HEADER_INDEX) &&
                                   std::wstring_view(remaining) == L"0";
            DWORD retryAfter = 0;
            size = sizeof(retryAfter);
            const bool retry = WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER,
                                                   WINHTTP_HEADER_NAME_BY_INDEX, &retryAfter, &size, WINHTTP_NO_HEADER_INDEX);
            *rateLimited = status == 429 || exhausted || retry;
        }
        return {};
    }
    if (recentOnly) {
        // This request reads only the first page. GitHub omits Link when that page contains the entire list.
        size = 0;
        *recentOnly = WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"Link", nullptr, &size,
                                          WINHTTP_NO_HEADER_INDEX) || GetLastError() != ERROR_WINHTTP_HEADER_NOT_FOUND;
    }
    constexpr size_t maxBytes = 8 * 1024 * 1024;
    constexpr DWORD readChunkBytes = 16 * 1024;
    const auto deadline = GetTickCount64() + 10000;
    std::string body;
    const auto buffer = std::make_unique_for_overwrite<char[]>(readChunkBytes);
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.get(), readChunkBytes, &read) ||
            body.size() + read > maxBytes || GetTickCount64() >= deadline) return {};
        if (!read) return widen(body);
        body.append(buffer.get(), read);
    }
}

constexpr wchar_t StateKey[] = L"Software\\Still Terminal\\Updates";
constexpr std::wstring_view Current = STILL_VERSION;

const wchar_t* stateValue(Channel channel) {
    switch (channel) {
    case Channel::Alpha: return L"Alpha";
    case Channel::Beta: return L"Beta";
    case Channel::Candidate: return L"ReleaseCandidate";
    default: return L"Stable";
    }
}

struct CheckState {
    uint64_t nextCheck = 0;
    std::array<wchar_t, 64> release{};
};

CheckState loadState(Channel channel) {
    CheckState state;
    DWORD size = sizeof(state);
    if (RegGetValueW(HKEY_CURRENT_USER, StateKey, stateValue(channel), RRF_RT_REG_BINARY,
                     nullptr, &state, &size) != ERROR_SUCCESS || size != sizeof(state)) return {};
    state.release.back() = L'\0';
    return state;
}

void saveState(Channel channel, const CheckState& state) {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, StateKey, 0, nullptr, 0, KEY_SET_VALUE,
                        nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, stateValue(channel), 0, REG_BINARY,
                       reinterpret_cast<const BYTE*>(&state), sizeof(state));
        RegCloseKey(key);
    }
}

uint64_t nowSeconds() {
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    return ((static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime) / 10000000;
}
std::optional<std::wstring> selectRelease(std::wstring_view json, Channel minimum) {
    std::optional<Version> best;
    std::wstring selected;
    JsonArray releases{nullptr};
    if (!JsonArray::TryParse(winrt::hstring(json), releases)) return {};
    for (const auto& release : releases)
        if (release.ValueType() == JsonValueType::Object)
            considerRelease(release.GetObject(), minimum, best, selected);
    return selected;
}

std::optional<std::wstring> selectRecentRelease(std::wstring_view xml, const Version& installed, Channel minimum) {
    using namespace winrt::Windows::Data::Xml::Dom;
    XmlLoadSettings settings;
    settings.ProhibitDtd(true);
    settings.ResolveExternals(false);
    XmlDocument feed;
    feed.LoadXml(winrt::hstring(xml), settings);
    const auto entries = feed.SelectNodesNS(L"/a:feed/a:entry/a:link/@href",
                                          winrt::box_value(L"xmlns:a='http://www.w3.org/2005/Atom'"));
    constexpr std::wstring_view prefix = L"https://github.com/katzzy/Still/releases/tag/v";
    bool foundInstalled = false;
    auto best = installed;
    std::wstring selected;
    for (const auto& entry : entries) {
        const auto href = entry.InnerText();
        std::wstring_view url(href);
        if (!url.starts_with(prefix)) continue;
        url.remove_prefix(prefix.size());
        const auto version = parseVersion(url);
        if (!version) continue;
        foundInstalled |= *version == installed;
        if (version->channel >= minimum && *version > best) {
            best = *version;
            selected = url;
        }
    }
    if (selected.empty() && !foundInstalled) return {};
    return selected;
}
}

std::optional<std::wstring> selectLatestRelease(std::wstring_view json, std::wstring_view current,
                                                UpdateChannel preference) {
    const auto installed = parseVersion(current);
    if (!installed) return {};
    return selectRelease(json, minimumChannel(preference, *installed));
}

namespace {
constexpr uint64_t CheckInterval = 24 * 60 * 60, RetryInterval = 4 * 60 * 60;

std::wstring newerRelease(std::wstring_view name, const Version& installed, Channel minimum) {
    const auto version = parseVersion(name);
    return version && version->channel >= minimum && *version > installed ? std::wstring(name) : L"";
}

struct Result {
    std::wstring available;
    bool failed = false;
    bool busy = false;
    bool rateLimited = false;
    bool recentOnly = false;
};

void applyReleaseResult(Result& result, CheckState& state, const std::wstring& latest,
                        const Version& installed, Channel channel, uint64_t now) {
    if (result.recentOnly && parseVersion(result.available) > parseVersion(latest)) {
        // An incomplete feed cannot invalidate a newer release seen in an earlier check.
        state.nextCheck = now + RetryInterval;
    } else {
        result.available = newerRelease(latest, installed, channel);
        state.release.fill(L'\0');
        latest.copy(state.release.data(), latest.size());
        state.nextCheck = now + (result.recentOnly ? RetryInterval : CheckInterval);
    }
    result.failed = false;
}

Result fetch(bool manual, Channel channel) {
    const auto installed = parseVersion(Current);
    if (!installed) return {{}, true};
    const auto mutexName = std::wstring(L"Local\\StillTerminal.UpdateCheck.") + stateValue(channel);
    const std::unique_ptr<void, decltype(&CloseHandle)> mutex(CreateMutexW(nullptr, FALSE, mutexName.c_str()), CloseHandle);
    const auto lock = mutex ? WaitForSingleObject(mutex.get(), 0) : WAIT_FAILED;
    auto state = loadState(channel);
    Result result{newerRelease(state.release.data(), *installed, channel)};
    if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) {
        result.busy = lock == WAIT_TIMEOUT;
        result.failed = lock == WAIT_FAILED;
        return result;
    }
    struct ReleaseLock {
        HANDLE handle;
        ~ReleaseLock() { ReleaseMutex(handle); }
    } release{mutex.get()};
    const auto now = nowSeconds();
    if (!manual && state.nextCheck > now && state.nextCheck - now <= CheckInterval) return result;

    // Record the attempt before making the request, including when the process exits early.
    state.nextCheck = now + RetryInterval;
    saveState(channel, state);
    result.failed = true;
    try {
        winrt::init_apartment();
        struct Apartment {
            ~Apartment() { winrt::uninit_apartment(); }
        } apartment;
        constexpr wchar_t headers[] = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
        const auto feed = releaseFeed(L"api.github.com", L"/repos/katzzy/Still/releases?per_page=100",
                                      headers, &result.rateLimited, &result.recentOnly);
        std::optional<std::wstring> latest;
        if (feed) {
            latest = selectRelease(*feed, channel);
        } else if (result.rateLimited) {
            const auto recent = releaseFeed(L"github.com", L"/katzzy/Still/releases.atom", nullptr);
            if (recent) latest = selectRecentRelease(*recent, *installed, channel);
            result.recentOnly = latest.has_value();
        }
        if (!latest || latest->size() >= state.release.size()) return result;
        applyReleaseResult(result, state, *latest, *installed, channel, now);
        saveState(channel, state);
    } catch (...) {
        // Keep the last known release and the retry time when parsing or networking fails.
    }
    return result;
}

constexpr UINT Completed = WM_APP + 1;
constexpr wchar_t OwnerProperty[] = L"StillTerminal.UpdateCheck.Owner";
constexpr UINT_PTR Schedule = 1;
constexpr UINT_PTR CompletionPoll = 2;

void openReleasePage(HWND owner, std::wstring_view version) {
    if (version.empty()) return;
    const auto url = L"https://github.com/katzzy/Still/releases/tag/v" + std::wstring(version);
    if (reinterpret_cast<INT_PTR>(ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
        showNotice(owner, L"Could not open release page",
                   L"Still could not open the GitHub release page in your browser.");
}

struct Request {
    Request(HWND window, bool manual, Channel channel, WPARAM id)
        : target(window), manual(manual), channel(channel), id(id) {}
    std::mutex mutex;
    HWND target;
    const bool manual;
    const Channel channel;
    const WPARAM id;
    std::optional<Result> result;
};

class UpdateChecks {
public:
    UpdateChecks(bool automatic, UpdateChannel preference) {
        constexpr auto name = L"StillTerminal.UpdateChecks";
        WNDCLASSW type{};
        type.lpfnWndProc = procedure;
        type.hInstance = instance;
        type.lpszClassName = name;
        RegisterClassW(&type);
        window_ = CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
        setPreferences(automatic, preference);
    }

    ~UpdateChecks() {
        clearOwner();
        disconnectRequest();
        if (window_) DestroyWindow(window_);
    }

    void setPreferences(bool automatic, UpdateChannel preference) {
        automatic = automatic && !benchmarkEnabled();
        if (!window_) return;
        const auto installed = parseVersion(Current);
        const auto channel = minimumChannel(preference, installed.value_or(Version{}));
        const bool changedChannel = channel != channel_;
        if (!changedChannel && automatic == automatic_) return;
        if (changedChannel) {
            clearOwner();
            disconnectRequest();
            shownManually_ = false;
            channel_ = channel;
        }
        const bool checkNow = changedChannel && automatic_;
        automatic_ = automatic;
        if (automatic_) {
            const auto cached = loadState(channel_);
            setAvailable(installed ? newerRelease(cached.release.data(), *installed, channel_) : L"");
            SetTimer(window_, Schedule, checkNow ? USER_TIMER_MINIMUM : 15000, nullptr);
        } else {
            KillTimer(window_, Schedule);
            if (!shownManually_) setAvailable({});
        }
    }

    void check(HWND owner) {
        if (!window_) {
            if (owner) showResult(owner, Result{{}, true});
            return;
        }
        if (owner && !owner_ && SetPropW(owner, OwnerProperty, this)) owner_ = owner;
        if (request_) return;
        auto request = std::make_shared<Request>(window_, owner != nullptr, channel_, ++requestId_);
        auto context = std::make_unique<std::shared_ptr<Request>>(request);
        if (!armRequest(std::move(request))) {
            finish(Result{{}, true});
            return;
        }
        if (!TrySubmitThreadpoolCallback(work, context.get(), nullptr)) {
            finish(Result{{}, true});
            return;
        }
        context.release();
    }

    bool inProgress() const { return request_ != nullptr; }
    std::wstring_view available() const { return available_; }

private:
#ifdef STILL_WINDOW_TESTS
    friend bool testRequestRecovery(UpdateChecks&);
#endif
    bool armRequest(std::shared_ptr<Request> request) {
        if (!SetTimer(window_, CompletionPoll, 500, nullptr)) return false;
        request_ = std::move(request);
        return true;
    }

    void disconnectRequest() {
        if (window_) KillTimer(window_, CompletionPoll);
        if (const auto previous = std::exchange(request_, nullptr)) {
            std::lock_guard lock(previous->mutex);
            previous->target = nullptr;
        }
    }

    static void CALLBACK work(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        const std::unique_ptr<std::shared_ptr<Request>> owned(static_cast<std::shared_ptr<Request>*>(context));
        auto& request = **owned;
        Result result;
        try {
            result = fetch(request.manual, request.channel);
        } catch (...) {
            result.failed = true;
        }
        std::lock_guard lock(request.mutex);
        request.result.emplace(std::move(result));
        // The message wakes the UI promptly. The timer also consumes the stored result if posting fails.
        if (request.target) PostMessageW(request.target, Completed, request.id, 0);
    }

    void collectResult() {
        if (!request_) return;
        std::optional<Result> result;
        {
            std::lock_guard lock(request_->mutex);
            result = std::exchange(request_->result, std::nullopt);
        }
        if (result) finish(std::move(*result));
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) try {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* checks = reinterpret_cast<UpdateChecks*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (checks && message == WM_TIMER && wparam == Schedule) {
            if (checks->automatic_) {
                SetTimer(window, Schedule, 60 * 60 * 1000, nullptr);
                checks->check(nullptr);
            }
            return 0;
        }
        if (checks && message == WM_TIMER && wparam == CompletionPoll) {
            checks->collectResult();
            return 0;
        }
        if (checks && message == Completed) {
            if (checks->request_ && checks->request_->id == wparam) checks->collectResult();
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    } catch (...) {
        return message == WM_NCCREATE ? FALSE : 0;
    }

    HWND clearOwner() {
        const auto owner = std::exchange(owner_, nullptr);
        return owner && GetPropW(owner, OwnerProperty) == this && RemovePropW(owner, OwnerProperty) ? owner : nullptr;
    }

    void setAvailable(std::wstring version) {
        if (available_ == version) return;
        available_ = std::move(version);
        Window::redrawUpdateStatus();
    }

    void finish(Result result) {
        disconnectRequest();
        const auto owner = clearOwner();
        if (owner && !result.failed && !result.busy) shownManually_ = !result.available.empty();
        if ((automatic_ || owner) && (!result.available.empty() || (!result.failed && !result.busy)))
            setAvailable(result.available);
        if (owner && GetForegroundWindow() == owner) showResult(owner, result);
    }

    static void showResult(HWND owner, const Result& result) {
        if (result.busy) {
            showNotice(owner, L"Update check in progress",
                       L"Another Still Terminal instance is checking for updates. Try again shortly.");
        } else if (result.failed) {
            if (result.rateLimited)
                showNotice(owner, L"GitHub update check limited",
                           L"GitHub limited release requests. Try again later to check for updates.");
            else
                showNotice(owner, L"Could not check for updates",
                           L"Still could not get release information from GitHub. Try again later.");
        } else if (!result.available.empty()) {
            const auto message = L"Still Terminal " + result.available + L" is available on GitHub.";
            if (showNotice(owner, L"Update available", message.c_str(), L"&View release"))
                openReleasePage(owner, result.available);
        } else {
            showNotice(owner, result.recentOnly ? L"No update found in recent releases" : L"No updates available",
                       result.recentOnly
                           ? L"GitHub's recent releases show no update for your channel.\r\nInstalled version: " STILL_VERSION
                           : L"No newer release is available for your update channel.\r\nInstalled version: " STILL_VERSION);
        }
    }

    HWND window_{}, owner_{};
    bool automatic_ = false, shownManually_ = false;
    Channel channel_ = Channel::Stable;
    WPARAM requestId_ = 0;
    std::shared_ptr<Request> request_;
    std::wstring available_;
};

#ifdef STILL_WINDOW_TESTS
bool testRequestRecovery(UpdateChecks& subject) {
    // Model a completion whose wake-up message was lost, with auto-checks disabled.
    if (!subject.window_ || subject.automatic_) return false;
    const auto enqueue = [&] {
        auto request = std::make_shared<Request>(subject.window_, true, subject.channel_, ++subject.requestId_);
        request->result.emplace();
        return subject.armRequest(std::move(request));
    };
    if (!enqueue()) return false;
    const auto stale = subject.request_->id;
    subject.setPreferences(false, UpdateChannel::Prerelease);
    if (subject.inProgress()) return false;
    if (!enqueue()) return false;
    SendMessageW(subject.window_, Completed, stale, 0);
    if (!subject.inProgress()) return false;
    const auto deadline = GetTickCount64() + 2000;
    while (subject.inProgress() && GetTickCount64() < deadline) {
        MSG message{};
        if (PeekMessageW(&message, subject.window_, WM_TIMER, WM_TIMER, PM_REMOVE)) DispatchMessageW(&message);
        else Sleep(10);
    }
    return !subject.inProgress();
}
#endif

std::unique_ptr<UpdateChecks> checks;
}

#ifdef STILL_WINDOW_TESTS
bool testUpdateRequestRecovery() {
    UpdateChecks subject(false, UpdateChannel::Stable);
    return testRequestRecovery(subject);
}

bool testPartialUpdateFeed() {
    const auto installed = parseVersion(L"1.0.0").value();
    auto state = CheckState{};
    constexpr std::wstring_view cached = L"1.1.0";
    cached.copy(state.release.data(), cached.size());
    auto result = Result{std::wstring(cached), true};
    result.recentOnly = true;
    constexpr auto previews = LR"([{"tag_name":"v1.2.0-beta.1","draft":false,"prerelease":true}])";
    const auto latest = selectRelease(previews, Channel::Stable);
    if (!latest || !latest->empty()) return false;
    applyReleaseResult(result, state, *latest, installed, Channel::Stable, 0);
    if (result.failed || result.available != cached || state.release.data() != cached ||
        state.nextCheck != RetryInterval) return false;
    result.recentOnly = false;
    applyReleaseResult(result, state, *latest, installed, Channel::Stable, 0);
    return !result.failed && result.available.empty() && !state.release.front() && state.nextCheck == CheckInterval;
}
#endif

void startUpdateChecks(bool automatic, UpdateChannel channel) { checks = std::make_unique<UpdateChecks>(automatic, channel); }
void stopUpdateChecks() { checks.reset(); }
void setUpdatePreferences(bool automatic, UpdateChannel channel) { if (checks) checks->setPreferences(automatic, channel); }
void checkForUpdates(HWND owner) { if (checks) checks->check(owner); }
bool updateCheckInProgress() { return checks && checks->inProgress(); }
std::wstring_view availableUpdate() { return checks ? checks->available() : std::wstring_view{}; }

void openUpdateRelease(HWND owner) { openReleasePage(owner, availableUpdate()); }
}
