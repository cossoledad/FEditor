#pragma once

#include <cstdint>

inline constexpr std::uint64_t maxScrollRange = 1'000'000'000;

inline std::uint64_t ScaleScroll(std::uint64_t position, std::uint64_t from, std::uint64_t to) {
    if (position >= from)
        return position ? to : 0;
    return static_cast<std::uint64_t>(static_cast<long double>(position) * to / from + 0.5);
}
