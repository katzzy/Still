#include "terminal_graphics.h"
#include "inline_media.h"
#include "terminal_graphics_util.h"
#include "terminal_vt.h"

#include <cstdio>
#include <utility>

using namespace still::graphics_protocol;


namespace {

constexpr auto StringStarts = static_cast<GhosttyTerminalBoundary>(
    GHOSTTY_TERMINAL_BOUNDARY_APC_START | GHOSTTY_TERMINAL_BOUNDARY_DCS_START | GHOSTTY_TERMINAL_BOUNDARY_OSC_START);
constexpr auto DelegateBoundaries = static_cast<GhosttyTerminalBoundary>(StringStarts | GHOSTTY_TERMINAL_BOUNDARY_GROUND);

// Complete numeric SGR sequences only affect Ghostty's text attributes. Keep them
// in the text run. Leave partial sequences and all other controls to the parser.
size_t textRunLength(std::string_view bytes, bool includeStyles) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        const auto start = bytes.find_first_of("\x1b\x90\x9b\x9d", offset);
        if (start == bytes.npos) return bytes.size();
        if (!includeStyles || !bytes.substr(start).starts_with("\x1b[")) return start;
        const auto sequence = bytes.substr(start, 128);
        const auto end = sequence.find_first_not_of("0123456789:;", 2);
        if (end == sequence.npos || sequence[end] != 'm') return start;
        offset = start + end + 1;
    }
    return offset;
}

GhosttyTerminalWriteStop writeUntil(GhosttyTerminal terminal, std::string_view bytes, GhosttyTerminalBoundary boundaries) {
    GhosttyTerminalWriteStop stop{};
    stop.size = sizeof(stop);
    ghostty_terminal_vt_write_until(terminal, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(),
                                   boundaries, &stop);
    return stop;
}

unsigned dimension(std::string_view value, unsigned cell, unsigned extent) {
    if (value.ends_with("px")) return std::min(number(value.substr(0, value.size() - 2)), extent);
    if (value.ends_with('%')) return static_cast<unsigned>(uint64_t{extent} *
        std::min(number(value.substr(0, value.size() - 1)), 100u) / 100);
    return static_cast<unsigned>(std::min<uint64_t>(uint64_t{number(value)} * cell, extent));
}

still::RasterImage inlineImageDimensions(std::string_view encoded) {
    // PNG IHDR and the GIF logical screen give the size before pixel decoding.
    // Inspect only the first 24 decoded bytes, even for multipart transfers.
    std::string prefix;
    for (const char byte : encoded) {
        if (byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n') continue;
        prefix += byte;
        if (prefix.size() == 32) break;
    }
    const auto header = base64(prefix);
    const auto signature = still::view({header.data(), header.size()});
    uint32_t width = 0, height = 0;
    if (header.size() >= 24 && signature.starts_with("\x89PNG\r\n\x1a\n") && signature.substr(12, 4) == "IHDR") {
        for (size_t i = 0; i < 4; ++i) {
            width = (width << 8) | header[16 + i];
            height = (height << 8) | header[20 + i];
        }
    } else if (header.size() >= 10 && (signature.starts_with("GIF87a") || signature.starts_with("GIF89a"))) {
        width = header[6] | (uint32_t{header[7]} << 8);
        height = header[8] | (uint32_t{header[9]} << 8);
    }
    if (!width || !height || width > 8192 || height > 8192) return {};
    return {width, height, {}};
}

std::vector<uint8_t> decodeFileParts(std::string_view encoded, bool multipart, const std::atomic_bool& cancelled) {
    if (cancelled) return {};
    if (!multipart) return base64(encoded);
    std::vector<uint8_t> data;
    data.reserve(std::min(encoded.size() / 4 * 3, still::ImageBytesPerSession));
    while (encoded.find_first_not_of(" \t\r\n") != encoded.npos) {
        const auto padding = encoded.find('=');
        auto length = encoded.size();
        if (padding != encoded.npos) {
            length = padding + 1;
            if (length < encoded.size() && encoded[length] == '=') ++length;
        }
        if (cancelled || !appendBase64(data, encoded.substr(0, length))) return {};
        encoded.remove_prefix(length);
    }
    return data;
}

}

