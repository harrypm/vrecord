/******************************************************************************
 * VectorScope.cpp (VrecordQt6 scopes)
 * Vectorscope, drawn into an image
 *
 * Ported from tbc-tools tbc-analyse vectorscopedialog.cpp, the Basic page
 * (GPL-3.0-or-later; (c) 2018-2025 Simon Inns, 2022 Adam Sampson), whose
 * graticule MISRC GUI's vectorscope panel ports too: 2-degree ticks,
 * crosshair, colour-bar target boxes with zones (75%, 100% or both), the
 * per-target colours, NTSC I/Q axes, the colour-burst boxes, and the
 * multi-colour point colouriser (BT.601 inverse at Y=0.5). The graticule
 * helpers below are tbc-analyse's, unchanged.
 *
 * Changed for vrecord:
 *  - input is the decoded 4:2:2 Cb / Cr (10-bit studio range), converted to
 *    tbc's U / V units: U = 0.492111 (B'-Y') and V = 0.877283 (R'-Y') - the
 *    BT.601 scaling the graticule's targets use - times the system's
 *    black-to-white range (tbc's ireRange); each chroma sample is plotted for
 *    both luma samples it covers, as tbc-analyse's 4:4:4 frame would
 *  - the points go straight into the image buffer (tbc-analyse draws each
 *    with QPainter::drawPoint, too slow for a live picture): opaque points,
 *    or added with the same alpha as QPainter's Plus composition for blend /
 *    density / translucent / bold (2 px) points; the graticule is drawn once
 *    per system and target set and laid over
 *  - Field 1 / Field 2 = even / odd frame lines; Scope area Active video (the
 *    704 active samples) or Full frame; Custom (a selection on tbc-analyse's
 *    picture) and the Advanced composite tab (needs the composite signal and
 *    its burst) are not here
 ******************************************************************************/

#include "ScopeRenderers.h"

#include "cvbs_signal_constants.h"
#include "tbcmetadata.h"

#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QMutex>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMajorMarkerLengthPixels = 18.0;
constexpr double kMinorMarkerLengthPixels = 10.0;
constexpr double kIqLabelOffsetPixels = 22.0;
constexpr double kColorLabelOffsetPixels = 48.0;
constexpr double kZoneHalfAngleDegrees = 13.0;
constexpr double kZoneHalfRadialSpanPercent = 0.14;
constexpr double kTargetBoxSizePixels = 42.0;
constexpr double kTargetCrosshairSizePixels = 22.0;

constexpr double kNtscIAxisDegrees = 147.0;
constexpr double kNtscNegIAxisDegrees = -33.0;
constexpr double kNtscQAxisDegrees = 57.0;
constexpr double kNtscNegQAxisDegrees = -123.0;
constexpr double kIqLabelAngularOffsetDegrees = 4.0;

// Colour-burst box geometry.  ITU-R BT.470-6 Table 2 item 2.16: the PAL burst
// swings +/-45 degrees about the -U axis with the V-switch; SMPTE 170M-2004
// section 8.4: the NTSC burst sits on the -U axis.
constexpr double kPalBurstVPositiveDegrees = 135.0;
constexpr double kPalBurstVNegativeDegrees = 225.0;
constexpr double kNtscBurstDegrees = 180.0;

// Nominal colour-burst peak amplitude as a fraction of the blanking-to-white
// range.  EBU Tech. 3280-E section 1.2: PAL burst is 300 mV peak-to-peak on a
// 700 mV luminance range.  SMPTE 170M-2004 section 8.4: NTSC burst is 40 IRE
// peak-to-peak on a 100 IRE range.
constexpr double kPalBurstAmplitudeFraction = 150.0 / 700.0;
constexpr double kNtscBurstAmplitudeFraction = 0.20;

constexpr double kBurstBoxSizePixels = 30.0;
constexpr double kBurstLabelOffsetPixels = 40.0;
constexpr double kBurstCrosshairSizePixels = 16.0;

QPointF pointFromStandardDegrees(double angleDegrees, double magnitude, qint32 halfSize)
{
    const double theta = (angleDegrees * kPi) / 180.0;
    const double x = static_cast<double>(halfSize) + (magnitude * std::cos(theta));
    const double y = static_cast<double>(halfSize) - (magnitude * std::sin(theta));
    return QPointF(x, y);
}

