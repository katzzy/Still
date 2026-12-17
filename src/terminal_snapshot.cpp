#include "terminal.h"
#include "terminal_graphics.h"
#include "terminal_graphics_util.h"

#include <bit>
#include <cstring>
#include <malloc.h>

namespace {
constexpr std::string_view SnapshotSignature = "StillSnapshot1:" GHOSTTY_EXPECTED_VERSION "\n";
constexpr size_t SnapshotMemoryLimit = 224 * 1024 * 1024;
constexpr uint32_t MaxImageDimension = 131072;
constexpr uint32_t MaxPlacements = 4096;
constexpr uint32_t MaxStrips = 65536;
constexpr uint32_t MaxSpans = 262144;

void appendNumber(std::vector<uint8_t>& bytes, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<uint8_t>(value >> shift));
}

bool takeNumber(std::span<const uint8_t>& bytes, uint32_t& value) {
    if (bytes.size() < sizeof(value)) return false;
    value = 0;
    for (unsigned index = 0; index < sizeof(value); ++index)
        value |= uint32_t{bytes[index]} << (index * 8);
    bytes = bytes.subspan(sizeof(value));
    return true;
}

void storeNumber(std::vector<uint8_t>& bytes, size_t offset, uint32_t value) {
    for (unsigned index = 0; index < sizeof(value); ++index)
        bytes[offset + index] = static_cast<uint8_t>(value >> (index * 8));
}

const GhosttyAllocatorVtable SnapshotAllocator{
    .alloc = [](void* data, size_t length, uint8_t alignment, uintptr_t) -> void* {
        auto& used = *static_cast<size_t*>(data);
        if (!length || length > SnapshotMemoryLimit - used || alignment >= 32) return nullptr;
        auto* memory = _aligned_malloc(length, std::max(sizeof(void*), size_t{1} << alignment));
        if (memory) used += length;
        return memory;
    },
    .resize = nullptr,
    .remap = nullptr,
    .free = [](void* data, void* memory, size_t length, uint8_t, uintptr_t) {
        _aligned_free(memory);
        *static_cast<size_t*>(data) -= length;
    },
    .reserved = {},
};
}

bool Terminal::snapshotsAvailable() {
    bool supported = false;
    return ghostty_build_info(GHOSTTY_BUILD_INFO_FEATURE_SNAPSHOT, &supported) == GHOSTTY_SUCCESS && supported;
}

std::vector<uint8_t> Terminal::saveSnapshot() {
    if (!ready_ || !snapshotsAvailable()) return {};
    std::lock_guard lock(terminalMutex_);
    if (snapshotLoading() || snapshotIncomplete_ || snapshotBlocked_ || !terminalGraphics_->atSnapshotBoundary() ||
        !still::graphics_protocol::data<bool>(terminal_, GHOSTTY_TERMINAL_DATA_VT_GROUND)) return {};
    try {
        std::vector<uint8_t> bytes(SnapshotSignature.begin(), SnapshotSignature.end());
        appendNumber(bytes, 0);
        const auto vtStart = bytes.size();
        size_t length = 0;
        if (ghostty_snapshot_encode_buf(terminal_, nullptr, 0, &length) != GHOSTTY_OUT_OF_SPACE ||
            !length || length > SnapshotFileLimit - vtStart) return {};
        bytes.resize(vtStart + length);
        size_t written = 0;
        if (ghostty_snapshot_encode_buf(terminal_, bytes.data() + vtStart, length, &written) != GHOSTTY_SUCCESS ||
            written != length) return {};
        storeNumber(bytes, SnapshotSignature.size(), static_cast<uint32_t>(length));
        if (!terminalGraphics_->saveSnapshotImages(terminal_, bytes)) return {};
        return bytes;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        return {};
    }
}

