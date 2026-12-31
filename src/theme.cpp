#include "theme.h"
#include "resources.h"
#include <windows.h>
#include "terminal_vt.h"

namespace {
bool matches(std::wstring_view key, const wchar_t* name) {
    return CompareStringOrdinal(key.data(), static_cast<int>(key.size()), name, -1, TRUE) == CSTR_EQUAL;
}

std::optional<size_t> colorIndex(std::wstring_view key) {
    constexpr auto count = std::size(ThemeColorFields);
    if (key.size() >= 6 && key.size() <= 7 && matches(key.substr(0, 5), L"ansi-")) {
        if (key.size() == 6 && key[5] >= L'0' && key[5] <= L'9') return count + (key[5] - L'0');
        if (key.size() == 7 && key[5] == L'1' && key[6] >= L'0' && key[6] <= L'5')
            return count + 10 + (key[6] - L'0');
        return std::nullopt;
    }
    for (size_t i = 0; i < count; ++i)
        if (matches(key, ThemeColorFields[i].key)) return i;
    return std::nullopt;
}
}

const ThemePreset* ThemeCatalog::find(std::wstring_view key) const {
    for (const auto& entry : entries)
        if (matches(key, entry.key.c_str())) return &entry;
    return nullptr;
}

static Themes buildThemes(const std::filesystem::path& root) {
    auto sources = still::loadResources(L"theme", root);
    auto catalog = std::make_shared<ThemeCatalog>();
    catalog->errors = std::move(sources.errors);
    for (const auto& item : sources.entries) {
        const auto* parent = catalog->find(item.parent);
        if (!item.parent.empty() && !parent) {
            catalog->errors.push_back(item.path + L": invalid parent " + item.parent);
            continue;
        }
        auto colors = parent ? parent->colors : ThemeColors{};
        std::wstring invalid;
        for (const auto& [section, fields] : item.sections) {
            if (section == L"theme") continue;
            for (const auto& [key, value] : fields) {
                const auto rgb = parseThemeColor(value);
                const auto index = colorIndex(section == L"ansi" ? L"ansi-" + key : key);
                if (rgb == DefaultThemeColor) invalid = key;
                else if (section == L"semantic") {
                    if (!colors.semantic) colors.semantic = item.get(L"theme", L"appearance") == L"light" ?
                        SemanticPalette::light() : still::ChromePalette(colors, false).semantic;
                    if (key == L"error") colors.semantic->error = rgb;
                    else if (key == L"warning") colors.semantic->warning = rgb;
                    else if (key == L"success") colors.semantic->success = rgb;
                    else invalid = key;
                } else if (!index || (section != L"terminal" && section != L"window" && section != L"ansi"))
                    invalid = key;
                else if (*index < std::size(ThemeColorFields)) colors.*ThemeColorFields[*index].member = rgb;
                else colors.ansi[*index - std::size(ThemeColorFields)] = rgb;
            }
        }
        if (!invalid.empty()) catalog->errors.push_back(item.path + L": invalid color " + invalid);
        else catalog->entries.push_back({item.id, item.name, colors, item.builtin});
    }
    if (!catalog->find(L"still-dark"))
        catalog->entries.push_back({L"still-dark", L"Still Dark", {}});
    return catalog;
}

Themes loadThemes(const std::filesystem::path& root) {
    static const auto builtin = buildThemes({});
    return root.empty() ? builtin : buildThemes(root);
}

uint32_t parseThemeColor(std::wstring_view value) {
    if (value.starts_with(L'#')) value.remove_prefix(1);
    if (value.size() != 6) return DefaultThemeColor;
    std::array<char, 7> hex{'#'};
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] > 0x7f) return DefaultThemeColor;
        hex[i + 1] = static_cast<char>(value[i]);
    }
    GhosttyColorRgb rgb{};
    return ghostty_color_parse(hex.data(), hex.size(), &rgb) == GHOSTTY_SUCCESS
        ? still::rgb(rgb) : DefaultThemeColor;
}

std::wstring ansiColorKey(size_t index) {
    return L"ansi-" + std::to_wstring(index);
}

bool isThemeColorKey(std::wstring_view key) {
    return colorIndex(key).has_value();
}