QColor vectorscopeTargetColor(qint32 rgb)
{
    switch (rgb) {
    case 1: return QColor(70, 150, 255, 120);  // Blue
    case 2: return QColor(70, 230, 120, 120);  // Green
    case 3: return QColor(90, 235, 235, 120);  // Cyan
    case 4: return QColor(255, 90, 90, 120);   // Red
    case 5: return QColor(230, 90, 230, 120);  // Magenta
    case 6: return QColor(245, 215, 80, 120);  // Yellow
    default: return QColor(255, 255, 255, 120);
    }
}

// Colourise a plotted point by its U/V position on the scope canvas via the
// BT.601 inverse matrix (ITU-R BT.470-6 / EBU Tech. 3280-E), ported from
// decode-orc's vectorscope dialog Pass-2.  Shared by the decoded and
// composite render paths: it recovers the BT.601 U/V coefficient from the
// canvas position, so it is agnostic to the units each path plots in (the
// decoded path scales U/V by ireRange in 16-bit units; the composite path by
// the system's blanking-to-white range in U10 units).
//
// Do NOT additionally divide by the 100%-bar magnitudes (0.436010 /
// 0.614975): that double-normalises and warps the recovered hue.
QColor colorizeScopePoint(qint32 px, qint32 py, qint32 ireRange)
{
    constexpr qint32 HALF_SIZE = 512;
    constexpr qint32 SCALE = 65536 / 1024;
    if (ireRange <= 0) return Qt::green;
    const double u_units = static_cast<double>((px - HALF_SIZE) * SCALE);
    const double v_units = -static_cast<double>((py - HALF_SIZE) * SCALE);
    // Recover the BT.601 U/V coefficient (U_bt601, V_bt601).
    const double u_n = u_units / ireRange;
    const double v_n = v_units / ireRange;
    // BT.601 inverse at Y=0.5:  B-Y = U/ku, R-Y = V/kv, G from luminance.
    const double r_raw = 0.5 + v_n / 0.877283;
    const double b_raw = 0.5 + u_n / 0.492111;
    const double g_raw = (0.5 - 0.299 * r_raw - 0.114 * b_raw) / 0.587;
    double r_c = std::clamp(r_raw, 0.0, 1.0);
    double g_c = std::clamp(g_raw, 0.0, 1.0);
    double b_c = std::clamp(b_raw, 0.0, 1.0);
    // Max-component normalise so the hue direction is always vivid;
    // the centre (U=V=0) gives equal components -> white.
    const double max_c = std::max({r_c, g_c, b_c});
    if (max_c > 0.001) {
        r_c /= max_c;
        g_c /= max_c;
        b_c /= max_c;
    } else {
        r_c = g_c = b_c = 1.0;
    }
    return QColor(static_cast<int>(r_c * 255), static_cast<int>(g_c * 255),
                  static_cast<int>(b_c * 255));
}

void drawReferenceAxis(QPainter &painter, qint32 halfSize, double angleDegrees, double innerMagnitude, double outerMagnitude)
{
    painter.drawLine(pointFromStandardDegrees(angleDegrees, innerMagnitude, halfSize),
                     pointFromStandardDegrees(angleDegrees, outerMagnitude, halfSize));
}

void drawCircleMarkers(QPainter &painter, qint32 size, qint32 halfSize, qint32 radius)
{
    (void) size;
    const double outerRadius = static_cast<double>(radius);
    for (qint32 degrees = 0; degrees < 360; degrees += 2) {
        const bool isMajor = (degrees % 10) == 0;
        const double markerLength = isMajor ? kMajorMarkerLengthPixels : kMinorMarkerLengthPixels;
        const double theta = (static_cast<double>(degrees) * kPi) / 180.0;
        const double x1 = static_cast<double>(halfSize) + ((outerRadius - markerLength) * std::cos(theta));
        const double y1 = static_cast<double>(halfSize) - ((outerRadius - markerLength) * std::sin(theta));
        const double x2 = static_cast<double>(halfSize) + (outerRadius * std::cos(theta));
        const double y2 = static_cast<double>(halfSize) - (outerRadius * std::sin(theta));
        painter.setPen(QPen(Qt::white, isMajor ? 2.0 : 1.0));
        painter.drawLine(QPointF(x1, y1), QPointF(x2, y2));
    }

    painter.setPen(QPen(Qt::white, 1.0));
    painter.drawEllipse(QPointF(halfSize, halfSize), outerRadius, outerRadius);
}

