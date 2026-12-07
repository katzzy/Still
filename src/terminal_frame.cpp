#include "terminal.h"
#include "terminal_vt.h"
#include "diagnostics.h"
#include "png.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

using still::rgb;
using still::view;

void Terminal::captureImages(GhosttyKittyGraphics graphics, uint64_t storageGeneration,
                             std::vector<ImageDecode>& decodes) {
    if (!images_) return;
    uint64_t generation = 0;
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_PLACEMENTS_GENERATION, &generation)
        != GHOSTTY_SUCCESS ||
        (generation == imagePlacementsGeneration_ && storageGeneration == imageStorageGeneration_)) return;
    if (ghostty_render_state_get(snapshot_, GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR, &images_)
        != GHOSTTY_SUCCESS) return;

    std::unordered_map<uint64_t, std::shared_ptr<const Frame::Image::Pixels>> pixels;
    for (const auto& image : snapshotImages_) pixels.try_emplace(image.generation, image.pixels);
    std::vector<Frame::Image> placements;
    std::unordered_set<uint64_t> counted;
    size_t remaining = still::ImageBytesPerSession;
    while (ghostty_render_state_image_iterator_next(images_)) {
        Frame::Image image;
        uint32_t id = 0;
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
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_X, image.sourceX) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_Y, image.sourceY) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_WIDTH, image.sourceWidth) ||
            !get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_HEIGHT, image.sourceHeight)) continue;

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
            decodes.push_back({decoded, gray, alpha});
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
    snapshotImages_ = std::move(placements);
    imagePlacementsGeneration_ = generation;
    imageStorageGeneration_ = storageGeneration;
}

void Terminal::convertImages(const std::vector<ImageDecode>& decodes) {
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
            const std::array<uint8_t, 4> pixel{
                premultiply(source[decode.gray ? 0 : 2]), premultiply(source[decode.gray ? 0 : 1]),
                premultiply(source[0]), static_cast<uint8_t>(opacity)};
            std::memcpy(bytes.data() + i * 4, pixel.data(), pixel.size());
        }
    }
}

