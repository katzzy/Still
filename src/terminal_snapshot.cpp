#include "terminal.h"
#include "terminal_graphics.h"
#include "terminal_graphics_util.h"

#include <bit>
#include <cstring>
#include <malloc.h>

namespace {
constexpr std::string_view SnapshotSignature = "StillSnapshot1:" GHOSTTY_EXPECTED_VERSION "\n";
constexpr size_t SnapshotMemoryLimit = 224 * 1024 * 1024;
std::atomic_size_t snapshotBytesUsed{0};
constexpr uint32_t MaxImageDimension = 131072;
constexpr uint32_t MaxPlacements = 4096;
constexpr uint32_t MaxStrips = 65536;
constexpr uint32_t MaxSpans = 262144;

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

}

bool SnapshotCodec::SnapshotMemory::reserve(size_t length) {
    if (!length) return true;
    auto used = snapshotBytesUsed.load(std::memory_order_relaxed);
    do {
        if (length > SnapshotProcessLimit - used) return false;
    } while (!snapshotBytesUsed.compare_exchange_weak(used, used + length, std::memory_order_relaxed));
    bytes_ += length;
    return true;
}

void SnapshotCodec::SnapshotMemory::release(size_t length) {
    if (!length) return;
    bytes_ -= length;
    snapshotBytesUsed.fetch_sub(length, std::memory_order_relaxed);
}

std::optional<SnapshotCodec::SnapshotBuffer> SnapshotCodec::allocateSnapshotBuffer(size_t length) {
    SnapshotBuffer buffer;
    if (length > SnapshotFileLimit || !buffer.memory.reserve(length)) return std::nullopt;
    buffer.bytes.resize(length);
    if (!buffer.memory.reserve(buffer.bytes.capacity() - length)) return std::nullopt;
    return buffer;
}

bool SnapshotCodec::snapshotsAvailable() {
    bool supported = false;
    return ghostty_build_info(GHOSTTY_BUILD_INFO_FEATURE_SNAPSHOT, &supported) == GHOSTTY_SUCCESS && supported;
}

class SnapshotCodec::SnapshotSave {
public:
    SnapshotSave(TerminalMutex& mutex, const std::atomic_bool& stopping)
        : mutex_(mutex), interrupt_(mutex.interrupt()), stopping_(stopping) {}

