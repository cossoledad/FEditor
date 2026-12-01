#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

struct PrintPagination {
    float scale = 1;
    std::size_t rowsPerPage = 1;
    std::size_t pageCount = 1;
};

inline PrintPagination PaginatePrintRows(std::size_t rows, float sourceWidth, float rowHeight,
                                         float printableWidth, float printableHeight) {
    const auto scale = std::min({1.0f, printableWidth / std::max(1.0f, sourceWidth),
                                printableHeight / std::max(1.0f, rowHeight)});
    const auto capacity = static_cast<std::size_t>(std::max(1.0f,
        std::floor(printableHeight / std::max(0.01f, rowHeight * scale))));
    return {scale, capacity, rows ? (rows - 1) / capacity + 1 : 1};
}