void drawNtscIqLabels(QPainter &painter, qint32 halfSize, qint32 radius)
{
    struct AxisLabel {
        const char *text;
        double angleDegrees;
        double labelOffsetDegrees;
    };
    constexpr AxisLabel axisLabels[] = {
        {"I", kNtscIAxisDegrees, kIqLabelAngularOffsetDegrees},
        {"Q", kNtscQAxisDegrees, -kIqLabelAngularOffsetDegrees},
        {"-I", kNtscNegIAxisDegrees, -kIqLabelAngularOffsetDegrees},
        {"-Q", kNtscNegQAxisDegrees, kIqLabelAngularOffsetDegrees},
    };

    QFont labelFont = painter.font();
    labelFont.setPointSize(24);
    labelFont.setBold(true);
    painter.setFont(labelFont);
    painter.setPen(QPen(QColor(200, 200, 200), 1));

    const double labelRadius = static_cast<double>(radius) - kIqLabelOffsetPixels;
    for (const AxisLabel &axisLabel : axisLabels) {
        const QPointF centre = pointFromStandardDegrees(axisLabel.angleDegrees + axisLabel.labelOffsetDegrees,
                                                        labelRadius,
                                                        halfSize);
        const QString text = QString::fromUtf8(axisLabel.text);
        const QFontMetrics metrics(labelFont);
        const QRect textRect = metrics.boundingRect(text);
        painter.drawText(static_cast<qint32>(centre.x()) - (textRect.width() / 2),
                         static_cast<qint32>(centre.y()) + (textRect.height() / 3),
                         text);
    }
}

void drawColorZone(QPainter &painter, qint32 halfSize, qint32 radius, double angleDegrees, double magnitude, const QColor &color)
{
    const double zoneHalfAngleRadians = (kZoneHalfAngleDegrees * kPi) / 180.0;
    const double radialSpan = magnitude * kZoneHalfRadialSpanPercent;
    const double innerRadius = std::max(0.0, magnitude - radialSpan);
    const double outerRadius = std::min(static_cast<double>(radius), magnitude + radialSpan);
    const double angleRadians = (angleDegrees * kPi) / 180.0;

    QPainterPath zonePath;
    zonePath.moveTo(pointFromStandardDegrees(angleDegrees - kZoneHalfAngleDegrees, innerRadius, halfSize));
    for (qint32 step = 0; step <= 12; ++step) {
        const double t = static_cast<double>(step) / 12.0;
        const double arcRadians = angleRadians - zoneHalfAngleRadians + (t * zoneHalfAngleRadians * 2.0);
        const double arcDegrees = (arcRadians * 180.0) / kPi;
        zonePath.lineTo(pointFromStandardDegrees(arcDegrees, outerRadius, halfSize));
    }
    for (qint32 step = 12; step >= 0; --step) {
        const double t = static_cast<double>(step) / 12.0;
        const double arcRadians = angleRadians - zoneHalfAngleRadians + (t * zoneHalfAngleRadians * 2.0);
        const double arcDegrees = (arcRadians * 180.0) / kPi;
        zonePath.lineTo(pointFromStandardDegrees(arcDegrees, innerRadius, halfSize));
    }
    zonePath.closeSubpath();

    QColor fillColor = color;
    fillColor.setAlpha(52);
    QColor outlineColor = color;
    outlineColor.setAlpha(180);
    painter.save();
    painter.setPen(QPen(outlineColor, 1));
    painter.setBrush(fillColor);
    painter.drawPath(zonePath);
    painter.restore();
}

void drawTargetBox(QPainter &painter, const QPointF &centerPoint, const QColor &color,
                   double boxSize = kTargetBoxSizePixels,
                   double crosshairSize = kTargetCrosshairSizePixels)
{
    const double halfBox = boxSize / 2.0;
    const double halfCrosshair = crosshairSize / 2.0;
    const QRectF boxRect(centerPoint.x() - halfBox, centerPoint.y() - halfBox,
                         boxSize, boxSize);

    QColor outlineColor = color;
    outlineColor.setAlpha(220);
    painter.save();
    painter.setPen(QPen(outlineColor, 2));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(boxRect);
    painter.drawLine(QPointF(centerPoint.x() - halfCrosshair, centerPoint.y()),
                     QPointF(centerPoint.x() + halfCrosshair, centerPoint.y()));
    painter.drawLine(QPointF(centerPoint.x(), centerPoint.y() - halfCrosshair),
                     QPointF(centerPoint.x(), centerPoint.y() + halfCrosshair));
    painter.restore();
}

