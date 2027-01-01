#include "terminal.h"
#include "terminal_vt.h"
#include "terminal_graphics.h"
#include "diagnostics.h"
#include "png.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using still::rgb;
using still::view;

// Image timestamps need sub-tick precision. Retry, warning and synchronized
// output deadlines still use the same GetTickCount64 clock as their producers.
static uint64_t animationTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool TerminalFrameBuilder::initialize() {
    return
        ghostty_render_state_new(nullptr, &snapshot_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_iterator_new(nullptr, &rows_) == GHOSTTY_SUCCESS &&
        ghostty_render_state_row_cells_new(nullptr, &cells_) == GHOSTTY_SUCCESS;
}

bool TerminalFrameBuilder::enableImages() {
    return ghostty_render_state_image_iterator_new(nullptr, &images_) == GHOSTTY_SUCCESS;
}

void TerminalFrameBuilder::release() {
    if (cells_) ghostty_render_state_row_cells_free(cells_);
    if (images_) ghostty_render_state_image_iterator_free(images_);
    if (rows_) ghostty_render_state_row_iterator_free(rows_);
    if (snapshot_) ghostty_render_state_free(snapshot_);
}

GhosttyResult TerminalFrameBuilder::update(GhosttyTerminal vt, bool force) {
    const auto begin = ghostty_render_state_begin_update(snapshot_, vt);
    const auto end = ghostty_render_state_end_update(snapshot_);
    if (begin != GHOSTTY_SUCCESS) return begin;
    if (end != GHOSTTY_SUCCESS || !force) return end;
    const auto dirty = GHOSTTY_RENDER_STATE_DIRTY_FULL;
    return ghostty_render_state_set(snapshot_, GHOSTTY_RENDER_STATE_OPT_DIRTY, &dirty);
}

bool TerminalFrameBuilder::hold(TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette) {
    auto guard = lock();
    if (ghostty_render_state_update(snapshot_, surface.vt) != GHOSTTY_SUCCESS) return false;
    GhosttyKittyGraphics graphics{};
    uint64_t generation = 0;
    ghostty_terminal_get(surface.vt, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics);
    if (graphics) ghostty_kitty_graphics_get(graphics, GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &generation);
    auto images = capture(surface, media, palette, graphics, generation);
    finishImages(images);
    return true;
}

TerminalFrameBuilder::Images TerminalFrameBuilder::capture(TerminalSurface surface, TerminalGraphics& media,
    const TerminalPalette& palette, GhosttyKittyGraphics graphics, uint64_t generation) {
    Images result;
    result.batch = captureImages(surface, media, palette, graphics, generation, result.decodes);
    return result;
}

void TerminalFrameBuilder::finishImages(Images& images) {
    convertImages(images.decodes);
    if (images.batch) snapshotImages_ = std::move(images.batch);
}

std::shared_ptr<const Frame::ImageBatch> TerminalFrameBuilder::captureImages(
    TerminalSurface surface, TerminalGraphics& media, const TerminalPalette& palette, GhosttyKittyGraphics graphics,
    uint64_t storageGeneration, std::vector<ImageDecode>& decodes) {
    if (!images_) return {};
    uint64_t generation = 0;
    std::vector<Frame::Image> inlineImages;
    media.capture(surface, inlineImages);
    uint64_t paletteGeneration = 0;
    std::shared_ptr<std::array<uint32_t, 256>> indexedColors;
    if (media.hasIndexedImages()) {
        std::array<GhosttyColorRgb, 256> current{};
        GhosttyColorRgb foreground{}, background{}, cursor{};
        ghostty_terminal_get(surface.vt, GHOSTTY_TERMINAL_DATA_COLOR_PALETTE, current.data());
        ghostty_terminal_get(surface.vt, GHOSTTY_TERMINAL_DATA_COLOR_FOREGROUND, &foreground);
        ghostty_terminal_get(surface.vt, GHOSTTY_TERMINAL_DATA_COLOR_BACKGROUND, &background);
        if (ghostty_terminal_get(surface.vt, GHOSTTY_TERMINAL_DATA_COLOR_CURSOR, &cursor) != GHOSTTY_SUCCESS)
            cursor = foreground;
        indexedColors = std::make_shared<std::array<uint32_t, 256>>();
        std::ranges::transform(current, indexedColors->begin(), [](auto color) { return rgb(color); });
        auto& colors = *indexedColors;
        colors[248] = rgb(background);
        colors[249] = rgb(foreground);
        colors[250] = palette.selectionBackground;
        colors[251] = palette.selectionForeground;
        colors[252] = rgb(cursor);
        colors[253] = rgb(background);
        colors[254] = rgb(foreground);
        colors[255] = rgb(foreground);
        paletteGeneration = 14695981039346656037ull;
        for (const auto color : colors) paletteGeneration = (paletteGeneration ^ color) * 1099511628211ull;
    }
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_PLACEMENTS_GENERATION, &generation)
        != GHOSTTY_SUCCESS) return {};
    if (generation == (snapshotImages_ ? snapshotImages_->placementsGeneration : 0) &&
        storageGeneration == (snapshotImages_ ? snapshotImages_->storageGeneration : 0) &&
        paletteGeneration == (snapshotImages_ ? snapshotImages_->paletteGeneration : 0)) {
        if (!snapshotImages_ && inlineImages.empty()) return {};
        if (snapshotImages_) {
            const auto& old = snapshotImages_->placements;
            const auto start = std::ranges::find_if(old, &Frame::Image::inlineImage);
            if (std::ranges::equal(start, old.end(), inlineImages.begin(), inlineImages.end())) return {};
        }
    }
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR, &images_)
        != GHOSTTY_SUCCESS) return {};

    std::unordered_map<uint64_t, std::shared_ptr<const Frame::Image::Pixels>> pixels;
    if (snapshotImages_) {
        for (const auto& image : snapshotImages_->placements) {
            if (!image.inlineImage && (paletteGeneration == snapshotImages_->paletteGeneration ||
                                       !media.indexed(image.generation)))
                pixels.try_emplace(image.generation, image.pixels);
        }
    }
    std::vector<Frame::Image> placements;
    std::unordered_set<uint64_t> counted;
    size_t remaining = still::ImageBytesPerSession;
    while (ghostty_render_state_image_iterator_next(images_)) {
        Frame::Image image;
        uint32_t id = 0;
        uint32_t sourceX = 0, sourceY = 0, sourceWidth = 0, sourceHeight = 0;
        const auto get = [this](GhosttyRenderStateImageData key, auto& value) {
            return ghostty_render_state_image_get(images_, key, &value) == GHOSTTY_SUCCESS;
        };
        if (!get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_ID, id) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_GENERATION, image.generation) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_LAYER, image.layer) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_COL, image.column) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_ROW, image.row) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_X, image.offsetX) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_Y, image.offsetY) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_WIDTH, image.width) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_HEIGHT, image.height) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_X, sourceX) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_Y, sourceY) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_WIDTH, sourceWidth) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_HEIGHT, sourceHeight)) continue;
        image.sourceX = static_cast<float>(sourceX);
        image.sourceY = static_cast<float>(sourceY);
        image.sourceWidth = static_cast<float>(sourceWidth);
        image.sourceHeight = static_cast<float>(sourceHeight);

        if (const auto found = pixels.find(image.generation); found != pixels.end()) {
            image.pixels = found->second;
        } else {
            const auto stored = ghostty_kitty_graphics_image(graphics, id);
            if (!stored) continue;
            auto decoded = std::make_shared<Frame::Image::Pixels>();
            GhosttyKittyImageFormat format{};
            GhosttyString raw{};
            if (ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &decoded->width)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &decoded->height)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format)
                    != GHOSTTY_SUCCESS ||
                ghostty_kitty_graphics_image_get(stored, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &raw)
                    != GHOSTTY_SUCCESS) continue;
            const bool gray = format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY ||
                              format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA;
            const bool alpha = format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA ||
                               format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY_ALPHA;
            const size_t channels = (gray ? 1u : 3u) + alpha;
            if (!decoded->width || !decoded->height || decoded->width > 8192 || decoded->height > 8192) continue;
            const auto count = size_t{decoded->width} * decoded->height;
            if (!raw.ptr || raw.len != count * channels || count > remaining / 4) continue;
            decoded->bgra.resize(count * 4);
            std::memcpy(decoded->bgra.data(), raw.ptr, raw.len);
            const bool indexed = indexedColors && media.indexed(image.generation);
            decodes.push_back({decoded, gray, alpha, indexed ? indexedColors : nullptr});
            image.pixels = std::move(decoded);
            pixels.emplace(image.generation, image.pixels);
        }
        if (!counted.contains(image.generation)) {
            if (image.pixels->bgra.size() > remaining) continue;
            remaining -= image.pixels->bgra.size();
            counted.insert(image.generation);
        }
        placements.push_back(std::move(image));
    }
    for (auto& image : inlineImages) placements.push_back(std::move(image));
    return std::make_shared<Frame::ImageBatch>(generation, storageGeneration, std::move(placements), paletteGeneration);
}

