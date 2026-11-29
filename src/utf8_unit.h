#pragma once
#include <cstddef>
#include <string_view>

// Invalid UTF-8 is one source byte, including isolated continuation bytes.
inline std::size_t Utf8Unit(std::string_view bytes, std::size_t offset) {
    const auto lead = static_cast<unsigned char>(bytes[offset]);
    if (lead < 0xc2 || lead > 0xf4)
        return 1;
    const std::size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (width > bytes.size() - offset)
        return 1;
    const auto second = static_cast<unsigned char>(bytes[offset + 1]);
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
        return 1;
    for (std::size_t i = 1; i < width; ++i)
        if ((static_cast<unsigned char>(bytes[offset + i]) & 0xc0) != 0x80)
            return 1;
    return width;
}