    bool interrupted() const { return stopping_ || mutex_.interrupt() != interrupt_; }
    size_t size() const { return buffer.bytes.size(); }
    bool append(std::span<const uint8_t> bytes) {
        if (interrupted() || bytes.size() > SnapshotFileLimit - size()) return false;
        const auto length = size() + bytes.size();
        auto& output = buffer.bytes;
        if (length > output.capacity()) {
            const auto old = output.capacity();
            const auto capacity = std::min(SnapshotFileLimit, std::max({length, size_t{65536}, old + old / 2}));
            if (!buffer.memory.reserve(capacity)) return false;
            try {
                output.reserve(capacity);
            } catch (...) {
                buffer.memory.release(capacity);
                throw;
            }
            buffer.memory.release(old);
            if (!buffer.memory.reserve(output.capacity() - capacity)) return false;
        }
        output.insert(output.end(), bytes.begin(), bytes.end());
        return true;
    }
    bool appendNumber(uint32_t value) {
        const std::array<uint8_t, 4> bytes{static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
            static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
        return append(bytes);
    }
    void store(size_t offset, uint32_t value) { storeNumber(buffer.bytes, offset, value); }
    void shrink(size_t length) { buffer.bytes.resize(length); }
    SnapshotBuffer buffer;

private:
    TerminalMutex& mutex_;
    const uint64_t interrupt_;
    const std::atomic_bool& stopping_;
};

bool SnapshotCodec::encode(GhosttyTerminal vt, const TerminalGraphics& graphics, SnapshotSave& output) {
    const auto signature = std::span(reinterpret_cast<const uint8_t*>(SnapshotSignature.data()),
                                     SnapshotSignature.size());
    const GhosttyWriter writer{
        [](void* context, const uint8_t* data, size_t length) noexcept {
            try { return static_cast<SnapshotSave*>(context)->append({data, length}); }
            catch (...) { return false; }
        },
        &output,
    };
    if (output.append(signature) && output.appendNumber(0)) {
        const auto vtStart = output.size();
        if (ghostty_snapshot_encode(vt, writer) == GHOSTTY_SUCCESS && output.size() > vtStart) {
            output.store(SnapshotSignature.size(), static_cast<uint32_t>(output.size() - vtStart));
            if (graphics.saveSnapshotImages(vt, output))
                return true;
        }
    }
    return false;
}

std::optional<Terminal::SnapshotBuffer> Terminal::encodeSnapshot() {
    if (!ready_ || !snapshotsAvailable()) return std::nullopt;
    try {
        for (unsigned attempt = 0; attempt < 4 && !runtime_.stopping(); ++attempt) {
            SnapshotCodec::SnapshotSave output(core_.mutex(), runtime_.stopping());
            {
                std::lock_guard lock(core_.mutex());
                encodingSnapshot_ = true;
                struct Reset {
                    std::atomic_bool& active;
                    ~Reset() { active = false; }
                } reset{encodingSnapshot_};
                if (snapshotLoading() || snapshotIncomplete() || frames_.blocked() ||
                    !core_.graphics().atSnapshotBoundary() ||
                    !still::graphics_protocol::data<bool>(core_.vt(), GHOSTTY_TERMINAL_DATA_VT_GROUND))
                    return std::nullopt;
#ifdef STILL_SMOKE_TESTS
                // Hold the real VT lock until the test has requested both published frames.
                if (resumeSnapshotForTest_.valid() &&
                    resumeSnapshotForTest_.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
                    return std::nullopt;
#endif
                if (SnapshotCodec::encode(core_.vt(), core_.graphics(), output)) return std::move(output.buffer);
            }
            if (!output.interrupted()) return std::nullopt;
            // Give the UI operation that interrupted the writer time to acquire the terminal.
            if (!runtime_.stopping() && attempt < 3) Sleep(25);
        }
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id_);
    }
    return std::nullopt;
}

#ifdef STILL_SMOKE_TESTS
std::vector<uint8_t> Terminal::saveSnapshot() {
    auto snapshot = encodeSnapshot();
    return snapshot ? std::move(snapshot->bytes) : std::vector<uint8_t>{};
}
#endif

bool Terminal::openSnapshot(std::vector<uint8_t> bytes, std::wstring name) {
    SnapshotBuffer buffer;
    if (!buffer.memory.reserve(bytes.capacity())) return false;
    buffer.bytes = std::move(bytes);
    HRESULT status = S_OK;
    return openSnapshot(prepareSnapshot(std::move(buffer), config_.scrollbackCompression, status), std::move(name));
}

SnapshotCodec::PreparedSnapshot SnapshotCodec::prepareSnapshot(SnapshotBuffer buffer, bool compressHistory, HRESULT& status) {
    status = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    const auto& bytes = buffer.bytes;
    if (!snapshotsAvailable() || bytes.size() > SnapshotFileLimit ||
        bytes.size() < SnapshotSignature.size() ||
        !std::equal(SnapshotSignature.begin(), SnapshotSignature.end(), bytes.begin())) return {};
    auto body = std::span<const uint8_t>(bytes).subspan(SnapshotSignature.size());
    uint32_t vtLength = 0;
    if (!takeNumber(body, vtLength) || !vtLength || body.size() < sizeof(uint32_t) ||
        vtLength > body.size() - sizeof(uint32_t)) return {};
    try {
        const auto offset = bytes.size() - body.size();
        auto restore = std::make_unique<SnapshotRestore>(std::move(buffer));
        restore->offset = offset;
        restore->vtEnd = restore->offset + vtLength;
        static const GhosttyAllocatorVtable allocator{
            .alloc = [](void* data, size_t length, uint8_t alignment, uintptr_t) -> void* {
                auto& state = *static_cast<SnapshotRestore*>(data);
                if (!length || alignment >= 32) return nullptr;
                if (length > SnapshotMemoryLimit - state.memory.size() || !state.memory.reserve(length)) {
                    state.budgetExceeded = true;
                    return nullptr;
                }
                auto* memory = _aligned_malloc(length, std::max(sizeof(void*), size_t{1} << alignment));
                if (!memory) {
                    state.memory.release(length);
                    state.budgetExceeded = true;
                }
                return memory;
            },
            .resize = nullptr,
            .remap = nullptr,
            .free = [](void* data, void* memory, size_t length, uint8_t, uintptr_t) {
                _aligned_free(memory);
                static_cast<SnapshotRestore*>(data)->memory.release(length);
            },
            .reserved = {},
        };
        restore->allocator = {restore.get(), &allocator};
        const GhosttyReader reader{
            [](void* data, uint8_t* dest, size_t capacity, size_t* read) {
                auto& state = *static_cast<SnapshotRestore*>(data);
                *read = std::min(capacity, state.vtEnd - state.offset);
                std::memcpy(dest, state.input.bytes.data() + state.offset, *read);
                state.offset += *read;
                return true;
            },
            restore.get(),
        };
        GhosttySnapshotDecoder decoder{};
        const auto reportAllocationFailure = [&] {
            if (restore->budgetExceeded) status = E_OUTOFMEMORY;
        };
        if (ghostty_snapshot_decoder_new(&restore->allocator, &decoder, reader) != GHOSTTY_SUCCESS) {
            reportAllocationFailure();
            return {};
        }
        restore->decoder.reset(decoder);
        const uint64_t imageLimit = still::ImageBytesPerSession;
        if (ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_KITTY_IMAGE_STORAGE_LIMIT,
                                        &imageLimit) != GHOSTTY_SUCCESS) return {};
        if (compressHistory &&
            ghostty_snapshot_decoder_set(decoder, GHOSTTY_SNAPSHOT_DECODER_OPT_COMPRESS_HISTORY,
                                        &compressHistory) != GHOSTTY_SUCCESS) return {};

        GhosttyTerminal decoded{};
        if (ghostty_snapshot_decoder_ready(decoder, &decoded) != GHOSTTY_SUCCESS) {
            reportAllocationFailure();
            return {};
        }
        restore->candidate.reset(decoded);
        using still::graphics_protocol::data;
        const auto cols = data<uint16_t>(decoded, GHOSTTY_TERMINAL_DATA_COLS);
        const auto rows = data<uint16_t>(decoded, GHOSTTY_TERMINAL_DATA_ROWS);
        if (!cols || !rows || cols > 1000 || rows > 1000) return {};
        const auto width = data<uint32_t>(decoded, GHOSTTY_TERMINAL_DATA_WIDTH_PX) / cols;
        const auto height = data<uint32_t>(decoded, GHOSTTY_TERMINAL_DATA_HEIGHT_PX) / rows;
        if (!width || !height || width > 512 || height > 512) return {};
        restore->size = {cols, rows, width, height};
        status = S_OK;
        return restore;
    } catch (const std::bad_alloc&) {
        status = E_OUTOFMEMORY;
        return {};
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, 0);
        return {};
    }
}

