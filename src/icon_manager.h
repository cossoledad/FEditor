#pragma once

#include <windows.h>

enum class IconId {
    add, close, pin, bookmark, fold, expand, match, file, folder, save, search, undo, redo, download
};

// All paths use a 16-unit grid. Bitmaps are shared by menus on the UI thread.
class IconManager {
public:
    static HBITMAP Bitmap(IconId icon, int size, COLORREF color);
    static void Draw(HDC dc, RECT bounds, IconId icon, int size, COLORREF color);
    static void Marker(HWND editor, int number, IconId icon, int size, COLORREF color);
};
