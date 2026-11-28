#include "binary_view.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>

bool ReadHexPage(const std::filesystem::path& path, std::uint64_t offset, std::string& output) {
    std::ifstream input(path, std::ios::binary);
    if (!input.seekg(static_cast<std::streamoff>(offset)))
        return false;
    std::array<char, binaryPageSize> bytes{};
    input.read(bytes.data(), bytes.size());
    if (input.bad() || (input.fail() && !input.eof()))
        return false;
    output.clear();
    const auto count = static_cast<std::size_t>(input.gcount());
    for (std::size_t row = 0; row < count; row += 16) {
        if (row)
            output += '\n';
        output += std::format("{:016X}  ", offset + row);
        const auto columns = std::min<std::size_t>(16, count - row);
        for (std::size_t i = 0; i < 16; ++i) {
            if (i == 8)
                output += ' ';
            if (i < columns)
                output += std::format("{:02X} ", static_cast<unsigned char>(bytes[row + i]));
            else
                output += "   ";
        }
        output += " |";
        for (std::size_t i = 0; i < columns; ++i) {
            const auto byte = static_cast<unsigned char>(bytes[row + i]);
            output += byte >= 0x20 && byte < 0x7F ? static_cast<char>(byte) : '.';
        }
        output.append(16 - columns, ' ');
        output += '|';
    }
    return true;
}
