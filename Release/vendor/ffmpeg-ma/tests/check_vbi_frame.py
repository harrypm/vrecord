#!/usr/bin/env python3
"""Checks raw frames captured from fake_decklink.cpp's card (vrecord patch
0104, the DeckLink input's vbi_frame option), row by row.

  check_vbi_frame.py FILE FORMAT LINES FRAMES [--vbi] [--black all|L1,L2,...]
                    [--black-picture]

FORMAT: uyvy, v210, or yuv422p10le (planar: a recording decoded with
-f rawvideo -pix_fmt yuv422p10le; the v210 encoder would clip codes 0-3 and
1020-1023). LINES: 625 or 525. --vbi: the frames carry the VBI rows
above the picture (720x608 / 720x512), else the picture only (720x576 /
720x486). --black: VBI rows expected black (every one, or those lines).
--black-picture: the picture expected black (the fake card without a signal).

The fake card's content (8-bit values; the 10-bit formats carry them times four):
  picture row p  U 192, V p & 0xff, Y 160 + ((p >> 8) & 3) * 16
  VBI line n     U  64, V n & 0xff, Y 16 + (n >> 8) * 64
  black          U 128, V 128,      Y 16
"""
import sys


def layout(lines):
    # as libavdevice/decklink_vbi.h: field order of the picture below
    if lines == 625:   # upper field first: field 1 on the even rows
        return [7 + j if r % 2 == 0 else 320 + j for j in range(16) for r in (0, 1)]
    return [270 + j if r % 2 == 0 else 8 + j for j in range(13) for r in (0, 1)]   # 525


def row_samples(row, fmt):
    """(U, Y, V, Y) sample sequence of one row, 8-bit scale for uyvy, 10-bit for v210"""
    if fmt == "uyvy":
        return list(row)
    out = []
    for i in range(0, len(row) - 15, 16):
        for k in range(4):
            w = int.from_bytes(row[i + 4 * k:i + 4 * k + 4], "little")
            out += [w & 0x3ff, (w >> 10) & 0x3ff, (w >> 20) & 0x3ff]
    return out[:720 * 2]


def planar_row_samples(frame, r, rows):
    """(U, Y, V, Y) sample sequence of row r of a yuv422p10le frame"""
    def plane(offset, count):
        return [int.from_bytes(frame[offset + 2 * i:offset + 2 * i + 2], "little") for i in range(count)]
    y = plane(r * 1440, 720)
    u = plane(rows * 1440 + r * 720, 360)
    v = plane(rows * 1440 + rows * 720 + r * 720, 360)
    out = []
    for i in range(360):
        out += [u[i], y[2 * i], v[i], y[2 * i + 1]]
    return out


def expect_row(u, y, v, fmt):
    scale = 1 if fmt == "uyvy" else 4
    return [u * scale, y * scale, v * scale, y * scale] * 360


def main():
    args = sys.argv[1:]
    path, fmt, lines, frames = args[0], args[1], int(args[2]), int(args[3])
    vbi = "--vbi" in args
    black_picture = "--black-picture" in args
    black = set()
    black_all = False
    if "--black" in args:
        b = args[args.index("--black") + 1]
        if b == "all":
            black_all = True
        else:
            black = {int(x) for x in b.split(",") if x}
    # bytes a row (planar: the Y row and its U and V half rows)
    row_bytes = {"uyvy": 1440, "v210": 1920, "yuv422p10le": 2880}.get(fmt)
    if not row_bytes:
        print(f"FAIL format {fmt}: uyvy, v210 or yuv422p10le")
        return 1
    pic_rows = 576 if lines == 625 else 486
    vbi_lines = layout(lines) if vbi else []
    rows = len(vbi_lines) + pic_rows
    try:
        data = open(path, "rb").read()
    except OSError as e:
        print(f"FAIL {path}: {e.strerror}")
        return 1
    want_size = frames * rows * row_bytes
    if len(data) != want_size:
        print(f"FAIL size {len(data)}, want {want_size} ({frames} x 720x{rows} {fmt})")
        return 1
    errors = 0
    for f in range(frames):
        frame = data[f * rows * row_bytes:(f + 1) * rows * row_bytes]
        for r in range(rows):
            if fmt == "yuv422p10le":
                got = planar_row_samples(frame, r, rows)
            else:
                got = row_samples(frame[r * row_bytes:(r + 1) * row_bytes], fmt)
            if r < len(vbi_lines):
                n = vbi_lines[r]
                if black_all or n in black:
                    want, what = expect_row(128, 16, 128, fmt), f"black (line {n})"
                else:
                    want, what = expect_row(64, 16 + (n >> 8) * 64, n & 0xff, fmt), f"line {n}"
            else:
                p = r - len(vbi_lines)
                if black_picture:
                    want, what = expect_row(128, 16, 128, fmt), f"black picture row {p}"
                else:
                    want, what = expect_row(192, 160 + ((p >> 8) & 3) * 16, p & 0xff, fmt), f"picture row {p}"
            if got != want:
                errors += 1
                if errors <= 5:
                    bad = next(i for i, (a, b) in enumerate(zip(got, want)) if a != b)
                    print(f"FAIL frame {f} row {r}: want {what}, sample {bad} is {got[bad]} (want {want[bad]})")
    if errors:
        print(f"FAIL {errors} row(s) wrong")
        return 1
    print(f"ok: {frames} frame(s) of 720x{rows} {fmt}, {len(vbi_lines)} VBI rows"
          + (f", black: {'all' if black_all else ','.join(map(str, sorted(black)))}" if (black_all or black) else "")
          + (", black picture" if black_picture else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
