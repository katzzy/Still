#include "terminal_graphics.h"
#include "terminal_graphics_util.h"
#include "terminal_vt.h"

#include <utility>

using namespace still::graphics_protocol;


namespace {

bool point(GhosttyTrackedGridRef anchor, GhosttyPointTag tag, GhosttyPointCoordinate& position) {
    return ghostty_tracked_grid_ref_point(anchor, tag, &position) == GHOSTTY_SUCCESS;
}

}

std::pair<unsigned, unsigned> TerminalGraphics::horizontalBounds(unsigned column, unsigned columns) const {
    // The mirrored DEC margins are reset by the protocol handler and clipped to the current grid.
    if (rightMargin_ && column >= leftMargin_ && column < rightMargin_)
        return {leftMargin_, std::min(rightMargin_, columns)};
    return {0, columns};
}

void TerminalGraphics::place(TerminalSurface surface, still::RasterImage image, uint32_t width, uint32_t height,
                             bool sixel, bool keepCursor, still::AnimatedRaster animation,
                             std::unique_ptr<PendingImage> pending) {
    const auto& size = surface.size;
    if (!size.width || !size.height || !width || !height) return;
    auto terminal = surface.vt;
    const auto x = sixel && displayMode_ ? 0u : data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X);
    const auto y = sixel && displayMode_ ? 0u : data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
    if (x >= size.columns || y >= size.rows) return;
    const auto right = horizontalBounds(x, size.columns).second;
    const auto widthClipped = std::min(width, (right - x) * size.width);
    const auto cursorWidth = pending && !pending->width ? std::min(widthClipped, size.width) : widthClipped;
    prune(terminal);
    auto space = image.bgra.size();
    for (const auto& frame : animation.frames) space += frame.image.bgra.size();
    if (!reserveImages(terminal, space, true)) return;
    Placement placement{.id = ++nextImage_, .screen = screen(terminal), .width = width, .height = height,
                        .cellWidth = size.width, .cellHeight = size.height, .sixel = sixel,
                        .pixels = {}, .strips = {}, .bytes = space, .frames = {}, .pending = std::move(pending)};
    if (!placement.pending) setPlacementPixels(placement, std::move(image), std::move(animation));
    const auto rows = (height + size.height - 1) / size.height;
    const auto bottom = bottomMargin_ && y < bottomMargin_ && y >= topMargin_
        ? std::min<unsigned>(bottomMargin_, size.rows) : size.rows;
    placement.strips.reserve(std::min<unsigned>(rows, bottom));
    for (unsigned i = 0; i < rows; ++i) {
        const auto row = keepCursor ? y + i : data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
        if (row >= bottom) break;
        GhosttyPoint position{};
        position.tag = GHOSTTY_POINT_TAG_ACTIVE;
        position.value.coordinate = {static_cast<uint16_t>(x), row};
        GhosttyTrackedGridRef anchor{};
        if (ghostty_terminal_grid_ref_track(terminal, position, &anchor) == GHOSTTY_SUCCESS) {
            placement.strips.push_back({decltype(Strip::anchor)(anchor), i * size.height,
                                        std::min(size.height, height - i * size.height),
                                        {{0, static_cast<int32_t>(widthClipped), 0}}});
        }
        if (!keepCursor && i + 1 < rows) feed(terminal, "\x1b" "D");
    }
    if (!keepCursor) {
        if (sixel && !cursorRight_) feed(terminal, "\x1b" "D");
        else feed(terminal, "\x1b[" + std::to_string((cursorWidth + size.width - 1) / size.width) + "C");
    }
    if (placement.strips.empty()) return;
    placementBytes_ += placement.bytes;
    placements_.push_back(std::move(placement));
}

void TerminalGraphics::setPlacementPixels(Placement& placement, still::RasterImage image,
                                           still::AnimatedRaster animation) {
    placement.pixels = std::make_shared<still::RasterImage>(std::move(image));
    if (animation.frames.size() <= 1) return;
    placement.loops = animation.loops;
    placement.frames.reserve(animation.frames.size());
    placement.frames.push_back({placement.pixels, animation.frames.front().delay});
    for (size_t i = 1; i < animation.frames.size(); ++i) {
        auto& frame = animation.frames[i];
        placement.frames.push_back({std::make_shared<still::RasterImage>(std::move(frame.image)), frame.delay});
    }
}

