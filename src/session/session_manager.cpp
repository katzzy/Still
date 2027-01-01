#include "session_manager.h"
#include "terminal.h"

#include <stdexcept>

namespace still {
SessionBinding SessionManager::attach(std::shared_ptr<Terminal> session) {
    if (!session || !session->id()) throw std::invalid_argument("Missing terminal session");
    const auto id = session->id();
    const auto [entry, inserted] = active_.try_emplace(id, std::move(session));
    if (!inserted) throw std::logic_error("Session already attached to a pane");
    return SessionBinding(*this, id, entry->second);
}

SessionBinding::~SessionBinding() {
    detach();
}

std::shared_ptr<Terminal> SessionBinding::detach() {
    if (!owner_) return {};
    auto session = std::move(*entry_);
    owner_->active_.erase(id_);
    owner_ = nullptr;
    entry_ = nullptr;
    id_ = 0;
    return session;
}
}