bool Terminal::openSnapshot(PreparedSnapshot restore, std::wstring name) {
    if (!restore || !ready_ || readOnly() || runtime_.launched()) return false;
    std::lock_guard lock(core_.mutex());
    core_.replace(restore->candidate.release(), restore->size);
    snapshots_.adopt(std::move(restore), std::move(name));
    runtime_.openSnapshot();
    return true;
}

std::wstring SnapshotCodec::title() const {
    if (loading()) return L"Loading snapshot · " + snapshotName_;
    if (incomplete()) return L"Incomplete snapshot · " + snapshotName_;
    return L"Snapshot · " + snapshotName_;
}

bool SnapshotCodec::advance(GhosttyTerminal vt, TerminalGraphics& graphics, UINT_PTR id) {
    auto& state = *snapshotRestore_;
    if (state.decoder) {
        const auto result = ghostty_snapshot_decoder_next(state.decoder.get());
        if (result == GHOSTTY_SUCCESS) return true;
        state.decoder.reset();
        snapshotIncomplete_ = result != GHOSTTY_NO_VALUE || state.offset != state.vtEnd;
    }
    if (!snapshotIncomplete_) try {
        const auto result = graphics.loadSnapshotImages(vt,
            std::span<const uint8_t>(state.input.bytes).subspan(state.vtEnd));
        if (result == S_FALSE) return true;
        snapshotIncomplete_ = FAILED(result);
    } catch (...) {
        diagnoseException(DiagnosticOperation::Snapshot, id);
        snapshotIncomplete_ = true;
    }
    if (snapshotIncomplete_ && state.budgetExceeded)
        diagnose(DiagnosticOperation::Snapshot, DiagnosticDomain::Win32, ERROR_NOT_ENOUGH_MEMORY, id);
    std::vector<uint8_t>().swap(state.input.bytes);
    state.input.memory.release(state.input.memory.size());
    return false;
}

