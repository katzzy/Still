#pragma once

#include "config.h"
#include <ghostty/vt.h>
#include <mutex>
#include <utility>

class ClipboardProtocol {
public:
    struct ClipboardWrite {
        std::wstring text;
        ClipboardPolicy policy;
    };
    struct KittyPaste {
        std::string text, png;
        DWORD sequence;
    };
    bool queueWrite(std::wstring text, ClipboardPolicy policy) {
        std::lock_guard lock(clipboardMutex_);
        if (clipboardWrite_ && policy != ClipboardPolicy::Allow) return false;
        clipboardWrite_ = ClipboardWrite{std::move(text), policy};
        return true;
    }
    std::optional<ClipboardWrite> takeWrite() {
        std::lock_guard lock(clipboardMutex_);
        return std::exchange(clipboardWrite_, std::nullopt);
    }
    std::optional<ClipboardPolicy> takeRead() {
        std::lock_guard lock(clipboardMutex_);
        return std::exchange(clipboardReadRequested_, std::nullopt);
    }

    // Serialize replies with incoming requests so a new request cannot
    // overtake the previous reply. The sink only enqueues protocol bytes.
    template<class Reply>
    bool request(ClipboardPolicy policy, bool focused, Reply reply) {
        std::lock_guard lock(clipboardMutex_);
        if (clipboardReadInFlight_) return false;
        if (policy == ClipboardPolicy::Deny || (policy == ClipboardPolicy::Ask && !focused)) {
            reply({});
            return false;
        }
#ifdef STILL_SMOKE_TESTS
        if (policy == ClipboardPolicy::Allow && fixture) {
            reply(*fixture);
            return false;
        }
#endif
        clipboardReadRequested_ = policy;
        clipboardReadInFlight_ = true;
        return true;
    }
    template<class Reply>
    void complete(Reply reply) {
        std::lock_guard lock(clipboardMutex_);
        if (!std::exchange(clipboardReadInFlight_, false)) return;
        clipboardReadRequested_.reset();
        reply();
    }
    template<class Reply>
    void blur(Reply deny) {
        kittyPaste_.reset();
        std::lock_guard lock(clipboardMutex_);
        if (clipboardReadRequested_ == ClipboardPolicy::Ask) {
            clipboardReadRequested_.reset();
            clipboardReadInFlight_ = false;
            deny();
        }
        if (clipboardWrite_ && clipboardWrite_->policy == ClipboardPolicy::Ask) clipboardWrite_.reset();
    }

    // Kitty authorization is tied to the clipboard sequence under the VT lock.
    void revoke() { kittyPaste_.reset(); }
    void authorize(KittyPaste snapshot) { kittyPaste_.emplace(std::move(snapshot)); }
    void replyKitty(const GhosttyClipboardRead& request, bool permitted);
#ifdef STILL_SMOKE_TESTS
    std::optional<std::wstring> fixture;
#endif

private:
    std::mutex clipboardMutex_;
    std::optional<ClipboardWrite> clipboardWrite_;
    std::optional<ClipboardPolicy> clipboardReadRequested_;
    bool clipboardReadInFlight_ = false;
    std::optional<KittyPaste> kittyPaste_;
};
