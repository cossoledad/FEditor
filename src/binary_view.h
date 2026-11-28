#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

inline constexpr std::uint64_t binaryPageSize = 4096;

bool ReadHexPage(const std::filesystem::path& path, std::uint64_t offset, std::string& output);