void TerminalGraphics::finishInlineImage(Placement& placement, still::AnimatedRaster animation) {
    if (animation.frames.empty()) {
        placement.strips.clear();
        return;
    }
    auto image = std::move(animation.frames.front().image);
    const auto [width, height] = inlineSize(*placement.pending, image);
    placement.width = std::min(width, placement.width);
    placement.height = std::min(height, placement.height);
    std::erase_if(placement.strips, [&](Strip& strip) {
        if (strip.y >= placement.height) return true;
        strip.height = std::min(strip.height, placement.height - strip.y);
        std::erase_if(strip.shown, [&](Strip::Span& span) {
            if (span.source >= placement.width) return true;
            span.right = span.left + std::min(span.right - span.left, static_cast<int32_t>(placement.width - span.source));
            return false;
        });
        return strip.shown.empty();
    });
    if (placement.strips.empty()) return;
    auto space = image.bgra.size();
    for (const auto& frame : animation.frames) space += frame.image.bgra.size();
    setPlacementPixels(placement, std::move(image), std::move(animation));
    placement.bytes = space;
}

void TerminalGraphics::completeInlineImages(GhosttyTerminal terminal) {
    bool changed = false;
    for (auto& placement : placements_) {
        if (!placement.pending ||
            placement.pending->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
        try {
            finishInlineImage(placement, placement.pending->result.get());
            placementBytes_ += placement.bytes;
        } catch (...) {
            placement.strips.clear();
            diagnoseException(DiagnosticOperation::DecodeInlineMedia);
        }
        placement.pending.reset();
        changed = true;
    }
    if (!changed) return;
    prune(terminal);
    if (!placements_.empty()) reserveImages(terminal, 0);
}

void TerminalGraphics::writeText(TerminalSurface surface, std::string_view text) {
    const auto terminal = surface.vt;
    while (!text.empty()) {
        const auto byte = static_cast<uint8_t>(text.front());
        if (byte < 32 || byte == 127) {
            feed(terminal, text.substr(0, 1));
            text.remove_prefix(1);
            continue;
        }
        const auto row = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
        const auto column = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X);
        const auto pending = data<bool>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_PENDING_WRAP);
        const auto [left, right] = horizontalBounds(column, surface.size.columns);
        const bool ascii = byte < 127 && data<bool>(terminal, GHOSTTY_TERMINAL_DATA_VT_GROUND);
        size_t length = 1;
        if (ascii && !pending && column + 1u < right) {
            const auto limit = std::min<size_t>(text.size(), right - column - 1);
            while (length < limit && text[length] >= 32 && text[length] < 127) ++length;
        }
        // A wide glyph at the right edge can leave a spacer behind in a row
        // that is about to scroll. Keep a reference to that row through the write.
        decltype(Strip::anchor) oldRow;
        if (!ascii && column + 1u == right) {
            GhosttyPoint position{};
            position.tag = GHOSTTY_POINT_TAG_ACTIVE;
            position.value.coordinate = {column, row};
            GhosttyTrackedGridRef anchor{};
            if (ghostty_terminal_grid_ref_track(terminal, position, &anchor) == GHOSTTY_SUCCESS)
                oldRow.reset(anchor);
        }
        feed(terminal, text.substr(0, length));
        text.remove_prefix(length);
        if (!data<bool>(terminal, GHOSTTY_TERMINAL_DATA_VT_GROUND)) continue;
        const auto nextRow = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
        const auto nextColumn = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X);
        const auto nextPending = data<bool>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_PENDING_WRAP);
        GhosttyPointCoordinate oldActive{};
        const bool scrolled = oldRow && (!point(oldRow.get(), GHOSTTY_POINT_TAG_ACTIVE, oldActive) || oldActive.y != row);
        const bool wrapped = scrolled || nextRow != row || nextColumn < column ||
            (pending && (ascii || !nextPending));
        if (wrapped) {
            GhosttyPointCoordinate old{};
            if (!pending && oldRow && point(oldRow.get(), GHOSTTY_POINT_TAG_SCREEN, old))
                erase(surface, old.y, old.x, old.x + 1u, GHOSTTY_POINT_TAG_SCREEN);
            erase(surface, nextRow, left, nextColumn + (nextPending || (ascii && nextColumn == left)));
        } else if (nextColumn != column || ascii || (!pending && nextPending)) {
            erase(surface, row, column, nextColumn + (nextPending || (ascii && nextColumn == column)));
        }
    }
}

