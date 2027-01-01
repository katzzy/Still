#include "terminal_events.h"
#include "terminal_vt.h"
#include "config.h"

#include <algorithm>

namespace {
using still::view;

std::wstring statusText(GhosttyString value) {
    auto bytes = view(value);
    if (bytes.size() > 384) {
        size_t length = 384;
        while ((static_cast<unsigned char>(bytes[length]) & 0xc0) == 0x80) --length;
        bytes = bytes.substr(0, length);
    }
    auto text = widen(bytes);
    std::erase_if(text, [](wchar_t ch) {
        return ch < 32 || (ch >= 0x7f && ch <= 0x9f) || ch == 0x061c || ch == 0xfeff ||
            (ch >= 0x200b && ch <= 0x200f) || (ch >= 0x2028 && ch <= 0x202e) || (ch >= 0x2060 && ch <= 0x206f);
    });
    return text;
}

unsigned programPriority(GhosttyProgramStatusState state) {
    switch (state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: return 6;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED: return 5;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: return 3;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: return 2;
    default: return 0;
    }
}
}

bool ProgramStatus::reset() {
    programRecords_.clear();
    commandStage_ = GHOSTTY_SEMANTIC_PROMPT_INVALID;
    commandStart_.reset();
    longCommand_ = CommandState::None;
    duration_ = {};
    commandExitCode_.reset();
    return changed();
}

bool ProgramStatus::update(const GhosttyTerminalProgramStatus& report) {
    constexpr size_t maxRecords = 128;
    const auto id = view(report.id);
    if (report.state == GHOSTTY_PROGRAM_STATUS_STATE_CLEAR) {
        const auto count = std::erase_if(programRecords_, [&](const ProgramRecord& record) {
            return id.empty() || record.id == id ||
                (record.id.starts_with(id) && record.id.size() > id.size() && record.id[id.size()] == '/');
        });
        return count && changed();
    }
    ProgramRecord record{std::string(id), report.state, report.kind, report.progress,
                         statusText(report.title), statusText(report.message)};
    std::erase_if(programRecords_, [&](const ProgramRecord& old) { return old.id == record.id; });
    if (programRecords_.size() == maxRecords) programRecords_.pop_front();
    programRecords_.push_back(std::move(record));
    return changed();
}

bool ProgramStatus::settle() {
    const auto count = std::erase_if(programRecords_, [](const ProgramRecord& record) {
        return record.state != GHOSTTY_PROGRAM_STATUS_STATE_DONE && record.state != GHOSTTY_PROGRAM_STATUS_STATE_ERROR;
    });
    return count && changed();
}

bool ProgramStatus::updateCommand(const GhosttyTerminalSemanticPrompt& event, Clock::time_point now) {
    bool wake = false;
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_PROMPT_START) {
        if (event.prompt_kind != GHOSTTY_SEMANTIC_PROMPT_PROMPT_PRIMARY) return false;
        wake = settle();
    }
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START) {
        commandStart_ = now;
        duration_ = {};
        commandExitCode_.reset();
    }
    if (event.kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END) {
        duration_ = std::chrono::duration_cast<std::chrono::seconds>(now - commandStart_.value_or(now));
        commandStart_.reset();
        commandExitCode_ = event.has_exit_code ? std::optional<int32_t>(event.exit_code) : std::nullopt;
        if (commandExitCode_ && duration_.count() >= 10)
            longCommand_ = *commandExitCode_ ? CommandState::Failed : CommandState::Succeeded;
    }
    if (commandStage_ != event.kind || event.kind == GHOSTTY_SEMANTIC_PROMPT_COMMAND_END) {
        commandStage_ = event.kind;
        wake = changed() || wake;
    }
    return wake;
}