void TerminalFrameBuilder::convertImages(const std::vector<ImageDecode>& decodes) {
    for (const auto& decode : decodes) {
        auto& bytes = decode.pixels->bgra;
        const size_t channels = (decode.gray ? 1u : 3u) + decode.alpha;
        // Work backwards so expanding Gray and RGB cannot overwrite unconverted bytes.
        for (size_t i = bytes.size() / 4; i-- > 0;) {
            const auto* source = bytes.data() + i * channels;
            const unsigned opacity = decode.alpha ? source[channels - 1] : 255;
            const auto premultiply = [opacity](uint8_t value) {
                return static_cast<uint8_t>((value * opacity + 127) / 255);
            };
            const auto color = decode.palette ? (*decode.palette)[source[0]] :
                (uint32_t{source[0]} << 16) | (uint32_t{source[decode.gray ? 0 : 1]} << 8) |
                source[decode.gray ? 0 : 2];
            const std::array<uint8_t, 4> pixel{
                premultiply(static_cast<uint8_t>(color)), premultiply(static_cast<uint8_t>(color >> 8)),
                premultiply(static_cast<uint8_t>(color >> 16)), static_cast<uint8_t>(opacity)};
            std::memcpy(bytes.data() + i * 4, pixel.data(), pixel.size());
        }
    }
}

