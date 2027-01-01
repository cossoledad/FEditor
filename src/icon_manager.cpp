#include "icon_manager.h"

#include <Scintilla.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <tuple>
#include <vector>

namespace {
// Round caps and a common stroke width, with one pixel of edge coverage.
struct Canvas {
    int side;
    std::vector<unsigned char> alpha;

    void Stroke(std::initializer_list<POINT> path, double width = 1.5) {
        const double scale = side / 16.0;
        auto a = *path.begin();
        for (auto it = path.begin() + 1; it != path.end(); ++it) {
            const double dx = it->x - a.x, dy = it->y - a.y;
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    const double u = (x + .5) / scale - a.x, v = (y + .5) / scale - a.y;
                    const double t = std::clamp((u * dx + v * dy) / (dx * dx + dy * dy), 0., 1.);
                    const double coverage = .5 + scale * (width / 2 - std::hypot(u - t * dx, v - t * dy));
                    auto& pixel = alpha[y * side + x];
                    pixel = std::max(pixel, static_cast<unsigned char>(std::clamp(coverage, 0., 1.) * 255 + .5));
                }
            }
            a = *it;
        }
    }

    void Paint(IconId id) {
        switch (id) {
        case IconId::add: Stroke({{3,8},{13,8}}); Stroke({{8,3},{8,13}}); break;
        case IconId::close: Stroke({{4,4},{12,12}}); Stroke({{4,12},{12,4}}); break;
        case IconId::pin:
            Stroke({{9,2},{14,7}});
            Stroke({{10,3},{6,6},{3,6},{10,13},{10,10},{13,6}});
            Stroke({{6,10},{2,14}});
            break;
        case IconId::bookmark:
            Stroke({{3,14},{3,2},{13,2},{13,14},{8,10},{3,14}}, 2);
            Stroke({{6,8},{6,5},{10,5},{10,8}}, 4);
            break;
        case IconId::fold: Stroke({{3,6},{8,11},{13,6}}, 1.8); break;
        case IconId::expand: Stroke({{6,3},{11,8},{6,13}}, 1.8); break;
        case IconId::match: Stroke({{3,8},{13,8}}, 2); Stroke({{8,3},{13,8},{8,13}}, 2); break;
        case IconId::file:
            Stroke({{3,2},{9,2},{13,6},{13,14},{3,14},{3,2}});
            Stroke({{9,2},{9,6},{13,6}});
            break;
        case IconId::folder:
            Stroke({{2,13},{2,3},{6,3},{8,5},{13,5},{13,7}});
            Stroke({{2,13},{4,7},{15,7},{13,13},{2,13}});
            break;
        case IconId::save:
            Stroke({{2,2},{11,2},{14,5},{14,14},{2,14},{2,2}});
            Stroke({{5,2},{5,6},{10,6},{10,2}});
            Stroke({{5,14},{5,9},{11,9},{11,14}});
            break;
        case IconId::search:
            Stroke({{2,6},{3,3},{6,2},{9,3},{10,6},{9,9},{6,10},{3,9},{2,6}});
            Stroke({{9,9},{14,14}}, 2);
            break;
        case IconId::undo: case IconId::redo:
            Stroke({{6,3},{2,7},{6,11}});
            Stroke({{2,7},{10,7},{13,9},{14,13}});
            if (id == IconId::redo)
                for (int y = 0; y < side; ++y)
                    std::reverse(alpha.begin() + y * side, alpha.begin() + (y + 1) * side);
            break;
        case IconId::download:
            Stroke({{8,2},{8,10}}); Stroke({{4,6},{8,10},{12,6}});
            Stroke({{2,11},{2,14},{14,14},{14,11}});
            break;
        }
    }
};

const auto& Mask(IconId id, int side) {
    static thread_local std::map<std::pair<IconId, int>, std::vector<unsigned char>> masks;
    auto& mask = masks[{id, side}];
    if (mask.empty()) {
        Canvas canvas{side, std::vector<unsigned char>(side * side)};
        canvas.Paint(id);
        mask = std::move(canvas.alpha);
    }
    return mask;
}

struct BitmapHandle {
    HBITMAP value{};
    ~BitmapHandle() { if (value) DeleteObject(value); }
};
}

HBITMAP IconManager::Bitmap(IconId icon, int size, COLORREF color) {
    if (size <= 0 || size > 128)
        return nullptr;
    static thread_local std::map<std::tuple<IconId, int, COLORREF>, BitmapHandle> cache;
    auto& image = cache[{icon, size, color}].value;
    if (!image) {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
        void* bits{};
        image = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!image)
            return nullptr;
        auto out = static_cast<unsigned char*>(bits);
        for (auto a : Mask(icon, size)) {
            for (auto c : {GetBValue(color), GetGValue(color), GetRValue(color)})
                *out++ = static_cast<unsigned char>((c * a + 127) / 255);
            *out++ = a;
        }
    }
    return image;
}

void IconManager::Draw(HDC dc, RECT bounds, IconId icon, int size, COLORREF color) {
    size = std::min<int>({size, bounds.right - bounds.left, bounds.bottom - bounds.top});
    const auto image = Bitmap(icon, size, color);
    if (!image)
        return;
    if (const auto memory = CreateCompatibleDC(dc)) {
        const auto old = SelectObject(memory, image);
        AlphaBlend(dc, (bounds.left + bounds.right - size) / 2, (bounds.top + bounds.bottom - size) / 2,
                   size, size, memory, 0, 0, size, size, {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
        SelectObject(memory, old);
        DeleteDC(memory);
    }
}

void IconManager::Marker(HWND editor, int number, IconId icon, int size, COLORREF color) {
    if (size <= 0 || size > 128)
        return;
    // Scintilla copies unpremultiplied RGBA, unlike GDI's premultiplied BGRA.
    std::vector<std::uint32_t> pixels;
    pixels.reserve(size * size);
    for (auto a : Mask(icon, size))
        pixels.push_back((static_cast<std::uint32_t>(a) << 24) | (color & 0xffffff));
    SendMessageW(editor, SCI_RGBAIMAGESETWIDTH, size, 0);
    SendMessageW(editor, SCI_RGBAIMAGESETHEIGHT, size, 0);
    SendMessageW(editor, SCI_MARKERDEFINERGBAIMAGE, number, reinterpret_cast<LPARAM>(pixels.data()));
}
