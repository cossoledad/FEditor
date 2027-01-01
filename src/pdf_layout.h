#pragma once

#include <windows.h>
#include <filesystem>
#include <string>

// Paper dimensions in tenths of a millimetre. Margins in millimetres.
struct PdfLayout {
    int width = 2100, height = 2970;
    int left = 18, right = 18, top = 18, bottom = 18;
    std::wstring header, footer;
    int number = 0; // Off, left, centre, right.
    bool Valid() const;
    int Paper() const;
};

bool ConfigurePdf(HWND owner, PdfLayout& layout);
