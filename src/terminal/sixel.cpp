#include "sixel.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>

namespace still {
namespace {

struct Parameters {
    std::array<unsigned, 5> values{};
    unsigned count = 0;
    bool valid = true;
};

Parameters parameters(std::string_view& input) {
    Parameters result;
    for (;;) {
        if (result.count == result.values.size()) {
            result.valid = false;
            break;
        }
        const auto next = input.find_first_not_of("0123456789");
        const auto value = input.substr(0, next);
        if (!value.empty() &&
            std::from_chars(value.data(), value.data() + value.size(), result.values[result.count]).ec != std::errc{}) {
            result.valid = false;
            break;
        }
        ++result.count;
        input.remove_prefix(value.size());
        if (input.empty() || input.front() != ';') break;
        input.remove_prefix(1);
    }
    return result;
}

uint32_t paletteColor(const Parameters& p) {
    const auto rgb = [](unsigned r, unsigned g, unsigned b) { return (r << 16) | (g << 8) | b; };
    const auto percent = [](unsigned value) { return (std::min(value, 100u) * 255 + 50) / 100; };
    if (p.values[1] == 2) return rgb(percent(p.values[2]), percent(p.values[3]), percent(p.values[4]));

    const unsigned hue = (p.values[2] % 360 + 240) % 360;
    const double light = std::min(p.values[3], 100u) / 100.0;
    const double saturation = std::min(p.values[4], 100u) / 100.0;
    const double chroma = (1.0 - std::abs(2.0 * light - 1.0)) * saturation;
    const auto channel = [&](double offset) {
        const double part = std::fmod(hue / 30.0 + offset, 12.0);
        const double value = light - chroma / 2 * std::max(-1.0, std::min({part - 3, 9 - part, 1.0}));
        return static_cast<unsigned>(std::lround(value * 255));
    };
    return rgb(channel(0), channel(8), channel(4));
}

struct Raster {
    unsigned numerator = 1, denominator = 1;
    unsigned width = 0, height = 0;
};

template<typename Paint>
bool readSixels(std::string_view input, Raster& raster, unsigned colorCount, SixelPalette& palette, Paint paint) {
    unsigned x = 0, y = 0, selected = std::min(15u, colorCount - 1);
    size_t work = 0;
    while (!input.empty()) {
        const char command = input.front();
        input.remove_prefix(1);
        unsigned repeat = 1;
        unsigned pattern = 0;
        if (command == '-' || command == '$') {
            x = 0;
            if (command == '-') y += 6;
            if (y > SixelMaxDimension) return false;
            continue;
        }
        if (command == '#' || command == '"') {
            const auto p = parameters(input);
            if (!p.valid) return false;
            if (command == '#') {
                selected = p.values[0] % colorCount;
                if (p.count == 5 && (p.values[1] == 1 || p.values[1] == 2)) palette[selected] = paletteColor(p);
            } else {
                if (p.values[0] && p.values[1]) {
                    raster.numerator = p.values[0];
                    raster.denominator = p.values[1];
                }
                raster.width = std::max(raster.width, p.values[2]);
                raster.height = std::max(raster.height, p.values[3]);
                if (raster.width > SixelMaxDimension || raster.height > SixelMaxDimension) return false;
            }
            continue;
        }
        if (command == '!') {
            const auto p = parameters(input);
            if (!p.valid || p.count != 1 || input.empty() || input.front() < '?' || input.front() > '~') return false;
            repeat = std::max(1u, p.values[0]);
            pattern = static_cast<unsigned>(input.front() - '?');
            input.remove_prefix(1);
        } else if (command >= '?' && command <= '~') {
            pattern = static_cast<unsigned>(command - '?');
        } else continue;

        const auto height = static_cast<unsigned>(std::bit_width(pattern));
        if (repeat > SixelMaxDimension - x || height > SixelMaxDimension - y) return false;
        work += size_t{repeat} * std::popcount(pattern);
        if (work > 8 * ImageBytesPerSession) return false;
        if (pattern) {
            raster.height = std::max(raster.height, y + height);
            paint(x, y, repeat, pattern, selected);
        }
        x += repeat;
        raster.width = std::max(raster.width, x);
    }
    return true;
}

}

SixelPalette defaultSixelPalette() {
    SixelPalette palette{0x000000, 0x3333cc, 0xcc2121, 0x33cc33, 0xcc33cc, 0x33cccc, 0xcccc33, 0x878787,
                         0x424242, 0x545499, 0x994242, 0x549954, 0x995499, 0x549999, 0x999954, 0xcccccc};
    constexpr std::array<unsigned, 6> levels{0, 95, 135, 175, 215, 255};
    for (unsigned i = 16; i < 232; ++i) {
        const auto n = i - 16;
        palette[i] = (levels[n / 36] << 16) | (levels[n / 6 % 6] << 8) | levels[n % 6];
    }
    for (unsigned i = 232; i < palette.size(); ++i) palette[i] = (8 + (i - 232) * 10) * 0x010101;
    return palette;
}

RasterImage decodeSixel(std::string_view header, std::string_view data, unsigned colorCount,
                        uint32_t background, SixelPalette& palette) {
    const auto p = parameters(header);
    if (!p.valid || !header.empty() || p.count > 3 || !colorCount || colorCount > palette.size()) return {};
    constexpr std::array<unsigned, 10> ratios{2, 2, 5, 3, 3, 2, 2, 1, 1, 1};
    Raster raster{p.values[0] < ratios.size() ? ratios[p.values[0]] : 1u};
    auto colors = palette;
    if (!readSixels(data, raster, colorCount, colors, [](auto...) {})) return {};
    if (!raster.width || !raster.height) {
        palette = colors;
        return {};
    }
    const size_t height = (uint64_t{raster.height} * raster.numerator + raster.denominator - 1) / raster.denominator;
    if (!height || height > SixelMaxDimension || height * raster.width > ImageBytesPerSession / 4 ||
        size_t{raster.height} * raster.width > ImageBytesPerSession / 4) return {};

    constexpr uint16_t blank = SixelColorCount;
    std::vector<uint16_t> indices(size_t{raster.height} * raster.width, blank);
    auto paint = [&](unsigned x, unsigned y, unsigned repeat, unsigned pattern, unsigned color) {
        while (pattern) {
            const auto row = y + std::countr_zero(pattern);
            std::fill_n(indices.data() + size_t{row} * raster.width + x, repeat, static_cast<uint16_t>(color));
            pattern &= pattern - 1;
        }
    };
    auto reparse = raster;
    if (!readSixels(data, reparse, colorCount, palette, paint)) return {};
    RasterImage image{raster.width, static_cast<uint32_t>(height), std::vector<uint8_t>(height * raster.width * 4)};
    for (size_t y = 0; y < height; ++y) {
        const auto row = std::min<uint64_t>(uint64_t{y} * raster.denominator / raster.numerator, raster.height - 1);
        for (size_t x = 0; x < raster.width; ++x) {
            const auto index = indices[row * raster.width + x];
            if (index == blank && p.values[1] == 1) continue;
            const auto color = index != blank ? palette[index] :
                p.values[2] ? palette[p.values[2] % colorCount] : background;
            const auto offset = (y * raster.width + x) * 4;
            image.bgra[offset] = static_cast<uint8_t>(color);
            image.bgra[offset + 1] = static_cast<uint8_t>(color >> 8);
            image.bgra[offset + 2] = static_cast<uint8_t>(color >> 16);
            image.bgra[offset + 3] = 255;
        }
    }
    return image;
}

}
