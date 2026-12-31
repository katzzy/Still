#pragma once

#include "config.h"

struct SettingRange {
    const wchar_t* key;
    int minimum, maximum;

    bool contains(long value) const { return value >= minimum && value <= maximum; }
};

inline constexpr SettingRange NumericSettings[] = {
    {L"font-size", MinFontPoints, MaxFontPoints},
    {L"padding", 0, 40},
    {L"scrollback-mib", 1, 128},
    {L"scrollback-lines", 0, 1000000},
};

inline const SettingRange* settingRange(const wchar_t* key) {
    for (const auto& range : NumericSettings)
        if (!_wcsicmp(key, range.key)) return &range;
    return nullptr;
}
