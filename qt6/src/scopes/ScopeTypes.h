/*
 * VrecordQt6 scopes - shared types.
 *
 * The scopes (waveform monitor, vectorscope, RGB parade) are ported from
 * tbc-tools' tbc-analyse (Qt6) with MISRC GUI's changes; MISRC GUI's panel
 * model (a picker per panel, pop-out windows, Quad grouping) is how they are
 * shown. They read the input's decoded 4:2:2 picture, unscaled, as 10-bit
 * Y / Cb / Cr planes (ScopeFrame) that the live preview's ffmpeg sends next
 * to the picture it shows (ScopeFeed). The picker also offers that picture
 * itself (Video), so a Quad can hold the picture beside the three scopes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QPalette>
#include <QSize>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <vector>

namespace Scopes {

// one decoded frame: 10-bit studio-range code values (Y 64-940, Cb/Cr 64-960
// around 512), 4:2:2 - Cb and Cr have width / 2 samples a line
struct Frame {
    int width = 0;
    int height = 0;
    // the source's line standard: 625 (PAL / SECAM), 525 (NTSC); 0 = not SD
    // (HD: the feed is half the source's size)
    int lines = 625;
    // SD with the VBI lines (a VBI pin mode or DeckLink VBI frame, 720x608 /
    // 720x512, while the preview shows them): the top rows that are VBI
    // lines, the picture below them; 0 = the picture only. The waveform
    // monitor plots them with the picture; the vectorscope's and the
    // parade's Active area leave them out, Full takes them
    int vbiRows = 0;
    // the source's samples a line before the feed scaled it (720 SD, 1920 HD)
    int sourceWidth = 720;
    // SD: the picture's display aspect, the capture's Aspect choice (4:3 or
    // 16:9 for the whole 720-sample line, as the input preview shows it);
    // 0 = not known: 4:3. HD has square pixels: width / height.
    double displayAspect = 0.0;
    std::vector<uint16_t> y;
    std::vector<uint16_t> cb;
    std::vector<uint16_t> cr;
    quint64 sequence = 0;

    bool isValid() const {
        return width > 1 && height > 0 && y.size() >= size_t(width) * size_t(height)
               && cb.size() >= size_t(width / 2) * size_t(height) && cr.size() >= size_t(width / 2) * size_t(height);
    }
    const uint16_t* yLine(int line) const { return y.data() + size_t(line) * size_t(width); }
    const uint16_t* cbLine(int line) const { return cb.data() + size_t(line) * size_t(width / 2); }
    const uint16_t* crLine(int line) const { return cr.data() + size_t(line) * size_t(width / 2); }
};

// bytes of one frame on the feed: yuv422p (8 bits) or yuv422p10le (10)
inline qsizetype frameBytes(int width, int height, int bits = 10) {
    const qsizetype bytes = bits > 8 ? 2 : 1;
    return (qsizetype(width) * height + 2 * qsizetype(width / 2) * height) * bytes;
}

// 75% colour bars (SMPTE / EBU order: white, yellow, cyan, green, magenta,
// red, blue), the self-test's and the screenshots' reference picture
Frame colourBars(int width, int height, int lines, double percent = 0.75);

// Video: the picture the scopes read, not a scope
enum class Type { Waveform = 0, Vectorscope = 1, RgbParade = 2, Video = 3 };
constexpr int kTypeCount = 4;
QString typeName(Type type);       // "Waveform monitor", "Vectorscope", "RGB parade", "Video"
QString typeKey(Type type);        // "waveform", "vectorscope", "parade", "video" (CLI, settings)
bool typeFromKey(const QString& key, Type* type);
// what the group window's places 1-4 start as: waveform monitor,
// vectorscope, RGB parade, Video (four different views in a Quad)
Type groupDefaultType(int place);

struct Settings {
    Type type = Type::Waveform;

    // Waveform monitor (tbc-analyse WaveformMonitorDialog)
    double wfmGain = 3.0;            // Intensity 0.1-10x, 3.0x default
    bool wfmPhosphor = false;        // green on black
    bool wfmMillivolts = false;      // axis: IRE (false) / mV
    bool wfmWholeLine = false;       // Range: Active video / Whole line

    // Vectorscope (tbc-analyse VectorscopeDialog, Basic page)
    int vecGraticule = 1;            // 0 None, 1 75% bars, 2 100% bars, 3 Both
    bool vecDefocus = false;
    bool vecBlend = false;           // Blend colors
    bool vecMultiColour = false;
    int vecField = 0;                // 0 All, 1 Field 1, 2 Field 2
    bool vecDensity = false;         // Mode: Point plot / Density plot
    int vecIntensity = 5;            // 1-10, 5 = tbc-analyse's original look
    bool vecFullArea = false;        // Scope area: Active video / Full frame

    // RGB parade (tbc-analyse RGB scope, MISRC GUI's parade options)
    int paradeChannel = 0;           // 0 RGB, 1 R, 2 G, 3 B, 4 W (luma)
    bool parade10bit = false;        // Range: 8-bit 0-255 / 10-bit 0-1023
    bool paradeFullArea = false;     // Area: Active / Full

    // Video
    int videoField = 0;              // 0 All, 1 Field 1, 2 Field 2 (that field's lines, doubled)

    // colours of the window, for the waveform monitor's non-phosphor look
    QPalette palette;

    void load(const QString& group);   // QSettings group, e.g. "scopes/mini"
    void save(const QString& group) const;

    // command-line parity (VrecordQt6 --cli scope-settings): every setting as
    // "name=value  (choices)", and one set by name
    QStringList describe() const;
    bool set(const QString& name, const QString& value, QString* error);
};

// the picker's order
QStringList typeNames();

}  // namespace Scopes