bool TerminalFrameBuilder::publish(Images images, uint32_t selectionForeground, uint32_t selectionBackground,
                                   uint32_t cursorText, bool powerShellPrompt, GhosttyTerminalScrollbar scrollbar,
                                   std::optional<LinkRange> hoveredLink) {
    finishImages(images);
    GhosttyRenderStateColors colors{};
    colors.size = sizeof(colors);
    GhosttyRenderStateCursor cursor{};
    cursor.size = sizeof(cursor);
    uint16_t lines = 0, columns = 0;
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors) != GHOSTTY_SUCCESS ||
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor) != GHOSTTY_SUCCESS ||
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_COLS, &columns) != GHOSTTY_SUCCESS ||
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROWS, &lines) != GHOSTTY_SUCCESS ||
        ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows_) != GHOSTTY_SUCCESS)
        return false;
    struct RowUpdate {
        uint16_t index;
        bool blinking = false;
        uint64_t revision = 0;
        std::vector<Cell> cells;
    };
    std::vector<RowUpdate> updates;
    uint16_t y = 0;
    while (ghostty_render_state_row_iterator_next_dirty(rows_, &y)) {
#ifdef STILL_SMOKE_TESTS
        if (std::exchange(failNextFrame_, false)) return false;
#endif
        if (y >= lines) return false;
        auto& change = updates.emplace_back(RowUpdate{y});
        auto& row = change.cells;
        row.reserve(columns);
        GhosttyRenderStateRowSelection selected{};
        selected.size = sizeof(selected);
        const auto selection = ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected);
        if (selection != GHOSTTY_SUCCESS && selection != GHOSTTY_NO_VALUE) return false;
        if (ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells_) != GHOSTTY_SUCCESS)
            return false;
        while (ghostty_render_state_row_cells_next(cells_)) {
            auto& cell = row.emplace_back();
            cell.foreground = rgb(colors.foreground);
            cell.background = rgb(colors.background);
            GhosttyColorRgb color{};
            const auto foreground = ghostty_render_state_row_cells_get(
                cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &color);
            if (foreground == GHOSTTY_SUCCESS) cell.foreground = rgb(color);
            else if (foreground != GHOSTTY_NO_VALUE) return false;
            const auto background = ghostty_render_state_row_cells_get(
                cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &color);
            if (background == GHOSTTY_SUCCESS) cell.background = rgb(color);
            else if (background != GHOSTTY_NO_VALUE) return false;
            GhosttyStyle style{};
            if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style)
                != GHOSTTY_SUCCESS) return false;
            cell.flags = style.flags;
            cell.underline = static_cast<GhosttySgrUnderline>(GHOSTTY_STYLE_UNDERLINE(style));
            if (cell.flags & GHOSTTY_STYLE_FLAG_INVERSE) std::swap(cell.foreground, cell.background);
            if (selection == GHOSTTY_SUCCESS && row.size() - 1 >= selected.start_x && row.size() - 1 <= selected.end_x) {
                cell.selected = true;
                cell.foreground = selectionForeground;
                cell.background = selectionBackground;
            }
            cell.underlineColor = cell.foreground;
            if (style.underline_color.tag == GHOSTTY_STYLE_COLOR_RGB)
                cell.underlineColor = rgb(style.underline_color.value.rgb);
            if (style.underline_color.tag == GHOSTTY_STYLE_COLOR_PALETTE)
                cell.underlineColor = rgb(colors.palette[style.underline_color.value.palette]);
            GhosttyCell raw{};
            GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
            if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw)
                    != GHOSTTY_SUCCESS ||
                ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) != GHOSTTY_SUCCESS) return false;
            // Older PSReadLine versions use the console's black background for draft text and erasing.
            // Use the terminal background for those cells in semantic shell input.
            if (powerShellPrompt && cell.flags == 0 && style.bg_color.tag == GHOSTTY_STYLE_COLOR_PALETTE &&
                style.bg_color.value.palette == 0 && !cell.selected) {
                GhosttyCellSemanticContent content{};
                if (ghostty_cell_get(raw, GHOSTTY_CELL_DATA_SEMANTIC_CONTENT, &content) == GHOSTTY_SUCCESS &&
                    content == GHOSTTY_CELL_SEMANTIC_INPUT)
                    cell.background = rgb(colors.background);
            }
            cell.width = wide == GHOSTTY_CELL_WIDE_NARROW ? 1 : wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : 0;
            if (!cell.width || (cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE)) continue;
            std::array<uint8_t, 32> shortText;
            GhosttyBuffer text{shortText.data(), shortText.size(), 0};
            auto result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
            if (result == GHOSTTY_OUT_OF_SPACE) {
                std::vector<uint8_t> longText(text.len);
                text = {longText.data(), longText.size(), 0};
                result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
                if (result == GHOSTTY_SUCCESS) cell.text = widen(view({text.ptr, text.len}));
            } else if (result == GHOSTTY_SUCCESS && text.len) {
                // Ghostty returns complete UTF-8 clusters. A single byte is always ASCII.
                if (text.len == 1) cell.text.push_back(static_cast<wchar_t>(text.ptr[0]));
                else cell.text = widen(view({text.ptr, text.len}));
            }
            if (result != GHOSTTY_SUCCESS) return false;
            if (text.len >= 4 && cell.text.starts_with(L"\U0010EEEE")) cell.text.clear();
            change.blinking |= (cell.flags & GHOSTTY_STYLE_FLAG_BLINK) &&
                        (!cell.text.empty() || cell.underline || (cell.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH));
        }
    }
    // A scroll region can move cell contents between existing row identities. Find a short shift
    // from a few sample rows, then confirm each reused row against the previous frame in full.
    const auto matchingRevision = [&](const RowUpdate& change, int from) -> uint64_t {
        if (from < 0 || static_cast<size_t>(from) >= frame_.rows.size() || frame_.rows[from] != change.cells)
            return 0;
        return frame_.rowStates[from].revision;
    };
    size_t changed = 0;
    for (auto& change : updates) {
        change.revision = matchingRevision(change, change.index);
        changed += !change.revision;
    }
    int shift = 0;
    if (frame_.rows.size() == lines && changed > lines / 2 && updates.size() >= 3) {
        constexpr int maxShift = 5;
        constexpr size_t probes = 4;
        size_t best = 1;
        for (int delta = -maxShift; delta <= maxShift; ++delta) {
            if (!delta) continue;
            size_t matches = 0;
            for (size_t i = 1; i <= probes; ++i) {
                const auto& row = updates[updates.size() * i / (probes + 1)];
                matches += !row.revision && matchingRevision(row, row.index + delta) != 0;
            }
            if (matches > best) {
                best = matches;
                shift = delta;
            }
        }
    }
    for (auto& change : updates) {
        if (!change.revision && shift) change.revision = matchingRevision(change, change.index + shift);
        if (!change.revision) change.revision = ++rowRevision_;
    }
    frame_.rows.reserve(lines);
    frame_.rowStates.reserve(lines);
    frame_.rows.resize(lines);
    frame_.rowStates.resize(lines);
    for (auto& change : updates) {
        auto& state = frame_.rowStates[change.index];
        if (state.revision != change.revision) frame_.rows[change.index] = std::move(change.cells);
        state = {change.revision, change.blinking};
    }
    frame_.background = rgb(colors.background);
    frame_.foreground = rgb(colors.foreground);
    frame_.cursorColor = colors.cursor_has_value ? rgb(colors.cursor) : frame_.foreground;
    frame_.cursorText = cursorText;
    frame_.cursor = cursor;
    frame_.scrollbar = scrollbar;
    frame_.hoveredLink = hoveredLink;
    frame_.hasBlinkingText = std::any_of(frame_.rowStates.begin(), frame_.rowStates.end(),
                                         [](const Frame::RowState& row) { return row.blinking; });
    if (frame_.imageBatch != snapshotImages_) frame_.imageBatch = snapshotImages_;
    ghostty_render_state_clean(snapshot_);
    return true;
}

