#include "terminal_input.h"
#include "terminal_vt.h"

#include <algorithm>

bool TerminalInput::initialize() {
    return keyboard_.initialize() &&
        ghostty_mouse_encoder_new(nullptr, &mouseEncoder_) == GHOSTTY_SUCCESS &&
        ghostty_mouse_event_new(nullptr, &mouseEvent_) == GHOSTTY_SUCCESS;
}

TerminalInput::~TerminalInput() {
    if (mouseEvent_) ghostty_mouse_event_free(mouseEvent_);
    if (mouseEncoder_) ghostty_mouse_encoder_free(mouseEncoder_);
}

PasteResult TerminalInput::key(GhosttyTerminal vt, GhosttyKey key, GhosttyMods mods, GhosttyKeyAction action,
                               std::string_view text, uint32_t baseCodepoint, unsigned repeat,
                               GhosttyKeyEventWin32 win32, KeyBytes& output) {
    repeat = action == GHOSTTY_KEY_ACTION_RELEASE ? 1 : std::clamp(repeat, 1u, 65535u);
    const auto encoded = keyboard_.encode(vt, key, mods, action, text, baseCodepoint, win32);
    if (!encoded) return PasteResult::Unavailable;
    constexpr auto chord = GHOSTTY_MODS_CTRL | GHOSTTY_MODS_SHIFT | GHOSTTY_MODS_ALT | GHOSTTY_MODS_SUPER;
    const bool interrupt = key == GHOSTTY_KEY_C && (mods & chord) == GHOSTTY_MODS_CTRL &&
                           action != GHOSTTY_KEY_ACTION_RELEASE;
    const auto priority = interrupt ? InputQueue::Priority::Interrupt :
        action == GHOSTTY_KEY_ACTION_RELEASE ? InputQueue::Priority::Control : InputQueue::Priority::Normal;
    output.priority = priority;
    if (repeat == 1) {
        output.single = *encoded;
    } else {
        auto& bytes = output.repeated;
        auto repeated = encoded;
        if (action == GHOSTTY_KEY_ACTION_PRESS) {
            bytes = *encoded;
            --repeat;
            repeated = keyboard_.encode(vt, key, mods, GHOSTTY_KEY_ACTION_REPEAT, text, baseCodepoint, win32);
            if (!repeated) return PasteResult::Unavailable;
        }
        if (bytes.size() > InputQueue::Capacity || repeated->size() > (InputQueue::Capacity - bytes.size()) / repeat)
            return PasteResult::QueueFull;
        bytes.reserve(bytes.size() + repeat * repeated->size());
        if (!repeated->empty()) {
            for (unsigned index = 0; index < repeat; ++index) bytes.append(*repeated);
        }
    }
    return PasteResult::Queued;
}

std::optional<std::string_view> TerminalInput::mouse(GhosttyTerminal vt, TerminalSize grid, GhosttyMouseAction action,
                                                      GhosttyMouseButton button, GhosttyMods mods,
                                                      float x, float y, bool held) {
    ghostty_mouse_encoder_set_from_terminal(mouseEncoder_, vt);
    GhosttyMouseEncoderSize size{};
    size.size = sizeof(size);
    size.screen_width = grid.columns * grid.width;
    size.screen_height = grid.rows * grid.height;
    size.cell_width = grid.width;
    size.cell_height = grid.height;
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    ghostty_mouse_encoder_set(mouseEncoder_, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &held);
    ghostty_mouse_event_set_action(mouseEvent_, action);
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN) ghostty_mouse_event_clear_button(mouseEvent_);
    else ghostty_mouse_event_set_button(mouseEvent_, button);
    ghostty_mouse_event_set_mods(mouseEvent_, mods);
    if (action == GHOSTTY_MOUSE_ACTION_RELEASE || (held && action == GHOSTTY_MOUSE_ACTION_MOTION)) {
        x = std::clamp(x, 0.f, static_cast<float>(size.screen_width - 1));
        y = std::clamp(y, 0.f, static_cast<float>(size.screen_height - 1));
    }
    ghostty_mouse_event_set_position(mouseEvent_, {x, y});
    size_t written = 0;
    if (ghostty_mouse_encoder_encode(mouseEncoder_, mouseEvent_, mouseBytes_, sizeof(mouseBytes_), &written)
        != GHOSTTY_SUCCESS) return {};
    return still::view({mouseBytes_, written});
}

PasteResult TerminalInput::paste(GhosttyTerminal vt, const GhosttyPaste& paste, std::string& encoded) {
    pasteOverflow_ = false;
    pasteBuffer_ = &encoded;
    const auto result = ghostty_terminal_paste(vt, &paste, nullptr);
    pasteBuffer_ = nullptr;
    if (result == GHOSTTY_REJECTED) return PasteResult::NeedsConfirmation;
    if (result != GHOSTTY_SUCCESS) return PasteResult::Unavailable;
    if (pasteOverflow_) return PasteResult::QueueFull;
    return PasteResult::Queued;
}

bool TerminalInput::capturePaste(std::string_view chunk) {
    if (!pasteBuffer_) return false;
    if (pasteOverflow_) return true;
    if (chunk.size() > InputQueue::Capacity - pasteBuffer_->size()) {
        pasteOverflow_ = true;
    } else {
        try { pasteBuffer_->append(chunk); }
        catch (...) { pasteOverflow_ = true; throw; }
    }
    return true;
}