// Draw the shared graticule.  |compositeMode| selects the measurement
// graticule drawn over the Advanced tab's composite acquisition; the standard
// page always passes false and gets exactly the graticule it always had plus
// the colour-burst boxes.
void drawDecodeOrcStyleGraticule(QPainter &scopePainter, qint32 size, qint32 halfSize, qint32 radius,
                                 const TbcMetaData::VideoParameters &videoParameters,
                                 const QVector<double> &barPercents, bool compositeMode)
{
    scopePainter.save();
    scopePainter.setRenderHint(QPainter::Antialiasing, true);
    // The Advanced (composite) graticule uses decode-orc's strokes: 2 px
    // axes and a 4 px outer circle
    const double axisWidth = compositeMode ? 2.0 : 1.0;
    scopePainter.setPen(QPen(Qt::white, axisWidth));

    // Draw center cross hairs and main circle/tick markers.
    const qint32 axisFrom = compositeMode ? halfSize - radius : 0;
    const qint32 axisTo = compositeMode ? halfSize + radius : size - 1;
    scopePainter.drawLine(halfSize, axisFrom, halfSize, axisTo);
    scopePainter.drawLine(axisFrom, halfSize, axisTo, halfSize);
    drawCircleMarkers(scopePainter, size, halfSize, radius);
    if (compositeMode) {
        scopePainter.setPen(QPen(Qt::white, 4.0));
        scopePainter.drawEllipse(QPointF(halfSize, halfSize), radius, radius);
    }
    scopePainter.setPen(QPen(Qt::white, axisWidth));

    // NTSC I/Q reference axes + labels.
    if (videoParameters.system == NTSC) {
        const double innerMagnitude = 0.2 * static_cast<double>(radius);
        const double outerMagnitude = static_cast<double>(radius);
        drawReferenceAxis(scopePainter, halfSize, kNtscIAxisDegrees, innerMagnitude, outerMagnitude);
        drawReferenceAxis(scopePainter, halfSize, kNtscNegIAxisDegrees, innerMagnitude, outerMagnitude);
        drawReferenceAxis(scopePainter, halfSize, kNtscQAxisDegrees, innerMagnitude, outerMagnitude);
        drawReferenceAxis(scopePainter, halfSize, kNtscNegQAxisDegrees, innerMagnitude, outerMagnitude);
        drawNtscIqLabels(scopePainter, halfSize, radius);
    }

    // Draw color-bar target zones and boxes.
    const qint32 ireRange = videoParameters.white16bIre - videoParameters.black16bIre;
    if (ireRange > 0) {
        constexpr std::array<const char *, 7> colorLabelsUpper = {"", "B", "G", "Cy", "R", "Mg", "Yl"};
        constexpr std::array<const char *, 7> colorLabelsLower = {"", "b", "g", "cy", "r", "mg", "yl"};
        constexpr qint32 scopeScale = 65536 / 1024;
        // The composite plot's samples are scaled over the system's
        // blanking-to-white range, so its targets must be too (as in
        // decode-orc); the metadata's IRE range includes NTSC's setup and
        // would put NTSC targets ~12% too far out
        // Advanced: decode-orc's geometry, full scale (+/-32768) at the plot
        // radius, the same scale as the plotted samples
        const double uvScale = compositeMode
            ? static_cast<double>(radius)
            : static_cast<double>(ireRange) / static_cast<double>(scopeScale);

        // A composite (measurement) acquisition does not undo the PAL
        // V-switch, so its graticule carries two mirrored sets of targets -
        // upper case for the +V line phase, lower case for -V (ITU-R BT.470-6
        // Table 2 item 2.16).  A blanking-referenced composite measurement
        // also sees the NTSC/PAL_M encoder's 0.925 chroma scale, which the
        // decoded acquisition's picture-excursion normalisation hides
        // (SMPTE 170M-2004 section 10).
        // Drawn for every system so PAL and NTSC show the same graticule; on
        // NTSC, which has no V-switch, the -V set is a reference only
        const bool mirrorTargets = compositeMode;
        const double chromaScale = (compositeMode
                                    && (videoParameters.system == NTSC
                                        || videoParameters.system == PAL_M))
                                       ? 0.925
                                       : 1.0;

        // "Both" draws the 75% and 100% sets; the labels go on the outer one
        for (const double percent : barPercents) {
        const bool labelTargets = (percent == barPercents.last());
        for (qint32 phasePass = 0; phasePass < 2; phasePass++) {
            const bool mirror = (phasePass == 1);
            if (mirror && !mirrorTargets) continue;

            for (qint32 rgb = 1; rgb < 7; rgb++) {
                const double R = percent * static_cast<double>((rgb >> 2) & 1);
                const double G = percent * static_cast<double>((rgb >> 1) & 1);
                const double B = percent * static_cast<double>(rgb & 1);

                const double U = (R * -0.147141) + (G * -0.288869) + (B * 0.436010);
                const double V = (R * 0.614975)  + (G * -0.514965) + (B * -0.100010);
                const double plotV = mirror ? -V : V;

                const double uScaled = U * uvScale * chromaScale;
                const double vScaled = plotV * uvScale * chromaScale;
                const QPointF targetPoint(static_cast<double>(halfSize) + uScaled,
                                          static_cast<double>(halfSize) - vScaled);
                const double targetMagnitude = std::hypot(uScaled, vScaled);
                const double targetAngleDegrees = (std::atan2(plotV, U) * 180.0) / kPi;
                const QColor targetColor = vectorscopeTargetColor(rgb);

                drawColorZone(scopePainter, halfSize, radius, targetAngleDegrees, targetMagnitude, targetColor);
                drawTargetBox(scopePainter, targetPoint, targetColor);
                if (!labelTargets) continue;

                const QPointF labelPoint = pointFromStandardDegrees(targetAngleDegrees,
                                                                    targetMagnitude + kColorLabelOffsetPixels,
                                                                    halfSize);
                QFont labelFont = scopePainter.font();
                labelFont.setPointSize(14);
                labelFont.setBold(true);
                scopePainter.setFont(labelFont);

                QColor labelColor = targetColor;
                labelColor.setAlpha(255);
                scopePainter.setPen(QPen(labelColor, 1.0));

                const QString labelText = QString::fromUtf8(mirror ? colorLabelsLower[rgb]
                                                                   : colorLabelsUpper[rgb]);
                const QFontMetrics metrics(labelFont);
                const qint32 textWidth = metrics.horizontalAdvance(labelText);
                const qint32 textHeight = metrics.height();
                scopePainter.drawText(static_cast<qint32>(labelPoint.x()) - (textWidth / 2),
                                      static_cast<qint32>(labelPoint.y()) + (textHeight / 4),
                                      labelText);
            }
        }
        }

        // Colour-burst target boxes: PAL carries two, swung +/-45 degrees
        // about the -U axis with the V-switch (ITU-R BT.470-6 Table 2 item
        // 2.16); NTSC one on the -U axis (SMPTE 170M-2004 section 8.4).  PAL_M
        // swings with PAL but takes its burst amplitude from the NTSC levels
        // (ITU-R BT.1700-1 Annex 1 Part B).  SECAM/MESECAM carry FM chroma and
        // have no burst to box.
        if (videoParameters.system == PAL || videoParameters.system == NTSC
            || videoParameters.system == PAL_M) {
            const bool isPal = (videoParameters.system == PAL);
            const double burstFraction = isPal ? kPalBurstAmplitudeFraction
                                               : kNtscBurstAmplitudeFraction;
            // The graticule's scale maps one U10-domain chroma unit to one
            // pixel, so the box radius is the burst's peak amplitude in U10
            // units: its fraction of the system's blanking-to-white range.
            const double levelRangeU10 =
                static_cast<double>(tbc::cvbs::cvbs_white(videoParameters.system)
                                    - tbc::cvbs::cvbs_blanking(videoParameters.system));
            const double burstMagnitude = burstFraction * (compositeMode ? static_cast<double>(radius) : levelRangeU10);
            const QColor burstBoxColor(220, 220, 220);
            // PAL labels its two V-switch phases Burst (+V) and burst (-V)
            struct BurstTarget { double degrees; const char *label; };
            const QVector<BurstTarget> burstTargets = isPal
                ? QVector<BurstTarget>{{kPalBurstVPositiveDegrees, "Burst"}, {kPalBurstVNegativeDegrees, "burst"}}
                : QVector<BurstTarget>{{kNtscBurstDegrees, "Burst"}};
            QFont burstFont = scopePainter.font();
            burstFont.setPointSize(12);
            burstFont.setBold(true);
            const QFontMetrics burstMetrics(burstFont);
            for (const BurstTarget &target : burstTargets) {
                drawTargetBox(scopePainter, pointFromStandardDegrees(target.degrees, burstMagnitude, halfSize),
                              burstBoxColor, kBurstBoxSizePixels, kBurstCrosshairSizePixels);
                const QPointF labelPoint = pointFromStandardDegrees(target.degrees,
                                                                    burstMagnitude + kBurstLabelOffsetPixels, halfSize);
                const QString text = QString::fromLatin1(target.label);
                scopePainter.setFont(burstFont);
                scopePainter.setPen(QPen(burstBoxColor, 1.0));
                scopePainter.drawText(static_cast<qint32>(labelPoint.x()) - burstMetrics.horizontalAdvance(text) / 2,
                                      static_cast<qint32>(labelPoint.y()) + burstMetrics.height() / 4, text);
            }
        }
    }

    scopePainter.restore();
}

