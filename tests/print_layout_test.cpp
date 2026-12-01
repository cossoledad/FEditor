#include "print_layout.h"

#include <iostream>

int main() {
    const auto portrait = PaginatePrintRows(100, 1000, 20, 500, 300);
    const auto landscape = PaginatePrintRows(100, 1000, 20, 700, 400);
    const auto fits = PaginatePrintRows(20, 320, 20, 800, 400);
    const auto empty = PaginatePrintRows(0, 500, 20, 500, 300);
    const auto smallPaper = PaginatePrintRows(2, 500, 20, 500, 10);
    if (portrait.scale != 0.5f || portrait.rowsPerPage != 30 || portrait.pageCount != 4 ||
        landscape.rowsPerPage != 28 || landscape.pageCount != 4 ||
        fits.scale != 1 || fits.rowsPerPage != 20 || fits.pageCount != 1 ||
        empty.pageCount != 1 || smallPaper.scale != 0.5f || smallPaper.rowsPerPage != 1 ||
        smallPaper.pageCount != 2) {
        std::cerr << "Pagination changed row capacity or produced an extra blank page.\n";
        return 1;
    }
}