bool Terminal::loadSnapshotStep() {
    if (!snapshotLoading()) return false;
    std::lock_guard lock(core_.mutex());
    core_.invalidateSearch();
    if (snapshots_.advance(core_.vt(), core_.graphics(), id_)) return true;
    core_.resize(snapshots_.restoreSize());
    return false;
}

bool TerminalGraphics::saveSnapshotImages(GhosttyTerminal terminal, SnapshotCodec::SnapshotSave& bytes) const {
    const auto screen = still::graphics_protocol::screen(terminal);
    const auto countOffset = bytes.size();
    if (!bytes.appendNumber(0)) return false;
    uint32_t count = 0, totalStrips = 0, totalSpans = 0;
    for (const auto& image : placements_) {
        if (image.screen != screen || image.strips.empty() || image.pending || !image.pixels) continue;
        const auto& pixels = *image.pixels;
        if (++count > MaxPlacements) return false;
        for (const auto value : {image.width, image.height, image.cellWidth, image.cellHeight,
                                 uint32_t{image.sixel}, pixels.width, pixels.height})
            if (!bytes.appendNumber(value)) return false;
        if (!bytes.append(pixels.bgra)) return false;
        const auto stripOffset = bytes.size();
        if (!bytes.appendNumber(0)) return false;
        uint32_t strips = 0;
        for (const auto& strip : image.strips) {
            GhosttyPointCoordinate point{};
            if (strip.shown.empty() || ghostty_tracked_grid_ref_point(strip.anchor.get(), GHOSTTY_POINT_TAG_SCREEN,
                                                                      &point) != GHOSTTY_SUCCESS) continue;
            if (++totalStrips > MaxStrips || strip.shown.size() > MaxSpans - totalSpans) return false;
            totalSpans += static_cast<uint32_t>(strip.shown.size());
            ++strips;
            for (const auto value : {uint32_t{point.x}, point.y, strip.y, strip.height,
                                     static_cast<uint32_t>(strip.shown.size())})
                if (!bytes.appendNumber(value)) return false;
            for (const auto& span : strip.shown) {
                if (!bytes.appendNumber(std::bit_cast<uint32_t>(span.left)) ||
                    !bytes.appendNumber(std::bit_cast<uint32_t>(span.right)) ||
                    !bytes.appendNumber(span.source)) return false;
            }
        }
        if (strips) bytes.store(stripOffset, strips);
        else {
            bytes.shrink(stripOffset - pixels.bgra.size() - 7 * sizeof(uint32_t));
            --count;
        }
    }
    bytes.store(countOffset, count);
    return true;
}