bool Terminal::openSnapshot(std::vector<uint8_t> bytes, std::wstring name) {
    if (!ready_ || readOnly_ || worker_.joinable() || !snapshotsAvailable() || bytes.size() > SnapshotFileLimit ||
        bytes.size() < SnapshotSignature.size() ||
        !std::equal(SnapshotSignature.begin(), SnapshotSignature.end(), bytes.begin())) return false;
    std::lock_guard lock(terminalMutex_);
    auto body = std::span<const uint8_t>(bytes).subspan(SnapshotSignature.size());
    uint32_t vtLength = 0;
    if (!takeNumber(body, vtLength) || !vtLength || body.size() < sizeof(uint32_t) ||
        vtLength > body.size() - sizeof(uint32_t)) return false;
    try {
        auto restore = std::make_unique<SnapshotRestore>();
        restore->offset = bytes.size() - body.size();
        restore->vtEnd = restore->offset + vtLength;
        restore->bytes = std::move(bytes);
        restore->allocator = {&restore->memoryUsed, &SnapshotAllocator};
        const GhosttyReader reader{
            [](void* data, uint8_t* dest, size_t capacity, size_t* read) {
                auto& state = *static_cast<SnapshotRestore*>(data);
                *read = std::min(capacity, state.vtEnd - state.offset);
                std::memcpy(dest, state.bytes.data() + state.offset, *read);
                state.offset += *read;
                return true;
            },
            restore.get(),
        };
        GhosttySnapshotDecoder decoder{};
        if (ghostty_snapshot_decoder_new(&restore->allocator, &decoder, reader) != GHOSTTY_SUCCESS) return false;
        restore->decoder.reset(decoder);
        const uint64_t imageLimit = still::ImageBytesPerSession;
        if (ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_KITTY_IMAGE_STORAGE_LIMIT,
                                        &imageLimit) != GHOSTTY_SUCCESS) return false;
        if (config_.scrollbackCompression &&
            ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_COMPRESS_HISTORY,
                                        &config_.scrollbackCompression) != GHOSTTY_SUCCESS) return false;

        GhosttyTerminal decoded{};
        if (ghostty_snapshot_decoder_ready(decoder, &decoded) != GHOSTTY_SUCCESS) return false;
        std::unique_ptr<std::remove_pointer_t<GhosttyTerminal>, decltype(&ghostty_terminal_free)>
            candidate(decoded, ghostty_terminal_free);
        using still::graphics_protocol::data;
        const auto cols = data<uint16_t>(decoded, GHOSTTY_TERMINAL_DATA_COLS);
        const auto rows = data<uint16_t>(decoded, GHOSTTY_TERMINAL_DATA_ROWS);
        if (!cols || !rows || cols > 1000 || rows > 1000) {
            restore->decoder.reset();
            return false;
        }
        const auto width = data<uint32_t>(decoded, GHOSTTY_TERMINAL_DATA_WIDTH_PX) / cols;
        const auto height = data<uint32_t>(decoded, GHOSTTY_TERMINAL_DATA_HEIGHT_PX) / rows;
        if (!width || !height || width > 512 || height > 512) {
            restore->decoder.reset();
            return false;
        }
        // The pane takes ownership of the decoder, its allocator, and the restored terminal together.
        if (commandCell_) ghostty_tracked_grid_ref_free(std::exchange(commandCell_, nullptr));
        if (search_) ghostty_search_free(std::exchange(search_, nullptr));
        ghostty_selection_gesture_reset(selectionGesture_, terminal_);
        ghostty_terminal_free(terminal_);
        releaseScrollbackReservation();
        terminal_ = candidate.release();
        snapshotRestore_ = std::move(restore);
        appliedSize_ = desiredSize_ = {cols, rows, width, height};
        ++gridGeneration_;
        snapshotName_ = std::move(name);
        status_.clear();
        readOnly_ = true;
        done_ = true;
        return true;
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        return false;
    }
}

bool Terminal::loadSnapshotStep() {
    if (!snapshotLoading()) return false;
    std::lock_guard lock(terminalMutex_);
    auto& state = *snapshotRestore_;
    const auto result = ghostty_snapshot_decoder_next(state.decoder.get());
    searchNeedsFeed_ = true;
    if (result == GHOSTTY_SUCCESS) return true;
    state.decoder.reset();
    snapshotIncomplete_ = result != GHOSTTY_NO_VALUE || state.offset != state.vtEnd;
    if (!snapshotIncomplete_) try {
        snapshotIncomplete_ = !terminalGraphics_->loadSnapshotImages(terminal_,
            std::span<const uint8_t>(state.bytes).subspan(state.vtEnd));
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
        snapshotIncomplete_ = true;
    }
    std::vector<uint8_t>().swap(state.bytes);
    const auto next = desiredSize_;
    if (next != appliedSize_ && ghostty_terminal_resize(terminal_, next.columns, next.rows, next.width, next.height)
            == GHOSTTY_SUCCESS) {
        appliedSize_ = next;
        ++gridGeneration_;
    }
    return false;
}

bool TerminalGraphics::saveSnapshotImages(GhosttyTerminal terminal, std::vector<uint8_t>& bytes) const {
    const auto screen = still::graphics_protocol::screen(terminal);
    const auto countOffset = bytes.size();
    if (Terminal::SnapshotFileLimit - bytes.size() < sizeof(uint32_t)) return false;
    appendNumber(bytes, 0);
    uint32_t count = 0, totalStrips = 0, totalSpans = 0;
    for (const auto& image : placements_) {
        if (image.screen != screen || image.strips.empty()) continue;
        const auto& pixels = *image.pixels;
        if (++count > MaxPlacements || bytes.size() + pixels.bgra.size() + 8 * sizeof(uint32_t) >
            Terminal::SnapshotFileLimit) return false;
        for (const auto value : {image.width, image.height, image.cellWidth, image.cellHeight,
                                 uint32_t{image.sixel}, pixels.width, pixels.height})
            appendNumber(bytes, value);
        bytes.insert(bytes.end(), pixels.bgra.begin(), pixels.bgra.end());
        const auto stripOffset = bytes.size();
        appendNumber(bytes, 0);
        uint32_t strips = 0;
        for (const auto& strip : image.strips) {
            GhosttyPointCoordinate point{};
            if (strip.shown.empty() || ghostty_tracked_grid_ref_point(strip.anchor.get(), GHOSTTY_POINT_TAG_SCREEN,
                                                                      &point) != GHOSTTY_SUCCESS) continue;
            if (++totalStrips > MaxStrips || strip.shown.size() > MaxSpans - totalSpans ||
                bytes.size() + (5 + 3 * strip.shown.size()) * sizeof(uint32_t) > Terminal::SnapshotFileLimit) return false;
            totalSpans += static_cast<uint32_t>(strip.shown.size());
            ++strips;
            for (const auto value : {uint32_t{point.x}, point.y, strip.y, strip.height,
                                     static_cast<uint32_t>(strip.shown.size())})
                appendNumber(bytes, value);
            for (const auto& span : strip.shown) {
                appendNumber(bytes, std::bit_cast<uint32_t>(span.left));
                appendNumber(bytes, std::bit_cast<uint32_t>(span.right));
                appendNumber(bytes, span.source);
            }
        }
        if (strips) storeNumber(bytes, stripOffset, strips);
        else {
            bytes.resize(stripOffset - pixels.bgra.size() - 7 * sizeof(uint32_t));
            --count;
        }
    }
    storeNumber(bytes, countOffset, count);
    return true;
}

