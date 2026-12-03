#pragma once

constexpr bool IsEastAsianWordCharacter(int character) noexcept {
    constexpr int ranges[][2] = {
        {0x1100, 0x11ff},                       // Hangul Jamo
        {0x3005, 0x3005}, {0x3007, 0x3007}, {0x303b, 0x303b},
        {0x3040, 0x30ff}, {0x3100, 0x312f},   // Hiragana, Katakana, Bopomofo
        {0x3130, 0x318f}, {0x31a0, 0x31ff},
        {0x3400, 0x4dbf}, {0x4e00, 0x9fff},   // Han ideographs
        {0xa960, 0xa97f}, {0xac00, 0xd7ff},   // Hangul syllables and extended Jamo
        {0xf900, 0xfaff}, {0xff66, 0xff9f},   // Compatibility Han and halfwidth Kana
        {0x1b000, 0x1b16f}, {0x20000, 0x2fa1f}, {0x30000, 0x3347f}
    };
    for (const auto& range : ranges) {
        if (character >= range[0] && character <= range[1])
            return true;
    }
    return false;
}
