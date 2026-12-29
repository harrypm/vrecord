/*
 * RgbParade.cpp (VrecordQt6 scopes)
 * RGB parade, drawn into an image
 *
 * Ported from tbc-tools tbc-analyse tbcsource.cpp renderRgbParadeScopeImage()
 * (the RGB Scope dialog's image; GPL-3.0-or-later, (c) 2018-2025 Simon Inns
 * and the tbc-tools authors): R / G / B side by side, density shown as
 * sqrt(count) x 48 (at least 20) added in the channel's colour, the 0 / 64 /
 * 128 / 192 / 255 guides, the 16 / 235 legal-range markers and the R G B
 * labels. With MISRC GUI's parade options (gui_histogram_panel.c, harrypm
 * 2026-11-27/28): Channel RGB / R / G / B / W (luma), Area Active / Full,
 * Range 8-bit 0-255 or 10-bit 0-1023.
 *
 * Changed for vrecord: the R'G'B' values come from the decoded 4:2:2 frame's
 * 10-bit Y / Cb / Cr (Rec. 601, studio range, not clipped: a value outside
 * the range sits on its edge), so a super-white shows above 235 / 940 as on
 * MISRC's parade; the 10-bit range puts its guides at 0 / 256 / 512 / 768 /
 * 1023 and the legal markers at 64 / 940.
 */

#include "ScopeRenderers.h"

#include <QFont>
#include <QPainter>
#include <QPen>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace Scopes {