void TerminalGraphics::clearAtBoundary(Terminal& session) {
    if (clearRequested_ && (state_ == State::Text || state_ == State::Delegate) &&
        data<bool>(session.terminal_, GHOSTTY_TERMINAL_DATA_VT_GROUND)) {
        clearRequested_ = false;
        session.clearScreenLocked();
    }
}

void TerminalGraphics::requestClear(Terminal& session) {
    clearRequested_ = true;
    if (outputEnded_) {
        // EOF guarantees that a partial sequence cannot receive any more bytes.
        state_ = State::Text;
        sequence_.clear();
        stringEscape_ = overflow_ = false;
        if (!data<bool>(session.terminal_, GHOSTTY_TERMINAL_DATA_VT_GROUND))
            feed(session.terminal_, "\x18");
    }
    clearAtBoundary(session);
}

void TerminalGraphics::endOutput(Terminal& session) {
    outputEnded_ = true;
    if (clearRequested_) requestClear(session);
}

void TerminalGraphics::write(Terminal& session, std::string_view bytes, std::unique_lock<Terminal::TerminalMutex>& lock) {
    auto terminal = session.terminal_;
    completeInlineImages(terminal);
    const auto intercept = [&](const GhosttyTerminalWriteStop& stop) {
        if (stop.reached & GHOSTTY_TERMINAL_BOUNDARY_OSC_START) {
            state_ = State::OscHeader;
            sequence_ = "\x1b]";
        } else if (stop.reached & GHOSTTY_TERMINAL_BOUNDARY_DCS_START) {
            state_ = State::DcsHeader;
            sequence_ = "\x1bP";
        } else if ((stop.reached & GHOSTTY_TERMINAL_BOUNDARY_APC_START) && (stop.byte == '_' || stop.byte == 0x9f)) {
            state_ = State::ApcHeader;
            sequence_ = "\x1b_";
        } else return;
        // Ghostty recognized the introducer. Cancel its empty string while we decide who receives the payload.
        feed(terminal, "\x18");
    };
    const auto flush = [&] {
        feed(terminal, sequence_);
        sequence_.clear();
        state_ = State::Delegate;
    };
    for (;;) {
        clearAtBoundary(session);
        if (bytes.empty()) return;
        if (state_ == State::Delegate) {
            const auto stop = writeUntil(terminal, bytes, DelegateBoundaries);
            bytes.remove_prefix(stop.consumed);
            if (!stop.reached) return;
            if (stop.reached & GHOSTTY_TERMINAL_BOUNDARY_GROUND) state_ = State::Text;
            else intercept(stop);
            continue;
        }
        if (state_ == State::Text) {
            const auto normal = bytes.substr(0, textRunLength(bytes, placements_.empty() && !clearRequested_));
            if (!normal.empty()) {
                const auto text = clearRequested_ ? normal.substr(0, 1) : normal;
                if (placements_.empty()) feed(terminal, text);
                else writeText(session, text);
                bytes.remove_prefix(text.size());
                continue;
            }
            const auto introducer = bytes.front();
            bytes.remove_prefix(1);
            if (introducer == '\x1b') {
                sequence_ = Esc;
                state_ = State::Escape;
            } else if (!data<bool>(terminal, GHOSTTY_TERMINAL_DATA_VT_GROUND)) {
                const std::string_view continuation{bytes.data() - 1, 1};
                if (placements_.empty()) feed(terminal, continuation);
                else writeText(session, continuation);
            } else if (introducer == '\x90') {
                // Ghostty interprets raw C1 bytes at ground as UTF-8. Normalize Still's 8-bit DCS.
                sequence_ = "\x1bP";
                state_ = State::DcsHeader;
            } else if (introducer == '\x9b') {
                sequence_ = "\x1b[";
                state_ = State::Csi;
            } else {
                sequence_ = "\x1b]";
                state_ = State::OscHeader;
            }
            continue;
        }

        const char byte = bytes.front();
        bytes.remove_prefix(1);
        if (state_ == State::Escape) {
            sequence_ += byte;
            if (byte == '[') {
                state_ = State::Csi;
                continue;
            }
            if (byte == 'c') {
                placements_.clear();
                placementBytes_ = 0;
                transfer_.reset();
                indexedTransfer_.reset();
                indexed_.clear();
                displayMode_ = privatePalette_ = cursorRight_ = false;
                colorCount_ = still::SixelColorCount;
                topMargin_ = bottomMargin_ = 0;
                leftMargin_ = rightMargin_ = 0;
                palette_ = still::defaultSixelPalette();
            }
            const auto stop = writeUntil(terminal, sequence_, StringStarts);
            sequence_.clear();
            state_ = State::Delegate;
            intercept(stop);
            continue;
        }
        if (state_ == State::ApcHeader) {
            sequence_ += byte;
            if (byte == 'G') state_ = State::Kitty;
            else flush();
            continue;
        }
        if (state_ == State::Csi || state_ == State::DcsHeader || state_ == State::OscHeader) {
            if (byte == '\x1b') {
                sequence_ = Esc;
                state_ = State::Escape;
                continue;
            }
            sequence_ += byte;
            if (state_ == State::Csi) {
                if (byte >= '@' && byte <= '~') {
                    if (handleCsi(session, std::string_view(sequence_).substr(2))) {
                        sequence_.clear();
                        state_ = State::Text;
                    } else flush();
                } else if (sequence_.size() > 128 || byte < ' ') flush();
            } else if (state_ == State::DcsHeader) {
                constexpr std::string_view tmux = "\x1bPtmux;";
                if (sequence_ == tmux) state_ = State::Tmux;
                else if (tmux.starts_with(sequence_)) continue;
                else if (byte == 'q') state_ = State::Dcs;
                else if (sequence_.size() > 40 || (byte != ';' && (byte < '0' || byte > '9'))) flush();
            } else {
                constexpr std::array commands{"52;", "1337;File=", "1337;MultipartFile=", "1337;FilePart=",
                                              "1337;FileEnd", "1337;Capabilities", "1337;ReportCellSize"};
                const auto candidate = std::string_view(sequence_).substr(2);
                if (std::ranges::find(commands, candidate) != commands.end()) state_ = State::Osc;
                else if (std::ranges::none_of(commands, [&](std::string_view code) {
                    return code.starts_with(candidate);
                })) flush();
            }
            continue;
        }

        const auto isOsc = state_ == State::Osc;
        const bool clipboard = isOsc && sequence_.starts_with("\x1b]52;");
        const auto limit = clipboard ? (still::OscClipboardTextLimit + 2) / 3 * 4 + 32 :
            state_ == State::Kitty ? 8192 : EncodedLimit + 4096;
        if (state_ == State::Tmux && stringEscape_ && byte == '\x1b') {
            if (sequence_.size() < EncodedLimit + 4096) sequence_ += byte;
            else overflow_ = true;
            stringEscape_ = false;
            continue;
        }
        if (byte == '\x18' || byte == '\x1a') {
            if (isOsc && !clipboard) transfer_.reset();
        } else if ((!stringEscape_ && (byte == '\x9c' || (isOsc && byte == '\x07'))) ||
                   (stringEscape_ && byte == '\\')) {
            if (!overflow_) {
                const auto command = std::string_view(sequence_).substr(2);
                if (isOsc) handleOsc(session, command, lock);
                else if (state_ == State::Tmux) {
                    auto wrapped = std::move(sequence_);
                    sequence_.clear();
                    state_ = State::Text;
                    stringEscape_ = false;
                    if (nesting_ < 4) {
                        ++nesting_;
                        write(session, std::string_view(wrapped).substr(7), lock);
                        --nesting_;
                    }
                    continue;
                }
                else if (state_ == State::Kitty) handleKitty(session, command.substr(1), lock);
                else handleDcs(session, command);
            } else if (isOsc && !clipboard) transfer_.reset();
        } else if (stringEscape_) {
            if (isOsc && !clipboard) transfer_.reset();
            sequence_ = Esc;
            state_ = State::Escape;
            stringEscape_ = overflow_ = false;
            bytes = std::string_view(bytes.data() - 1, bytes.size() + 1);
            continue;
        } else {
            if (byte == '\x1b') stringEscape_ = true;
            else if (sequence_.size() < limit) sequence_ += byte;
            else overflow_ = true;
            continue;
        }
        sequence_.clear();
        state_ = State::Text;
        stringEscape_ = overflow_ = false;
    }
}