// ---------------------------------------------------------------------------
// vrecord: the decoded frame's levels as tbc-analyse's video parameters
// ---------------------------------------------------------------------------

constexpr qint32 SIZE = 1024;
constexpr qint32 SCALE = 65536 / SIZE;
constexpr qint32 HALF_SIZE = SIZE / 2;

TbcMetaData::VideoParameters videoParametersFor(int lines)
{
    TbcMetaData::VideoParameters vp;
    vp.system = lines == 525 ? NTSC : PAL;
    // tbc's 16-bit levels (cvbs_signal_constants.h): the decoded picture's
    // black-to-white excursion is tbc's ireRange
    if (vp.system == NTSC) {
        vp.black16bIre = tbc::cvbs::kTbcNtscBlack;
        vp.white16bIre = tbc::cvbs::kTbcNtscWhite;
        vp.blanking16bIre = tbc::cvbs::kTbcNtscBlanking;
    } else {
        vp.black16bIre = tbc::cvbs::kTbcPalBlanking;
        vp.white16bIre = tbc::cvbs::kTbcPalWhite;
        vp.blanking16bIre = tbc::cvbs::kTbcPalBlanking;
    }
    vp.isValid = true;
    return vp;
}

// 10-bit Cb / Cr -> tbc's U / V units (BT.601 U = 0.492111 (B'-Y'),
// V = 0.877283 (R'-Y'); B'-Y' = 1.772 Pb, R'-Y' = 1.402 Pr, Pb / Pr = (C - 512) / 896)
double uUnits(int cb10, qint32 ireRange) { return 0.492111 * 1.772 * (cb10 - 512) / 896.0 * ireRange; }
double vUnits(int cr10, qint32 ireRange) { return 0.877283 * 1.402 * (cr10 - 512) / 896.0 * ireRange; }