bool TerminalGraphics::loadSnapshotImages(GhosttyTerminal terminal, std::span<const uint8_t> bytes) {
    const auto screen = still::graphics_protocol::screen(terminal);
    uint32_t count = 0, totalStrips = 0, totalSpans = 0;
    size_t totalPixels = 0;
    if (!takeNumber(bytes, count) || count > MaxPlacements) return false;
    std::deque<Placement> restored;
    for (uint32_t item = 0; item < count; ++item) {
        auto pixels = std::make_shared<still::RasterImage>();
        Placement image{.id = uint64_t{item} + 1, .screen = screen, .pixels = pixels, .strips = {}, .frames = {}};
        uint32_t sixel = 0;
        if (!takeNumber(bytes, image.width) || !takeNumber(bytes, image.height) ||
            !takeNumber(bytes, image.cellWidth) || !takeNumber(bytes, image.cellHeight) ||
            !takeNumber(bytes, sixel) || !takeNumber(bytes, pixels->width) || !takeNumber(bytes, pixels->height) ||
            !image.width || image.width > MaxImageDimension || !image.height || image.height > MaxImageDimension ||
            !image.cellWidth || image.cellWidth > 512 || !image.cellHeight || image.cellHeight > 512 ||
            sixel > 1 || !pixels->width || pixels->width > 8192 || !pixels->height || pixels->height > 8192) return false;
        image.sixel = sixel != 0;
        image.bytes = size_t{pixels->width} * pixels->height * 4;
        if (image.bytes > still::ImageBytesPerSession - totalPixels || image.bytes > bytes.size()) return false;
        totalPixels += image.bytes;
        pixels->bgra.assign(bytes.begin(), bytes.begin() + image.bytes);
        bytes = bytes.subspan(image.bytes);
        uint32_t strips = 0;
        if (!takeNumber(bytes, strips) || !strips || strips > MaxStrips - totalStrips) return false;
        totalStrips += strips;
        for (uint32_t row = 0; row < strips; ++row) {
            uint32_t column = 0, line = 0, spans = 0;
            Strip strip{};
            if (!takeNumber(bytes, column) || !takeNumber(bytes, line) || !takeNumber(bytes, strip.y) ||
                !takeNumber(bytes, strip.height) || !takeNumber(bytes, spans) || column >= 1000 ||
                strip.y >= image.height || !strip.height || strip.height > image.height - strip.y ||
                !spans || spans > MaxSpans - totalSpans) return false;
            totalSpans += spans;
            const GhosttyPoint point{.tag = GHOSTTY_POINT_TAG_SCREEN,
                .value = {.coordinate = {static_cast<uint16_t>(column), line}}};
            GhosttyTrackedGridRef anchor{};
            if (ghostty_terminal_grid_ref_track(terminal, point, &anchor) != GHOSTTY_SUCCESS) return false;
            strip.anchor.reset(anchor);
            for (uint32_t segment = 0; segment < spans; ++segment) {
                uint32_t rawLeft = 0, rawRight = 0, source = 0;
                if (!takeNumber(bytes, rawLeft) || !takeNumber(bytes, rawRight) ||
                    !takeNumber(bytes, source)) return false;
                const auto left = std::bit_cast<int32_t>(rawLeft);
                const auto right = std::bit_cast<int32_t>(rawRight);
                if (left < -static_cast<int32_t>(MaxImageDimension) || right > static_cast<int32_t>(MaxImageDimension) ||
                    left >= right || source > image.width || static_cast<uint32_t>(right - left) > image.width - source)
                    return false;
                strip.shown.push_back({left, right, source});
            }
            image.strips.push_back(std::move(strip));
        }
        restored.push_back(std::move(image));
    }
    if (!bytes.empty()) return false;
    placements_ = std::move(restored);
    placementBytes_ = totalPixels;
    nextImage_ = count;
    return true;
}