void TerminalGraphics::erase(TerminalSurface surface, unsigned row, uint32_t firstColumn, uint32_t endColumn,
                             GhosttyPointTag tag) {
    if (firstColumn >= endColumn || placements_.empty()) return;
    const auto terminal = surface.vt;
    const auto active = screen(terminal);
    for (auto& placement : placements_) {
        if (placement.screen != active) continue;
        for (auto& strip : placement.strips) {
            GhosttyPointCoordinate position{};
            if (!point(strip.anchor.get(), tag, position) || position.y != row) continue;
            const auto cell = static_cast<int32_t>(placement.cellWidth);
            const auto first = (static_cast<int32_t>(firstColumn) - position.x) * cell;
            const auto end = (static_cast<int32_t>(endColumn) - position.x) * cell;
            for (size_t i = 0; i < strip.shown.size();) {
                const auto [left, right, source] = strip.shown[i];
                if (left >= end || right <= first) {
                    ++i;
                    continue;
                }
                if (left < first && right > end) {
                    strip.shown[i].right = first;
                    strip.shown.insert(strip.shown.begin() + i + 1, {end, right, source + (end - left)});
                    break;
                }
                if (left < first) strip.shown[i++].right = first;
                else if (right > end) strip.shown[i++] = {end, right, source + (end - left)};
                else strip.shown.erase(strip.shown.begin() + i);
            }
        }
    }
}

void TerminalGraphics::editColumns(TerminalSurface surface, unsigned row, unsigned column, unsigned count, bool insert) {
    const auto columns = surface.size.columns;
    const auto rightMargin = horizontalBounds(column, columns).second;
    if (column >= rightMargin) return;
    count = std::min(count, rightMargin - column);
    if (!insert) erase(surface, row, column, column + count);
    const auto active = screen(surface.vt);
    for (auto& image : placements_) {
        if (image.screen != active) continue;
        const auto cell = static_cast<int32_t>(image.cellWidth);
        const auto shift = static_cast<int32_t>(count) * cell * (insert ? 1 : -1);
        for (auto& strip : image.strips) {
            GhosttyPointCoordinate position{};
            if (!point(strip.anchor.get(), GHOSTTY_POINT_TAG_ACTIVE, position) || position.y != row) continue;
            const auto origin = position.x * cell;
            const auto start = static_cast<int32_t>(column + (insert ? 0 : count)) * cell - origin;
            const auto stop = static_cast<int32_t>(rightMargin) * cell - origin;
            std::vector<Strip::Span> adjusted;
            for (const auto [left, right, source] : strip.shown) {
                if (left < start) adjusted.push_back({left, std::min(right, start), source});
                const auto movingLeft = std::max(left, start);
                const auto movingRight = std::min({right, stop, stop - shift});
                if (movingLeft < movingRight) {
                    adjusted.push_back({movingLeft + shift, movingRight + shift, source + (movingLeft - left)});
                }
                if (right > stop) {
                    const auto staticLeft = std::max(left, stop);
                    adjusted.push_back({staticLeft, right, source + (staticLeft - left)});
                }
            }
            strip.shown = std::move(adjusted);
        }
    }
}

void TerminalGraphics::eraseDisplay(TerminalSurface surface, unsigned mode) {
    auto terminal = surface.vt;
    const auto cursorRow = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_Y);
    const auto cursorCol = data<uint16_t>(terminal, GHOSTTY_TERMINAL_DATA_CURSOR_X);
    const auto& size = surface.size;
    if (mode == 3) return; // Grid references expire when the history is removed.
    for (unsigned row = 0; row < size.rows; ++row) {
        if ((mode == 0 && row < cursorRow) || (mode == 1 && row > cursorRow)) continue;
        erase(surface, row, mode == 0 && row == cursorRow ? cursorCol : 0,
              mode == 1 && row == cursorRow ? cursorCol + 1 : size.columns);
    }
}

void TerminalGraphics::clearScreen(GhosttyTerminal terminal) {
    const auto active = screen(terminal);
    for (auto& placement : placements_) {
        if (placement.screen != active) continue;
        std::erase_if(placement.strips, [&](const Strip& strip) {
            GhosttyPointCoordinate position{};
            return point(strip.anchor.get(), GHOSTTY_POINT_TAG_ACTIVE, position);
        });
    }
    prune(terminal);
}

void TerminalGraphics::prune(GhosttyTerminal terminal) {
    const auto active = screen(terminal);
    std::erase_if(placements_, [&](Placement& placement) {
        if (placement.screen != active) return false;
        std::erase_if(placement.strips, [&](const Strip& strip) {
            return strip.shown.empty() || !ghostty_tracked_grid_ref_has_value(strip.anchor.get());
        });
        if (!placement.strips.empty()) return false;
        placementBytes_ -= placement.bytes;
        return true;
    });
}

