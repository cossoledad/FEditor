"""Build the Windows icon and README preview from the original pixel grids."""

from pathlib import Path
import struct
import zlib


PALETTE = {
    ".": (0, 0, 0, 0),
    "a": (16, 24, 40, 255),
    "b": (34, 48, 69, 255),
    "c": (233, 244, 252, 255),
    "d": (161, 191, 209, 255),
    "e": (93, 119, 141, 255),
    "f": (79, 226, 186, 255),
    "g": (22, 93, 87, 255),
}

# The small icon simplifies the document fold and text lines.
SMALL = (
    "................",
    "...aaaaaaaaaa...",
    "..abbbbbbbbbba..",
    ".abbbbbbbbbbbba.",
    ".abccccccdbbbba.",
    ".abccccccddbbba.",
    ".abccccccdddbba.",
    ".abceeeeccccbba.",
    ".abcccccccccbba.",
    ".abceeecccgggba.",
    ".abcccccccgffga.",
    ".abdddddddgffga.",
    ".abbbbbbbbgffga.",
    "..abbbbbbbggga..",
    "...aaaaaaaaaa...",
    "................",
)


def large_grid():
    grid = [["."] * 32 for _ in range(32)]

    def fill(x, y, width, height, color):
        for row in grid[y:y + height]:
            row[x:x + width] = [color] * width

    # Stepped tile and one-pixel bevel.
    for x, y, w, h in [(5, 1, 22, 30), (3, 3, 26, 26), (1, 5, 30, 22)]:
        fill(x, y, w, h, "a")
    for x, y, w, h in [(6, 3, 20, 26), (4, 5, 24, 22), (3, 7, 26, 18)]:
        fill(x, y, w, h, "b")
    fill(9, 6, 10, 19, "a")
    fill(18, 11, 7, 15, "a")
    # Document and fold.
    fill(8, 5, 10, 19, "c")
    fill(18, 10, 6, 14, "c")
    for step in range(5):
        fill(18, 5 + step, step + 1, 1, "d")
    fill(18, 10, 6, 1, "d")
    fill(8, 23, 16, 1, "d")
    fill(11, 12, 9, 2, "e")
    fill(11, 16, 6, 2, "e")
    fill(11, 20, 4, 1, "d")
    # Block caret projects over the page edge.
    fill(19, 18, 8, 10, "a")
    fill(20, 17, 6, 10, "g")
    fill(21, 18, 4, 8, "f")
    return grid


def pixels(size):
    grid = SMALL if size <= 24 else large_grid()
    assert all(len(row) == len(grid) for row in grid)
    scale = len(grid)
    return [
        [PALETTE[grid[y * scale // size][x * scale // size]] for x in range(size)]
        for y in range(size)
    ]


def png(rows):
    def chunk(kind, payload):
        return (struct.pack(">I", len(payload)) + kind + payload
                + struct.pack(">I", zlib.crc32(kind + payload)))

    size = len(rows)
    scanlines = b"".join(b"\0" + bytes(v for pixel in row for v in pixel) for row in rows)
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(scanlines))
            + chunk(b"IEND", b""))


def bitmap(rows):
    size = len(rows)
    stride = ((size + 31) // 32) * 4
    mask = bytearray(size * stride)
    color = bytearray()
    for y, row in enumerate(reversed(rows)):
        for x, (r, g, b, a) in enumerate(row):
            color.extend((b, g, r, a))
            if not a:
                mask[y * stride + x // 8] |= 0x80 >> (x % 8)
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, len(color), 0, 0, 0, 0)
    return header + color + mask


def main():
    assets = Path(__file__).resolve().parent.parent / "assets"
    assets.mkdir(exist_ok=True)
    sizes = (16, 20, 24, 32, 40, 48, 64, 128, 256)
    entries = bytearray(struct.pack("<HHH", 0, 1, len(sizes)))
    data = bytearray()
    offset = 6 + 16 * len(sizes)
    for size in sizes:
        rows = pixels(size)
        image = png(rows) if size >= 128 else bitmap(rows)
        entries.extend(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(image), offset))
        data.extend(image)
        offset += len(image)
    (assets / "feditor.ico").write_bytes(entries + data)
    (assets / "feditor.png").write_bytes(png(pixels(128)))


if __name__ == "__main__":
    main()
