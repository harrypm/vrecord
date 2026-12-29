/*
 * VideoPicture.cpp (VrecordQt6 scopes)
 *
 * The picker's Video: the frame the scopes read (the input's decoded 4:2:2,
 * SD at its own raster with the VBI rows cropped off, HD halved) shown as a
 * picture, so a place in the group window or a pop-out can hold the picture
 * beside the scopes, e.g. on a second screen at full size (F11).
 *
 * Studio range in (Y 64-940, Cb / Cr 64-960 around 512); Rec. 601 for SD
 * and Rec. 709 for HD, as the preview's conversion uses; chroma between two
 * co-sited samples is their mean. Shown at the picture's display aspect
 * (SD: the capture's Aspect choice over the whole line, as the input preview
 * shows it), with Qt's smooth scaling. Field 1 / Field 2 shows that field's
 * lines (the frame's even / odd lines, as the vectorscope's Field picks
 * them), each doubled: one video head's field on its own.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeRenderers.h"

#include <QPainter>

#include <algorithm>
#include <array>
#include <cmath>

namespace Scopes {

namespace {

// 10-bit code -> its share of an 8-bit R'G'B' value, x 256
struct Matrix {
    std::array<int, 1024> y{};
    std::array<int, 1024> rFromCr{};
    std::array<int, 1024> gFromCb{};
    std::array<int, 1024> gFromCr{};
    std::array<int, 1024> bFromCb{};
};

Matrix makeMatrix(double kr, double kb) {
    const double kg = 1.0 - kr - kb;
    Matrix m;
    for (int code = 0; code < 1024; ++code) {
        const double luma = (code - 64) / 876.0;
        const double chroma = (code - 512) / 896.0;
        const auto scaled = [](double v) { return int(std::lround(v * 255.0 * 256.0)); };
        m.y[size_t(code)] = scaled(luma);
        m.rFromCr[size_t(code)] = scaled(2.0 * (1.0 - kr) * chroma);
        m.gFromCb[size_t(code)] = scaled(2.0 * kb * (1.0 - kb) / kg * chroma);
        m.gFromCr[size_t(code)] = scaled(2.0 * kr * (1.0 - kr) / kg * chroma);
        m.bFromCb[size_t(code)] = scaled(2.0 * (1.0 - kb) * chroma);
    }
    return m;
}

const Matrix& rec601() {
    static const Matrix m = makeMatrix(0.299, 0.114);
    return m;
}

const Matrix& rec709() {
    static const Matrix m = makeMatrix(0.2126, 0.0722);
    return m;
}

inline int to8(int v) {
    return std::clamp((v + 128) >> 8, 0, 255);
}

inline uint16_t code(uint16_t v) {
    return std::min<uint16_t>(v, 1023);
}

// SD: the Aspect choice the frame carries (4:3 when not known) - the
// picture's, so VBI rows above it make the frame that much taller, as the
// input preview shows it; HD: square pixels
double displayAspect(const Frame& frame) {
    if (frame.lines == 0) {
        return frame.height > 0 ? double(frame.width) / frame.height : 16.0 / 9.0;
    }
    const double picture = frame.displayAspect > 0.0 ? frame.displayAspect : 4.0 / 3.0;
    if (frame.vbiRows > 0 && frame.vbiRows < frame.height) {
        return picture * (frame.height - frame.vbiRows) / frame.height;
    }
    return picture;
}

}  // namespace

QImage renderVideo(const Frame& frame, const Settings& settings, const QSize& size) {
    if (!size.isValid() || size.width() < 2 || size.height() < 2) {
        return QImage();
    }
    if (!frame.isValid()) {
        QImage empty(size, QImage::Format_RGB32);
        empty.fill(Qt::black);
        QPainter note(&empty);
        note.setPen(QColor(170, 170, 170));
        note.drawText(empty.rect(), Qt::AlignCenter, QStringLiteral("No picture"));
        return empty;
    }

    // the lines shown: every line, or one field's
    const int field = std::clamp(settings.videoField, 0, 2);
    const int firstLine = field == 2 ? 1 : 0;
    const int step = field == 0 ? 1 : 2;
    const int rows = (frame.height - firstLine + step - 1) / step;
    if (rows <= 0) {
        return QImage();
    }

    const Matrix& m = frame.lines == 0 ? rec709() : rec601();
    QImage picture(frame.width, rows, QImage::Format_RGB32);
    const int chromaWidth = frame.width / 2;
    for (int row = 0; row < rows; ++row) {
        const int line = firstLine + row * step;
        const uint16_t* y = frame.yLine(line);
        const uint16_t* cb = frame.cbLine(line);
        const uint16_t* cr = frame.crLine(line);
        auto* out = reinterpret_cast<QRgb*>(picture.scanLine(row));
        for (int x = 0; x < frame.width; ++x) {
            const int c = x / 2;
            int u = code(cb[c]);
            int v = code(cr[c]);
            if ((x & 1) && c + 1 < chromaWidth) {
                u = (u + code(cb[c + 1]) + 1) / 2;
                v = (v + code(cr[c + 1]) + 1) / 2;
            }
            const int luma = m.y[code(y[x])];
            out[x] = qRgb(to8(luma + m.rFromCr[size_t(v)]),
                          to8(luma - m.gFromCb[size_t(u)] - m.gFromCr[size_t(v)]),
                          to8(luma + m.bFromCb[size_t(u)]));
        }
    }

    // the largest picture of the display aspect that fits; the view centres it
    const double aspect = displayAspect(frame);
    int width = size.width();
    int height = int(std::lround(width / aspect));
    if (height > size.height()) {
        height = size.height();
        width = int(std::lround(height * aspect));
    }
    width = std::clamp(width, 1, size.width());
    height = std::clamp(height, 1, size.height());
    return picture.scaled(width, height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
}

}  // namespace Scopes
