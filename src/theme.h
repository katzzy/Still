#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Settings = std::vector<std::pair<std::wstring, std::wstring>>;

inline constexpr uint32_t DefaultThemeColor = UINT32_MAX;

struct SemanticPalette {
    static constexpr uint32_t danger = 0xc42b1c, onDanger = 0xffffff;
    static constexpr uint32_t linkOnDark = 0x69aaff, linkOnLight = 0x0059b3;
    uint32_t error = 0xe88385, warning = 0xe4b76f, success = 0x9ccb8f;
    static constexpr SemanticPalette light() { return {0xa02125, 0x734b06, 0x416542}; }
};

struct TerminalPalette {
    uint32_t background = 0x141b23;
    uint32_t foreground = 0xdfe7ec;
    uint32_t cursor = 0x9fe2d1;
    uint32_t cursorText = 0x141b23;
    uint32_t selectionBackground = 0x2b5151;
    uint32_t selectionForeground = 0xf1faf7;
    std::array<uint32_t, 16> ansi{
        0x293745, 0xe9918b, 0x9ccb8f, 0xdebb79, 0x8eb5e8, 0xc4a5d7, 0x79c7c1, 0xcbd7de,
        0x8296a7, 0xffaca4, 0xb5e3a6, 0xf6d68e, 0xa9ceff, 0xe1bef2, 0xa0e6d9, 0xf3f8fa,
    };
    bool operator==(const TerminalPalette&) const = default;
};

struct ThemeColors : TerminalPalette {
    uint32_t chromeBackground = 0x1b242e;
    uint32_t chromeForeground = 0xe7eef2;
    uint32_t chromeMuted = 0xa8b6c3;
    uint32_t accent = 0x78c9b7;
    uint32_t border = 0x354653;
    uint32_t divider = 0x364550;
    uint32_t activePane = 0x78c9b7;
    bool operator==(const ThemeColors&) const = default;
};

struct ThemeColorField {
    const wchar_t* key;
    const wchar_t* label;
    uint32_t ThemeColors::*member;
};

inline constexpr ThemeColorField ThemeColorFields[] = {
    {L"foreground", L"Terminal · Foreground", &ThemeColors::foreground},
    {L"background", L"Terminal · Background", &ThemeColors::background},
    {L"cursor-color", L"Terminal · Cursor", &ThemeColors::cursor},
    {L"cursor-text", L"Terminal · Cursor text", &ThemeColors::cursorText},
    {L"selection-background", L"Terminal · Selection background", &ThemeColors::selectionBackground},
    {L"selection-foreground", L"Terminal · Selection text", &ThemeColors::selectionForeground},
    {L"chrome-background", L"Window · Background", &ThemeColors::chromeBackground},
    {L"chrome-foreground", L"Window · Text", &ThemeColors::chromeForeground},
    {L"chrome-muted", L"Window · Secondary text", &ThemeColors::chromeMuted},
    {L"accent-color", L"Window · Accent", &ThemeColors::accent},
    {L"border-color", L"Window · Border", &ThemeColors::border},
    {L"split-divider", L"Splits · Divider", &ThemeColors::divider},
    {L"active-pane", L"Splits · Active pane", &ThemeColors::activePane},
};
inline constexpr const wchar_t* AnsiColorNames[] = {
    L"Black", L"Red", L"Green", L"Yellow", L"Blue", L"Magenta", L"Cyan", L"White",
    L"Bright black", L"Bright red", L"Bright green", L"Bright yellow",
    L"Bright blue", L"Bright magenta", L"Bright cyan", L"Bright white",
};
std::wstring ansiColorKey(size_t index);
bool isThemeColorKey(std::wstring_view key);

struct ThemePreset {
    const wchar_t* key;
    const wchar_t* label;
    ThemeColors colors;
};

// The first entry supplies the defaults for new and unrecognized configurations.
inline constexpr ThemePreset ThemePresets[] = {
    {L"still-dark", L"Still Dark", {}},
    {L"still-light", L"Still Light", [] {
        ThemeColors preset;
        static_cast<TerminalPalette&>(preset) = {
            .background = 0xf8f5ef, .foreground = 0x26343d, .cursor = 0x215d54, .cursorText = 0xf9f8f3,
            .selectionBackground = 0xcfe3da, .selectionForeground = 0x23433d,
            .ansi = {
                0x273640, 0xa13b43, 0x416542, 0x7a551a, 0x365e8d, 0x754a79, 0x246a69, 0x55636d,
                0x65717b, 0xb73345, 0x3f6e37, 0x8b5d12, 0x245fa6, 0x863d82, 0x13746e, 0x394954,
            },
        };
        preset.chromeBackground = 0xeee9df;
        preset.chromeForeground = 0x25323a;
        preset.chromeMuted = 0x56636c;
        preset.accent = 0x24685d;
        preset.border = 0xbcbbb0;
        preset.divider = 0xa8aea5;
        preset.activePane = 0x24685d;
        return preset;
    }()},
};

struct ThemeSettings : ThemeColors {
    size_t themeIndex = 0;
    Settings colorOverrides;

    const ThemePreset& preset() const { return ThemePresets[themeIndex]; }
};

inline constexpr size_t ThemeColorCount = std::size(ThemeColorFields) + std::size(AnsiColorNames);
static_assert(std::size(AnsiColorNames) == ThemeColors{}.ansi.size());
std::wstring themeColorKey(size_t index);
uint32_t themeColorAt(const ThemeColors& colors, size_t index);
std::optional<size_t> findThemePreset(std::wstring_view key);
uint32_t parseThemeColor(std::wstring_view value);
void applyTheme(ThemeSettings& config, const Settings& values);

namespace still {
uint32_t blend(uint32_t base, uint32_t ink, unsigned amount);

struct ControlColors {
    uint32_t fill, ink, edge;
};

struct ChromePalette {
    ControlColors button(bool enabled, bool hot, bool pressed, bool focused, bool primary) const;
    ControlColors editor(bool enabled, bool hot, bool focused) const;
    ControlColors tab(bool active, bool hot) const;
    ControlColors caption(bool close, bool hot, bool pressed, bool active) const;
    uint32_t scrollThumb(bool hot, bool pressed, bool focused) const;
    uint32_t progressTrack{}, tabGlyph{}, editSelection{}, editSelectionInk{};
    SemanticPalette semantic{};
    uint32_t divider{}, activePane{}, link{}, scroll{}, scrollHot{}, scrollPressed{}, scrollFocused{};
    ChromePalette() = default;
    ChromePalette(const ThemeColors& theme, bool highContrast);

    uint32_t window{}, panel{}, field{}, hover{}, selected{}, pressed{};
    uint32_t ink{}, muted{}, disabled{}, selectedInk{}, edge{}, focus{};
    bool highContrast = false;
};
}