void TerminalFrameBuilder::setHold(bool active, TerminalSurface surface, TerminalGraphics& media,
                                   const TerminalPalette& palette, UINT_PTR id) noexcept {
    if (active && !holdDeadline_) try {
        snapshotBlocked_ = !hold(surface, media, palette);
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id);
        snapshotBlocked_ = true;
    }
    if (!active) {
        holdDeadline_ = 0;
        snapshotBlocked_ = false;
    } else if (!holdDeadline_) {
        holdDeadline_ = GetTickCount64() + 1000;
    }
}

bool TerminalFrameBuilder::releaseExpiredHold(GhosttyTerminal vt, ULONGLONG now) {
    const auto hold = holdDeadline_.load();
    if (hold && now >= hold) {
#ifdef STILL_SMOKE_TESTS
        if (std::exchange(failNextHoldRelease_, false)) return false;
#endif
        GhosttyTerminalModeConfig mode{};
        mode.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
        if (ghostty_terminal_set(vt, GHOSTTY_TERMINAL_OPT_MODE, &mode) != GHOSTTY_SUCCESS)
            return false;
        holdDeadline_ = 0;
        snapshotBlocked_ = false;
    }
    return true;
}

TerminalFrameBuilder::ImageSource TerminalFrameBuilder::advance(GhosttyTerminal vt, TerminalGraphics& media,
                                                                ULONGLONG now) {
    GhosttyKittyGraphics graphics{};
    uint64_t storageGeneration = 0;
    if (images_ &&
        ghostty_terminal_get(vt, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics) == GHOSTTY_SUCCESS) {
        uint64_t next = 0;
        imageDeadline_ = ghostty_kitty_graphics_animation_tick(graphics, now, &next) == GHOSTTY_SUCCESS
            ? std::max<uint64_t>(next, now + 1) : 0;
        ghostty_kitty_graphics_get(graphics, GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &storageGeneration);
    }
    {
        const auto inlineDeadline = media.advance(vt, now);
        if (inlineDeadline && (!imageDeadline_ || inlineDeadline < imageDeadline_))
            imageDeadline_ = inlineDeadline;
    }
    return {graphics, storageGeneration};
}

