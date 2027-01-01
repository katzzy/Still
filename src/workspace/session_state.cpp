#include "workspace.h"
#include "terminal.h"

#include <algorithm>

namespace still {

const std::wstring& Tab::label(std::wstring_view mode) const {
    if (!labelDirty_ && mode == mode_) return customTitle.empty() ? label_ : customTitle;
    bool encoding = false;
    visitLeaves(*root, [&](const Pane& pane) { encoding |= pane.terminal->encodingSnapshot(); });
    if (encoding) return customTitle.empty() ? label_ : customTitle;

    auto& active = *focus->terminal;
    const auto title = active.title();
    const std::wstring profile = active.profile() ? active.profile()->name : shellName(active.shell());
    folder = active.readOnly() ? L"" : active.tabDirectory();
    const auto leaf = folder.find_last_of(L"/\\");
    const auto name = leaf == folder.npos || leaf + 1 == folder.size() ? folder : folder.substr(leaf + 1);
    directoryLabel = false;
    if (active.readOnly() || mode == L"application") label_ = title;
    else if (mode == L"profile") label_ = profile;
    else if (mode == L"auto" && !title.empty() && title != profile && title != folder &&
             title != name && !title.starts_with(L"Windows PowerShell : ") && !title.starts_with(L"PowerShell 7 : "))
        label_ = title;
    else if (name.empty() || (mode == L"auto" && active.profile())) label_ = profile;
    else {
        directoryLabel = true;
        label_ = name;
    }

    auto summary = active.programSummary();
    size_t count = 0, source = 0, focused = 0;
    visitLeaves(*root, [&](Pane& pane) {
        ++count;
        if (&pane == focus) {
            focused = count;
            return;
        }
        auto candidate = pane.terminal->programSummary();
        if (candidate.priority > summary.priority) {
            source = count;
            summary = std::move(candidate);
        }
    });
    using State = ProgramStatus::CommandState;
    if (summary.command == State::Succeeded && commandState_ != State::Succeeded)
        successUntil = GetTickCount64() + 2200;
    commandState_ = summary.command;
    if (active.readOnly() && !source) {
        commandState_ = State::Snapshot;
        summary.label = L"Read-only snapshot";
    } else if (active.finished() && !source) {
        commandState_ = State::Exited;
        summary.label = L"Session ended";
    }
    mode_ = mode;
    details = folder;
    if (!active.readOnly()) details += L"\n" + profile;
    if (!title.empty() && title != profile && title != folder && (title != label_ || !customTitle.empty()))
        details += L"\n" + title;
    if (count > 1) details += L"\nPane " + std::to_wstring(source ? source : focused) + L" of " + std::to_wstring(count);
    if (!summary.label.empty()) details += L"\n" + summary.label;
    labelDirty_ = false;
    return customTitle.empty() ? label_ : customTitle;
}

bool Workspace::refreshProgress(size_t index) {
    const auto priority = [](TerminalProgress::State state) {
        switch (state) {
        case TerminalProgress::Error: return 4;
        case TerminalProgress::Paused: return 3;
        case TerminalProgress::Normal: return 2;
        case TerminalProgress::Indeterminate: return 1;
        case TerminalProgress::None: return 0;
        }
        return 0;
    };
    auto& tab = tabs_[index];
    auto next = tab.focus->terminal->progress();
    visitLeaves(*tab.root, [&](const Pane& pane) {
        const auto candidate = pane.terminal->progress();
        if (priority(candidate.state) > priority(next.state)) next = candidate;
    });
    if (tab.progress == next) return false;
    tab.progress = next;
    return true;
}

SessionReaper::SessionReaper() { retired_.reserve(SessionLimit); }

bool SessionReaper::retire(std::unique_ptr<Pane> item) {
    const bool wasEmpty = retired_.empty();
    visitLeaves(*item, [&](Pane& node) {
        node.terminal->stop();
        retired_.push_back(node.terminal.detach());
    });
    return wasEmpty;
}

bool SessionReaper::reap() {
    std::erase_if(retired_, [](const auto& session) { return session->finished(); });
    bool delayed = false;
    for (const auto& session : retired_) delayed |= session->reportOverdueShutdown();
    return std::exchange(delayed_, delayed) != delayed;
}

}