const Frame& Terminal::frame() {
    if (!ready_) return frame_;
    const auto now = GetTickCount64();
    if (frameRetry_ > now) return frame_;
    frameRetry_ = 0;
    auto retry = [&](GhosttyResult result = GHOSTTY_INVALID_VALUE) -> const Frame& {
        diagnose(DiagnosticOperation::Snapshot, DiagnosticDomain::Ghostty, result, id_);
        frameRetry_ = now + 100;
        return frame_;
    };
    try {
        std::unique_lock capture(terminalMutex_);
        std::lock_guard snapshotLock(snapshotMutex_);
        const auto hold = holdDeadline_.load();
        if (hold && now >= hold) {
#ifdef STILL_SMOKE_TESTS
            if (std::exchange(failNextHoldRelease_, false)) return retry();
#endif
            GhosttyTerminalModeConfig mode{};
            mode.mode = GHOSTTY_MODE_SYNCHRONIZED_OUTPUT;
            if (ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE, &mode) != GHOSTTY_SUCCESS)
                return retry();
            holdDeadline_ = 0;
            snapshotBlocked_ = false;
        }
        if (snapshotBlocked_) return frame_;
        const bool update = !holdDeadline_;
        GhosttyKittyGraphics graphics{};
        uint64_t storageGeneration = 0;
        if (update && images_ &&
            ghostty_terminal_get(terminal_, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics) == GHOSTTY_SUCCESS)
            ghostty_kitty_graphics_get(graphics, GHOSTTY_KITTY_GRAPHICS_DATA_GENERATION, &storageGeneration);
        const auto begin = update ? ghostty_render_state_begin_update(snapshot_, terminal_) : GHOSTTY_SUCCESS;
        // Pixel buffers belong to the terminal, so keep it locked until those pixels are copied.
        if (!storageGeneration) capture.unlock();
        const auto end = update ? ghostty_render_state_end_update(snapshot_) : GHOSTTY_SUCCESS;
        if (begin != GHOSTTY_SUCCESS || end != GHOSTTY_SUCCESS) return retry(begin != GHOSTTY_SUCCESS ? begin : end);
        std::vector<ImageDecode> decodes;
        if (update) captureImages(capture.owns_lock() ? graphics : nullptr, storageGeneration, decodes);
        if (capture.owns_lock()) capture.unlock();
        convertImages(decodes);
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
            return retry();
        struct RowUpdate {
            uint16_t index;
            bool blinking = false;
            std::vector<Cell> cells;
        };
        std::vector<RowUpdate> updates;
        uint16_t y = 0;
        while (ghostty_render_state_row_iterator_next_dirty(rows_, &y)) {
#ifdef STILL_SMOKE_TESTS
            if (std::exchange(failNextFrame_, false)) return retry();
#endif
            if (y >= lines) return retry();
            auto& change = updates.emplace_back(RowUpdate{y});
            auto& row = change.cells;
            row.reserve(columns);
            GhosttyRenderStateRowSelection selected{};
            selected.size = sizeof(selected);
            const auto selection = ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected);
            if (selection != GHOSTTY_SUCCESS && selection != GHOSTTY_NO_VALUE) return retry();
            if (ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells_) != GHOSTTY_SUCCESS)
                return retry();
            while (ghostty_render_state_row_cells_next(cells_)) {
                auto& cell = row.emplace_back();
                cell.foreground = rgb(colors.foreground);
                cell.background = rgb(colors.background);
                GhosttyColorRgb color{};
                const auto foreground = ghostty_render_state_row_cells_get(
                    cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &color);
                if (foreground == GHOSTTY_SUCCESS) cell.foreground = rgb(color);
                else if (foreground != GHOSTTY_NO_VALUE) return retry();
                const auto background = ghostty_render_state_row_cells_get(
                    cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &color);
                if (background == GHOSTTY_SUCCESS) cell.background = rgb(color);
                else if (background != GHOSTTY_NO_VALUE) return retry();
                GhosttyStyle style{};
                if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style)
                    != GHOSTTY_SUCCESS) return retry();
                cell.flags = style.flags;
                cell.underline = static_cast<GhosttySgrUnderline>(GHOSTTY_STYLE_UNDERLINE(style));
                if (cell.flags & GHOSTTY_STYLE_FLAG_INVERSE) std::swap(cell.foreground, cell.background);
                if (selection == GHOSTTY_SUCCESS && row.size() - 1 >= selected.start_x && row.size() - 1 <= selected.end_x) {
                    cell.selected = true;
                    cell.foreground = 0xffffff;
                    cell.background = 0x405774;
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
                    ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide) != GHOSTTY_SUCCESS) return retry();
                cell.width = wide == GHOSTTY_CELL_WIDE_NARROW ? 1 : wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : 0;
                if (!cell.width || (cell.flags & GHOSTTY_STYLE_FLAG_INVISIBLE)) continue;
                std::array<uint8_t, 32> shortText{};
                GhosttyBuffer text{shortText.data(), shortText.size(), 0};
                auto result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
                if (result == GHOSTTY_OUT_OF_SPACE) {
                    std::vector<uint8_t> longText(text.len);
                    text = {longText.data(), longText.size(), 0};
                    result = ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text);
                    if (result == GHOSTTY_SUCCESS) cell.text = widen(view({text.ptr, text.len}));
                } else if (result == GHOSTTY_SUCCESS) {
                    cell.text = widen(view({text.ptr, text.len}));
                }
                if (result != GHOSTTY_SUCCESS) return retry();
                change.blinking |= (cell.flags & GHOSTTY_STYLE_FLAG_BLINK) &&
                            (!cell.text.empty() || cell.underline || (cell.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH));
            }
        }
        frame_.rows.reserve(lines);
        frame_.rowStates.reserve(lines);
        if (frameImagePlacementsGeneration_ != imagePlacementsGeneration_ ||
            frameImageStorageGeneration_ != imageStorageGeneration_) {
            frame_.images = snapshotImages_;
            frameImagePlacementsGeneration_ = imagePlacementsGeneration_;
            frameImageStorageGeneration_ = imageStorageGeneration_;
        }
        frame_.rows.resize(lines);
        frame_.rowStates.resize(lines);
        if (!updates.empty()) ++rowRevision_;
        for (auto& change : updates) {
            // Ghostty can invalidate more rows than visually changed, for example after a grid resize.
            if (frame_.rows[change.index] == change.cells) continue;
            frame_.rows[change.index] = std::move(change.cells);
            frame_.rowStates[change.index] = {rowRevision_, change.blinking};
        }
        frame_.background = rgb(colors.background);
        frame_.foreground = rgb(colors.foreground);
        frame_.cursorColor = colors.cursor_has_value ? rgb(colors.cursor) : frame_.foreground;
        frame_.cursor = cursor;
        frame_.hasBlinkingText = std::any_of(frame_.rowStates.begin(), frame_.rowStates.end(),
                                             [](const Frame::RowState& row) { return row.blinking; });
        ghostty_render_state_clean(snapshot_);
        return frame_;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        frameRetry_ = now + 100;
        return frame_;
    }
}

UINT Terminal::frameDelay() const {
    const auto now = GetTickCount64();
    UINT delay = 0;
    const auto warning = std::max(inputWarningUntil_.load(), replyWarningUntil_.load());
    const auto retry = frameRetry_.load();
    auto hold = holdDeadline_.load();
    if (hold && hold <= now && retry > now) hold = retry;
    for (auto deadline : {hold, retry, warning > now ? warning : 0}) {
        if (!deadline) continue;
        const auto wait = static_cast<UINT>(deadline > now ? deadline - now : 1);
        delay = delay ? std::min(delay, wait) : wait;
    }
    return delay;
}
