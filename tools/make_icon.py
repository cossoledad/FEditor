"""Build the Windows icon and README preview from the original pixel grids."""

from pathlib import Path
import struct
import zlib


PALETTE = {
    ".": (0, 0, 0, 0),
    "a": (33, 24, 87, 255),
    "p": (249, 243, 255, 255),
    "l": (199, 175, 255, 255),
    "v": (113, 70, 214, 255),
    "t": (0, 223, 183, 255),
    "g": (255, 193, 57, 255),
    "h": (255, 235, 153, 255),
    "r": (254, 92, 128, 255),
}

# The 16px version gives each stroke its own pixel.
SMALL = (
    "................",
    "..aaaaaa....t...",
    "..appppaa..ttt..",
    "..appppla...t...",
    "..apppplaa...aa.",
    "..appppppa..arra",
    "..apvvvppa.arhga",
    "..appppppaarhga.",
    "..apvvppaaghga..",
    "..appppaaghga...",
    "..apppaaghga....",
    "..apppaghaa....t",
    "..apllaaa.pa....",
    "..aallapppa.....",
    "...aaaaaaaa.....",
    "................",
)


def large_grid():
    grid = [["."] * 32 for _ in range(32)]

    def fill(x, y, width, height, color):
        for row in grid[y:y + height]:
            row[x:x + width] = [color] * width

    def spark(x, y, radius, color):
        fill(x - radius, y, radius * 2 + 1, 1, color)
        fill(x, y - radius, 1, radius * 2 + 1, color)
        fill(x - 1, y - 1, 3, 3, color)

    # Cropped corners, folded paper, and a lavender lower edge.
    fill(5, 3, 11, 25, "a")
    fill(4, 4, 12, 23, "a")
    fill(6, 5, 10, 21, "p")
    for step in range(6):
        fill(16, 3 + step, step + 1, 1, "a")
        if step > 0:
            fill(16, 3 + step, step, 1, "l")
    fill(16, 9, 7, 19, "a")
    fill(16, 11, 6, 15, "p")
    fill(6, 25, 16, 2, "l")
    fill(8, 11, 5, 2, "v")
    fill(8, 15, 9, 2, "v")
    fill(8, 19, 6, 2, "v")

    # The pencil crosses the page edge. Hue shifts make its shape legible against white.
    for step in range(16):
        x, y = 11 + step, 24 - step
        fill(x, y, 6, 2, "a")
        if step == 0:
            continue
        fill(x + 1, y, 4, 1, "r" if step >= 12 else "g")
        if 3 <= step < 12:
            fill(x + 1, y, 1, 1, "h")
        if step == 11:
            fill(x + 1, y, 4, 1, "l")
        if step == 14:
            fill(x + 1, y, 2, 1, "h")
    spark(25, 5, 3, "t")
    spark(27, 24, 2, "t")
    fill(30, 20, 1, 1, "r")
    fill(2, 24, 1, 1, "g")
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