bool TerminalGraphics::handleCsi(Terminal& session, std::string_view sequence) {
    auto terminal = session.terminal_;
    const auto final = sequence.back();
    sequence.remove_suffix(1);
    const auto columns = session.appliedSize_.columns;
    if (sequence.starts_with('?')) {
        sequence.remove_prefix(1);
        if (final == 'S') {
            const auto item = number(part(sequence, ';'));
            const auto action = number(part(sequence, ';'));
            const auto value = number(sequence);
            std::string result = "\x1b[?" + std::to_string(item) + ";";
            if (item != 1 && item != 2) result += "1;0";
            else if (action < 1 || action > 4) result += "2;0";
            else if (item == 2) {
                if (action == 3) result += "3;0";
                else {
                    // A complete image at both reported dimensions must fit the pixel budget.
                    constexpr unsigned maximum = 2048;
                    const auto& size = session.appliedSize_;
                    const auto width = std::min(maximum, size.columns * size.width);
                    const auto height = std::min(maximum, size.rows * size.height);
                    result += "0;" + std::to_string(action == 4 ? maximum : width) + ";" +
                              std::to_string(action == 4 ? maximum : height);
                }
            } else {
                if (action == 2) colorCount_ = still::SixelColorCount;
                if (action == 3 && value && value <= still::SixelColorCount) colorCount_ = value;
                result += action == 3 && (!value || value > still::SixelColorCount) ? "3;" : "0;";
                result += std::to_string(action == 4 ? still::SixelColorCount : colorCount_);
            }
            session.send(result + "S", Terminal::InputPriority::Reply);
            return true;
        }
        const auto modeFlag = [&](unsigned mode) -> bool* {
            if (mode == 80) return &displayMode_;
            if (mode == 1070) return &privatePalette_;
            if (mode == 8452) return &cursorRight_;
            return nullptr;
        };
        if (final == 'p' && sequence.ends_with('$')) {
            sequence.remove_suffix(1);
            const auto mode = number(sequence);
            if (const auto flag = modeFlag(mode)) {
                session.send("\x1b[?" + std::to_string(mode) + ";" + (*flag ? "1$y" : "2$y"),
                             Terminal::InputPriority::Reply);
                return true;
            }
        }
        if (final == 'h' || final == 'l') {
            while (!sequence.empty()) {
                const auto mode = number(part(sequence, ';'));
                if (const auto flag = modeFlag(mode)) *flag = final == 'h';
                if (mode == 69 && final == 'l') leftMargin_ = rightMargin_ = 0;
                if ((mode == 1047 && final == 'l') || (mode == 1049 && final == 'h')) {
                    std::erase_if(placements_, [&](const Placement& image) {
                        if (image.screen != GHOSTTY_TERMINAL_SCREEN_ALTERNATE) return false;
                        placementBytes_ -= image.bytes;
                        return true;
                    });
                }
            }
        }
    } else if (final == 'r' && sequence.find_first_not_of("0123456789;") == sequence.npos) {
        const auto top = number(part(sequence, ';'), 1);
        const auto bottom = number(sequence, session.appliedSize_.rows);
        if (top && top < bottom && bottom <= session.appliedSize_.rows) {
            topMargin_ = top - 1;
            bottomMargin_ = bottom;
        }
    } else if (final == 's' && sequence.find_first_not_of("0123456789;") == sequence.npos) {
        GhosttyTerminalModeConfig mode{GHOSTTY_MODE_ENABLE_LEFT_AND_RIGHT_MARGIN, false};
        if (ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MODE, &mode) == GHOSTTY_SUCCESS && mode.value) {
            const auto first = number(part(sequence, ';'), 1);
            const auto last = number(sequence, columns);
            if (first && first < last && last <= columns) {
                leftMargin_ = first - 1;
                rightMargin_ = last;
            }
        }
    } else if (final == 'p' && sequence == "!") {
        displayMode_ = privatePalette_ = cursorRight_ = false;
        topMargin_ = bottomMargin_ = 0;
        leftMargin_ = rightMargin_ = 0;
    }
    if (placements_.empty() || std::string_view("JKX@P").find(final) == std::string_view::npos) return false;
    const auto row = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
    const auto column = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X);
    if (final == 'J' && sequence.find_first_not_of("0123") == sequence.npos) {
        eraseDisplay(session, number(sequence));
    } else if (final == 'K' && sequence.find_first_not_of("012") == sequence.npos) {
        const auto mode = number(sequence);
        erase(session, row, mode ? 0 : column, mode == 1 ? column + 1 : columns);
    } else if (final == 'X' && sequence.find_first_not_of("0123456789") == sequence.npos) {
        erase(session, row, column, column + std::min<unsigned>(std::max(number(sequence), 1u), columns));
    } else if ((final == '@' || final == 'P') && sequence.find_first_not_of("0123456789") == sequence.npos) {
        editColumns(session, row, column, std::min<unsigned>(std::max(number(sequence), 1u), columns), final == '@');
    }
    return false;
}

