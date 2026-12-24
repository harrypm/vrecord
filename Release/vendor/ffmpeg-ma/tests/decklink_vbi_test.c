/*
 * Test of libavdevice/decklink_vbi.h (vrecord patch 0104): the VBI frame's
 * row layout, black rows, picture placement and the line report. No card
 * needed. Build against the patched FFmpeg tree, as C and as C++:
 *
 *   cc  -std=c99   -Wall -Wextra -I FFMPEG_SRC/libavdevice -o t decklink_vbi_test.c && ./t
 *   c++ -x c++     -Wall -Wextra -I FFMPEG_SRC/libavdevice -o t decklink_vbi_test.c && ./t
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decklink_vbi.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* a fake card: line n is filled with the byte (n & 0xff); lines in the
 * "missing" list are refused */
typedef struct FakeCard {
    int row_bytes;
    const int *missing;
    int nmissing;
    uint8_t lines[700][2048];
} FakeCard;

static int fake_get_line(void *opaque, int line, const uint8_t **buf)
{
    FakeCard *c = (FakeCard *)opaque;
    int i;
    for (i = 0; i < c->nmissing; i++)
        if (c->missing[i] == line)
            return -1;
    if (line < 1 || line >= 700)
        return -1;
    *buf = c->lines[line];
    return 0;
}

static void test_layout(void)
{
    DecklinkVbiLayout l;
    int j;

    CHECK(decklink_vbi_layout(&l, 625) == 0, "625 layout");
    CHECK(l.rows == 32, "625 rows %d", l.rows);
    /* upper field first: field 1 on the even rows, then the picture's 23 / 336 */
    for (j = 0; j < 16; j++) {
        CHECK(l.line[2 * j] == 7 + j, "625 row %d line %d", 2 * j, l.line[2 * j]);
        CHECK(l.line[2 * j + 1] == 320 + j, "625 row %d line %d", 2 * j + 1, l.line[2 * j + 1]);
    }
    CHECK(l.line[30] == 22 && l.line[31] == 335, "625 last rows %d %d (the picture starts 23 / 336)", l.line[30], l.line[31]);
    /* each field-2 row is its field-1 neighbour + 313 */
    for (j = 0; j < 16; j++)
        CHECK(l.line[2 * j + 1] - l.line[2 * j] == 313, "625 pair %d", j);

    CHECK(decklink_vbi_layout(&l, 525) == 0, "525 layout");
    CHECK(l.rows == 26, "525 rows %d", l.rows);
    CHECK(486 + l.rows == 512, "525 frame height");
    /* lower field first: field 2 on the even rows, then the picture's 283 / 21 */
    for (j = 0; j < 13; j++) {
        CHECK(l.line[2 * j] == 270 + j, "525 row %d line %d", 2 * j, l.line[2 * j]);
        CHECK(l.line[2 * j + 1] == 8 + j, "525 row %d line %d", 2 * j + 1, l.line[2 * j + 1]);
    }
    CHECK(l.line[24] == 282 && l.line[25] == 20, "525 last rows %d %d (the picture starts 283 / 21)", l.line[24], l.line[25]);

    CHECK(decklink_vbi_layout(&l, 750) == -1 && l.rows == 0, "other line counts refused");
}

static void test_black(void)
{
    uint8_t row[1920 + 3];
    int i;

    memset(row, 0xee, sizeof(row));
    decklink_vbi_black_row(row, 1440, 0);
    for (i = 0; i < 1440; i += 4)
        CHECK(row[i] == 0x80 && row[i + 1] == 0x10 && row[i + 2] == 0x80 && row[i + 3] == 0x10, "uyvy black at %d", i);
    CHECK(row[1440] == 0xee, "uyvy writes past the row");

    memset(row, 0xee, sizeof(row));
    decklink_vbi_black_row(row, 1920, 1);
    for (i = 0; i < 1920; i += 16) {
        int k;
        for (k = 0; k < 4; k++) {
            uint32_t v = (uint32_t)row[i + 4 * k] | ((uint32_t)row[i + 4 * k + 1] << 8) |
                         ((uint32_t)row[i + 4 * k + 2] << 16) | ((uint32_t)row[i + 4 * k + 3] << 24);
            unsigned s0 = v & 0x3ff, s1 = (v >> 10) & 0x3ff, s2 = (v >> 20) & 0x3ff;
            /* v210 sample order: Cb Y Cr | Y Cb Y | Cr Y Cb | Y Cr Y */
            if (k & 1)
                CHECK(s0 == 64 && s1 == 512 && s2 == 64 && !(v >> 30), "v210 word %d at %d: %u %u %u", k, i, s0, s1, s2);
            else
                CHECK(s0 == 512 && s1 == 64 && s2 == 512 && !(v >> 30), "v210 word %d at %d: %u %u %u", k, i, s0, s1, s2);
        }
    }
    CHECK(row[1920] == 0xee, "v210 writes past the row");
}