QVector<double> graticuleBarPercents(int graticule)
{
    if (graticule == 3) return {0.75, 1.0};
    if (graticule == 2) return {1.0};
    return {0.75};
}

// the graticule layer, once per system and target set
QImage graticuleLayer(int lines, int graticule)
{
    static QMutex mutex;
    static QHash<int, QImage> cache;
    const int key = (lines == 525 ? 1 : 0) * 8 + graticule;
    QMutexLocker lock(&mutex);
    auto it = cache.constFind(key);
    if (it != cache.constEnd()) {
        return it.value();
    }
    QImage layer(SIZE, SIZE, QImage::Format_ARGB32_Premultiplied);
    layer.fill(Qt::transparent);
    QPainter painter(&layer);
    drawDecodeOrcStyleGraticule(painter, SIZE, HALF_SIZE, HALF_SIZE - 1, videoParametersFor(lines),
                                graticuleBarPercents(graticule), false);
    painter.end();
    cache.insert(key, layer);
    return layer;
}

// the multi-colour colour of every canvas point, once per ireRange
const std::vector<QRgb>& colourLut(qint32 ireRange)
{
    static QMutex mutex;
    static QHash<qint32, std::vector<QRgb>> cache;
    QMutexLocker lock(&mutex);
    auto it = cache.find(ireRange);
    if (it == cache.end()) {
        std::vector<QRgb> lut(size_t(SIZE) * size_t(SIZE));
        for (qint32 y = 0; y < SIZE; ++y) {
            for (qint32 x = 0; x < SIZE; ++x) {
                lut[size_t(y) * SIZE + size_t(x)] = colorizeScopePoint(x, y, ireRange).rgb();
            }
        }
        it = cache.insert(ireRange, std::move(lut));
    }
    return it.value();
}