void TerminalGraphics::handleDcs(Terminal& session, std::string_view sequence) {
    const auto header = part(sequence, 'q');
    auto privateColors = privatePalette_ ? still::defaultSixelPalette() : still::SixelPalette{};
    const auto background = data<GhosttyColorRgb>(session.terminal_, GHOSTTY_TERMINAL_DATA_COLOR_BACKGROUND);
    auto image = still::decodeSixel(header, sequence, colorCount_, still::rgb(background),
                                    privatePalette_ ? privateColors : palette_);
    const auto width = image.width, height = image.height;
    if (!image.bgra.empty()) place(session, std::move(image), width, height, true, displayMode_);
}

void TerminalGraphics::handleOsc(Terminal& session, std::string_view sequence, std::unique_lock<Terminal::TerminalMutex>& lock) {
    if (sequence.starts_with("52;")) {
        auto fields = sequence.substr(3);
        if (fields.find(';') == fields.npos) return;
        const auto target = part(fields, ';');
        if (target.size() > 1 || target == "p" || target == "s") return;
        if (fields == "?") {
            session.requestClipboardRead();
        } else {
            // Use libghostty's OSC 52 text decoding. OSC 5522 needs its own transaction replies.
            if (fields.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=")
                != fields.npos) return;
            const auto command = "\x1b]52;c;" + std::string(fields) + "\x1b\\";
            session.osc52Write_ = true;
            feed(session.terminal_, command);
            session.osc52Write_ = false;
        }
        return;
    }
    sequence.remove_prefix(5); // 1337;
    if (sequence == "Capabilities") {
        session.send("\x1b]1337;Capabilities=" + std::string(TerminalGraphicsFeatures) + "\x1b\\",
                     Terminal::InputPriority::Reply);
    } else if (sequence == "ReportCellSize") {
        const auto& size = session.appliedSize_;
        const auto dpi = GetDpiForWindow(session.window_);
        const double scale = dpi ? dpi / 96.0 : 1.0;
        char reply[120];
        const auto length = std::snprintf(reply, sizeof(reply), "\x1b]1337;ReportCellSize=%.3f;%.3f;%.3f\x1b\\",
                                          size.height / scale, size.width / scale, scale);
        if (length > 0 && length < sizeof(reply))
            session.send({reply, static_cast<size_t>(length)}, Terminal::InputPriority::Reply);
    } else if (sequence.starts_with("File=")) {
        transfer_.reset();
        sequence.remove_prefix(5);
        if (sequence.find(':') == sequence.npos) return;
        const auto args = part(sequence, ':');
        inlineImage(session, args, sequence, sequence_, false, lock);
    } else if (sequence.starts_with("MultipartFile=")) {
        sequence.remove_prefix(14);
        if (sequence.size() > 4096) transfer_.reset();
        else transfer_ = Transfer{std::string(sequence), {}};
    } else if (sequence.starts_with("FilePart=")) {
        sequence.remove_prefix(9);
        if (!transfer_) return;
        if (sequence.size() > EncodedLimit - transfer_->payload.size()) transfer_.reset();
        else transfer_->payload.append(sequence);
    } else if (sequence == "FileEnd" && transfer_) {
        auto completed = std::exchange(transfer_, std::nullopt);
        inlineImage(session, completed->options, completed->payload, completed->payload, true, lock);
    }
}

