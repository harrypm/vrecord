#pragma once

// File playout cross conversion: the ffmpeg filter chain that turns a file of
// any size / rate / scan into the card's output mode.
//
//   1. deinterlace (bwdif) when the fields have to be re-timed or re-sized:
//      interlaced -> progressive, any rate change, any line-count change.
//      Field rate out (send_field) when the motion is needed (an interlaced
//      output, or a progressive output above the file's frame rate).
//   2. geometry at the display aspect: Fit (letter/pillarbox), Fill (crop),
//      or Stretch; SD rasters use the Display Aspect Ratio choice.
//   3. frame rate: Nearest (drop/repeat, fps) or Blend (framerate). An
//      interlaced output is built at its field rate ...
//   4. ... and woven back into fields (interlace) in the output field order.
//
// Pure functions (no Qt widgets, no processes) so the self-test can check
// the chains.

#include "VideoModes.h"

#include <QString>
#include <QStringList>

#include <cmath>

namespace PlayoutConversion {

enum class Scaling { Fit, Fill, Stretch };
enum class RateMethod { Nearest, Blend };

inline QStringList scalingChoices() {
    return {QStringLiteral("Fit (letterbox / pillarbox)"), QStringLiteral("Fill (crop)"), QStringLiteral("Stretch")};
}
inline QStringList rateChoices() {
    return {QStringLiteral("Nearest frame (drop / repeat)"), QStringLiteral("Frame blend")};
}
inline Scaling scalingFromChoice(const QString& choice) {
    if (choice.startsWith(QStringLiteral("Fill"))) {
        return Scaling::Fill;
    }
    if (choice.startsWith(QStringLiteral("Stretch"))) {
        return Scaling::Stretch;
    }
    return Scaling::Fit;
}
inline RateMethod rateFromChoice(const QString& choice) {
    return choice.startsWith(QStringLiteral("Frame blend")) ? RateMethod::Blend : RateMethod::Nearest;
}

struct Source {
    int width = 0;
    int height = 0;
    int rateNum = 0;      // frame rate
    int rateDen = 1;
    int sarNum = 1;
    int sarDen = 1;
    QString fieldOrder;   // "tff", "bff" or empty (progressive)
};

// an SD raster, the VBI rasters (720x608 / 720x512) included
inline bool isSdRaster(int width, int height) {
    return VideoModes::sdRaster(width, height).isValid();
}

inline bool sameRate(int aNum, int aDen, int bNum, int bDen) {
    return qint64(aNum) * bDen == qint64(bNum) * aDen;
}

inline int even(double value) {
    const int v = int(std::lround(value));
    return qMax(2, v - (v % 2));
}

// targetAspect: the output's display aspect (VideoModes::displayAspect)
// steps: what was done, for the status line ("deinterlace", "fit 1440x1080", ...)
inline QString buildFilter(const Source& input, const VideoMode& target, double targetAspect,
                           Scaling scaling, RateMethod rateMethod, QStringList* steps = nullptr) {
    QStringList chain;
    QStringList done;
    // 0. a VBI recording (720x608 / 720x512) plays its picture: the VBI rows
    //    above it are not sent to the card (32 rows: the field order holds)
    Source src = input;
    const VideoModes::SdRaster sd = VideoModes::sdRaster(src.width, src.height);
    if (sd.hasVbi()) {
        chain << QStringLiteral("crop=%1:%2:0:%3").arg(src.width).arg(sd.activeHeight).arg(sd.vbiRows);
        done << QStringLiteral("VBI rows off");
        src.height = sd.activeHeight;
    }
    const bool srcInterlaced = !src.fieldOrder.isEmpty();
    const bool dstInterlaced = !target.fieldOrder.isEmpty();
    const bool haveRate = src.rateNum > 0 && src.rateDen > 0;
    const bool rateChange = !haveRate || !sameRate(src.rateNum, src.rateDen, target.rateNum, target.rateDen);
    const bool sizeChange = src.width != target.width || src.height != target.height;

    // display aspects: an SD file without a pixel aspect (1:1 / unset) is taken
    // as the SD output's own aspect, not as square pixels
    const bool srcSquareSd = isSdRaster(src.width, src.height) && src.sarNum == src.sarDen;
    double srcAspect = src.height > 0 ? double(src.width) * qMax(src.sarNum, 1) / (double(src.height) * qMax(src.sarDen, 1)) : targetAspect;
    if (srcSquareSd && isSdRaster(target.width, target.height)) {
        srcAspect = targetAspect;
    } else if (srcSquareSd) {
        srcAspect = src.width * 3 == src.height * 4 ? srcAspect : 4.0 / 3.0;
    }
    const bool aspectChange = std::abs(srcAspect - targetAspect) > 0.01;
    const bool geometry = sizeChange || (aspectChange && scaling != Scaling::Stretch);

    // 1. deinterlace when fields cannot pass through untouched
    const bool lineChange = src.height != target.height || (geometry && scaling != Scaling::Stretch && aspectChange);
    const bool deinterlace = srcInterlaced && (!dstInterlaced || rateChange || lineChange);
    // the stream's rate as it goes through the chain
    int streamNum = src.rateNum;
    int streamDen = src.rateDen;
    // the rate the frame stage must produce: field rate for interlaced outputs
    const bool buildAtFieldRate = dstInterlaced && (deinterlace || rateChange);
    const int wantNum = buildAtFieldRate ? target.rateNum * 2 : target.rateNum;
    const int wantDen = target.rateDen;
    const double wantFps = double(wantNum) / wantDen;
    if (deinterlace) {
        const bool fieldRate = dstInterlaced || !haveRate || wantFps > double(streamNum) / streamDen + 0.01;
        chain << QStringLiteral("bwdif=mode=%1:parity=%2:deint=all")
                     .arg(fieldRate ? QStringLiteral("send_field") : QStringLiteral("send_frame"), src.fieldOrder);
        if (fieldRate) {
            streamNum *= 2;
        }
        done << (fieldRate ? QStringLiteral("deinterlace (field rate)") : QStringLiteral("deinterlace"));
    }

    // 2. geometry at the display aspect; pixels of the output raster are
    //    targetAspect * H / W wide
    if (geometry) {
        const int w = target.width;
        const int h = target.height;
        if (scaling == Scaling::Stretch || !aspectChange) {
            chain << QStringLiteral("scale=%1:%2").arg(w).arg(h);
            done << QStringLiteral("%1 %2x%3").arg(aspectChange ? QStringLiteral("stretch") : QStringLiteral("scale")).arg(w).arg(h);
        } else {
            const bool wider = srcAspect > targetAspect;
            const bool fit = scaling == Scaling::Fit;
            // Fit: the long side fills; Fill: the short side fills (then crop)
            int aw = w;
            int ah = h;
            if (wider == fit) {
                ah = even(h * targetAspect / srcAspect);
            } else {
                aw = even(w * srcAspect / targetAspect);
            }
            chain << QStringLiteral("scale=%1:%2").arg(aw).arg(ah);
            if (fit) {
                const int x = ((w - aw) / 2) & ~1;
                const int y = ((h - ah) / 2) & ~1;   // even: keeps field parity
                chain << QStringLiteral("pad=%1:%2:%3:%4:black").arg(w).arg(h).arg(x).arg(y);
                done << QStringLiteral("fit %1x%2 in %3x%4").arg(aw).arg(ah).arg(w).arg(h);
            } else {
                const int x = ((aw - w) / 2) & ~1;
                const int y = ((ah - h) / 2) & ~1;
                chain << QStringLiteral("crop=%1:%2:%3:%4").arg(w).arg(h).arg(x).arg(y);
                done << QStringLiteral("fill %1x%2 (crop)").arg(w).arg(h);
            }
        }
        // the card's pixel aspect, so a recorder / ffprobe sees the right shape
        const double par = targetAspect * h / w;
        if (std::abs(par - 1.0) < 0.001) {
            chain << QStringLiteral("setsar=1");
        } else {
            // smallest fraction for it (16/15 for PAL 4:3, 9/10 for NTSC 4:3)
            int bestNum = qRound(par * 10000);
            int bestDen = 10000;
            for (int den = 1; den <= 1000; ++den) {
                const int num = qRound(par * den);
                if (std::abs(double(num) / den - par) < 1e-6) {
                    bestNum = num;
                    bestDen = den;
                    break;
                }
            }
            chain << QStringLiteral("setsar=%1/%2").arg(bestNum).arg(bestDen);
        }
    }

    // 3. frame rate
    if (!haveRate || !sameRate(streamNum, streamDen, wantNum, wantDen)) {
        const QString rate = QStringLiteral("%1/%2").arg(wantNum).arg(wantDen);
        if (rateMethod == RateMethod::Blend) {
            chain << QStringLiteral("framerate=fps=%1").arg(rate);
            done << QStringLiteral("blend to %1 fps").arg(wantFps, 0, 'f', wantDen == 1 ? 0 : 2);
        } else {
            chain << QStringLiteral("fps=%1").arg(rate);
            done << QStringLiteral("drop/repeat to %1 fps").arg(wantFps, 0, 'f', wantDen == 1 ? 0 : 2);
        }
    }

    // 4. weave the field-rate frames back into fields
    if (buildAtFieldRate) {
        // progressive pictures get the anti-twitter lowpass; deinterlaced
        // fields already have field resolution
        chain << QStringLiteral("interlace=scan=%1:lowpass=%2")
                     .arg(target.fieldOrder, deinterlace ? QStringLiteral("off") : QStringLiteral("linear"));
        done << QStringLiteral("interlace %1").arg(target.fieldOrder);
    }
    if (dstInterlaced) {
        chain << QStringLiteral("setfield=%1").arg(target.fieldOrder);
    }
    if (steps) {
        *steps = done;
    }
    return chain.join(QLatin1Char(','));
}

}  // namespace PlayoutConversion