inline void addPixel(QRgb* bits, qint32 x, qint32 y, QRgb colour, int alpha)
{
    if (x < 0 || y < 0 || x >= SIZE || y >= SIZE) return;
    QRgb& p = bits[size_t(y) * SIZE + size_t(x)];
    p = qRgb(qMin(255, qRed(p) + (qRed(colour) * alpha) / 255), qMin(255, qGreen(p) + (qGreen(colour) * alpha) / 255),
             qMin(255, qBlue(p) + (qBlue(colour) * alpha) / 255));
}

inline void setPixel(QRgb* bits, qint32 x, qint32 y, QRgb colour)
{
    if (x < 0 || y < 0 || x >= SIZE || y >= SIZE) return;
    bits[size_t(y) * SIZE + size_t(x)] = colour | 0xff000000u;
}

}  // namespace

namespace Scopes {

// tbc-analyse VectorscopeDialog::getTraceImage, on the decoded 4:2:2 frame
QImage renderVectorscope(const Frame& frame, const Settings& settings, const QSize& size)
{
    const bool densityMode = settings.vecDensity;
    const bool blendColors = settings.vecBlend;
    const bool multiColour = settings.vecMultiColour;

    // Intensity (1..10, 5 = the original look).  Density plot: the additive
    // per-point alpha (14 at 5) scales by 2^((i - 5) / 1.5).  Point plot:
    // below 5 the points turn translucent and additive, so sparse areas dim
    // while dense vectors stay bright; above 5 they are drawn 2 px wide and
    // additive, a brighter, bolder trace.
    const int intensity = settings.vecIntensity;
    const double intensityScale = std::pow(2.0, (intensity - 5) / 1.5);
    const int densityAlpha = qBound(1, static_cast<int>(std::lround(14.0 * intensityScale)), 255);
    const int pointAlpha = qBound(1, static_cast<int>(std::lround(255.0 * qMin(1.0, intensityScale))), 255);
    const bool boldPoints = !densityMode && intensity > 5;

    QImage scopeImage(SIZE, SIZE, QImage::Format_ARGB32);
    scopeImage.fill(Qt::black);

    if (frame.isValid()) {
        const bool additivePoints = densityMode || pointAlpha < 255 || boldPoints || blendColors;
        QRgb* bits = reinterpret_cast<QRgb*>(scopeImage.bits());

        // Initialise a cheap, predictable random number generator, for defocussing
        std::minstd_rand randomEngine(12345);
        std::normal_distribution<double> normalDist(0.0, 100.0);
        const bool defocus = settings.vecDefocus;

        // Skip second field if first only is selected; skip first field if
        // second only is selected
        const qint32 fieldCount = settings.vecField != 1 ? 2 : 1;
        const qint32 startingFrame = settings.vecField != 2 ? 0 : 1;

        // Scope area: Active video (the 704 active samples of the picture's
        // lines: 8 samples a side at the source's rate, scaled with the feed,
        // and no VBI rows) / Full frame (every sample of every row). The VBI
        // rows are an even number, so a row's field stays its parity
        const qint32 edge = settings.vecFullArea ? 0 : static_cast<qint32>(std::lround(8.0 * frame.width / std::max(1, frame.sourceWidth)));
        const qint32 xStart = qBound<qint32>(0, edge, frame.width - 1);
        const qint32 xEnd = qBound<qint32>(xStart + 1, frame.width - edge, frame.width);
        const qint32 yStart = settings.vecFullArea ? 0 : qBound<qint32>(0, frame.vbiRows, frame.height - 1);
        const qint32 yEnd = frame.height;

        const TbcMetaData::VideoParameters videoParameters = videoParametersFor(frame.lines);
        const qint32 ireRange = videoParameters.white16bIre - videoParameters.black16bIre;
        const std::vector<QRgb>* lut = multiColour ? &colourLut(ireRange) : nullptr;

        // the plot offset of every Cb / Cr code
        std::array<double, 1024> uOf{};
        std::array<double, 1024> vOf{};
        for (int code = 0; code < 1024; ++code) {
            uOf[size_t(code)] = uUnits(code, ireRange);
            vOf[size_t(code)] = vUnits(code, ireRange);
        }

        for (auto fieldN = startingFrame; fieldN < fieldCount; fieldN++) {
            QColor color = Qt::green;
            if (settings.vecField == 2) {
                color = Qt::cyan;
            } else if (settings.vecField == 1) {
                color = Qt::yellow;
            } else if (blendColors || densityMode) {
                color = (fieldN == 0) ? QColor(255, 255, 0) : QColor(0, 255, 255);
            }
            const int alpha = densityMode ? densityAlpha : pointAlpha;

            // For each sample in the selected area, plot its U/V values on the chart
            for (qint32 lineNumber = yStart; lineNumber < yEnd; lineNumber++) {
                if ((lineNumber % 2) != fieldN) {
                    continue;
                }
                const uint16_t* cbLine = frame.cbLine(lineNumber);
                const uint16_t* crLine = frame.crLine(lineNumber);
                for (qint32 xPosition = xStart; xPosition < xEnd; xPosition++) {
                    const int cb = qMin<int>(cbLine[xPosition / 2], 1023);
                    const int cr = qMin<int>(crLine[xPosition / 2], 1023);
                    // If defocussing, add a random (but normally-distributed) value to U/V
                    const double uOffset = defocus ? normalDist(randomEngine) : 0.0;
                    const double vOffset = defocus ? normalDist(randomEngine) : 0.0;

                    // On a real vectorscope, U is positive to the right, and V is positive *upwards*
                    const qint32 x = HALF_SIZE + (static_cast<qint32>(uOf[size_t(cb)] + uOffset) / SCALE);
                    const qint32 y = HALF_SIZE - (static_cast<qint32>(vOf[size_t(cr)] + vOffset) / SCALE);

                    QRgb pc = color.rgb();
                    if (lut) {
                        if (x < 0 || y < 0 || x >= SIZE || y >= SIZE) continue;
                        pc = (*lut)[size_t(y) * SIZE + size_t(x)];
                    }
                    if (!additivePoints) {
                        setPixel(bits, x, y, pc);
                    } else if (boldPoints) {
                        addPixel(bits, x, y, pc, alpha);
                        addPixel(bits, x + 1, y, pc, alpha);
                        addPixel(bits, x, y + 1, pc, alpha);
                        addPixel(bits, x + 1, y + 1, pc, alpha);
                    } else {
                        addPixel(bits, x, y, pc, alpha);
                    }
                }
            }
        }
    }

    // Overlay the graticule, unless it's disabled
    if (settings.vecGraticule != 0) {
        QPainter scopePainter(&scopeImage);
        scopePainter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        scopePainter.drawImage(0, 0, graticuleLayer(frame.lines, settings.vecGraticule));
    }

    if (!size.isValid() || size == scopeImage.size()) {
        return scopeImage;
    }
    return scopeImage.scaled(size, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QPointF vectorscopePoint(int cb10, int cr10, int lines)
{
    const TbcMetaData::VideoParameters vp = videoParametersFor(lines);
    const qint32 ireRange = vp.white16bIre - vp.black16bIre;
    return QPointF(HALF_SIZE + (static_cast<qint32>(uUnits(cb10, ireRange)) / SCALE),
                   HALF_SIZE - (static_cast<qint32>(vUnits(cr10, ireRange)) / SCALE));
}

QPointF vectorscopeTarget(double r, double g, double b, int lines)
{
    const TbcMetaData::VideoParameters vp = videoParametersFor(lines);
    const qint32 ireRange = vp.white16bIre - vp.black16bIre;
    const double uvScale = static_cast<double>(ireRange) / static_cast<double>(SCALE);
    const double U = (r * -0.147141) + (g * -0.288869) + (b * 0.436010);
    const double V = (r * 0.614975) + (g * -0.514965) + (b * -0.100010);
    return QPointF(HALF_SIZE + U * uvScale, HALF_SIZE - V * uvScale);
}

}  // namespace Scopes