static void test_fill(int lines, int v210)
{
    static FakeCard card;
    DecklinkVbiLayout l;
    const int pic_rows = lines == 625 ? 576 : 486;
    const int row_bytes = v210 ? 1920 : 1440;
    const int missing[] = { 9, 330, 275 };
    uint8_t *picture, *frame;
    uint64_t got;
    int r, i, line;

    decklink_vbi_layout(&l, lines);
    card.row_bytes = row_bytes;
    card.missing = missing;
    card.nmissing = 3;
    for (line = 1; line < 700; line++)
        memset(card.lines[line], line & 0xff, sizeof(card.lines[line]));
    picture = (uint8_t *)malloc((size_t)pic_rows * row_bytes);
    frame = (uint8_t *)malloc((size_t)(pic_rows + l.rows) * row_bytes + 1);
    for (r = 0; r < pic_rows; r++)
        memset(picture + (size_t)r * row_bytes, 0x40 + (r % 64), row_bytes);
    frame[(size_t)(pic_rows + l.rows) * row_bytes] = 0x5a;

    got = decklink_vbi_fill(frame, &l, row_bytes, v210, fake_get_line, &card, picture, pic_rows);

    for (r = 0; r < l.rows; r++) {
        const uint8_t *row = frame + (size_t)r * row_bytes;
        int is_missing = 0;
        for (i = 0; i < 3; i++)
            is_missing |= l.line[r] == missing[i];
        if (is_missing) {
            uint8_t black[2048];
            decklink_vbi_black_row(black, row_bytes, v210);
            CHECK(!(got & ((uint64_t)1 << r)), "%d row %d reported as given", lines, r);
            CHECK(!memcmp(row, black, row_bytes), "%d row %d (line %d) not black", lines, r, l.line[r]);
        } else {
            CHECK(got & ((uint64_t)1 << r), "%d row %d not reported", lines, r);
            for (i = 0; i < row_bytes; i++)
                if (row[i] != (l.line[r] & 0xff)) {
                    CHECK(0, "%d row %d byte %d: %d, line %d", lines, r, i, row[i], l.line[r]);
                    break;
                }
        }
    }
    CHECK(!memcmp(frame + (size_t)l.rows * row_bytes, picture, (size_t)pic_rows * row_bytes), "%d picture not below the VBI rows", lines);
    CHECK(frame[(size_t)(pic_rows + l.rows) * row_bytes] == 0x5a, "%d writes past the frame", lines);

    /* no card lines at all: every VBI row black, the picture still placed */
    got = decklink_vbi_fill(frame, &l, row_bytes, v210, NULL, NULL, picture, pic_rows);
    CHECK(got == 0, "%d no source, got %llx", lines, (unsigned long long)got);
    CHECK(!memcmp(frame + (size_t)l.rows * row_bytes, picture, (size_t)pic_rows * row_bytes), "%d picture (no source)", lines);
    free(picture);
    free(frame);
}

static void test_describe(void)
{
    DecklinkVbiLayout l;
    char s[256];
    uint64_t all;
    int r, n;

    decklink_vbi_layout(&l, 625);
    all = ((uint64_t)1 << l.rows) - 1;
    n = decklink_vbi_describe(s, sizeof(s), &l, all);
    CHECK(n == 32 && !strcmp(s, "7-22, 320-335"), "625 all: %d \"%s\"", n, s);
    n = decklink_vbi_describe(s, sizeof(s), &l, 0);
    CHECK(n == 0 && !strcmp(s, "none"), "none: %d \"%s\"", n, s);
    /* drop line 9 (row 4) and 330 (row 21) */
    n = decklink_vbi_describe(s, sizeof(s), &l, all & ~((uint64_t)1 << 4) & ~((uint64_t)1 << 21));
    CHECK(n == 30 && !strcmp(s, "7-8, 10-22, 320-329, 331-335"), "625 gaps: %d \"%s\"", n, s);

    decklink_vbi_layout(&l, 525);
    all = ((uint64_t)1 << l.rows) - 1;
    n = decklink_vbi_describe(s, sizeof(s), &l, all);
    CHECK(n == 26 && !strcmp(s, "8-20, 270-282"), "525 all: %d \"%s\"", n, s);
    /* only line 14 (row 13) */
    for (r = 0; r < l.rows; r++)
        if (l.line[r] == 14)
            break;
    n = decklink_vbi_describe(s, sizeof(s), &l, (uint64_t)1 << r);
    CHECK(n == 1 && !strcmp(s, "14"), "525 one: %d \"%s\"", n, s);
    /* a short buffer is cut, never overrun */
    memset(s, 0x7f, sizeof(s));
    decklink_vbi_describe(s, 6, &l, all);
    CHECK(strlen(s) < 6 && s[6] == 0x7f, "short buffer: \"%s\"", s);
}

int main(void)
{
    test_layout();
    test_black();
    test_fill(625, 0);
    test_fill(625, 1);
    test_fill(525, 0);
    test_fill(525, 1);
    test_describe();
    if (failures) {
        printf("decklink_vbi_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("decklink_vbi_test: all passed\n");
    return 0;
}