void TerminalGraphics::inlineImage(Terminal& session, std::string_view args, std::string_view payload,
                                   std::string& storage, bool multipart, std::unique_lock<Terminal::TerminalMutex>& lock) {
    std::string_view widthValue, heightValue, name;
    bool display = false, preserve = true, keepCursor = false;
    while (!args.empty()) {
        auto option = part(args, ';');
        const auto key = part(option, '=');
        if (key == "inline") display = option == "1";
        else if (key == "width") widthValue = option;
        else if (key == "height") heightValue = option;
        else if (key == "preserveAspectRatio") preserve = option != "0";
        else if (key == "doNotMoveCursor") keepCursor = option == "1";
        else if (key == "name") name = option;
    }
    if (payload.empty() || payload.size() > EncodedLimit) return;
    if (!display) {
        if (session.download_ || session.stopping_ || session.abortOutput_) return;
        // Bounded CPU-only decode on the output reader. A busy image decoder
        // does not consume the download slot or change the order of the stream.
        std::vector<uint8_t> decoded;
        lock.unlock();
        try {
            decoded = decodeFileParts(payload, multipart, session.stopping_);
        } catch (...) {
            lock.lock();
            throw;
        }
        lock.lock();
        if (decoded.empty() || session.stopping_ || session.abortOutput_) return;
        const auto filename = name.size() <= 1024 ? base64(name) : std::vector<uint8_t>{};
        auto label = widen(still::view({filename.data(), filename.size()}));
        for (auto& c : label) {
            if (c < L' ' || std::wstring_view(L"<>:\"/\\|?*").find(c) != label.npos) c = L'_';
        }
        while (!label.empty() && (label.back() == L'.' || label.back() == L' ')) label.pop_back();
        if (label.empty() || label.size() > 128) label = L"Downloaded file";
        session.download_ = Terminal::Download{std::move(label), std::move(decoded)};
        session.notify();
        return;
    }
    if (session.stopping_ || session.abortOutput_) return;
    const auto size = session.appliedSize_;
    if (!size.width || !size.height) return;
    const auto maxWidth = size.columns * size.width, maxHeight = size.rows * size.height;
    auto pending = std::make_unique<PendingImage>();
    pending->width = dimension(widthValue, size.width, maxWidth);
    pending->height = dimension(heightValue, size.height, maxHeight);
    pending->maxWidth = maxWidth;
    pending->maxHeight = maxHeight;
    pending->preserve = preserve;
    pending->cancelled = std::make_shared<std::atomic_bool>(false);
    const auto header = inlineImageDimensions(payload);
    const auto [headerWidth, headerHeight] = header.width ? inlineSize(*pending, header) : std::pair{0u, 0u};
    const auto width = headerWidth ? headerWidth : pending->width ? pending->width : maxWidth;
    const auto height = headerHeight ? headerHeight : pending->height ? pending->height : maxHeight;
    const auto offset = static_cast<size_t>(payload.data() - storage.data());
    pending->result = startImageJob(session.id_,
        [encoded = std::move(storage), offset, multipart, id = session.id_, cancelled = pending->cancelled] {
            const auto bytes = decodeFileParts(std::string_view(encoded).substr(offset), multipart, *cancelled);
            return still::decodeInlineMedia(bytes, *cancelled, id);
        });
    if (!pending->result.valid()) return;

    if (header.width) {
        pending->width = width;
        pending->height = height;
        pending->preserve = false;
    }
    if (keepCursor) {
        place(session, {}, width, height, false, true, {}, std::move(pending));
    } else {
        // Reserve the requested rows at the protocol position. With automatic
        // height, anchor the image to the grid without scrolling unknown rows.
        const bool automaticHeight = !pending->height;
        const auto advance = pending->width ? (pending->width + size.width - 1) / size.width : 1;
        place(session, {}, width, height, false, automaticHeight, {}, std::move(pending));
        if (automaticHeight) feed(session.terminal_, "\x1b[" + std::to_string(advance) + "C");
    }
}

std::pair<uint32_t, uint32_t> TerminalGraphics::inlineSize(const PendingImage& pending,
                                                          const still::RasterImage& image) {
    auto width = pending.width, height = pending.height;
    const auto scaleWidth = [&](unsigned h) {
        return static_cast<unsigned>(std::max<uint64_t>(1, uint64_t{h} * image.width / image.height));
    };
    const auto scaleHeight = [&](unsigned w) {
        return static_cast<unsigned>(std::max<uint64_t>(1, uint64_t{w} * image.height / image.width));
    };
    if (!width && !height) {
        width = std::min(image.width, pending.maxWidth);
        height = std::min(image.height, pending.maxHeight);
    }
    if (!width) width = std::min(pending.preserve ? scaleWidth(height) : image.width, pending.maxWidth);
    if (!height) height = std::min(pending.preserve ? scaleHeight(width) : image.height, pending.maxHeight);
    if (pending.preserve) {
        if (scaleHeight(width) > height) width = std::min(width, scaleWidth(height));
        else height = std::min(height, scaleHeight(width));
    }
    return {width, height};
}