ProgramStatus::ProgramSummary ProgramStatus::summary(bool finished) const {
    ProgramSummary summary;
    if (commandExitCode_ && *commandExitCode_ != 0)
        summary = {4, L"Command exited " + std::to_wstring(*commandExitCode_), CommandState::Failed};
    else if (commandExitCode_)
        summary = {1, L"Command completed", CommandState::Succeeded};
    else if (!finished && commandStage_ == GHOSTTY_SEMANTIC_PROMPT_OUTPUT_START)
        summary = {1, L"Command running", CommandState::Running};
    if (commandExitCode_ && duration_.count() >= 2)
        summary.label = std::to_wstring(duration_.count()) + L"s · " + summary.label;
    const ProgramRecord* best = nullptr;
    auto priority = summary.priority;
    for (auto iter = programRecords_.rbegin(); iter != programRecords_.rend(); ++iter) {
        const auto candidate = programPriority(iter->state);
        if (candidate > priority) {
            priority = candidate;
            best = &*iter;
        }
    }
    if (!best) return summary;
    std::wstring label;
    switch (best->state) {
    case GHOSTTY_PROGRAM_STATUS_STATE_ERROR: label = L"Program error"; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED:
        switch (best->kind) {
        case GHOSTTY_PROGRAM_STATUS_KIND_PERMISSION: label = L"Permission requested"; break;
        case GHOSTTY_PROGRAM_STATUS_KIND_QUESTION: label = L"Question pending"; break;
        case GHOSTTY_PROGRAM_STATUS_KIND_AUTH: label = L"Authentication requested"; break;
        default: label = L"Program waiting"; break;
        }
        break;
    case GHOSTTY_PROGRAM_STATUS_STATE_WORKING: label = L"Program working"; break;
    case GHOSTTY_PROGRAM_STATUS_STATE_DONE: label = L"Program completed"; break;
    default: break;
    }
    if (best->progress >= 0) label += L" " + std::to_wstring(best->progress) + L"%";
    if (!best->title.empty()) label += L" · " + best->title;
    if (!best->message.empty()) label += L" · " + best->message;
    const auto state = best->state == GHOSTTY_PROGRAM_STATUS_STATE_ERROR ? CommandState::Failed :
        best->state == GHOSTTY_PROGRAM_STATUS_STATE_BLOCKED ? CommandState::Waiting :
        best->state == GHOSTTY_PROGRAM_STATUS_STATE_WORKING ? CommandState::Running : CommandState::Succeeded;
    return {priority, std::move(label), state};
}

bool ProgramStatus::updateProgress(const GhosttyTerminalProgressReport& report) noexcept {
    const auto previous = progress_.load();
    TerminalProgress next;
    switch (report.state) {
    case GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE: break;
    case GHOSTTY_TERMINAL_PROGRESS_STATE_SET: next.state = TerminalProgress::Normal; break;
    case GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR: next.state = TerminalProgress::Error; break;
    case GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE: next.state = TerminalProgress::Indeterminate; break;
    case GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE: next.state = TerminalProgress::Paused; break;
    default: return false;
    }
    if (next.state != TerminalProgress::None) {
        next.percent = previous.percent;
        const bool blocked = next.state == TerminalProgress::Error || next.state == TerminalProgress::Paused;
        if ((blocked && report.progress > 0) || (next.state == TerminalProgress::Normal && report.progress >= 0)) {
            next.percent = static_cast<uint8_t>(std::min<int>(report.progress, 100));
        } else if (blocked && !next.percent) {
            // Match Windows Terminal's visible minimum for an error or pause with no progress yet.
            next.percent = 10;
        }
    }
    if (previous == next) return false;
    progress_ = next;
    return true;
}

void TerminalNotifications::publish(DesktopNotification notice) {
    std::lock_guard lock(desktopNotificationsMutex_);
    constexpr size_t maxPending = 16;
    if (desktopNotifications_.size() == maxPending) desktopNotifications_.pop_front();
    desktopNotifications_.push_back(std::move(notice));
}

std::deque<TerminalNotifications::DesktopNotification> TerminalNotifications::takeDesktopNotifications() {
    std::deque<DesktopNotification> pending;
    std::lock_guard lock(desktopNotificationsMutex_);
    pending.swap(desktopNotifications_);
    return pending;
}