HRESULT TerminalGraphics::loadSnapshotImages(GhosttyTerminal terminal, std::span<const uint8_t> input) {
    // Keep pins private until the entire tail validates. A failure drops the local owner.
    auto state = std::move(imageRestore_);
    if (!state) {
        state = std::make_unique<ImageRestore>();
        state->bytes = input;
        if (!takeNumber(state->bytes, state->count) || state->count > MaxPlacements) return E_INVALIDARG;
    }
    auto& bytes = state->bytes;
    const auto screen = still::graphics_protocol::screen(terminal);
    const auto readImage = [&]() -> HRESULT {
        struct SnapshotImage {
            SnapshotCodec::SnapshotMemory memory;
            still::RasterImage pixels;
        };
        auto storage = std::make_shared<SnapshotImage>();
        auto pixels = std::shared_ptr<still::RasterImage>(storage, &storage->pixels);
        Placement image{.id = state->images.size() + 1, .screen = screen, .pixels = pixels, .strips = {}, .frames = {}, .pending = {}};
        uint32_t sixel = 0;
        if (!takeNumber(bytes, image.width) || !takeNumber(bytes, image.height) ||
            !takeNumber(bytes, image.cellWidth) || !takeNumber(bytes, image.cellHeight) ||
            !takeNumber(bytes, sixel) || !takeNumber(bytes, pixels->width) || !takeNumber(bytes, pixels->height) ||
            !image.width || image.width > MaxImageDimension || !image.height || image.height > MaxImageDimension ||
            !image.cellWidth || image.cellWidth > 512 || !image.cellHeight || image.cellHeight > 512 ||
            sixel > 1 || !pixels->width || pixels->width > 8192 || !pixels->height || pixels->height > 8192) return E_INVALIDARG;
        image.sixel = sixel != 0;
        image.bytes = size_t{pixels->width} * pixels->height * 4;
        if (image.bytes > still::ImageBytesPerSession - state->totalPixels || image.bytes > bytes.size()) return E_INVALIDARG;
        if (!storage->memory.reserve(image.bytes)) {
            diagnose(DiagnosticOperation::Snapshot, DiagnosticDomain::Win32, ERROR_NOT_ENOUGH_MEMORY);
            return E_OUTOFMEMORY;
        }
        state->totalPixels += image.bytes;
        pixels->bgra.assign(bytes.begin(), bytes.begin() + image.bytes);
        if (!storage->memory.reserve(pixels->bgra.capacity() - image.bytes)) return E_OUTOFMEMORY;
        bytes = bytes.subspan(image.bytes);
        uint32_t strips = 0;
        if (!takeNumber(bytes, strips) || !strips || strips > MaxStrips - state->totalStrips) return E_INVALIDARG;
        state->totalStrips += strips;
        state->stripsLeft = strips;
        state->images.push_back(std::move(image));
        return S_OK;
    };

    unsigned stripsBudget = 256, spansBudget = 1024;
    const auto pixelsBefore = state->totalPixels;
    while (state->stripsLeft || state->images.size() < state->count) {
        if (!stripsBudget || !spansBudget || state->totalPixels - pixelsBefore >= 1024 * 1024) {
            imageRestore_ = std::move(state);
            return S_FALSE;
        }
        if (!state->stripsLeft) {
            if (const auto result = readImage(); FAILED(result)) return result;
        }
        auto& image = state->images.back();
        if (!state->spansLeft) {
            uint32_t column = 0, line = 0, spans = 0;
            Strip strip{};
            if (!takeNumber(bytes, column) || !takeNumber(bytes, line) || !takeNumber(bytes, strip.y) ||
                !takeNumber(bytes, strip.height) || !takeNumber(bytes, spans) || column >= 1000 ||
                strip.y >= image.height || !strip.height || strip.height > image.height - strip.y ||
                !spans || spans > MaxSpans - state->totalSpans) return E_INVALIDARG;
            state->totalSpans += spans;
            const GhosttyPoint point{.tag = GHOSTTY_POINT_TAG_SCREEN,
                .value = {.coordinate = {static_cast<uint16_t>(column), line}}};
            GhosttyTrackedGridRef anchor{};
            if (ghostty_terminal_grid_ref_track(terminal, point, &anchor) != GHOSTTY_SUCCESS) return E_INVALIDARG;
            strip.anchor.reset(anchor);
            image.strips.push_back(std::move(strip));
            state->spansLeft = spans;
            --stripsBudget;
        }
        auto& strip = image.strips.back();
        while (state->spansLeft && spansBudget) {
            uint32_t rawLeft = 0, rawRight = 0, source = 0;
            if (!takeNumber(bytes, rawLeft) || !takeNumber(bytes, rawRight) ||
                !takeNumber(bytes, source)) return E_INVALIDARG;
            const auto left = std::bit_cast<int32_t>(rawLeft);
            const auto right = std::bit_cast<int32_t>(rawRight);
            if (left < -static_cast<int32_t>(MaxImageDimension) || right > static_cast<int32_t>(MaxImageDimension) ||
                left >= right || source > image.width || static_cast<uint32_t>(right - left) > image.width - source)
                return E_INVALIDARG;
            strip.shown.push_back({left, right, source});
            --state->spansLeft;
            --spansBudget;
        }
        if (!state->spansLeft) --state->stripsLeft;
    }
    if (!bytes.empty()) return E_INVALIDARG;
    placements_ = std::move(state->images);
    placementBytes_ = state->totalPixels;
    nextImage_ = state->count;
    return S_OK;
}