bool TerminalGraphics::reserveImages(GhosttyTerminal terminal, size_t requestedBytes, bool adding) {
    constexpr size_t MaxPlacements = 256;
    constexpr auto StoredImageBudget = 2 * still::ImageBytesPerSession;
    GhosttyTerminalMemoryUsage usage{};
    usage.size = sizeof(usage);
    ghostty_terminal_get(terminal, GHOSTTY_TERMINAL_DATA_MEMORY_USAGE, &usage);
    const auto kitty = usage.primary_image_bytes + usage.alternate_image_bytes;
    const auto fits = [&] {
        return placements_.size() + adding <= MaxPlacements &&
               placementBytes_ + requestedBytes <= still::ImageBytesPerSession &&
               placementBytes_ + requestedBytes + kitty <= StoredImageBudget;
    };
    while (!placements_.empty() && !fits()) {
        placementBytes_ -= placements_.front().bytes;
        placements_.pop_front();
    }
    return fits();
}

uint64_t TerminalGraphics::advance(GhosttyTerminal terminal, uint64_t now) {
    completeInlineImages(terminal);
    uint64_t deadline = 0;
    const auto active = screen(terminal);
    for (auto& placement : placements_) {
        if (placement.pending) {
            if (!deadline || deadline > now + 16) deadline = now + 16;
            continue;
        }
        if (placement.screen != active || placement.frames.empty()) continue;
        if (placement.deadline && now >= placement.deadline) {
            if (placement.current + 1 < placement.frames.size()) ++placement.current;
            else if (placement.loops != 1) {
                placement.current = 0;
                if (placement.loops) --placement.loops;
            } else {
                placement.frames.clear();
                placementBytes_ -= placement.bytes - placement.pixels->bgra.size();
                placement.bytes = placement.pixels->bgra.size();
                continue;
            }
            placement.pixels = placement.frames[placement.current].pixels;
        }
        if (placement.deadline <= now) {
            const auto delay = placement.frames[placement.current].delay;
            // Preserve the media timeline across small scheduling delays.
            placement.deadline += delay;
            if (placement.deadline <= now) placement.deadline = now + delay;
        }
        if (!deadline || placement.deadline < deadline) deadline = placement.deadline;
    }
    return deadline;
}

void TerminalGraphics::capture(TerminalSurface surface, std::vector<Frame::Image>& images) {
    const auto terminal = surface.vt;
    const auto active = screen(terminal);
    const auto& size = surface.size;
    const auto source = [](uint32_t offset, uint32_t target, uint32_t pixels) {
        return static_cast<float>(uint64_t{offset} * pixels) / static_cast<float>(target);
    };
    prune(terminal);
    if (!placements_.empty()) reserveImages(terminal, 0);
    for (const auto& placement : placements_) {
        if (placement.screen != active || !placement.pixels || placement.pending) continue;
        const auto& pixels = placement.pixels;
        for (const auto& strip : placement.strips) {
            GhosttyPointCoordinate position{};
            if (!point(strip.anchor.get(), GHOSTTY_POINT_TAG_VIEWPORT, position)) continue;
            const auto sy = source(strip.y, placement.height, pixels->height);
            const auto bottom = source(strip.y + strip.height, placement.height, pixels->height);
            for (const auto [left, right, x] : strip.shown) {
                const auto sx = source(x, placement.width, pixels->width);
                const auto end = source(x + (right - left), placement.width, pixels->width);
                const auto offset = static_cast<int32_t>(int64_t{left} * size.width / placement.cellWidth);
                const auto cellWidth = static_cast<int32_t>(size.width);
                if (!cellWidth) continue;
                const auto shift = offset < 0 ? (offset - cellWidth + 1) / cellWidth : offset / cellWidth;
                Frame::Image image;
                image.generation = placement.id;
                image.inlineImage = true;
                image.layer = placement.sixel ? GHOSTTY_IMAGE_LAYER_ABOVE_TEXT : GHOSTTY_IMAGE_LAYER_BELOW_TEXT;
                image.column = position.x + shift;
                image.row = position.y;
                image.offsetX = offset - shift * cellWidth;
                image.width = std::max(1u, static_cast<uint32_t>(uint64_t{static_cast<uint32_t>(right - left)} *
                                                                      size.width / placement.cellWidth));
                image.height = std::max(1u, static_cast<uint32_t>(uint64_t{strip.height} *
                                                                       size.height / placement.cellHeight));
                image.sourceX = sx;
                image.sourceY = sy;
                image.sourceWidth = end - sx;
                image.sourceHeight = bottom - sy;
                image.pixels = pixels;
                images.push_back(std::move(image));
            }
        }
    }
}