QImage renderRgbParade(const Frame& frame, const Settings& settings, const QSize& targetSize)
{
    const qint32 requestedWidth = targetSize.width() > 0 ? targetSize.width() : frame.width;
    const qint32 requestedHeight = targetSize.height() > 0 ? targetSize.height() : frame.height;
    const qint32 scopeWidth = qBound<qint32>(192, requestedWidth, 2048);
    const qint32 scopeHeight = qBound<qint32>(120, requestedHeight, 1536);

    QImage scopeImage(scopeWidth, scopeHeight, QImage::Format_RGB32);
    scopeImage.fill(Qt::black);

    const qint32 leftAxisWidth = qBound<qint32>(20, scopeWidth / 11, 64);
    const qint32 rightPadding = qBound<qint32>(4, scopeWidth / 64, 16);
    const qint32 topPadding = qBound<qint32>(12, scopeHeight / 14, 52);
    const qint32 bottomPadding = qBound<qint32>(10, scopeHeight / 12, 48);
    const QRect plotRect(leftAxisWidth,
                         topPadding,
                         qMax<qint32>(1, scopeWidth - leftAxisWidth - rightPadding),
                         qMax<qint32>(1, scopeHeight - topPadding - bottomPadding));
    const qint32 plotHeight = qMax<qint32>(1, plotRect.height());

    // MISRC GUI's range: 8-bit codes (0-255) or 10-bit (0-1023)
    const bool tenBit = settings.parade10bit;
    const qint32 maxCode = tenBit ? 1023 : 255;

    auto mapCodeValueToY = [&](qint32 value) {
        const qint32 clamped = qBound<qint32>(0, value, maxCode);
        if (plotHeight <= 1) {
            return plotRect.top();
        }
        const qint32 localY = (plotHeight - 1) - ((clamped * (plotHeight - 1)) / maxCode);
        return plotRect.top() + localY;
    };

    // MISRC GUI's channel: RGB (three sections) or one of R / G / B / W
    struct Section { int channel; QColor colour; QString label; };
    static const std::array<QColor, 4> channelColors = {
        QColor(255, 96, 96),
        QColor(96, 255, 128),
        QColor(128, 176, 255),
        QColor(230, 230, 230)
    };
    static const std::array<QString, 4> channelLabels = {
        QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("W")
    };
    QVector<Section> sections;
    if (settings.paradeChannel == 0) {
        for (int c = 0; c < 3; ++c) {
            sections.push_back({c, channelColors[size_t(c)], channelLabels[size_t(c)]});
        }
    } else {
        const int c = qBound(1, settings.paradeChannel, 4) - 1;
        sections.push_back({c, channelColors[size_t(c)], channelLabels[size_t(c)]});
    }
    const qint32 sectionCount = sections.size();

    if (frame.isValid()) {
        // Area: Active (the 704 active samples of the picture's lines, no VBI
        // rows) / Full (every sample of every row)
        const qint32 edge = settings.paradeFullArea ? 0 : static_cast<qint32>(std::lround(8.0 * frame.width / std::max(1, frame.sourceWidth)));
        qint32 sourceXStart = qBound<qint32>(0, edge, frame.width - 1);
        qint32 sourceXEnd = qBound<qint32>(sourceXStart + 1, frame.width - edge, frame.width);
        const qint32 sourceYStart = settings.paradeFullArea ? 0 : qBound<qint32>(0, frame.vbiRows, frame.height - 1);
        const qint32 sourceYEnd = frame.height;

        const qint32 sourceWidth = qMax<qint32>(1, sourceXEnd - sourceXStart);
        const qint32 sourceHeight = qMax<qint32>(1, sourceYEnd - sourceYStart);
        const qint32 xDenominator = qMax<qint32>(1, sourceWidth - 1);
        const qint32 channelRenderWidth = qMax<qint32>(1, plotRect.width() / sectionCount);
        const qint32 sampleStepX = qMax<qint32>(1, sourceWidth / channelRenderWidth);
        const qint32 sampleStepY = qMax<qint32>(1, sourceHeight / qMax<qint32>(1, plotHeight * 2));

        struct WaveformChannel {
            qint32 startX = 0;
            qint32 width = 1;
            QVector<quint16> bins;
        };
        QVector<WaveformChannel> waveformChannels(sectionCount);
        for (qint32 s = 0; s < sectionCount; ++s) {
            const qint32 channelStart = plotRect.left() + ((s * plotRect.width()) / sectionCount);
            const qint32 channelEnd = plotRect.left() + (((s + 1) * plotRect.width()) / sectionCount);
            WaveformChannel& waveformChannel = waveformChannels[s];
            waveformChannel.startX = channelStart;
            waveformChannel.width = qMax<qint32>(1, channelEnd - channelStart);
            waveformChannel.bins.fill(0, waveformChannel.width * plotHeight);
        }

        // R'G'B' (and W = Y') in 10-bit studio codes from Y / Cb / Cr, in
        // fixed point (x 4096): Rec. 601, chroma scaled from its 896-code
        // excursion to luma's 876
        constexpr double kChromaToLuma = 876.0 / 896.0;
        constexpr qint32 kR = qint32(1.402 * kChromaToLuma * 4096.0 + 0.5);
        constexpr qint32 kGb = qint32(0.344136 * kChromaToLuma * 4096.0 + 0.5);
        constexpr qint32 kGr = qint32(0.714136 * kChromaToLuma * 4096.0 + 0.5);
        constexpr qint32 kB = qint32(1.772 * kChromaToLuma * 4096.0 + 0.5);
        const auto channelValueAt = [tenBit](int y, int cb, int cr, int channel) -> qint32 {
            qint32 v10 = y;
            switch (channel) {
            case 0: v10 = y + ((kR * (cr - 512) + 2048) >> 12); break;
            case 1: v10 = y - ((kGb * (cb - 512) + kGr * (cr - 512) - 2048) >> 12); break;
            case 2: v10 = y + ((kB * (cb - 512) + 2048) >> 12); break;
            default: break;
            }
            return tenBit ? v10 : (v10 + 2) >> 2;
        };

        // the plot row of every code value and the column of every sample,
        // once per image (tbc-analyse's mapping, looked up)
        std::vector<qint32> rowOfCode(size_t(maxCode) + 1);
        for (qint32 code = 0; code <= maxCode; ++code) {
            rowOfCode[size_t(code)] = mapCodeValueToY(code) - plotRect.top();
        }
        QVector<std::vector<qint32>> columnOf(sectionCount);
        for (qint32 s = 0; s < sectionCount; ++s) {
            const qint32 w = waveformChannels[s].width;
            columnOf[s].resize(size_t(sourceWidth));
            for (qint32 offset = 0; offset < sourceWidth; ++offset) {
                columnOf[s][size_t(offset)] = (w <= 1) ? 0 : ((offset * (w - 1)) / xDenominator);
            }
        }

        for (qint32 sourceY = sourceYStart; sourceY < sourceYEnd; sourceY += sampleStepY) {
            const uint16_t* yLine = frame.yLine(sourceY);
            const uint16_t* cbLine = frame.cbLine(sourceY);
            const uint16_t* crLine = frame.crLine(sourceY);
            for (qint32 sourceX = sourceXStart; sourceX < sourceXEnd; sourceX += sampleStepX) {
                const int yv = yLine[sourceX];
                const int cb = cbLine[sourceX / 2];
                const int cr = crLine[sourceX / 2];
                const qint32 sourceOffsetX = sourceX - sourceXStart;
                for (qint32 s = 0; s < sectionCount; ++s) {
                    WaveformChannel& waveformChannel = waveformChannels[s];
                    const qint32 localX = columnOf[s][size_t(sourceOffsetX)];
                    const qint32 value = qBound<qint32>(0, channelValueAt(yv, cb, cr, sections[s].channel), maxCode);
                    const qint32 mappedY = rowOfCode[size_t(value)];
                    quint16& binValue = waveformChannel.bins.data()[(mappedY * waveformChannel.width) + localX];
                    if (binValue < std::numeric_limits<quint16>::max()) {
                        ++binValue;
                    }
                }
            }
        }

        // brightness of a count: sqrt(count) x 48, 20 at least, 255 from 29 on
        std::array<qint32, 30> intensityOf{};
        for (int density = 1; density < 30; ++density) {
            intensityOf[size_t(density)] = qBound<qint32>(20, static_cast<qint32>(std::sqrt(static_cast<double>(density)) * 48.0), 255);
        }

        for (qint32 s = 0; s < sectionCount; ++s) {
            const WaveformChannel& waveformChannel = waveformChannels[s];
            const QColor channelColor = sections[s].colour;
            for (qint32 localY = 0; localY < plotHeight; ++localY) {
                QRgb* scanLine = reinterpret_cast<QRgb*>(scopeImage.scanLine(plotRect.top() + localY));
                const quint16* binRow = waveformChannel.bins.constData() + (localY * waveformChannel.width);
                for (qint32 localX = 0; localX < waveformChannel.width; ++localX) {
                    const quint16 density = binRow[localX];
                    if (density == 0) {
                        continue;
                    }

                    const qint32 intensity = density < 30 ? intensityOf[density] : 255;
                    const qint32 addRed = (channelColor.red() * intensity) / 255;
                    const qint32 addGreen = (channelColor.green() * intensity) / 255;
                    const qint32 addBlue = (channelColor.blue() * intensity) / 255;

                    const qint32 targetX = waveformChannel.startX + localX;
                    const QRgb current = scanLine[targetX];
                    scanLine[targetX] = qRgb(
                        qMin<qint32>(255, qRed(current) + addRed),
                        qMin<qint32>(255, qGreen(current) + addGreen),
                        qMin<qint32>(255, qBlue(current) + addBlue));
                }
            }
        }
    }

    QPainter scopePainter(&scopeImage);
    scopePainter.setRenderHint(QPainter::Antialiasing, false);

    scopePainter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    scopePainter.setPen(QPen(QColor(150, 150, 150), 1));
    scopePainter.drawRect(plotRect.adjusted(0, 0, -1, -1));
    for (qint32 s = 1; s < sectionCount; ++s) {
        scopePainter.drawLine(plotRect.left() + ((plotRect.width() * s) / sectionCount),
                              plotRect.top(),
                              plotRect.left() + ((plotRect.width() * s) / sectionCount),
                              plotRect.bottom());
    }

    const std::array<qint32, 5> rangeGuideValues = tenBit ? std::array<qint32, 5>{0, 256, 512, 768, 1023}
                                                          : std::array<qint32, 5>{0, 64, 128, 192, 255};
    for (const qint32 value : rangeGuideValues) {
        const bool majorGuide = (value == rangeGuideValues[0] || value == rangeGuideValues[2] || value == rangeGuideValues[4]);
        scopePainter.setPen(QPen(majorGuide ? QColor(110, 110, 110) : QColor(80, 80, 80), 1));
        const qint32 yPosition = mapCodeValueToY(value);
        scopePainter.drawLine(plotRect.left(), yPosition, plotRect.right(), yPosition);
    }

    const std::array<qint32, 2> legalRangeMarkers = tenBit ? std::array<qint32, 2>{64, 940} : std::array<qint32, 2>{16, 235};
    scopePainter.setPen(QPen(QColor(150, 150, 150, 200), 1, Qt::DashLine));
    for (const qint32 value : legalRangeMarkers) {
        const qint32 yPosition = mapCodeValueToY(value);
        scopePainter.drawLine(plotRect.left(), yPosition, plotRect.right(), yPosition);
    }

    QFont axisFont = scopePainter.font();
    axisFont.setPointSize(qMax<qint32>(7, scopeHeight / 42));
    scopePainter.setFont(axisFont);
    const qint32 axisLabelWidth = qMax<qint32>(10, leftAxisWidth - 6);
    for (const qint32 value : rangeGuideValues) {
        const qint32 yPosition = mapCodeValueToY(value);
        scopePainter.setPen(QColor(205, 205, 205));
        scopePainter.drawText(QRect(2, yPosition - 8, axisLabelWidth, 16),
                              Qt::AlignRight | Qt::AlignVCenter,
                              QString::number(value));
    }

    scopePainter.setPen(QColor(170, 170, 170));
    scopePainter.drawText(QRect(plotRect.left(),
                                qMax<qint32>(0, scopeHeight - bottomPadding),
                                plotRect.width(),
                                bottomPadding),
                          Qt::AlignLeft | Qt::AlignVCenter,
                          tenBit ? QStringLiteral("10-bit range 0-1023") : QStringLiteral("8-bit range 0-255"));

    QFont labelFont = scopePainter.font();
    labelFont.setPointSize(qMax<qint32>(8, scopeHeight / 36));
    labelFont.setBold(true);
    scopePainter.setFont(labelFont);

    for (qint32 s = 0; s < sectionCount; ++s) {
        const qint32 channelStart = plotRect.left() + ((s * plotRect.width()) / sectionCount);
        const qint32 channelEnd = plotRect.left() + (((s + 1) * plotRect.width()) / sectionCount);
        scopePainter.setPen(sections[s].colour);
        scopePainter.drawText(QRect(channelStart,
                                    2,
                                    qMax<qint32>(8, channelEnd - channelStart),
                                    qMax<qint32>(10, topPadding - 2)),
                              Qt::AlignHCenter | Qt::AlignVCenter,
                              sections[s].label);
    }
    scopePainter.end();

    if (!frame.isValid()) {
        QPainter note(&scopeImage);
        note.setPen(QColor(170, 170, 170));
        note.drawText(plotRect, Qt::AlignCenter, QStringLiteral("No data"));
    }
    return scopeImage;
}

QImage render(const Frame& frame, const Settings& settings, const QSize& size)
{
    switch (settings.type) {
    case Type::Waveform:
        return renderWaveform(frame, settings, size);
    case Type::Vectorscope:
        return renderVectorscope(frame, settings, size);
    case Type::RgbParade:
        return renderRgbParade(frame, settings, size);
    case Type::Video:
        return renderVideo(frame, settings, size);
    }
    return QImage();
}

}  // namespace Scopes