std::wstring themeColorKey(size_t index) {
    constexpr auto count = std::size(ThemeColorFields);
    return index < count ? ThemeColorFields[index].key : ansiColorKey(index - count);
}

uint32_t themeColorAt(const ThemeColors& colors, size_t index) {
    constexpr auto count = std::size(ThemeColorFields);
    return index < count ? colors.*ThemeColorFields[index].member : colors.ansi.at(index - count);
}

void applyTheme(ThemeSettings& config, const Settings& values) {
    config.themeId = L"still-dark";
    for (const auto& [key, value] : values) {
        if (!matches(key, L"theme")) continue;
        if (const auto* selected = config.themes->find(value)) config.themeId = selected->key;
        break;
    }
    static_cast<ThemeColors&>(config) = config.preset().colors;
    config.colorOverrides.clear();
    constexpr auto count = std::size(ThemeColorFields);
    std::array<bool, ThemeColorCount> applied{};
    for (const auto& [key, value] : values) {
        const auto index = colorIndex(key);
        if (!index) continue;
        const auto parsed = parseThemeColor(value);
        if (parsed == DefaultThemeColor) continue;
        config.colorOverrides.emplace_back(key, value);
        if (applied[*index]) continue; // First valid override wins.
        applied[*index] = true;
        if (*index < count) config.*ThemeColorFields[*index].member = parsed;
        else config.ansi[*index - count] = parsed;
    }
}

namespace still {
uint32_t blend(uint32_t base, uint32_t ink, unsigned amount) {
    uint32_t color = 0;
    for (unsigned shift : {0u, 8u, 16u}) {
        auto first = (base >> shift) & 255u;
        auto second = (ink >> shift) & 255u;
        color |= ((first * (100 - amount) + second * amount) / 100) << shift;
    }
    return color;
}

namespace {
uint32_t systemRgb(int index) {
    const auto color = GetSysColor(index);
    return (uint32_t{GetRValue(color)} << 16) | (uint32_t{GetGValue(color)} << 8) | GetBValue(color);
}
}

ChromePalette::ChromePalette(const ThemeColors& theme, bool contrast)
    : window(theme.chromeBackground), panel(window),
      field(blend(window, theme.chromeForeground, 7)), hover(blend(window, theme.chromeForeground, 13)),
      selected(blend(window, theme.accent, 16)), pressed(blend(window, theme.accent, 24)),
      ink(theme.chromeForeground), muted(theme.chromeMuted), disabled(blend(window, ink, 46)),
      selectedInk(ink), edge(theme.border), focus(theme.accent), highContrast(contrast) {
    editSelection = theme.selectionBackground;
    editSelectionInk = theme.selectionForeground;
    divider = theme.divider;
    activePane = theme.activePane;
    progressTrack = blend(window, ink, 21);
    tabGlyph = blend(window, ink, 82);
    link = focus;
    scroll = blend(window, ink, 39);
    scrollHot = blend(window, ink, 67);
    scrollPressed = blend(window, ink, 86);
    scrollFocused = blend(window, ink, 49);
    const auto brightness = [](uint32_t color) {
        return 3 * ((color >> 16) & 255) + 6 * ((color >> 8) & 255) + (color & 255);
    };
    if (brightness(window) > brightness(ink)) {
        semantic = SemanticPalette::light();
        field = blend(window, 0xffffff, 55);
        hover = blend(window, focus, 8);
    }
    if (theme.semantic) semantic = *theme.semantic;
    if (!highContrast) return;
    window = panel = field = systemRgb(COLOR_WINDOW);
    hover = selected = pressed = focus = systemRgb(COLOR_HIGHLIGHT);
    ink = muted = edge = systemRgb(COLOR_WINDOWTEXT);
    selectedInk = systemRgb(COLOR_HIGHLIGHTTEXT);
    editSelection = selected;
    editSelectionInk = selectedInk;
    disabled = systemRgb(COLOR_GRAYTEXT);
    progressTrack = divider = scroll = ink;
    tabGlyph = selectedInk;
    activePane = scrollHot = scrollFocused = scrollPressed = focus;
    link = systemRgb(COLOR_HOTLIGHT);
    semantic = {focus, focus, focus};
}
}
