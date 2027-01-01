#pragma once

#include <windows.h>
#include <memory>
#include <unordered_map>
#include <utility>

class Terminal;

namespace still {
using SessionId = UINT_PTR;
class SessionManager;

// A move-only binding gives exactly one pane control of input and grid size.
// Workers may retain a session separately while encoding a snapshot or retiring.
class SessionBinding {
public:
    SessionBinding() = default;
    SessionBinding(const SessionBinding&) = delete;
    SessionBinding& operator=(const SessionBinding&) = delete;
    SessionBinding(SessionBinding&& other) noexcept { swap(other); }
    SessionBinding& operator=(SessionBinding&& other) noexcept {
        SessionBinding old(std::move(other));
        swap(old);
        return *this;
    }
    ~SessionBinding();

    SessionId id() const { return id_; }
    explicit operator bool() const { return owner_ != nullptr; }
    Terminal* get() const { return entry_ ? entry_->get() : nullptr; }
    Terminal* operator->() const { return get(); }
    Terminal& operator*() const { return *get(); }
    std::shared_ptr<Terminal> retain() const { return entry_ ? *entry_ : nullptr; }
    std::shared_ptr<Terminal> detach();

private:
    friend class SessionManager;
    SessionBinding(SessionManager& owner, SessionId id, std::shared_ptr<Terminal>& entry)
        : owner_(&owner), id_(id), entry_(&entry) {}
    void swap(SessionBinding& other) noexcept {
        std::swap(owner_, other.owner_);
        std::swap(id_, other.id_);
        std::swap(entry_, other.entry_);
    }
    SessionManager* owner_{};
    SessionId id_{};
    std::shared_ptr<Terminal>* entry_{};
};

// One per application. Only the UI thread changes bindings. Map entries stay
// at stable addresses across rehashes, including when a split adds a session.
class SessionManager {
public:
    SessionManager() = default;
    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;
    SessionId nextId() { return ++next_; }
    SessionBinding attach(std::shared_ptr<Terminal> session);
    Terminal* find(SessionId id) const {
        const auto entry = active_.find(id);
        return entry == active_.end() ? nullptr : entry->second.get();
    }

private:
    friend class SessionBinding;
    SessionId next_{};
    std::unordered_map<SessionId, std::shared_ptr<Terminal>> active_;
};
}