const Frame& Terminal::frame(std::optional<POINT> hoverCell) {
    frames_.resetHover();
    if (!ready_) return frames_.published();
    const auto now = GetTickCount64();
    if (!frames_.due(now)) return frames_.published();
    auto retry = [&](GhosttyResult result = GHOSTTY_INVALID_VALUE) -> const Frame& {
        diagnose(DiagnosticOperation::Snapshot, DiagnosticDomain::Ghostty, result, id_);
        frames_.retryAt(now + 100);
        return frames_.published();
    };
    try {
        std::unique_lock capture(core_.mutex(), std::defer_lock);
        if (encodingSnapshot_ && !capture.try_lock()) {
            frames_.retryAt(now + 16);
            return frames_.published();
        }
        if (!capture) capture.lock();
        auto snapshotLock = frames_.lock();
        if (!frames_.releaseExpiredHold(core_.vt(), now)) return retry();
        if (frames_.blocked()) return frames_.published();
        const bool update = !frames_.held();
        if (themeRedraw_ && !update) return frames_.published();
        const auto selectionForeground = terminalColors_.selectionForeground;
        const auto selectionBackground = terminalColors_.selectionBackground;
        const auto cursorText = terminalColors_.cursorText;
        TerminalFrameBuilder::ImageSource source;
        if (update) {
            source = frames_.advance(core_.vt(), core_.graphics(), animationTimeMs());
            const auto result = frames_.update(core_.vt(), themeRedraw_);
            if (result != GHOSTTY_SUCCESS) return retry(result);
        }
        if (update) wakeScrollbackCompressionLocked();
        std::optional<LinkRange> hoveredLink;
        if (update && hoverCell) {
            LinkRange range{};
            if (!linkAtLocked(hoverCell->x, hoverCell->y, &range).empty()) hoveredLink = range;
        }
        TerminalFrameBuilder::Images images;
        auto scrollbar = frames_.published().scrollbar;
        if (update) {
            scrollbar = {};
            ghostty_terminal_get(core_.vt(), GHOSTTY_TERMINAL_DATA_SCROLLBAR, &scrollbar);
        }
        if (update) images = frames_.capture(core_.surface(), core_.graphics(), terminalColors_,
                                             source.graphics, source.generation);
        frames_.finishCapture();
        const bool themeRedraw = themeRedraw_;
        capture.unlock();
        const bool powerShellPrompt = !profile_ && config_.shellIntegration &&
            (shell_ == Shell::PowerShell || shell_ == Shell::PowerShell7);
        if (!frames_.publish(std::move(images), selectionForeground, selectionBackground, cursorText,
                             powerShellPrompt, scrollbar, hoveredLink)) return retry();
        if (themeRedraw) {
            // Live configuration is applied by the same UI thread that consumes frames.
            themeRedraw_ = false;
        }
        return frames_.published();
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        frames_.retryAt(now + 100);
        return frames_.published();
    }
}

UINT Terminal::frameDelay() const {
    return frames_.delay(std::max(inputWarningUntil_.load(), replyWarningUntil_.load()));
}

UINT TerminalFrameBuilder::delay(ULONGLONG warning) const {
    const auto now = GetTickCount64();
    UINT delay = 0;
    const auto retry = frameRetry_.load();
    auto hold = holdDeadline_.load();
    if (hold && hold <= now && retry > now) hold = retry;
    ULONGLONG animation = 0;
    if (!hold && imageDeadline_) {
        const auto tick = animationTimeMs();
        animation = now + (imageDeadline_ > tick ? imageDeadline_ - tick : 0);
    }
    if (animation && animation <= now && retry > now) animation = retry;
    for (auto deadline : {hold, retry, animation, warning > now ? warning : 0}) {
        if (!deadline) continue;
        const auto wait = static_cast<UINT>(deadline > now ? deadline - now : 1);
        delay = delay ? std::min(delay, wait) : wait;
    }
    return delay;
}
