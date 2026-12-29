#include "BackendController.h"
#include "PlayoutConversion.h"

#include "DeckLinkDiscovery.h"
#include "Wss.h"
#include "PipeFeed.h"
#include "Platform.h"
#include "VrecordOptions.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QTextStream>
#include <QThread>
#include <QTimer>

#include <cmath>
#include <cstring>

namespace {
bool s_testMode = false;
QStringList s_sessionArguments;
QString s_sessionLogName = QStringLiteral("VrecordQt6-backend.log");
QStringList s_captured;

// ffmpeg's decklink muxer keeps up to 2 x preroll frames scheduled on the
// card ("frames buffer size" = 2 * preroll) and blocks once that is full, so
// in steady state a frame reaches the wire 2 x preroll after ffmpeg emits it.
// The panes are delayed by that much to show the frame on the wire.
// Playout sets its preroll explicitly (shorter = lower output latency); the
// test signal keeps ffmpeg's default of 0.5 s.
constexpr double kPlayoutPreroll = 0.25;
constexpr double kDefaultPreroll = 0.5;

QString lockedPatternSize(const QString& pattern) {
    if (pattern.contains(QStringLiteral("UHD"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("2160p"), Qt::CaseInsensitive)) {
        return QStringLiteral("3840x2160");
    }
    if (pattern.contains(QStringLiteral("HD"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("1080p"), Qt::CaseInsensitive)) {
        return QStringLiteral("1920x1080");
    }
    return {};
}

// SMPTE EG 1-style split-field bars at 75% or 100% (as the shell backend
// draws them; ffmpeg's smptebars is 75% only): the seven bars over the top
// 2/3, the reverse castellation row on the next 1/12, then -I / white / +Q /
// black with the 3.5-7.5-11.5 IRE PLUGE trio on the bottom 1/4
bool isSmpteSdPattern(const QString& pattern) {
    return pattern.startsWith(QStringLiteral("SMPTE SD Bars")) || pattern.startsWith(QStringLiteral("SMPTE Bars ("));
}

QString smpteSdBarsFilter(const QString& pattern) {
    const QString l = pattern.contains(QStringLiteral("100%")) ? QStringLiteral("FF") : QStringLiteral("BF");
    const QString o = QStringLiteral("00");
    const QStringList bars{l + l + l, l + l + o, o + l + l, o + l + o, l + o + l, l + o + o, o + o + l};
    QStringList boxes;
    for (int i = 0; i < bars.size(); ++i) {
        boxes << QStringLiteral("drawbox=x=iw*%1/7:w=iw*1/7:h=ih*2/3:color=0x%2:thickness=fill").arg(i).arg(bars.at(i));
    }
    const QStringList castellation{o + o + l, l + o + l, o + l + l, l + l + l};   // under bars 0, 2, 4, 6
    for (int i = 0; i < castellation.size(); ++i) {
        boxes << QStringLiteral("drawbox=x=iw*%1/7:w=iw*1/7:y=ih*2/3:h=ih*1/12:color=0x%2:thickness=fill").arg(2 * i).arg(castellation.at(i));
    }
    boxes << QStringLiteral("drawbox=x=0:w=iw*1/7:y=ih*3/4:h=ih*1/4:color=0x00214D:thickness=fill")
          << QStringLiteral("drawbox=x=iw*1/7:w=iw*1/7:y=ih*3/4:h=ih*1/4:color=0xFFFFFF:thickness=fill")
          << QStringLiteral("drawbox=x=iw*2/7:w=iw*1/7:y=ih*3/4:h=ih*1/4:color=0x32006A:thickness=fill")
          << QStringLiteral("drawbox=x=iw*12/21:w=iw*1/21:y=ih*3/4:h=ih*1/4:color=0x090909:thickness=fill")
          << QStringLiteral("drawbox=x=iw*13/21:w=iw*1/21:y=ih*3/4:h=ih*1/4:color=0x131313:thickness=fill")
          << QStringLiteral("drawbox=x=iw*14/21:w=iw*1/21:y=ih*3/4:h=ih*1/4:color=0x1D1D1D:thickness=fill");
    return boxes.join(QLatin1Char(','));
}

// ITU-R BT.2111 HDR bars (HLG / PQ narrow range over BT.2020), as the shell
// backend's _bt_build draws them: the 100% bars (b/12), the 75% (HLG) or 58%
// (PQ) bars (b/2), the 13-step grey staircase (b/12), the ramp row (b/12, the
// pre-rendered band PNG overlaid) and the bottom b/4 with the BT.709-equivalent
// bars, the BT.814 PLUGE and the white chip. Table 1 pixel geometry at 1080 or
// 2160 lines; sub-black / super-white levels render clipped to the RGB range.
bool isBt2111Pattern(const QString& pattern) {
    return pattern.contains(QStringLiteral("BT.2111"), Qt::CaseInsensitive);
}

QString bt2111BarsFilter(const QString& pattern, const VideoMode& mode, const QString& resources) {
    const bool pq = pattern.contains(QStringLiteral("PQ"));
    const bool uhd = mode.height >= 2160;
    const int k = uhd ? 2 : 1;
    const int C = 240 * k, D = 206 * k, E = 204 * k, F = 136 * k, G = 70 * k, H = 68 * k, I = 238 * k, J = 438 * k, K = 282 * k;
    const int R1 = 90 * k, R2 = 540 * k, R3 = 90 * k, R4 = 90 * k, R5 = 270 * k;
    const QString clW = pq ? QStringLiteral("0x949494") : QStringLiteral("0xBFBFBF");
    const QStringList primaries = pq
        ? QStringList{QStringLiteral("0x949494"), QStringLiteral("0x949400"), QStringLiteral("0x009494"), QStringLiteral("0x009400"),
                      QStringLiteral("0x940094"), QStringLiteral("0x940000"), QStringLiteral("0x000094")}
        : QStringList{QStringLiteral("0xBFBFBF"), QStringLiteral("0xBFBF00"), QStringLiteral("0x00BFBF"), QStringLiteral("0x00BF00"),
                      QStringLiteral("0xBF00BF"), QStringLiteral("0xBF0000"), QStringLiteral("0x0000BF")};
    const QStringList bt709 = pq   // Y C G | M R B
        ? QStringList{QStringLiteral("0x93945C"), QStringLiteral("0x7A9294"), QStringLiteral("0x779259"),
                      QStringLiteral("0x8A5791"), QStringLiteral("0x885438"), QStringLiteral("0x4A3291")}
        : QStringList{QStringLiteral("0xBDBF49"), QStringLiteral("0x8ABCBE"), QStringLiteral("0x82BB44"),
                      QStringLiteral("0xAB41BB"), QStringLiteral("0xA73C1D"), QStringLiteral("0x2F18BA")};
    const QStringList full{QStringLiteral("0xFFFFFF"), QStringLiteral("0xFFFF00"), QStringLiteral("0x00FFFF"), QStringLiteral("0x00FF00"),
                           QStringLiteral("0xFF00FF"), QStringLiteral("0xFF0000"), QStringLiteral("0x0000FF")};
    // bar x positions and widths (the green bar is E wide, the others D)
    const QList<int> barX{C, C + D, C + 2 * D, C + 3 * D, C + 3 * D + E, C + 4 * D + E, C + 5 * D + E};
    const QList<int> barW{D, D, D, E, D, D, D};
    const int xr = C + 6 * D + E;
    const int y2 = R1, y3 = R1 + R2, y4 = y3 + R3, y5 = y4 + R4;

    QStringList boxes;
    const auto box = [&boxes](int x, int y, int w, int h, const QString& color) {
        boxes << QStringLiteral("drawbox=x=%1:y=%2:w=%3:h=%4:color=%5:thickness=fill").arg(x).arg(y).arg(w).arg(h).arg(color);
    };
    // rows 1 and 2: the 100% bars, then the 75% / 58% bars, on grey pads
    for (int row = 0; row < 2; ++row) {
        const int y = row == 0 ? 0 : y2;
        const int h = row == 0 ? R1 : R2;
        box(0, y, C, h, QStringLiteral("0x666666"));
        for (int i = 0; i < 7; ++i) {
            box(barX.at(i), y, barW.at(i), h, row == 0 ? full.at(i) : primaries.at(i));
        }
        box(xr, y, C, h, QStringLiteral("0x666666"));
    }
    // row 3: the grey staircase (-7% over the white bar, then 0..109% in
    // half-bar steps) between primary-white pads
    box(0, y3, C, R3, clW);
    box(barX.at(0), y3, D, R3, QStringLiteral("0x000000"));
    const QStringList steps{QStringLiteral("0x000000"), QStringLiteral("0x1A1A1A"), QStringLiteral("0x333333"), QStringLiteral("0x4D4D4D"),
                            QStringLiteral("0x666666"), QStringLiteral("0x808080"), QStringLiteral("0x999999"), QStringLiteral("0xB2B2B2"),
                            QStringLiteral("0xCCCCCC"), QStringLiteral("0xE5E5E5"), QStringLiteral("0xFFFFFF"), QStringLiteral("0xFFFFFF")};
    for (int i = 1; i < 7; ++i) {
        const int half = barW.at(i) / 2;
        box(barX.at(i), y3, half, R3, steps.at(2 * (i - 1)));
        box(barX.at(i) + half, y3, half, R3, steps.at(2 * (i - 1) + 1));
    }
    box(xr, y3, C, R3, clW);
    // row 4: black underlay for the ramp band
    boxes << QStringLiteral("drawbox=x=0:y=%1:w=iw:h=%2:color=0x000000:thickness=fill").arg(y4).arg(R4);
    // row 5: BT.709-equivalent bars, PLUGE (-2% clips to black, 0, +2%, 0,
    // +4%), the white chip between black guards, then M R B
    const int w709 = C / 3;
    const int p0 = 3 * w709, p1 = p0 + F, p2 = p1 + G, p3 = p2 + H, p4 = p3 + G, p5 = p4 + H, p6 = p5 + G;
    const int j0 = p6 + I, k0 = j0 + J, xm = k0 + K;
    box(0, y5, w709, R5, bt709.at(0));
    box(w709, y5, w709, R5, bt709.at(1));
    box(2 * w709, y5, w709, R5, bt709.at(2));
    box(p0, y5, F, R5, QStringLiteral("0x000000"));
    box(p1, y5, G, R5, QStringLiteral("0x000000"));
    box(p2, y5, H, R5, QStringLiteral("0x000000"));
    box(p3, y5, G, R5, QStringLiteral("0x050505"));
    box(p4, y5, H, R5, QStringLiteral("0x000000"));
    box(p5, y5, G, R5, QStringLiteral("0x0A0A0A"));
    box(p6, y5, I, R5, QStringLiteral("0x000000"));
    box(j0, y5, J, R5, clW);
    box(k0, y5, K, R5, QStringLiteral("0x000000"));
    box(xm, y5, w709, R5, bt709.at(3));
    box(xm + w709, y5, w709, R5, bt709.at(4));
    box(xm + 2 * w709, y5, w709, R5, bt709.at(5));

    QString chain = boxes.join(QLatin1Char(','));
    // the ramp band: loaded inside the graph (movie source) so the same chain
    // works as -vf (vsignal) and inside -filter_complex (GUI); overlay holds
    // its single frame for the whole stream
    const QString ramp = QDir(resources).filePath(uhd ? QStringLiteral("bt2111-ramp-2160.png") : QStringLiteral("bt2111-ramp-1080.png"));
    if (QFile::exists(ramp)) {
        QString escaped = QDir::fromNativeSeparators(ramp);
        escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        escaped.replace(QLatin1Char(':'), QStringLiteral("\\:"));
        chain += QStringLiteral("[bt2111base];movie='%1'[bt2111ramp];[bt2111base][bt2111ramp]overlay=x=%2:y=%3")
                     .arg(escaped).arg(C).arg(y4);
    }
    return chain;
}

// EBU Tech 3243 full-field bars (as the shell backend draws them): seven
// equal stripes, white yellow cyan green magenta red blue, at 75% or 100%
// amplitude, drawn on black at the target raster
bool isEbuPattern(const QString& pattern) {
    return pattern.contains(QStringLiteral("EBU"), Qt::CaseInsensitive);
}

QString ebuBarsFilter(const QString& pattern) {
    const QString level = pattern.contains(QStringLiteral("100%")) ? QStringLiteral("FF") : QStringLiteral("BF");
    const QString off = QStringLiteral("00");
    const QStringList colors{level + level + level, level + level + off, off + level + level, off + level + off,
                             level + off + level, level + off + off, off + off + level};
    QStringList boxes;
    for (int i = 0; i < colors.size(); ++i) {
        boxes << QStringLiteral("drawbox=x=iw*%1/7:w=iw*1/7:h=ih:color=0x%2:thickness=fill").arg(i).arg(colors.at(i));
    }
    return boxes.join(QLatin1Char(','));
}

QString testVideoSourceForPattern(const QString& pattern, const VideoMode& mode) {
    // generated at the card mode's raster (cardModeForTestSignal applies the
    // pattern's locked raster when the card can play it)
    const QString size = mode.size();
    const QString rate = mode.rate();
    if (isEbuPattern(pattern) || isSmpteSdPattern(pattern) || isBt2111Pattern(pattern) || pattern.contains(QStringLiteral("black"), Qt::CaseInsensitive)) {
        return QStringLiteral("color=c=black:size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("white"), Qt::CaseInsensitive)) {
        return QStringLiteral("color=c=white:size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("grid"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("pluge"), Qt::CaseInsensitive)) {
        return QStringLiteral("color=c=black:size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("test pattern"), Qt::CaseInsensitive)) {
        return QStringLiteral("testsrc2=size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("ffmpeg"), Qt::CaseInsensitive)) {
        return QStringLiteral("testsrc=size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("rgb"), Qt::CaseInsensitive)) {
        return QStringLiteral("rgbtestsrc=size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("yuv"), Qt::CaseInsensitive)) {
        return QStringLiteral("yuvtestsrc=size=%1:rate=%2").arg(size, rate);
    }
    if (pattern.contains(QStringLiteral("HD"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("BT.2111"), Qt::CaseInsensitive)) {
        return QStringLiteral("smptehdbars=size=%1:rate=%2").arg(size, rate);
    }
    return QStringLiteral("smptebars=size=%1:rate=%2").arg(size, rate);
}

QStringList videoFilterChainForPattern(const QString& pattern, const VideoMode& mode, const QString& resources) {
    QStringList filters;
    // locked HD/UHD patterns output progressive at their specified raster:
    // the shell backend forces TS_FIELD empty for them, so must we
    const bool patternLocked = !lockedPatternSize(pattern).isEmpty();
    if (isEbuPattern(pattern)) {
        filters << ebuBarsFilter(pattern);
    } else if (isSmpteSdPattern(pattern)) {
        filters << smpteSdBarsFilter(pattern);
    } else if (isBt2111Pattern(pattern)) {
        filters << bt2111BarsFilter(pattern, mode, resources);
    } else if (pattern.contains(QStringLiteral("grid"), Qt::CaseInsensitive)) {
        // crosshatch: 16 x 12 cells of white lines on black
        filters << QStringLiteral("drawgrid=w=iw/16:h=ih/12:t=2:c=white");
    } else if (pattern.contains(QStringLiteral("pluge"), Qt::CaseInsensitive)) {
        // BT.814-style PLUGE, built in 10-bit Y'CbCr so the sub-black stripe
        // is real (an RGB pipeline clips it): -2% / +2% / +4% stripes around
        // black (code 64) and a peak-white patch for the contrast setting
        filters << QStringLiteral("format=yuv422p10le")
                << QStringLiteral("geq=lum='if(between(Y,H*0.25,H*0.75),"
                                  "if(between(X,W*0.28,W*0.34),46,"
                                  "if(between(X,W*0.40,W*0.46),82,"
                                  "if(between(X,W*0.52,W*0.58),99,"
                                  "if(between(X,W*0.66,W*0.80),940,64)))),64)':cb=512:cr=512");
    }
    if (!patternLocked && !mode.fieldOrder.isEmpty()) {
        filters << QStringLiteral("setfield=%1").arg(mode.fieldOrder);
    }
    if (pattern.contains(QStringLiteral("UHD"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("BT.2020"), Qt::CaseInsensitive)
        || pattern.contains(QStringLiteral("BT.2111"), Qt::CaseInsensitive)) {
        filters << QStringLiteral("scale=out_color_matrix=bt2020");
    } else if (pattern.contains(QStringLiteral("HD"), Qt::CaseInsensitive) || pattern.contains(QStringLiteral("1080p"), Qt::CaseInsensitive)) {
        filters << QStringLiteral("scale=out_color_matrix=bt709");
    }
    return filters;
}

QString testAudioSource(const QString& audioChoice) {
    if (audioChoice.contains(QStringLiteral("silence"), Qt::CaseInsensitive)) {
        return QStringLiteral("anullsrc=channel_layout=stereo:sample_rate=48000");
    }
    if (audioChoice.contains(QStringLiteral("stereo"), Qt::CaseInsensitive) || audioChoice.contains(QStringLiteral("440"), Qt::CaseInsensitive)) {
        return QStringLiteral("aevalsrc=sin(1000*2*PI*t)|cos(440*2*PI*t):channel_layout=stereo:sample_rate=48000");
    }
    return QStringLiteral("aevalsrc=sin(1000*2*PI*t)|sin(1000*2*PI*t):channel_layout=stereo:sample_rate=48000");
}

// raw BGRA frames on stdout for a FrameFeed
QStringList previewPipeOutput(const QString& filterPrefix, int width, int height) {
    QString chain = filterPrefix;
    if (!chain.isEmpty()) {
        chain += QLatin1Char(',');
    }
    chain += QStringLiteral("scale=%1:%2:flags=fast_bilinear,format=bgra").arg(width).arg(height);
    return {QStringLiteral("-map"), QStringLiteral("0:v:0"),
            QStringLiteral("-vf"), chain,
            QStringLiteral("-an"),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-flush_packets"), QStringLiteral("1"),
            QStringLiteral("pipe:1")};
}

// per-channel peak/RMS every 2400 samples (50 ms at 48 kHz), printed to
// stderr unbuffered (direct=1) for FrameFeed::audioLevels
QString audioMeterFilter() {
    return QStringLiteral("asetnsamples=n=2400:p=0,astats=metadata=1:reset=1:measure_perchannel=Peak_level+RMS_level:measure_overall=none,"
                          "ametadata=mode=print:direct=1:file='pipe\\:2'");
}

// the live preview's outputs: the picture scaled to the pane as BGRA on
// stdout (with wssRows of the input's first lines at full width under it,
// for the WSS reader) and the level meters (channels 1-4 of 8 when the
// capture channels are "4"). vbiCrop: the filter that takes the input's VBI
// frame down to its picture, whose first lines the WSS rows are; hideVbi:
// the pane shows the picture only
QStringList previewPipeOutputs(int width, int height, int wssRows, int usedChannels, const QString& vbiCrop = {}, bool hideVbi = false) {
    QString pictureFilter = QStringLiteral("scale=%1:%2:flags=fast_bilinear,setsar=1,format=bgra").arg(width).arg(height);
    if (hideVbi && !vbiCrop.isEmpty()) {
        pictureFilter.prepend(vbiCrop + QLatin1Char(','));
    }
    const QString wssCrop = vbiCrop.isEmpty() ? QString() : vbiCrop + QLatin1Char(',');
    const QString videoFilter = wssRows > 0
        ? QStringLiteral("split=2[pic][wss];[pic]%1[p];[wss]%4crop=iw:%2:0:0,format=bgra,pad=%3:%2:0:0[w];[p][w]vstack=inputs=2")
              .arg(pictureFilter, QString::number(wssRows), QString::number(width), wssCrop)
        : pictureFilter;
    const QString meterFilter = usedChannels == 4
        ? QStringLiteral("pan=4c|c0=c0|c1=c1|c2=c2|c3=c3,") + audioMeterFilter()
        : audioMeterFilter();
    return {QStringLiteral("-map"), QStringLiteral("0:v:0"),
            QStringLiteral("-vf"), videoFilter,
            QStringLiteral("-an"),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-flush_packets"), QStringLiteral("1"),
            QStringLiteral("pipe:1"),
            // level meters: astats per 50 ms block, printed live on stderr
            QStringLiteral("-map"), QStringLiteral("0:a:0"),
            QStringLiteral("-af"), meterFilter,
            QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")};
}

// a stereo pair choice "1/2", "3/4", ... -> 0, 1, ...
int pairChoice(const VrecordConfig& config, const QString& key) {
    const QString choice = config.value(key, QStringLiteral("1/2"));
    const int first = choice.section(QLatin1Char('/'), 0, 0).toInt();
    return first >= 1 ? (first - 1) / 2 : 0;
}

// monitored stereo pair of the input (MONITOR_PAIR_CHOICE)
int monitorPair(const VrecordConfig& config) {
    return pairChoice(config, QStringLiteral("MONITOR_PAIR_CHOICE"));
}

QString describeMode(const QString& code) {
    const VideoMode mode = VideoModes::forCode(code);
    if (!mode.isValid()) {
        return code;
    }
    return QStringLiteral("%1 %2%3 @ %4").arg(code, mode.size(), mode.fieldOrder.isEmpty() ? QStringLiteral("p") : QStringLiteral("i"),
                                                QString::number(mode.fps(), 'f', mode.rateDen == 1 ? 0 : 2));
}

bool pidAlive(qint64 pid) {
    return Platform::pidAlive(pid);
}

QString lastLogLines(const QString& logPath, int count) {
    QFile logFile(logPath);
    if (!logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    QStringList lines = QString::fromUtf8(logFile.readAll()).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    // drop ANSI colour codes the shell's _report uses
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*[A-Za-z]"));
    QStringList kept;
    for (auto it = lines.crbegin(); it != lines.crend() && kept.size() < count; ++it) {
        QString line = *it;
        line.remove(ansi);
        line = line.trimmed();
        // skip ffmpeg progress and ffplay's per-frame status ("1.23 A-V: ... aq=")
        if (!line.isEmpty() && !line.startsWith(QStringLiteral("frame=")) && !line.startsWith(QStringLiteral("tput:"))
            && !line.contains(QStringLiteral(" aq="))
            && !line.contains(QStringLiteral("A-V:"))) {
            kept.prepend(line);
        }
    }
    return kept.join(QLatin1Char('\n'));
}

QString quoteForBash(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("'\"'\"'"));
    return QStringLiteral("'%1'").arg(value);
}

QString toBashPath(const QString& value) {
    return Platform::toBashPath(value);
}

void sweepOrphanedTestStreams(bool background = false) {
    Platform::sweepOrphanedTestStreams(background);
}

void hideConsole(QProcess* process) {
    Platform::prepareChild(process);
}

int parseRational(const QString& text, int* num, int* den) {
    const QStringList parts = text.split(QLatin1Char('/'));
    if (parts.size() == 2) {
        *num = parts.at(0).toInt();
        *den = qMax(1, parts.at(1).toInt());
        return *num;
    }
    if (parts.size() == 1 && text.contains(QLatin1Char(':'))) {
        const QStringList colon = text.split(QLatin1Char(':'));
        *num = colon.at(0).toInt();
        *den = qMax(1, colon.value(1).toInt());
        return *num;
    }
    return 0;
}
}

// Why a session failed, from its log: a plain reason for the failures we
// know, then the tools' own error lines. The shell's closing lines (its
// "unexpected way" notice and the command it ran) say nothing about the cause.
QString BackendController::sessionFailure(const QString& logPath) {
    QFile logFile(logPath);
    if (!logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    const QStringList lines = QString::fromUtf8(logFile.readAll()).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*[A-Za-z]"));
    static const QRegularExpression errorWords(QStringLiteral("error|not support|could not|cannot|can't|failed|invalid|no such|denied|unable|not found|already in use"),
                                               QRegularExpression::CaseInsensitiveOption);
    // "[in#0 @ 0x55d0c8]" on Linux / macOS, "[in#0 @ 000001f95c56b400]" on Windows
    static const QRegularExpression ffmpegContext(QStringLiteral("^\\[[^\\]]*@ (?:0x)?[0-9a-fA-F]+\\]\\s*"));
    QStringList errors;
    for (QString line : lines) {
        line.remove(ansi);
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("tput:")) || line.startsWith(QStringLiteral("frame="))
            || line.contains(QStringLiteral(" aq=")) || line.contains(QStringLiteral("A-V:"))
            || line.contains(QStringLiteral("Error details:")) || line.contains(QStringLiteral("in an unexpected way"))
            || !errorWords.match(line).hasMatch()) {
            continue;
        }
        line.remove(ffmpegContext);
        if (!errors.contains(line)) {
            errors << line;
        }
    }
    const QString all = errors.join(QLatin1Char('\n'));
    QString reason;
    if (all.contains(QStringLiteral("does not support selected audio input"))) {
        reason = QStringLiteral("The capture card does not have the chosen Audio Input. Choose one the card has (Decklink tab, Audio Input).");
    } else if (all.contains(QStringLiteral("does not support selected video input"))) {
        reason = QStringLiteral("The capture card does not have the chosen Video Input. Choose one the card has (Decklink tab, Video Input).");
    } else if (all.contains(QStringLiteral("Cannot Autodetect input stream or No signal"))) {
        reason = QStringLiteral("The capture card found no signal on its input. Check the source is playing and the Video Input matches the cable.");
    } else if (all.contains(QStringLiteral("Cannot enable video input")) || all.contains(QStringLiteral("Cannot enable audio input"))) {
        reason = QStringLiteral("The capture card refused to start - another program (or another Vrecord session) may be using it, or it cannot capture the chosen Standard.");
    } else if (all.contains(QStringLiteral("Could not create DeckLink iterator"))) {
        reason = QStringLiteral("The DeckLink driver did not answer. Check Desktop Video is installed and the card is listed in Desktop Video Setup.");
    } else if (all.contains(QStringLiteral("already in use by other application"))) {
        // DirectShow (UVC on Windows): ffmpeg could not run the capture.
        // The GV-USB2 serves one program at a time, and its driver says
        // which one has it
        const QString holder = all.contains(QStringLiteral("video=GV-USB2")) ? Uvc::deviceHolder(QStringLiteral("GV-USB2")) : QString();
        reason = holder.isEmpty()
                     ? QStringLiteral("The capture device would not start - another program (or another Vrecord window) may be using it. "
                                      "Stop the preview or recording there, or close it, and try again.")
                     : QStringLiteral("The GV-USB2 is in use by %1. It serves one program at a time: stop the preview or recording there, "
                                      "or close that program, and try again.").arg(holder);
    } else if (all.contains(QStringLiteral("Could not find video device with name"))) {
        static const QRegularExpression missing(QStringLiteral("Could not find video device with name \\[([^\\]]*)\\]"));
        reason = QStringLiteral("The video device \"%1\" is not connected, or the system lists it under another name now. "
                                "Choose it again on the UVC tab.").arg(missing.match(all).captured(1));
    }
    const QString shown = QStringList(errors.mid(qMax(0, errors.size() - 6))).join(QLatin1Char('\n'));
    if (reason.isEmpty()) {
        return shown;
    }
    return shown.isEmpty() ? reason : reason + QStringLiteral("\n\n") + shown;
}

QString BackendController::sessionSignalWarning(const QString& logPath) {
    QFile logFile(logPath);
    if (!logFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    static const QRegularExpression ansi(QStringLiteral("\x1b\\[[0-9;]*[A-Za-z]"));
    const QStringList lines = QString::fromUtf8(logFile.readAll()).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    for (QString line : lines) {
        if (line.contains(QStringLiteral("The capture card reported no input signal"))
            || line.contains(QStringLiteral("The capture card lost its input signal"))
            || line.contains(QStringLiteral("The AJA card's input did not carry"))) {
            line.remove(ansi);
            return line.trimmed();
        }
    }
    return {};
}

BackendController::BackendController(const QString& packageRoot, QObject* parent)
    : QObject(parent)
    , m_packageRoot(packageRoot) {}

BackendController::~BackendController() {
    stopFeed(m_previewFeed);
    stopFeed(m_playoutFeed);
    stopFeed(m_testSignalFeed);
}

QString BackendController::packageRoot() const {
    return m_packageRoot;
}

QString BackendController::ffmpegPath() const {
    return Platform::toolPath(m_packageRoot, QStringLiteral("ffmpeg-ma"));
}

QString BackendController::ffprobePath() const {
    return Platform::toolPath(m_packageRoot, QStringLiteral("ffprobe-ma"));
}

QString BackendController::deviceForOutput(const VrecordConfig& config) {
    for (const QString& key : {QStringLiteral("VIDEO_OUTPUT_DEVICE_CHOICE"), QStringLiteral("PREVIEW_RELAY_DEV_CHOICE"), QStringLiteral("DECKLINK_INPUT_CHOICE")}) {
        const QString device = config.value(key).trimmed();
        if (!device.isEmpty()) {
            return device;
        }
    }
    return {};
}

bool BackendController::saveConfig(const VrecordConfig& config, QString* errorMessage) const {
    VrecordConfig prepared = config;
    prepared.prepareForBackend();
    if (prepared.save()) {
        return true;
    }
    if (errorMessage) {
        *errorMessage = QStringLiteral("Failed to save configuration to %1").arg(QDir::toNativeSeparators(config.configPath));
    }
    return false;
}

// ---------------------------------------------------------------- feeds

FrameFeed* BackendController::startFeed(const QString& kind, const QList<FrameFeed::Attempt>& attempts, int width, int height, int delayFrames) {
    auto* feed = new FrameFeed(ffmpegPath(), attempts, width, height, this);
    feed->setDisplayDelayFrames(delayFrames);
    feed->setLogPath(QDir(Platform::stateDir(m_packageRoot)).filePath(QStringLiteral("VrecordQt6-feeds.log")));
    const bool isInput = kind == QStringLiteral("input");
    // feed as the context object: queued frames of a feed that has been
    // replaced are dropped together with it
    connect(feed, &FrameFeed::frameReady, feed, [this, feed, isInput] {
        const QImage frame = feed->takeFrame();
        // a stopped feed lives on until deleteLater: drop its queued frames so
        // they cannot repaint a pane that was already cleared
        if (feed != m_previewFeed && feed != m_playoutFeed && feed != m_testSignalFeed) {
            return;
        }
        if (isInput) {
            if (feed == m_previewFeed && m_previewWssRows > 0 && frame.height() == m_previewPictureHeight + m_previewWssRows) {
                // the rows under the picture are the input's first lines at
                // full width: read WSS from them, show only the picture
                if (++m_wssFrameCounter % 12 == 0) {
                    readWss(frame);
                }
                auto* keep = new QImage(frame);
                const QImage picture(keep->constBits(), keep->width(), m_previewPictureHeight, keep->bytesPerLine(), keep->format(),
                                     [](void* info) { delete static_cast<QImage*>(info); }, keep);
                emit inputFrame(picture);
                return;
            }
            emit inputFrame(frame);
        } else {
            emit outputFrame(frame);
        }
    });
    connect(feed, &FrameFeed::audioLevels, feed, [this, feed, isInput](const QVector<float>& peak, const QVector<float>& rms) {
        if (isInput && feed == m_previewFeed) {
            emit inputAudioLevels(peak, rms);
        } else if (!isInput && (feed == m_playoutFeed || feed == m_testSignalFeed)) {
            emit outputAudioLevels(peak, rms);
        }
    });
    if (isInput) {
        // the DeckLink VBI frame: which VBI lines the card gives
        connect(feed, &FrameFeed::vbiFrameReport, feed, [this, feed](const QString& text) {
            if (feed == m_previewFeed && !m_previewUvc && !m_previewAja) {
                m_vbiFrameReport = text;
                m_vbiFrameReportDevice = m_previewDevice;
                emit vbiLinesStatus(QStringLiteral("Preview: %1").arg(text));
            }
        });
        connect(feed, &FrameFeed::inputSignal, feed, [this, feed](bool present) {
            if (feed == m_previewFeed) {
                emit inputSignalPresent(present);
            }
        });
        // the AJA preview's helper says what its input carries
        connect(feed, &FrameFeed::sourceMessage, feed, [this, feed](const QString& line) {
            readAjaMessage(feed, line);
        });
    }
    connect(feed, &FrameFeed::streaming, feed, [this, isInput](const QString& label) {
        QString message = QStringLiteral("streaming (%1)").arg(label);
        if (isInput && m_previewUvc) {
            emit inputStatus(message);
        } else if (isInput && m_previewAja) {
            // what the AJA card's input carries, as its helper last said
            const QString state = m_ajaInputState;
            if (VideoModes::forCode(state).isValid()) {
                message = QStringLiteral("streaming (%1)").arg(describeMode(state));
            } else if (state == QStringLiteral("none")) {
                message = QStringLiteral("streaming (%1 - no signal)").arg(label);
            }
            emit inputStatus(message);
        } else if (isInput) {
            // the capture has the input enabled now, so the driver's
            // detection status is live: report what the card actually locked
            const QString detected = DeckLinkDiscovery::detectInputFormatCode(m_previewDevice, nullptr, true);
            message = QStringLiteral("streaming (%1)").arg(detected.isEmpty() ? QStringLiteral("%1 - no signal lock").arg(label) : describeMode(detected));
            emit inputStatus(message);
            followInputMode(detected);
        } else {
            emit outputStatus(message);
        }
    });
    connect(feed, &FrameFeed::attemptFailed, feed, [this, feed, isInput](const QString& label, const QString& message) {
        // the AJA helper's own reason (card in use, no such input) rather
        // than ffmpeg's about the stream that never came
        const bool ajaReason = isInput && feed == m_previewFeed && m_previewAja && !m_ajaError.isEmpty();
        const QString text = QStringLiteral("%1 failed: %2").arg(label, ajaReason ? m_ajaError : message);
        if (isInput) {
            emit inputStatus(text);
        } else {
            emit outputStatus(text);
        }
    });
    connect(feed, &FrameFeed::ended, feed, [this, feed, isInput](bool hadFrames, const QString& message) {
        QString text = hadFrames ? QStringLiteral("stopped: %1").arg(message) : QStringLiteral("could not start: %1").arg(message);
        if (isInput && feed == m_previewFeed && m_previewAja && !m_ajaError.isEmpty()) {
            text = hadFrames ? QStringLiteral("stopped: %1").arg(m_ajaError) : QStringLiteral("could not start: %1").arg(m_ajaError);
        }
        if (isInput && feed == m_previewFeed && m_previewUvc && !hadFrames) {
            // a device that serves one program at a time (the GV-USB2 on
            // Windows) and is busy: say who has it. ffmpeg's own line only
            // says "sometimes caused by a device already in use" (seen
            // 2026-12-09: a second Vrecord window showed "I/O error" while
            // another one's preview held the GV-USB2)
            const QString holder = Uvc::deviceHolder(m_previewDevice);
            if (!holder.isEmpty()) {
                text = QStringLiteral("could not start: %1 is in use by %2. It serves one program at a time: "
                                      "stop the preview or recording there, or close that program")
                           .arg(m_previewDevice, holder);
            }
        }
        if (isInput && feed == m_previewFeed && m_previewUvc && hadFrames) {
            // a UVC capture that was streaming ended by itself: the device
            // ended it (e.g. the GV-USB2 filter when the source changes
            // between PAL and NTSC, or a device unplugged). Size and rate on
            // Auto: restart, and the device opens in what the source is now;
            // a fixed size would only end again, so then just say why. A
            // device that keeps ending streams that ran under 3 s is left
            // after 3 restarts in 30 s; one that ran longer (a real change of
            // the source, however often) starts the count again
            static QElapsedTimer window;
            static int restarts = 0;
            const Uvc::Settings uvc = uvcSettings(m_previewConfig);
            const bool follow = uvc.size == Uvc::kAuto && uvc.rate == Uvc::kAuto;
            if (!window.isValid() || window.elapsed() > 30000 || feed->framesDelivered() >= 75) {
                window.start();
                restarts = 0;
            }
            if (follow && restarts < 3 && !isShellRunning()) {
                ++restarts;
                text += QStringLiteral(" - the device ended the stream, restarting");
                // at once (was 1 s, 2026-12-09): the process has exited, so
                // the device is free; every 100 ms here is 100 ms of black
                // after a PAL/NTSC change
                QTimer::singleShot(150, this, [this, feed] {
                    if (feed != m_previewFeed || !m_previewUvc || isShellRunning()) {
                        return;   // stopped or replaced meanwhile
                    }
                    const VrecordConfig config = m_previewConfig;
                    startVideoPreview(config, nullptr);
                });
            } else if (!follow) {
                text += QStringLiteral(" - the device ended the stream (a change of the source's standard?); "
                                       "with the UVC size and rate on Auto the preview restarts by itself");
            }
        }
        if (isInput) {
            emit inputStatus(text);
        } else {
            emit outputStatus(text);
        }
    });
    feed->start();
    return feed;
}

void BackendController::stopFeed(QPointer<FrameFeed>& feed) {
    if (feed) {
        feed->stop();
        feed->deleteLater();
    }
    feed = nullptr;
}

void BackendController::releaseDeckLink() {
    // the card's input and output are exclusive between processes: nothing of
    // ours may hold it while a shell session or another feed takes over
    stopVideoPreview();
    stopManagedFileOutputInternal(nullptr);
    stopTestSignalInternal(nullptr);
}

// ---------------------------------------------------------------- shell sessions

void BackendController::setSessionArguments(const QStringList& arguments) {
    s_sessionArguments = arguments;
}

bool BackendController::sessionTestSignal() {
    return s_sessionArguments.contains(QStringLiteral("-s"));
}

void BackendController::setSessionLogName(const QString& name) {
    s_sessionLogName = name;
}

bool BackendController::startRecord(const VrecordConfig& config, QString* errorMessage) {
    if (config.value(QStringLiteral("ID")).trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Enter a Name of Recording first.");
        }
        return false;
    }
    // the shell's test signal (-s) needs no device
    const bool testSignal = s_sessionArguments.contains(QStringLiteral("-s"));
    if (!testSignal && config.value(QStringLiteral("DEVICE_INPUT_CHOICE"), QStringLiteral("0")) == QStringLiteral("0")
        && config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a DeckLink device first.");
        }
        return false;
    }
    if (!testSignal && config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("2")
        && config.value(QStringLiteral("AUDIO_DEV_CHOICE")).trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select an audio device on the Audio tab first.");
        }
        return false;
    }
    if (!testSignal && config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("3")
        && config.value(QStringLiteral("UVC_VIDEO_DEVICE")).trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a UVC video device on the UVC tab first.");
        }
        return false;
    }
    if (!testSignal && config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("4")
        && config.value(QStringLiteral("AJA_DEVICE_CHOICE")).trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select an AJA card on the AJA tab first.");
        }
        return false;
    }
    return startShellSession(QStringLiteral("record"), {QStringLiteral("-r")}, config, errorMessage);
}

bool BackendController::startPassthrough(const VrecordConfig& config, QString* errorMessage) {
    return startShellSession(QStringLiteral("passthrough"), {QStringLiteral("-p")}, config, errorMessage);
}

bool BackendController::startAudioCheck(const VrecordConfig& config, QString* errorMessage) {
    return startShellSession(QStringLiteral("audio check"), {QStringLiteral("-a")}, config, errorMessage);
}

QString BackendController::shellLogPath() const {
    return QDir(Platform::stateDir(m_packageRoot)).filePath(s_sessionLogName);
}

bool BackendController::isShellRunning() const {
    return m_shellProcess && m_shellProcess->state() != QProcess::NotRunning;
}

bool BackendController::startShellSession(const QString& mode, const QStringList& arguments, const VrecordConfig& config, QString* errorMessage) {
    if (isShellRunning()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("A %1 session is already running - close its player window first.").arg(m_shellMode);
        }
        return false;
    }
    if (!saveConfig(config, errorMessage)) {
        return false;
    }
    const QString script = QDir(m_packageRoot).filePath(QStringLiteral("vrecord"));
    QStringList shellArgs{toBashPath(script)};
    shellArgs << arguments << s_sessionArguments << QStringLiteral("-c") << QDir::fromNativeSeparators(config.configPath);

    if (s_testMode) {
        s_captured << (QStringLiteral("bash ") + shellArgs.join(QLatin1Char(' ')) + QLatin1Char(' '));
        return true;
    }

    const QString bash = Platform::findBash();
    if (bash.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find bash to run the vrecord backend. %1").arg(Platform::bashMissingHint());
        }
        return false;
    }
    if (!QFileInfo::exists(script)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find the vrecord backend script at %1").arg(QDir::toNativeSeparators(script));
        }
        return false;
    }

    releaseDeckLink();
    // a DeckLink capture with VBI lines into the picture: set on the card
    // before ffmpeg opens it, held until the session ends
    const bool deckLinkCapture = config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("0")
                                 && !s_sessionArguments.contains(QStringLiteral("-s"))
                                 && (mode == QStringLiteral("record") || mode == QStringLiteral("passthrough"));
    if (deckLinkCapture) {
        holdVbiLines(config);
    }

    // same environment the native launchers give the GTK frontend: package
    // tools first, the POSIX tools, the resources in the shell's path form.
    // Windows also needs HOME = the real profile (so ~/.vrecord.conf is the
    // file this frontend writes) and no MSYS argument mangling of the filter
    // graphs.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // the VBI lines the card took (its readback), for the session's ingest log
    env.remove(QStringLiteral("VRECORD_DECKLINK_VBI_LINES"));
    if (deckLinkCapture && m_vbiHold) {
        const std::array<int, 3> held = m_vbiHold->lines();
        env.insert(QStringLiteral("VRECORD_DECKLINK_VBI_LINES"), QStringLiteral("%1 %2 %3").arg(held[0]).arg(held[1]).arg(held[2]));
    }
#ifdef Q_OS_WIN
    const QString nativeRoot = QDir::toNativeSeparators(m_packageRoot);
    env.insert(QStringLiteral("PATH"), QStringLiteral("%1\\bin;%2;%3")
                                           .arg(nativeRoot, QDir::toNativeSeparators(Platform::posixToolsDir(bash)), env.value(QStringLiteral("PATH"))));
    const QString profile = env.value(QStringLiteral("USERPROFILE"));
    if (!profile.isEmpty()) {
        env.insert(QStringLiteral("HOME"), profile);
    }
    env.insert(QStringLiteral("MSYS2_ARG_CONV_EXCL"), QStringLiteral("*"));
    env.insert(QStringLiteral("MSYS_NO_PATHCONV"), QStringLiteral("1"));
#else
    env.insert(QStringLiteral("PATH"), Platform::childPath(m_packageRoot, env.value(QStringLiteral("PATH"))));
#endif
    // an AJA card: the shell's capture runs the vrecord-aja the window found
    // (in a build of qt6/ it is beside VrecordQt6, not among the tools)
    if (config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("4")) {
        const QString ajaHelper = ajaHelperPath();
        if (!ajaHelper.isEmpty()) {
            env.insert(QStringLiteral("PATH"), env.value(QStringLiteral("PATH")) + QDir::listSeparator()
                                                   + QDir::toNativeSeparators(QFileInfo(ajaHelper).absolutePath()));
        }
    }
    const QString resources = Platform::resourcesDir(m_packageRoot);
    if (!resources.isEmpty()) {
        env.insert(QStringLiteral("VRECORD_RESOURCES"), toBashPath(resources));
    }
    // the ffplay view shape picked in the GUI (16:9 / 21:9 / 5:4)
    env.insert(QStringLiteral("VRECORD_VIEW_ASPECT"), config.value(QStringLiteral("FFPLAY_VIEW_ASPECT_CHOICE"), QStringLiteral("16:9")));
    // ffplay monitor window: the shell makes the Visual view 16:9 (so a
    // fullscreen view fills a 1080p monitor); open it at two thirds of the
    // SMALLEST attached monitor's height so it fits whichever screen it is
    // dragged to (a primary ultrawide must not size it past a 1080p one).
    // A user-set value wins.
    if (!env.contains(QStringLiteral("VRECORD_FFPLAY_HEIGHT"))) {
        const int smallestHeight = Platform::smallestScreenHeight();
        if (smallestHeight > 0) {
            env.insert(QStringLiteral("VRECORD_FFPLAY_HEIGHT"), QString::number(qRound(smallestHeight * 2.0 / 3.0)));
        }
    }

    // ffplay monitor off: the session's monitor stream comes to the input pane
    // (frames over a named pipe, levels through a small file) instead of an
    // ffplay window
    // (not headless - the command line, CI: the shell then drains its monitor
    // stream itself and never opens the pipe, so closing an unused feed at
    // Stop counted as the player closing and Stop waited 20 s for nothing)
    const bool qtMonitor = mode != QStringLiteral("audio check")
                           && qEnvironmentVariable("VRECORD_HEADLESS") != QLatin1String("1")
                           && config.value(QStringLiteral("FFPLAY_MONITOR_CHOICE"), QStringLiteral("true")) == QStringLiteral("false")
                           && (config.value(QStringLiteral("DEVICE_INPUT_CHOICE"), QStringLiteral("0")) == QStringLiteral("0")
                               || config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("3")
                               || config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("4"));
    if (qtMonitor) {
        startSessionMonitor(config, &env);
    }

    auto* process = new QProcess(this);
    hideConsole(process);
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(m_packageRoot);
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setStandardOutputFile(shellLogPath(), QIODevice::Truncate);
    // EOF instead of a hang if the shell ever falls back to a prompt
    process->setStandardInputFile(QProcess::nullDevice());
    connect(process, &QProcess::finished, this, [this, process, mode](int exitCode, QProcess::ExitStatus status) {
        // a failed session: the reason and the tools' error lines; otherwise
        // (and when the log names no error) its closing lines
        QString message = status == QProcess::NormalExit && exitCode == 0 ? QString() : sessionFailure(shellLogPath());
        if (message.isEmpty()) {
            message = lastLogLines(shellLogPath(), 6);
        }
        if (status == QProcess::CrashExit && message.isEmpty()) {
            message = QStringLiteral("the backend was terminated");
        }
        if (m_shellProcess == process) {
            m_shellProcess = nullptr;
            m_shellMode.clear();
        }
        stopSessionMonitor();
        process->deleteLater();
        releaseVbiLinesIfIdle();
        emit shellFinished(mode, status == QProcess::CrashExit ? -1 : exitCode, message);
    });
    process->start(bash, shellArgs);
    if (!process->waitForStarted(5000)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to start the vrecord backend (%1).").arg(process->errorString());
        }
        stopSessionMonitor();
        process->deleteLater();
        releaseVbiLinesIfIdle();
        return false;
    }
    m_shellProcess = process;
    m_shellMode = mode;
    emit shellStarted(mode);
    return true;
}

bool BackendController::isSessionMonitorActive() const {
    return m_monitorFeed && m_monitorFeed->isRunning();
}

void BackendController::startSessionMonitor(const VrecordConfig& config, QProcessEnvironment* env) {
    stopSessionMonitor();
    const VideoMode mode = VideoModes::forStandard(config.value(QStringLiteral("STANDARD_CHOICE")).trimmed());
    int width = 0;
    int height = 0;
    VideoModes::previewSize(mode.isValid() ? mode.height : 486,
                            VideoModes::displayAspect(mode, config.value(QStringLiteral("ASPECT_RATIO_CHOICE"))), &width, &height);
    m_monitorFeed = new PipeFeed(QStringLiteral("vrecord-monitor-%1").arg(QCoreApplication::applicationPid()), width, height, this);
    PipeFeed* feed = m_monitorFeed;
    connect(feed, &PipeFeed::frameReady, feed, [this, feed] {
        if (feed == m_monitorFeed) {
            emit inputFrame(feed->takeFrame());
        }
    });
    feed->start();
    // levels: the monitor player appends astats blocks to this file
    m_monitorLevelsPath = QDir(Platform::stateDir(m_packageRoot)).filePath(QStringLiteral("VrecordQt6-monitor-levels.txt"));
    QFile::remove(m_monitorLevelsPath);
    QFile(m_monitorLevelsPath).open(QIODevice::WriteOnly);
    m_monitorLevelsOffset = 0;
    m_levelText.clear();
    if (!m_monitorLevelsTimer) {
        m_monitorLevelsTimer = new QTimer(this);
        m_monitorLevelsTimer->setInterval(50);
        connect(m_monitorLevelsTimer, &QTimer::timeout, this, &BackendController::pollMonitorLevels);
    }
    m_monitorLevelsTimer->start();
    QString escaped = QDir::fromNativeSeparators(m_monitorLevelsPath);
    escaped.replace(QLatin1Char(':'), QStringLiteral("\\:"));
    env->insert(QStringLiteral("VRECORD_MONITOR_PIPE"), feed->clientPath());
    env->insert(QStringLiteral("VRECORD_MONITOR_SIZE"), QStringLiteral("%1x%2").arg(width).arg(height));
    env->insert(QStringLiteral("VRECORD_MONITOR_LEVELS"), escaped);
}

void BackendController::stopSessionMonitor() {
    if (m_monitorLevelsTimer) {
        m_monitorLevelsTimer->stop();
    }
    if (m_monitorFeed) {
        PipeFeed* feed = m_monitorFeed;
        m_monitorFeed = nullptr;
        feed->stop();
        feed->deleteLater();
    }
}

// tail the levels file and turn its astats blocks into inputAudioLevels
void BackendController::pollMonitorLevels() {
    QFile file(m_monitorLevelsPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    if (file.size() <= m_monitorLevelsOffset) {
        return;
    }
    file.seek(m_monitorLevelsOffset);
    const QByteArray data = file.readAll();
    m_monitorLevelsOffset += data.size();
    m_levelText.append(data);
    qsizetype start = 0;
    for (;;) {
        const qsizetype newline = m_levelText.indexOf('\n', start);
        if (newline < 0) {
            break;
        }
        const QByteArray line = m_levelText.mid(start, newline - start).trimmed();
        start = newline + 1;
        if (line.startsWith("lavfi.astats.")) {
            const QList<QByteArray> parts = line.mid(13).split('=');
            const QList<QByteArray> head = parts.value(0).split('.');
            const int channel = head.value(0).toInt() - 1;
            if (channel >= 0 && channel < 32 && parts.size() == 2) {
                const float value = parts.at(1).contains("inf") ? -120.0f : parts.at(1).toFloat();
                QVector<float>& target = head.value(1) == "RMS_level" ? m_levelRms : m_levelPeak;
                if (target.size() <= channel) {
                    target.resize(channel + 1, -120.0f);
                }
                target[channel] = value;
            }
        } else if (line.startsWith("frame:")) {
            if (!m_levelPeak.isEmpty()) {
                emit inputAudioLevels(m_levelPeak, m_levelRms);
            }
            m_levelPeak.clear();
            m_levelRms.clear();
        }
    }
    m_levelText.remove(0, start);
}

bool BackendController::stopShell() {
    if (!isShellRunning()) {
        return true;
    }
    // end it the way the user would: close the player window (WM_CLOSE, not a
    // kill) so the tee muxer finishes and the recording gets its trailer.
    // (taskkill's WINDOWTITLE filter does not match these titles reliably.)
    // in-pane monitor: closing our end of the pipe ends the monitor player,
    // which ends the capture exactly like closing the ffplay window
    int closed = 0;
    if (m_monitorFeed) {
        m_monitorFeed->stop();
        closed = 1;
    } else {
        closed = Platform::closePlayerWindows(m_shellProcess ? m_shellProcess->processId() : 0);
    }
    if (closed > 0 && m_shellProcess && m_shellProcess->waitForFinished(20000)) {
        return true;
    }
    if (m_shellProcess) {
        Platform::killTree(m_shellProcess->processId());
    }
    return true;
}

// ---------------------------------------------------------------- live input preview

bool BackendController::startVideoPreview(const VrecordConfig& config, QString* errorMessage) {
    if (isVideoPreviewActive()) {
        return true;
    }
    if (s_testMode) {
        s_captured << QStringLiteral("ffmpeg-ma -f decklink -i preview");
        return true;
    }
    if (isShellRunning()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The %1 session is using the card.").arg(m_shellMode);
        }
        return false;
    }
    if (config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("3")) {
        return startUvcPreview(config, errorMessage);
    }
    if (config.value(QStringLiteral("DEVICE_INPUT_CHOICE")) == QStringLiteral("4")) {
        return startAjaPreview(config, errorMessage);
    }
    m_previewUvc = false;
    m_previewAja = false;
    m_previewFollowsFormat = false;
    const QString device = config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed();
    if (device.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a DeckLink device first.");
        }
        return false;
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg backend at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }

    // half-duplex cards cannot capture while they play out: drop our outputs
    // first. Full-duplex cards (Intensity Pro 4K reports dxfu) run the
    // preview alongside playout / the test signal.
    if (!deviceIsFullDuplex(device)) {
        stopManagedFileOutputInternal(nullptr);
        stopTestSignalInternal(nullptr);
        m_outputClaimed = false;
    }
    stopFeed(m_previewFeed);
    // VBI lines into the picture: the preview shows what the recording gets
    holdVbiLines(config);

    const VideoMode mode = VideoModes::forStandard(config.value(QStringLiteral("STANDARD_CHOICE")).trimmed());
    // "Enforce manual selection": capture exactly the chosen standard (no
    // input autodetect, no relaunch when the input changes)
    const bool enforced = config.value(QStringLiteral("STANDARD_ENFORCE_CHOICE")) == QStringLiteral("true") && !mode.formatCode.isEmpty();
    m_previewEnforced = enforced;
    // native framing: the pane gets the signal's own raster shape. The driver
    // keeps the last detected input mode even while no capture runs; when the
    // live capture reports a different one the preview relaunches at that
    // size (see the streaming handler and the mode poll)
    QString frameCode = enforced ? mode.formatCode : DeckLinkDiscovery::detectInputFormatCode(device, nullptr, true);
    VideoMode frameMode = VideoModes::forCode(frameCode);
    if (!frameMode.isValid()) {
        frameMode = mode;
        frameCode = mode.formatCode;
    }
    int width = 0;
    int height = 0;
    VideoModes::previewSize(frameMode.height, VideoModes::displayAspect(frameMode, config.value(QStringLiteral("ASPECT_RATIO_CHOICE"))), &width, &height);
    // the VBI frame (DECKLINK_VBI_FRAME, ffmpeg-ma's vbi_frame): an NTSC or
    // PAL capture carries the card's VBI lines above the picture. Shown
    // (DECKLINK_VBI_PREVIEW), they make the pane taller at the picture's
    // scale and it keeps its width, so PAL's WSS rows still fit at full
    // width. The scopes read what the pane shows (with the VBI rows or
    // without); the WSS reader and the relay take the picture only.
    // Captured at 10 bits: some cards give VBI lines only in 10-bit frames
    const int vbiRows = deckLinkVbiRows(config, frameCode);
    const bool showVbi = vbiRows > 0 && config.value(QStringLiteral("DECKLINK_VBI_PREVIEW"), QStringLiteral("true")) == QStringLiteral("true");
    if (showVbi) {
        int vbiPaneRows = qRound(double(height) * vbiRows / frameMode.height);
        vbiPaneRows += vbiPaneRows % 2;
        height += vbiPaneRows;
    }
    const QString vbiCrop = vbiRows > 0 ? VideoModes::deckLinkVbiCropFilter() : QString();
    m_previewFrameCode = frameCode;
    m_previewConfig = config;
    // PAL: carry lines 23 / 336 (the picture's first two rows) at full width
    // under the picture for the WSS reader; the 4:3 PAL pane is 720 wide,
    // 16:9 wider
    m_previewWssRows = frameCode == QStringLiteral("pal") && width >= 720 ? 2 : 0;
    m_previewPictureHeight = height;
    m_wssFrameCounter = 0;
    m_wssCandidate.clear();
    m_wssStableReads = 0;
    m_wssReported.clear();

    bool autodetect = true;
    bool relayPossible = false;
    QString relayDevice = config.value(QStringLiteral("PREVIEW_RELAY_DEV_CHOICE")).trimmed();
    if (relayDevice.isEmpty()) {
        relayDevice = device;
    }
    for (const auto& info : DeckLinkDiscovery::enumerateDevices()) {
        if (info.ffmpegName == device || info.modelName == device) {
            autodetect = info.supportsInputFormatDetection && !enforced;
            // relaying the input back out of the same card needs full duplex
            relayPossible = (relayDevice != info.ffmpegName && relayDevice != info.modelName) || info.supportsFullDuplex;
        }
    }
    // the relay needs the card output: while playout or the test signal owns
    // it, preview without the relay (it comes back when the output is released)
    const bool relay = config.value(QStringLiteral("PREVIEW_RELAY_CHOICE")) == QStringLiteral("true") && relayPossible && !m_outputClaimed;
    m_previewRelaying = relay;

    // capture straight to a raw pipe: every captured frame is forwarded (no
    // fps filter), probing is cut to the minimum so the first frame arrives
    // as soon as the card locks, and the pipe is flushed per frame
    // warnings on: the card flags frames without a source, and ffmpeg says
    // so once when the signal goes and once when it returns
    const QStringList inputHead{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                                QStringLiteral("-loglevel"), QStringLiteral("warning"),
                                QStringLiteral("-fflags"), QStringLiteral("nobuffer"),
                                QStringLiteral("-probesize"), QStringLiteral("32"),
                                QStringLiteral("-analyzeduration"), QStringLiteral("0")};
    // audio is captured too (same input and channel count as a recording) so
    // the level meters show what would be recorded
    // 2 / 8 / 16 go to the card as chosen; "4" captures 8 and meters 1-4
    const QString channelChoice = config.value(QStringLiteral("DECKLINK_AUDIO_CHANNELS_CHOICE"), QStringLiteral("8")).trimmed();
    const QString audioChannels = VrecordOptions::decklinkCaptureChannels(channelChoice);
    const int usedChannels = channelChoice == QStringLiteral("4") ? 4 : audioChannels.toInt();
    // -draw_bars 0: frames without a source stay black (ffmpeg would paint
    // colour bars into them, which reads as a signal); the pane says so
    QStringList deviceOptions{QStringLiteral("-draw_bars"), QStringLiteral("0"),
                              QStringLiteral("-video_input"), VrecordOptions::ffmpegVideoInput(config.value(QStringLiteral("VIDEO_INPUT_CHOICE"))),
                              QStringLiteral("-raw_format"), vbiRows > 0 ? QStringLiteral("yuv422p10") : QStringLiteral("uyvy422"),
                              QStringLiteral("-audio_input"), VrecordOptions::ffmpegAudioInput(config.value(QStringLiteral("AUDIO_INPUT_CHOICE"))),
                              QStringLiteral("-channels"), audioChannels};
    // relay: capture the card's native 10-bit 4:2:2 (raw_format yuv422p10 =
    // v210 on the wire) and re-pack it as v210 for the output - no colour or
    // bit-depth conversion, the output carries the input frames at the input rate
    QStringList relayDeviceOptions{QStringLiteral("-video_input"), VrecordOptions::ffmpegVideoInput(config.value(QStringLiteral("VIDEO_INPUT_CHOICE"))),
                                   QStringLiteral("-raw_format"), QStringLiteral("yuv422p10"),
                                   QStringLiteral("-audio_input"), VrecordOptions::ffmpegAudioInput(config.value(QStringLiteral("AUDIO_INPUT_CHOICE"))),
                                   QStringLiteral("-channels"), audioChannels};
    if (vbiRows > 0) {
        deviceOptions << QStringLiteral("-vbi_frame") << QStringLiteral("1");
        relayDeviceOptions << QStringLiteral("-vbi_frame") << QStringLiteral("1");
    }
    const QStringList pipeOut = previewPipeOutputs(width, height, m_previewWssRows, usedChannels, vbiCrop, vbiRows > 0 && !showVbi);
    // relay audio: the monitored stereo pair (1/2 unless chosen otherwise)
    const int pair = qBound(0, monitorPair(config), qMax(0, usedChannels / 2 - 1));
    QStringList relayOut{QStringLiteral("-map"), QStringLiteral("0:v:0"), QStringLiteral("-map"), QStringLiteral("0:a:0"),
                         // re-pack rather than -c:v copy: a copied stream keeps the capture's
                         // 1/1000000 time base and the muxer then cannot derive the mode
                         QStringLiteral("-c:v"), QStringLiteral("v210"), QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
                         QStringLiteral("-af"), QStringLiteral("pan=stereo|c0=c%1|c1=c%2").arg(pair * 2).arg(pair * 2 + 1),
                         QStringLiteral("-ar"), QStringLiteral("48000"),
                         QStringLiteral("-f"), QStringLiteral("decklink"), relayDevice};
    // the card output takes the mode's own raster: the picture, without the
    // VBI frame's rows
    if (vbiRows > 0) {
        relayOut.insert(4, QStringLiteral("-vf"));
        relayOut.insert(5, vbiCrop);
    }

    // the scopes' feed: the card's picture at the mode's raster, 10-bit - the
    // preview then captures the card's native 10-bit 4:2:2 (as the relay
    // does) instead of 8-bit UYVY. The VBI frame shown with its VBI rows:
    // the scopes read the whole frame too (720x608 / 720x512)
    const QStringList scopeOut = showVbi ? scopeFeedArguments(frameMode.width, frameMode.height + vbiRows, 10, vbiCrop, vbiRows)
                                         : scopeFeedArguments(frameMode.width, frameMode.height, 10, vbiCrop);
    QStringList scopeDeviceOptions = deviceOptions;
    if (const qsizetype format = scopeDeviceOptions.indexOf(QStringLiteral("uyvy422")); format >= 0) {
        scopeDeviceOptions[format] = QStringLiteral("yuv422p10");
    }
    const auto makeAttempt = [&](bool detect, bool withRelay, bool withScopes) {
        FrameFeed::Attempt attempt;
        attempt.label = detect ? QStringLiteral("input autodetect") : QStringLiteral("format %1").arg(mode.formatCode);
        if (withRelay) {
            attempt.label += QStringLiteral(" + relay to %1").arg(relayDevice);
        }
        if (withScopes) {
            attempt.label += QStringLiteral(" + scopes");
        }
        if (vbiRows > 0) {
            attempt.label += QStringLiteral(" + VBI frame");
        }
        attempt.arguments = inputHead;
        if (!detect && !mode.formatCode.isEmpty()) {
            attempt.arguments << QStringLiteral("-format_code") << mode.formatCode;
        }
        attempt.arguments << (withRelay ? relayDeviceOptions : withScopes ? scopeDeviceOptions : deviceOptions)
                          << QStringLiteral("-f") << QStringLiteral("decklink") << QStringLiteral("-i") << device
                          << pipeOut;
        if (withRelay) {
            attempt.arguments << relayOut;
        }
        if (withScopes) {
            attempt.arguments << scopeOut;
        }
        return attempt;
    };

    // autodetect first (follows whatever the deck sends, like the macOS/Linux
    // preview), then the selected standard's format code; a relay variant
    // that cannot open the output falls back to the plain preview, and one
    // with the scopes' feed to the same without it
    QList<FrameFeed::Attempt> attempts;
    for (const bool withScopes : scopeOut.isEmpty() ? QList<bool>{false} : QList<bool>{true, false}) {
        for (const bool withRelay : relay ? QList<bool>{true, false} : QList<bool>{false}) {
            if (autodetect) {
                attempts << makeAttempt(true, withRelay, withScopes);
            }
            if (!mode.formatCode.isEmpty()) {
                attempts << makeAttempt(false, withRelay, withScopes);
            }
        }
    }
    if (attempts.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a standard on the Decklink tab first.");
        }
        return false;
    }
    ++m_previewGeneration;
    m_previewFeed = startFeed(QStringLiteral("input"), attempts, width, height + m_previewWssRows, 0);
    m_previewDevice = device;
    if (!m_inputModeTimer) {
        m_inputModeTimer = new QTimer(this);
        m_inputModeTimer->setInterval(2000);
        connect(m_inputModeTimer, &QTimer::timeout, this, [this] {
            if (!isVideoPreviewActive() || !m_previewFeed->isStreaming() || m_previewUvc || m_previewAja) {
                return;
            }
            followInputMode(DeckLinkDiscovery::detectInputFormatCode(m_previewDevice, nullptr, true));
        });
    }
    m_inputModeTimer->start();
    emit inputStatus(QStringLiteral("starting (%1) at %2x%3").arg(attempts.first().label).arg(width).arg(height));
    return true;
}

// ---------------------------------------------------------------- UVC devices

Uvc::Settings BackendController::uvcSettings(const VrecordConfig& config) {
    Uvc::Settings settings;
    settings.videoDevice = config.value(QStringLiteral("UVC_VIDEO_DEVICE")).trimmed();
    settings.audioDevice = config.value(QStringLiteral("UVC_AUDIO_DEVICE")).trimmed();
    settings.format = config.value(QStringLiteral("UVC_FORMAT_CHOICE"), Uvc::kAuto);
    settings.size = config.value(QStringLiteral("UVC_SIZE_CHOICE"), Uvc::kAuto);
    settings.rate = config.value(QStringLiteral("UVC_FPS_CHOICE"), Uvc::kAuto);
    return settings;
}

namespace {
// ffmpeg's listing output (it prints the lists on stderr and exits non-zero)
QString runListing(const QString& ffmpeg, const QStringList& arguments) {
    QProcess process;
    hideConsole(&process);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(ffmpeg, arguments);
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
    }
    return QString::fromUtf8(process.readAll());
}
}  // namespace

bool BackendController::listUvcDevices(QList<Uvc::Device>* video, QList<Uvc::Device>* audio, QString* errorMessage) const {
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }
    switch (Uvc::currentApi()) {
    case Uvc::Api::DShow:
        Uvc::parseDshowDevices(runListing(ffmpegPath(), {QStringLiteral("-hide_banner"), QStringLiteral("-list_devices"), QStringLiteral("true"),
                                                         QStringLiteral("-f"), QStringLiteral("dshow"), QStringLiteral("-i"), QStringLiteral("dummy")}),
                               video, audio);
        break;
    case Uvc::Api::AvFoundation:
        Uvc::parseAvfDevices(runListing(ffmpegPath(), {QStringLiteral("-hide_banner"), QStringLiteral("-f"), QStringLiteral("avfoundation"),
                                                       QStringLiteral("-list_devices"), QStringLiteral("true"), QStringLiteral("-i"), QString()}),
                             video, audio);
        // the GV-USB2 direct, ahead of the system's devices: no driver claims
        // it on macOS, so AVFoundation never lists it. Only for the UVC
        // input (video asked for): the Audio tab records through AVFoundation
        if (video && gvusb2DirectCount() > 0) {
            *video = Uvc::gvusb2VideoDevices() + *video;
            if (audio) {
                audio->prepend(Uvc::gvusb2AudioDevice());
            }
        }
        break;
    case Uvc::Api::V4l2:
        if (video) {
            *video = Uvc::parseSources(runListing(ffmpegPath(), {QStringLiteral("-hide_banner"), QStringLiteral("-sources"), QStringLiteral("v4l2")}));
            if (video->isEmpty()) {
                // an ffmpeg without device enumeration: the nodes themselves
                const QStringList nodes = QDir(QStringLiteral("/dev")).entryList({QStringLiteral("video*")}, QDir::System | QDir::Files, QDir::Name);
                for (const QString& node : nodes) {
                    video->append({QStringLiteral("/dev/%1").arg(node), QStringLiteral("/dev/%1").arg(node)});
                }
            }
        }
        if (audio) {
            *audio = Uvc::captureAlsaDevices(
                Uvc::parseSources(runListing(ffmpegPath(), {QStringLiteral("-hide_banner"), QStringLiteral("-sources"), QStringLiteral("alsa")})));
            if (audio->isEmpty()) {
                audio->append({QStringLiteral("default (ALSA default device)"), QStringLiteral("default")});
            }
        }
        break;
    }
    return true;
}

QString BackendController::ffmpegDeviceList() const {
    return QFileInfo::exists(ffmpegPath()) ? runListing(ffmpegPath(), {QStringLiteral("-hide_banner"), QStringLiteral("-devices")}) : QString();
}

QString BackendController::gvusb2CapturePath() const {
    return Platform::findTool(m_packageRoot, QStringLiteral("gvusb2-capture"));
}

int BackendController::gvusb2DirectCount() const {
    const QString tool = gvusb2CapturePath();
    if (tool.isEmpty()) {
        return 0;
    }
    QProcess process;
    hideConsole(&process);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(tool, {QStringLiteral("--list")});
    if (!process.waitForFinished(5000)) {
        process.kill();
        process.waitForFinished(1000);
        return 0;
    }
    return int(QString::fromUtf8(process.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts).size());
}

QList<Uvc::Mode> BackendController::listUvcModes(const QString& videoDevice) const {
    if (Uvc::isGvusb2Direct(videoDevice)) {
        return Uvc::gvusb2Modes();
    }
    if (videoDevice.isEmpty() || !QFileInfo::exists(ffmpegPath())) {
        return {};
    }
    const Uvc::Api api = Uvc::currentApi();
    QList<Uvc::Mode> modes = Uvc::parseModes(api, runListing(ffmpegPath(), Uvc::modeListArguments(api, videoDevice)));
    if (api == Uvc::Api::AvFoundation && !modes.isEmpty()) {
        // the pixel formats come from a second listing; they are offered as
        // format-only entries (any listed size / rate)
        for (const QString& format : Uvc::parsePixelFormatsFor(api, runListing(ffmpegPath(), Uvc::avfFormatListArguments(videoDevice, modes.first())))) {
            Uvc::Mode entry;
            entry.format = format;
            modes << entry;
        }
    }
    return modes;
}

// the live preview of a UVC device: its picture in the input pane (at the
// chosen raster's display aspect) and its audio on the level meters
bool BackendController::startUvcPreview(const VrecordConfig& config, QString* errorMessage) {
    Uvc::Settings settings = uvcSettings(config);
    if (settings.videoDevice.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a UVC video device on the UVC tab first.");
        }
        return false;
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg backend at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }
    const bool gvusb2Direct = Uvc::isGvusb2Direct(settings.videoDevice);
    const QString gvusb2Tool = gvusb2Direct ? gvusb2CapturePath() : QString();
    if (gvusb2Direct && gvusb2Tool.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The GV-USB2 needs gvusb2-capture (GV-USB2-Universal), which was not found beside Vrecord's tools.");
        }
        return false;
    }
    stopFeed(m_previewFeed);
    if (m_inputModeTimer) {
        m_inputModeTimer->stop();
    }

    // pane: the raster's display aspect (an SD raster takes the Display
    // Aspect Ratio choice). Auto size: the raster ffmpeg reported for this
    // device last time (the preview relaunches once when it learns it or it
    // changes); not known yet: 16:9 with the picture fitted in it
    static const QRegularExpression sizePattern(QStringLiteral("^(\\d+)x(\\d+)$"));
    const auto sizeMatch = sizePattern.match(settings.size);
    int sourceWidth = sizeMatch.hasMatch() ? sizeMatch.captured(1).toInt() : 0;
    int sourceHeight = sizeMatch.hasMatch() ? sizeMatch.captured(2).toInt() : 0;
    const bool autoSize = !sizeMatch.hasMatch();
    if (autoSize) {
        const QSize learned = uvcAutoRaster(settings.videoDevice);
        if (learned.isValid()) {
            sourceWidth = learned.width();
            sourceHeight = learned.height();
        }
    }
#ifdef Q_OS_WIN
    // a device that switches PAL/NTSC while it runs (the GV-USB2 driver,
    // when the receiver takes the new format): ffmpeg-ma follows the new
    // frame size and the preview runs on - no stop, no restart, the pane
    // keeps its 4:3 shape. Size and rate on Auto and "Follow the input
    // signal" on, as for the restart it replaces (2026-12-09)
    const bool autoRate = settings.rate.isEmpty() || settings.rate == Uvc::kAuto;
    settings.followFormat = autoSize && autoRate && QSettings().value(QStringLiteral("uvc/followSignal"), true).toBool()
                            && ffmpegHasDshowOption(QStringLiteral("allow_format_change"));
#endif
    m_previewFollowsFormat = settings.followFormat;
    // VBI pin mode (720x608 / 720x512): the whole frame, the VBI rows above
    // the picture, or (UVC_VBI_PREVIEW false) the picture only
    const bool showVbi = config.value(QStringLiteral("UVC_VBI_PREVIEW"), QStringLiteral("true")) == QStringLiteral("true");
    double aspect = 16.0 / 9.0;
    if (sourceWidth > 0 && sourceHeight > 0) {
        aspect = double(sourceWidth) / sourceHeight;
        const VideoModes::SdRaster sd = VideoModes::sdRaster(sourceWidth, sourceHeight);
        if (sd.isValid()) {
            // the display aspect is the picture's; VBI rows shown above it
            // make the frame that much taller
            aspect = config.value(QStringLiteral("ASPECT_RATIO_CHOICE")).startsWith(QStringLiteral("16/9")) ? 16.0 / 9.0 : 4.0 / 3.0;
            if (sd.hasVbi() && showVbi) {
                aspect = aspect * sd.activeHeight / sourceHeight;
            }
        }
    }
    int width = 0;
    int height = 0;
    VideoModes::previewSize(sourceHeight > 0 ? sourceHeight : 1080, aspect, &width, &height);

    int audioInput = -1;
    // Auto size: info level, so ffmpeg names the raster it opened
    // (FrameFeed::sourceRaster); -nostats keeps the progress lines out
    QStringList arguments{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                          QStringLiteral("-loglevel"), autoSize ? QStringLiteral("info") : QStringLiteral("error"),
                          QStringLiteral("-fflags"), QStringLiteral("nobuffer")};
    if (autoSize) {
        arguments << QStringLiteral("-nostats");
    }
    arguments << Uvc::inputArguments(Uvc::currentApi(), settings, &audioInput);
    // known raster: scaled to the pane (an SD raster stretched to its display
    // aspect); Auto: fitted in, the rest padded black
    QString picture = sourceWidth > 0
        ? QStringLiteral("scale=%1:%2:flags=fast_bilinear").arg(width).arg(height)
        : QStringLiteral("scale=%1:%2:force_original_aspect_ratio=decrease:flags=fast_bilinear,pad=%1:%2:(ow-iw)/2:(oh-ih)/2").arg(width).arg(height);
    if (!showVbi) {
        picture.prepend(VideoModes::vbiCropFilter() + QLatin1Char(','));
    }
    // an SD raster (or one not yet known) can be interlaced: idet votes on
    // the field order frame by frame, into a file read once a second
    m_idetVotes.clear();
    m_idetPartial.clear();
    m_idetOffset = 0;
    m_idetReported.clear();
    if (sourceWidth == 0 || PlayoutConversion::isSdRaster(sourceWidth, sourceHeight)) {
        m_idetPath = QDir(Platform::stateDir(m_packageRoot)).filePath(QStringLiteral("VrecordQt6-uvc-fields.txt"));
        QFile::remove(m_idetPath);
        QString escaped = QDir::fromNativeSeparators(m_idetPath);
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char(':'), QStringLiteral("\\:")).replace(QLatin1Char('\''), QStringLiteral("\\'"));
        picture.prepend(QStringLiteral("idet,metadata=mode=print:key=lavfi.idet.single.current_frame:file='%1',").arg(escaped));
        if (!m_idetTimer) {
            m_idetTimer = new QTimer(this);
            m_idetTimer->setInterval(1000);
            connect(m_idetTimer, &QTimer::timeout, this, &BackendController::readFieldVotes);
        }
        m_idetTimer->start();
    } else if (m_idetTimer) {
        m_idetTimer->stop();
    }
    arguments << QStringLiteral("-map") << QStringLiteral("0:v:0")
              << QStringLiteral("-vf") << picture + QStringLiteral(",setsar=1,format=bgra")
              << QStringLiteral("-an")
              << QStringLiteral("-f") << QStringLiteral("rawvideo")
              << QStringLiteral("-flush_packets") << QStringLiteral("1")
              << QStringLiteral("pipe:1");
    if (audioInput >= 0) {
        arguments << QStringLiteral("-map") << QStringLiteral("%1:a:0").arg(audioInput)
                  << QStringLiteral("-af") << audioMeterFilter()
                  << QStringLiteral("-f") << QStringLiteral("null") << QStringLiteral("-");
    }
    FrameFeed::Attempt attempt;
    const QString name = config.value(QStringLiteral("UVC_VIDEO_DEVICE_NAME"), settings.videoDevice);
    attempt.label = QStringLiteral("UVC %1 (%2)").arg(name, gvusb2Direct ? QStringLiteral("USB direct") : Uvc::apiName(Uvc::currentApi()));
    attempt.arguments = arguments;
    if (gvusb2Direct) {
        // gvusb2-capture drives the stick; its stream is ffmpeg's stdin
        attempt.sourceProgram = gvusb2Tool;
        attempt.sourceArguments = Uvc::gvusb2CaptureArguments(settings.audioDevice, settings.size, settings.rate, QStringLiteral("-"));
    }
    QList<FrameFeed::Attempt> attempts{attempt};
    // the scopes' feed, at the raster the device opens at (Auto not known
    // yet: SD 625); should the feed output not open, the preview runs
    // without. A VBI pin mode raster shown with its VBI rows: the scopes
    // read them too
    const VideoModes::SdRaster scopeRaster = VideoModes::sdRaster(sourceWidth, sourceHeight);
    const QStringList scopeArguments = scopeFeedArguments(sourceWidth > 0 ? sourceWidth : 720, sourceHeight > 0 ? sourceHeight : 576, 8, {},
                                                          showVbi && scopeRaster.hasVbi() ? scopeRaster.vbiRows : 0);
    if (!scopeArguments.isEmpty()) {
        attempts.first().arguments << scopeArguments;
        attempts.first().label += QStringLiteral(" + scopes");
        attempts << attempt;
    }

    m_previewUvc = true;
    m_previewAja = false;
    m_previewRelaying = false;
    m_previewEnforced = true;
    m_previewWssRows = 0;
    m_previewPictureHeight = height;
    m_previewFrameCode.clear();
    m_previewConfig = config;
    ++m_previewGeneration;
    m_previewFeed = startFeed(QStringLiteral("input"), attempts, width, height, 0);
    m_previewDevice = settings.videoDevice;
    if (settings.followFormat) {
        // the device switched (PAL <-> NTSC) and ffmpeg followed: the pane
        // keeps showing frames - a "streaming" status keeps the picture -
        // and the raster is remembered for the next open, without the
        // relaunch a learned raster would bring
        const QString device = settings.videoDevice;
        const QString label = attempt.label;
        FrameFeed* const feed = m_previewFeed;
        connect(m_previewFeed, &FrameFeed::sourceFormatChanged, this, [this, device, label, feed](int rasterWidth, int rasterHeight) {
            if (feed != m_previewFeed || !m_previewUvc) {
                return;
            }
            const QSize raster(rasterWidth, rasterHeight);
            m_uvcAutoRaster.insert(device, raster);
            QSettings().setValue(uvcRasterKey(device), raster);
            emit inputStatus(QStringLiteral("streaming (%1, now %2x%3 - followed without a restart)").arg(label).arg(rasterWidth).arg(rasterHeight));
            // the scopes take the new standard's lines, levels and graticule
            reportScopeSource(rasterWidth, rasterHeight);
        });
    }
    if (!scopeArguments.isEmpty()) {
        // what the device really opened at (the size it opened at last
        // time can be the other standard)
        FrameFeed* const feed = m_previewFeed;
        connect(m_previewFeed, &FrameFeed::sourceRaster, this, [this, feed](int rasterWidth, int rasterHeight) {
            if (feed == m_previewFeed) {
                reportScopeSource(rasterWidth, rasterHeight);
            }
        });
    }
    if (autoSize) {
        // learn the raster the device opened at: a new one reshapes the pane
        // (no black bars around a 4:3 SD picture), once
        const QString device = settings.videoDevice;
        const QSize shaped(sourceWidth, sourceHeight);
        FrameFeed* const feed = m_previewFeed;
        connect(m_previewFeed, &FrameFeed::sourceRaster, this, [this, device, shaped, feed](int rasterWidth, int rasterHeight) {
            const QSize raster(rasterWidth, rasterHeight);
            if (raster == shaped || !m_previewUvc || m_previewDevice != device) {
                return;
            }
            m_uvcAutoRaster.insert(device, raster);
            QSettings().setValue(uvcRasterKey(device), raster);
            // SD to SD (PAL 720x576 <-> NTSC 720x480): the pane is the
            // display aspect either way and the picture is scaled to it, so
            // no relaunch (2026-12-09: each PAL/NTSC follow relaunched the
            // preview once more for this, ~2.5 s of black)
            if (PlayoutConversion::isSdRaster(shaped.width(), shaped.height())
                && PlayoutConversion::isSdRaster(raster.width(), raster.height())) {
                emit uvcRasterLearned();
                return;
            }
            // the window may change the aspect for it and relaunch the
            // preview itself: then this feed is gone and nothing more is done
            emit uvcRasterLearned();
            QTimer::singleShot(0, this, [this, feed] {
                if (m_previewFeed != feed || !isVideoPreviewActive() || !m_previewUvc || isShellRunning()) {
                    return;
                }
                const VrecordConfig config = m_previewConfig;
                stopFeed(m_previewFeed);
                startVideoPreview(config, nullptr);
            });
        });
    }
    emit inputStatus(QStringLiteral("starting (%1) at %2x%3").arg(attempt.label).arg(width).arg(height));
    return true;
}

// idet's verdicts since the last read; over the last 500 frames, at least 60
// determined and 85 % of them alike decide (a still picture decides nothing,
// so the driver's field order stays)
void BackendController::readFieldVotes() {
    if (!m_previewUvc || !isVideoPreviewActive()) {
        m_idetTimer->stop();
        return;
    }
    QFile file(m_idetPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    if (file.size() < m_idetOffset) {
        m_idetOffset = 0;
    }
    file.seek(m_idetOffset);
    m_idetPartial += file.readAll();
    m_idetOffset = file.pos();
    qsizetype start = 0;
    for (qsizetype newline; (newline = m_idetPartial.indexOf('\n', start)) >= 0; start = newline + 1) {
        const char verdict = Uvc::idetVerdict(m_idetPartial.mid(start, newline - start).trimmed());
        if (verdict) {
            m_idetVotes.append(verdict);
        }
    }
    m_idetPartial.remove(0, start);
    if (m_idetVotes.size() > 500) {
        m_idetVotes.remove(0, m_idetVotes.size() - 500);
    }
    QString detail;
    const QString order = Uvc::fieldOrderFromVotes(m_idetVotes, &detail);
    if (!order.isEmpty() && order != m_idetReported) {
        m_idetReported = order;
        emit uvcFieldOrderDetected(order, detail);
    }
}

// ---------------------------------------------------------------- AJA cards

// among the package's tools; else beside this program (a build of qt6/)
QString BackendController::ajaHelperPath() const {
    const QString found = Platform::findTool(m_packageRoot, QStringLiteral("vrecord-aja"));
    return found.isEmpty() ? Platform::besideProgram(QStringLiteral("vrecord-aja")) : found;
}

bool BackendController::listAjaCards(QList<Aja::Card>* cards, QString* sdk, QString* errorMessage) const {
    if (cards) {
        cards->clear();
    }
    const QString tool = ajaHelperPath();
    if (tool.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("vrecord-aja (the AJA capture helper) was not found beside Vrecord's tools.");
        }
        return false;
    }
    QProcess process;
    hideConsole(&process);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(tool, {QStringLiteral("--list")});
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
        if (errorMessage) {
            *errorMessage = QStringLiteral("vrecord-aja --list did not answer.");
        }
        return false;
    }
    bool ok = false;
    const QList<Aja::Card> found = Aja::parseList(process.readAllStandardOutput(), sdk, &ok);
    if (!ok) {
        if (errorMessage) {
            const QString messages = QString::fromUtf8(process.readAllStandardError()).trimmed();
            *errorMessage = messages.isEmpty() ? QStringLiteral("vrecord-aja --list gave no listing.") : messages;
        }
        return false;
    }
    if (cards) {
        *cards = found;
    }
    return true;
}

QString BackendController::detectAjaInput(const VrecordConfig& config, QString* errorMessage) const {
    const QString device = config.value(QStringLiteral("AJA_DEVICE_CHOICE")).trimmed();
    const QString input = config.value(QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), QStringLiteral("SDI 1"));
    if (device.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select an AJA card on the AJA tab first.");
        }
        return {};
    }
    // the preview's capture is on this input: what it last reported (a
    // second open could reset the analog decoder under it)
    if (m_previewAja && isVideoPreviewActive() && m_previewDevice == device && !m_ajaInputState.isEmpty()
        && Aja::inputKey(m_previewConfig.value(QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), QStringLiteral("SDI 1"))) == Aja::inputKey(input)) {
        return m_ajaInputState;
    }
    if (isShellRunning()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The %1 session is using the card.").arg(m_shellMode);
        }
        return {};
    }
    const QString tool = ajaHelperPath();
    if (tool.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("vrecord-aja (the AJA capture helper) was not found beside Vrecord's tools.");
        }
        return {};
    }
    QProcess process;
    hideConsole(&process);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(tool, {QStringLiteral("--detect"), QStringLiteral("--device"), device, QStringLiteral("--input"), input,
                         QStringLiteral("--setup"), Aja::helperSetup(config.value(QStringLiteral("AJA_NTSC_SETUP_CHOICE"))),
                         QStringLiteral("--component"), Aja::helperComponent(config.value(QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE")))});
    if (!process.waitForFinished(10000)) {
        process.kill();
        process.waitForFinished(1000);
        if (errorMessage) {
            *errorMessage = QStringLiteral("vrecord-aja --detect did not answer.");
        }
        return {};
    }
    const QString code = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    if (code.isEmpty() && errorMessage) {
        // its "vrecord-aja: error: ..." line says why
        QString reason;
        for (const QString& line : QString::fromUtf8(process.readAllStandardError()).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            if (line.contains(QStringLiteral("error: "))) {
                reason = line.section(QStringLiteral("error: "), 1).trimmed();
            }
        }
        *errorMessage = reason.isEmpty() ? QStringLiteral("vrecord-aja could not read the input.") : reason;
    }
    return code;
}

// The AJA card's picture comes through vrecord-aja: its live Matroska stream
// is ffmpeg's stdin, and ffmpeg makes the pane's frames and the level meters
// from it as for a DeckLink card. The capture runs in the input's own
// standard (read from the card first; the chosen one while there is no
// signal or with "Enforce manual selection"), and the helper's "input"
// lines drive the no-signal notice and the Standard follow: a new standard
// on the input relaunches the preview in it (followInputMode).
bool BackendController::startAjaPreview(const VrecordConfig& config, QString* errorMessage) {
    const QString device = config.value(QStringLiteral("AJA_DEVICE_CHOICE")).trimmed();
    if (device.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select an AJA card on the AJA tab first.");
        }
        return false;
    }
    const QString tool = ajaHelperPath();
    if (tool.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The AJA cards need vrecord-aja, which was not found beside Vrecord's tools.");
        }
        return false;
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg backend at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }
    stopFeed(m_previewFeed);
    if (m_inputModeTimer) {
        m_inputModeTimer->stop();
    }

    const VideoMode mode = VideoModes::forStandard(config.value(QStringLiteral("STANDARD_CHOICE")).trimmed());
    const bool enforced = config.value(QStringLiteral("STANDARD_ENFORCE_CHOICE")) == QStringLiteral("true") && mode.isValid();
    QString frameCode = mode.formatCode;
    if (!enforced) {
        const QString detected = detectAjaInput(config);
        if (VideoModes::forCode(detected).isValid()) {
            frameCode = detected;
        }
    }
    if (frameCode.startsWith(QStringLiteral("4k")) || frameCode.startsWith(QStringLiteral("4d"))) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("UHD / 4K capture from AJA cards is not supported yet: choose an SD or HD standard on the Decklink tab.");
        }
        return false;
    }
    const VideoMode frameMode = VideoModes::forCode(frameCode);
    if (!frameMode.isValid()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a standard on the Decklink tab first.");
        }
        return false;
    }
    int width = 0;
    int height = 0;
    VideoModes::previewSize(frameMode.height, VideoModes::displayAspect(frameMode, config.value(QStringLiteral("ASPECT_RATIO_CHOICE"))), &width, &height);
    m_previewFrameCode = frameCode;
    m_previewConfig = config;
    // PAL: the first two lines at full width under the picture, for the WSS
    // reader, as for a DeckLink card
    m_previewWssRows = frameCode == QStringLiteral("pal") && width >= 720 ? 2 : 0;
    m_previewPictureHeight = height;
    m_wssFrameCounter = 0;
    m_wssCandidate.clear();
    m_wssStableReads = 0;
    m_wssReported.clear();

    // the recording's channel count: 2 / 8 / 16 as chosen, "4" captures 8
    // and meters 1-4
    const QString channelChoice = config.value(QStringLiteral("DECKLINK_AUDIO_CHANNELS_CHOICE"), QStringLiteral("8")).trimmed();
    const QString audioChannels = VrecordOptions::decklinkCaptureChannels(channelChoice);
    const int usedChannels = channelChoice == QStringLiteral("4") ? 4 : audioChannels.toInt();
    const QString input = config.value(QStringLiteral("AJA_VIDEO_INPUT_CHOICE"), QStringLiteral("SDI 1"));
    const auto helperArguments = [&](bool tenBit) {
        return QStringList{QStringLiteral("--capture"), QStringLiteral("--device"), device, QStringLiteral("--input"), input,
                           QStringLiteral("--standard"), frameCode,
                           QStringLiteral("--pixel-format"), tenBit ? QStringLiteral("v210") : QStringLiteral("uyvy"),
                           QStringLiteral("--audio"), Aja::helperAudio(config.value(QStringLiteral("AJA_AUDIO_INPUT_CHOICE"))),
                           QStringLiteral("--channels"), audioChannels,
                           QStringLiteral("--setup"), Aja::helperSetup(config.value(QStringLiteral("AJA_NTSC_SETUP_CHOICE"))),
                           QStringLiteral("--component"), Aja::helperComponent(config.value(QStringLiteral("AJA_COMPONENT_LEVELS_CHOICE"))),
                           QStringLiteral("--timecode"), QStringLiteral("none"),
                           QStringLiteral("-o"), QStringLiteral("-")};
    };
    // the stream's exact rate (Matroska keeps whole microseconds: 59.94
    // would read as 19001/317), no probing beyond the stream's header, the
    // channels discrete (no "Guessed Channel Layout" guess)
    const QStringList inputHead{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                                QStringLiteral("-loglevel"), QStringLiteral("warning"),
                                QStringLiteral("-fflags"), QStringLiteral("nobuffer"),
                                QStringLiteral("-probesize"), QStringLiteral("32"),
                                QStringLiteral("-analyzeduration"), QStringLiteral("0"),
                                QStringLiteral("-guess_layout_max"), QStringLiteral("0"),
                                QStringLiteral("-r:v"), frameMode.rate(),
                                QStringLiteral("-f"), QStringLiteral("matroska"),
                                QStringLiteral("-i"), QStringLiteral("pipe:0")};
    const QStringList pipeOut = previewPipeOutputs(width, height, m_previewWssRows, usedChannels);
    // the scopes' feed: the card's 10-bit picture (v210) at the mode's
    // raster; without it, 8-bit UYVY is enough for the pane
    const QStringList scopeOut = scopeFeedArguments(frameMode.width, frameMode.height, 10);
    QString name = config.value(QStringLiteral("AJA_DEVICE_NAME")).trimmed();
    if (name.isEmpty()) {
        name = device;
    }
    QList<FrameFeed::Attempt> attempts;
    for (const bool withScopes : scopeOut.isEmpty() ? QList<bool>{false} : QList<bool>{true, false}) {
        FrameFeed::Attempt attempt;
        attempt.label = QStringLiteral("AJA %1, %2").arg(name, input);
        attempt.arguments = inputHead;
        attempt.arguments << pipeOut;
        if (withScopes) {
            attempt.label += QStringLiteral(" + scopes");
            attempt.arguments << scopeOut;
        }
        attempt.sourceProgram = tool;
        attempt.sourceArguments = helperArguments(withScopes);
        attempts << attempt;
    }

    m_previewUvc = false;
    m_previewAja = true;
    m_previewRelaying = false;
    m_previewEnforced = enforced;
    m_previewFollowsFormat = false;
    m_ajaInputState.clear();
    m_ajaSignalMissing = false;
    m_ajaError.clear();
    ++m_previewGeneration;
    m_previewFeed = startFeed(QStringLiteral("input"), attempts, width, height + m_previewWssRows, 0);
    m_previewDevice = device;
    emit inputStatus(QStringLiteral("starting (%1) at %2x%3").arg(attempts.first().label).arg(width).arg(height));
    return true;
}

// vrecord-aja's messages (see qt6/aja/vrecord-aja.cpp): "input <code>" when
// the input's standard is read and whenever it changes, "input none" while
// there is no signal, "error: ..." when the capture cannot run
void BackendController::readAjaMessage(FrameFeed* feed, const QString& line) {
    if (feed != m_previewFeed || !m_previewAja) {
        return;
    }
    static const QString prefix = QStringLiteral("vrecord-aja: ");
    if (!line.startsWith(prefix)) {
        return;
    }
    const QString message = line.mid(prefix.size());
    if (message.startsWith(QStringLiteral("error: "))) {
        m_ajaError = message.mid(7).trimmed();
        return;
    }
    if (message.startsWith(QStringLiteral("capturing "))) {
        // this attempt's capture is set up (the helper's errors all come
        // before it): an error from the attempt before is not its reason
        m_ajaError.clear();
        return;
    }
    if (!message.startsWith(QStringLiteral("input "))) {
        return;
    }
    const QString state = message.mid(6).trimmed();
    m_ajaInputState = state;
    if (state == QStringLiteral("none")) {
        if (!m_ajaSignalMissing) {
            m_ajaSignalMissing = true;
            emit inputSignalPresent(false);
        }
        return;
    }
    if (m_ajaSignalMissing) {
        m_ajaSignalMissing = false;
        emit inputSignalPresent(true);
    }
    if (state == QStringLiteral("unsupported")) {
        emit inputStatus(QStringLiteral("streaming (the input carries a standard Vrecord cannot capture from an AJA card - UHD / 4K is not supported yet)"));
        return;
    }
    followInputMode(state);
}

void BackendController::followInputMode(const QString& detected) {
    if (m_previewUvc || detected.isEmpty() || !VideoModes::forCode(detected).isValid()) {
        return;
    }
    if (detected != m_lastReportedInputMode) {
        m_lastReportedInputMode = detected;
        emit inputModeDetected(detected);
    }
    if (detected != m_previewFrameCode && !m_previewEnforced) {
        // the signal changed raster/rate: relaunch so the pane keeps native framing
        m_previewFrameCode = detected;
        QTimer::singleShot(0, this, [this] {
            if (!isVideoPreviewActive() || isShellRunning()) {
                return;
            }
            const VrecordConfig config = m_previewConfig;
            stopFeed(m_previewFeed);
            startVideoPreview(config, nullptr);
        });
    }
}

// WSS on the first two input lines (rows under the picture): report an
// aspect once it reads the same 3 times in a row (about 1.5 s); a line
// without WSS reports nothing, so a manual choice stays
void BackendController::readWss(const QImage& frame) {
    Wss::Result result;
    for (int row = 0; row < m_previewWssRows && result.aspect == Wss::Aspect::None; ++row) {
        result = Wss::decode(Wss::rowLuma(frame, m_previewPictureHeight + row));
    }
    if (result.aspect == Wss::Aspect::None) {
        m_wssCandidate.clear();
        m_wssStableReads = 0;
        return;
    }
    const QString aspect = result.aspect == Wss::Aspect::Wide ? QStringLiteral("16/9") : QStringLiteral("4/3");
    if (aspect != m_wssCandidate) {
        m_wssCandidate = aspect;
        m_wssStableReads = 1;
        return;
    }
    if (++m_wssStableReads >= 3 && aspect != m_wssReported) {
        m_wssReported = aspect;
        emit inputAspectDetected(aspect, QStringLiteral("WSS %1 - %2").arg(result.group, result.description));
    }
}

bool BackendController::deviceIsFullDuplex(const QString& device) const {
    for (const auto& info : DeckLinkDiscovery::enumerateDevices()) {
        if (info.ffmpegName == device || info.modelName == device) {
            return info.supportsFullDuplex;
        }
    }
    return false;
}

// playout / the test signal is about to own the output of outputDevice
void BackendController::claimOutputFromPreview(const QString& outputDevice) {
    m_outputClaimed = true;
    if (s_testMode || !m_previewFeed) {
        return;
    }
    const bool sameCard = outputDevice == m_previewDevice;
    if (sameCard && !deviceIsFullDuplex(m_previewDevice)) {
        stopVideoPreview();
        return;
    }
    if (m_previewRelaying) {
        // the relay holds the output: relaunch the preview without it
        const VrecordConfig config = m_previewConfig;
        stopFeed(m_previewFeed);
        startVideoPreview(config, nullptr);
        QThread::msleep(300);   // let the driver release the output
    }
}

// the user stopped playout / the test signal: give the relay its output back
void BackendController::releaseOutputClaim() {
    m_outputClaimed = false;
    if (s_testMode || !m_previewFeed || m_previewRelaying
        || m_previewConfig.value(QStringLiteral("PREVIEW_RELAY_CHOICE")) != QStringLiteral("true")) {
        return;
    }
    QTimer::singleShot(400, this, [this] {
        if (m_outputClaimed || isShellRunning() || !isVideoPreviewActive() || m_previewRelaying) {
            return;
        }
        const VrecordConfig config = m_previewConfig;
        stopFeed(m_previewFeed);
        startVideoPreview(config, nullptr);
    });
}

bool BackendController::stopVideoPreview() {
    if (m_inputModeTimer) {
        m_inputModeTimer->stop();
    }
    if (m_previewFeed) {
        stopFeed(m_previewFeed);
        emit inputStatus(QStringLiteral("stopped"));
    }
    releaseVbiLinesIfIdle();
    return true;
}

bool BackendController::isVideoPreviewActive() const {
    return m_previewFeed && m_previewFeed->isRunning();
}

bool BackendController::isVideoPreviewStreaming() const {
    return isVideoPreviewActive() && m_previewFeed->isStreaming();
}

// kept across runs (2026-12-09): the first preview of a run is shaped for the
// raster the device opened at last time, instead of being relaunched once
// when it learns it again
QString BackendController::uvcRasterKey(QString device) {
    device.replace(QLatin1Char('/'), QLatin1Char('_'));
    return QStringLiteral("uvc-raster/%1").arg(device);
}

// The scopes' feed: the input's own picture to the window's ScopeFeed
// (tcp://127.0.0.1:<port>), 4:2:2 at the capture's own depth (8-bit UVC,
// 10-bit DeckLink: no conversion that adds nothing - 10-bit for an 8-bit
// source cost 10% of a core more in ffmpeg), every 2nd frame. SD goes out as
// a 720 x 576 frame (720 x 608 with the VBI rows the preview shows) with the
// picture's own lines at the top, unscaled
// vertically, and the source's real size is reported (scopeSourceChanged)
// when ffmpeg opens it and whenever it switches (PAL 576 <-> NTSC 480 / 486
// followed live): the scopes take exactly those lines, with that standard's
// levels. The raster the device opened at last time can be the other
// standard (seen 2026-12-09: PAL squeezed into 480 lines and read as NTSC
// before this). An HD picture goes out halved, fixed for the run.
BackendController::ScopeFeedPlan BackendController::scopeFeedPlan(int sourceWidth, int sourceHeight, int bits, const QString& vbiCrop, int keptVbiRows) {
    ScopeFeedPlan plan;
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        return plan;
    }
    const QString format = bits > 8 ? QStringLiteral("yuv422p10le") : QStringLiteral("yuv422p");
    plan.width = 720;
    plan.height = 576;
    plan.sourceHeight = sourceHeight;
    // a VBI raster (720x608 / 720x512) shown with its VBI rows: the scopes
    // read the whole frame, as the preview shows it, on a 720x608 feed
    // (PAL 608, NTSC 512 at the top; a switch to a picture-only raster
    // while it runs pads the same way). Shown without them, the scopes take
    // its picture, the VBI rows cropped off (also when the device switches
    // to or from one while it runs), and the source is reported as that
    // picture. A DeckLink VBI frame's crop comes from the caller (its NTSC
    // frame is 26 rows + 486)
    const int pictureHeight = VideoModes::activeHeight(sourceWidth, sourceHeight);
    if (keptVbiRows > 0 && sourceWidth <= 1024 && sourceHeight <= 608 && keptVbiRows < sourceHeight) {
        plan.height = 608;
        plan.vbiRows = keptVbiRows;
        plan.filter = QStringLiteral("framestep=2,scale=720:'min(ih\\,608)':flags=neighbor,pad=720:608:0:0,format=%1").arg(format);
    } else if (pictureHeight <= 576 && sourceWidth <= 1024) {
        plan.filter = QStringLiteral("framestep=2,%1,scale=720:'min(ih\\,576)':flags=neighbor,pad=720:576:0:0,format=%2")
                          .arg(vbiCrop.isEmpty() ? VideoModes::vbiCropFilter() : vbiCrop, format);
        plan.sourceHeight = pictureHeight;
    } else {
        plan.width = (sourceWidth / 2) & ~1;   // 4:2:2: an even number of samples
        plan.height = sourceHeight / 2;
        plan.filter = QStringLiteral("framestep=2,scale=%1:%2:flags=neighbor,format=%3").arg(plan.width).arg(plan.height).arg(format);
    }
    return plan;
}

QStringList BackendController::scopeFeedArguments(int sourceWidth, int sourceHeight, int bits, const QString& vbiCrop, int keptVbiRows) {
    m_scopeKeepsVbi = false;
    if (m_scopeUrl.isEmpty() || sourceWidth <= 0 || sourceHeight <= 0) {
        return {};
    }
    const ScopeFeedPlan plan = scopeFeedPlan(sourceWidth, sourceHeight, bits, vbiCrop, keptVbiRows);
    m_scopeKeepsVbi = plan.vbiRows > 0;
    emit scopeFeedStarted(plan.width, plan.height, sourceWidth, plan.sourceHeight, bits > 8 ? 10 : 8, plan.vbiRows);
    return {QStringLiteral("-map"), QStringLiteral("0:v:0"),
            QStringLiteral("-vf"), plan.filter,
            QStringLiteral("-an"),
            QStringLiteral("-f"), QStringLiteral("rawvideo"),
            QStringLiteral("-flush_packets"), QStringLiteral("1"),
            m_scopeUrl};
}

void BackendController::reportScopeSource(int rasterWidth, int rasterHeight) {
    const VideoModes::SdRaster sd = VideoModes::sdRaster(rasterWidth, rasterHeight);
    if (m_scopeKeepsVbi && sd.hasVbi()) {
        emit scopeSourceChanged(rasterWidth, rasterHeight, sd.vbiRows);
    } else {
        emit scopeSourceChanged(rasterWidth, VideoModes::activeHeight(rasterWidth, rasterHeight), 0);
    }
}

// "ffmpeg -h demuxer=<input>" lists the input's options, once per ffmpeg and
// input (an older ffmpeg-ma without dshow's allow_format_change or
// decklink's vbi_frame would refuse the whole command)
bool BackendController::ffmpegHasDemuxerOption(const QString& demuxer, const QString& option) const {
    static QHash<QString, QString> helpByProgram;   // key: program, newline, input
    const QString program = ffmpegPath();
    const QString key = program + QLatin1Char('\n') + demuxer;
    if (!helpByProgram.contains(key)) {
        QString help;
        QProcess process;
        Platform::prepareChild(&process);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start(program, {QStringLiteral("-hide_banner"), QStringLiteral("-h"), QStringLiteral("demuxer=") + demuxer});
        if (process.waitForStarted(5000) && process.waitForFinished(5000)) {
            help = QString::fromUtf8(process.readAll());
        } else {
            process.kill();
            process.waitForFinished(1000);
        }
        helpByProgram.insert(key, help);
    }
    return helpByProgram.value(key).contains(QStringLiteral("-%1 ").arg(option));
}

bool BackendController::ffmpegHasDshowOption(const QString& option) const {
    return ffmpegHasDemuxerOption(QStringLiteral("dshow"), option);
}

QSize BackendController::uvcAutoRaster(const QString& device) const {
    const auto it = m_uvcAutoRaster.constFind(device);
    if (it != m_uvcAutoRaster.constEnd()) {
        return it.value();
    }
    return QSettings().value(uvcRasterKey(device)).toSize();
}

// ---------------------------------------------------------------- file playout

bool BackendController::startFileOutput(const VrecordConfig& config, QString* errorMessage) {
    if (!saveConfig(config, errorMessage)) {
        return false;
    }

    const QString playFile = config.value(QStringLiteral("VRECORD_PLAY_FILE")).trimmed();
    if (playFile.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a file to play to the output device first.");
        }
        return false;
    }
    if (!QFileInfo::exists(playFile)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Selected playout file does not exist: %1").arg(QDir::toNativeSeparators(playFile));
        }
        return false;
    }
    const QString outputDevice = deviceForOutput(config);
    if (outputDevice.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a hardware video output device first.");
        }
        return false;
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg backend at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }

    if (s_testMode) {
        s_captured << (ffmpegPath() + QLatin1Char(' ') + QStringLiteral("-stream_loop -1 -i %1 -f decklink %2").arg(playFile, outputDevice));
        m_playbackFile = playFile;
        m_playbackDevice = outputDevice;
        m_playbackDuration = 60.0;
        m_playbackFps = 25.0;
        m_playbackCueFrame = 0;
        m_playbackTotalFrames = qRound64(m_playbackDuration * m_playbackFps);
        m_playbackHolding = false;
        m_testPlaybackActive = true;
        return true;
    }
    if (isShellRunning()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The %1 session is using the card.").arg(m_shellMode);
        }
        return false;
    }

    MediaInfo media;
    if (!probeMediaFile(playFile, &media, errorMessage)) {
        return false;
    }

    // conform to a mode the card accepts (mirrors _start_file_playback):
    // broadcast size/rate combinations play natively when auto-detect is on,
    // everything else is converted to the selected standard
    VideoMode target;
    QString filter;
    QString description;
    // the output has its own standard, independent of the capture Standard:
    // "Auto" plays the file in its native mode; a named standard converts to it.
    // Composite/S-Video only carry SD, so there Auto follows the file's rate
    // (25/50 fps -> PAL, everything else -> NTSC).
    QString nativeNote;
    const QString outputStandard = config.value(QStringLiteral("OUTPUT_STANDARD_CHOICE")).trimmed();
    const bool autoOutput = outputStandard.isEmpty() || outputStandard.startsWith(QStringLiteral("Auto"));
    const QString connection = config.value(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE")).trimmed();
    const bool analogSdOnly = connection == QStringLiteral("Composite") || connection == QStringLiteral("S-Video");
    if (autoOutput && !analogSdOnly) {
        target = nativePlayoutMode(media, outputDevice, &nativeNote);
    }
    const QString fileRate = QString::number(media.rateDen > 0 ? double(media.rateNum) / media.rateDen : 0.0, 'f', media.rateDen == 1 ? 0 : 2);
    const QString fileScan = media.fieldOrder.isEmpty() ? QStringLiteral("p") : QStringLiteral("i");
    QString standardName;
    if (!target.isValid()) {
        const bool pal = media.rateDen > 0 && (media.rateNum == 25 * media.rateDen || media.rateNum == 50 * media.rateDen);
        standardName = !autoOutput    ? outputStandard
                       : analogSdOnly ? (pal ? QStringLiteral("PAL") : QStringLiteral("NTSC"))
                                      : config.value(QStringLiteral("STANDARD_CHOICE")).trimmed();
        target = VideoModes::forStandard(standardName);
        if (!target.isValid()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Select a standard on the Decklink tab first (the file is converted to it).");
            }
            return false;
        }
        // a standard the card cannot output (4K DCI on an Intensity Pro 4K,
        // UHD above 30p): the nearest mode it has, and say so
        const QString wantedCode = target.formatCode;
        QString cardNote;
        target = cardModeFor(target, outputDevice, &cardNote);
        if (target.formatCode != wantedCode) {
            nativeNote = QStringLiteral("%1 is not supported by this card, playing %2").arg(wantedCode, target.formatCode);
        }
    }
    // cross conversion: size, aspect, scan and frame rate (PlayoutConversion.h)
    PlayoutConversion::Source source;
    source.width = media.width;
    source.height = media.height;
    source.rateNum = media.rateNum;
    source.rateDen = media.rateDen;
    source.sarNum = media.sarNum;
    source.sarDen = media.sarDen;
    source.fieldOrder = media.fieldOrder;
    const double targetAspect = VideoModes::displayAspect(target, config.value(QStringLiteral("ASPECT_RATIO_CHOICE")));
    QStringList steps;
    filter = PlayoutConversion::buildFilter(source, target, targetAspect,
                                            PlayoutConversion::scalingFromChoice(config.value(QStringLiteral("OUTPUT_SCALING_CHOICE"))),
                                            PlayoutConversion::rateFromChoice(config.value(QStringLiteral("OUTPUT_RATE_CONVERSION_CHOICE"))),
                                            &steps);
    if (standardName.isEmpty()) {
        description = QStringLiteral("native %1x%2%3 @ %4 -> %5").arg(media.width).arg(media.height).arg(fileScan, fileRate, describeMode(target.formatCode));
        if (!nativeNote.isEmpty()) {
            description += QStringLiteral(" (%1)").arg(nativeNote);
        }
    } else {
        description = QStringLiteral("%1x%2%3 @ %4 converted to %5").arg(media.width).arg(media.height).arg(fileScan, fileRate, standardName);
        if (!nativeNote.isEmpty()) {
            description += QStringLiteral(" (%1)").arg(nativeNote);
        }
    }
    if (!steps.isEmpty()) {
        description += QStringLiteral(": ") + steps.join(QStringLiteral(", "));
    }

    // the file playout owns the card output: a relaying preview steps aside,
    // a plain preview keeps running on full-duplex cards
    claimOutputFromPreview(outputDevice);
    stopTestSignalInternal(nullptr);
    // tear the previous playout down BEFORE applying the connector (teardown
    // race: SetInt silently fails while the driver is still stopping a stream)
    stopManagedFileOutputInternal(nullptr);
    QThread::msleep(400);
    QString connectorNote;
    if (!applyVideoOutputConnection(config, errorMessage, &target, &connectorNote)) {
        return false;
    }
    if (!connectorNote.isEmpty()) {
        description += QStringLiteral(", %1").arg(connectorNote);
    }

    // the pane shows the file at its display aspect
    double aspect = target.height > 0 ? double(target.width) / target.height : 16.0 / 9.0;
    if (media.width > 0 && media.height > 0 && media.sarNum > 0 && media.sarDen > 0) {
        aspect = double(media.width) * media.sarNum / (double(media.height) * media.sarDen);
    }
    if (target.formatCode == QStringLiteral("ntsc") || target.formatCode == QStringLiteral("pal")) {
        if (media.sarNum == media.sarDen) {
            aspect = VideoModes::displayAspect(target, config.value(QStringLiteral("ASPECT_RATIO_CHOICE")));
        }
    }
    VideoModes::previewSize(target.height, aspect, &m_previewWidth, &m_previewHeight);

    if (playFile != m_playbackFile) {
        m_playbackCueFrame = 0;   // another file: start at its first frame
    }
    m_playbackMedia = media;
    m_playbackMode = target;
    m_playbackFilter = filter;
    // audio: the chosen pair of the file (OUTPUT_PAIR_CHOICE) on card
    // channels 1/2; files with up to 2 channels go out as before (mono on both)
    m_playbackAudioFilter.clear();
    if (media.audioChannels > 2) {
        int pair = pairChoice(config, QStringLiteral("OUTPUT_PAIR_CHOICE"));
        if (pair * 2 + 2 > media.audioChannels) {
            description += QStringLiteral(", audio %1 not in the file (%2 channels): playing 1/2")
                               .arg(config.value(QStringLiteral("OUTPUT_PAIR_CHOICE"))).arg(media.audioChannels);
            pair = 0;
        } else {
            description += QStringLiteral(", audio channels %1/%2 of %3").arg(pair * 2 + 1).arg(pair * 2 + 2).arg(media.audioChannels);
        }
        m_playbackAudioFilter = QStringLiteral("pan=stereo|c0=c%1|c1=c%2").arg(pair * 2).arg(pair * 2 + 1);
    }
    m_playbackGpuDecode = config.value(QStringLiteral("OUTPUT_GPU_DECODE_CHOICE"), QStringLiteral("true")) != QStringLiteral("false");
    if (m_playbackGpuDecode) {
        description += QStringLiteral(", GPU decode (%1)").arg(Platform::gpuDecodeMethod());
    }
    m_playbackDescription = description;
    m_playbackFile = playFile;
    m_playbackDevice = outputDevice;
    m_playbackDuration = media.duration;
    m_playbackFps = target.fps() > 0 ? target.fps() : 25.0;
    m_playbackDelayFrames = qRound(2.0 * kPlayoutPreroll * m_playbackFps);
    m_playbackTotalFrames = media.duration > 0 ? qMax<qint64>(1, qint64(std::floor(media.duration * m_playbackFps + 1e-6))) : 0;
    m_playbackConfig = config;
    m_playbackHolding = false;
    // a cued / halted frame survives: Play resumes exactly there
    qint64 resumeFrame = m_playbackCueFrame;
    if (resumeFrame < 0 || (m_playbackTotalFrames > 0 && resumeFrame >= m_playbackTotalFrames)) {
        resumeFrame = 0;
    }
    return launchFileOutputProcess(resumeFrame, false, errorMessage);
}

bool BackendController::restartFileOutput(const VrecordConfig& config, QString* errorMessage) {
    if (!isFileOutputActive()) {
        return true;
    }
    const bool holding = m_playbackHolding;
    const qint64 frame = s_testMode ? m_playbackCueFrame : currentPlaybackFrame();
    m_playbackCueFrame = frame;
    if (!startFileOutput(config, errorMessage)) {
        return false;
    }
    return holding ? launchFileOutputProcess(frame, true, errorMessage) : true;
}

bool BackendController::stopAllOutputs(const VrecordConfig& config, QString* errorMessage) {
    Q_UNUSED(config);
    if (!stopTestSignalInternal(errorMessage)) {
        return false;
    }
    const bool ok = stopManagedFileOutputInternal(errorMessage);
    m_playbackCueFrame = 0;
    releaseOutputClaim();
    return ok;
}

bool BackendController::probeMediaFile(const QString& file, MediaInfo* info, QString* errorMessage) const {
    if (!QFileInfo::exists(ffprobePath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffprobe backend at %1").arg(QDir::toNativeSeparators(ffprobePath()));
        }
        return false;
    }
    QProcess probe;
    hideConsole(&probe);
    probe.start(ffprobePath(),
                {QStringLiteral("-v"), QStringLiteral("error"),
                 QStringLiteral("-show_entries"),
                 QStringLiteral("format=duration:stream=codec_type,width,height,r_frame_rate,sample_aspect_ratio,field_order,pix_fmt,channels"),
                 QStringLiteral("-of"), QStringLiteral("json"), file});
    if (!probe.waitForFinished(15000)) {
        probe.kill();
        if (errorMessage) {
            *errorMessage = QStringLiteral("ffprobe timed out on %1").arg(QDir::toNativeSeparators(file));
        }
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    info->duration = root.value(QStringLiteral("format")).toObject().value(QStringLiteral("duration")).toString().toDouble();
    bool haveVideo = false;
    for (const QJsonValue& value : root.value(QStringLiteral("streams")).toArray()) {
        const QJsonObject stream = value.toObject();
        const QString type = stream.value(QStringLiteral("codec_type")).toString();
        if (type == QStringLiteral("audio")) {
            if (!info->hasAudio) {
                info->audioChannels = stream.value(QStringLiteral("channels")).toInt();
            }
            info->hasAudio = true;
        } else if (type == QStringLiteral("video") && !haveVideo) {
            haveVideo = true;
            info->width = stream.value(QStringLiteral("width")).toInt();
            info->height = stream.value(QStringLiteral("height")).toInt();
            parseRational(stream.value(QStringLiteral("r_frame_rate")).toString(), &info->rateNum, &info->rateDen);
            // yuv420p10le, p010le, yuv422p10le, gbrp12le, v210 ...
            static const QRegularExpression deep(QStringLiteral("(p010|p210|p016|v210|v410|y210|1[0246](le|be)?$)"));
            info->highBitDepth = deep.match(stream.value(QStringLiteral("pix_fmt")).toString()).hasMatch();
            // Matroska's millisecond timebase gives 19001/317 for 59.94: snap
            // a rate within 0.05% of a broadcast rate to the exact fraction
            if (info->rateNum > 0 && info->rateDen > 0) {
                static const int kRates[][2] = {{24000, 1001}, {24, 1}, {25, 1}, {30000, 1001}, {30, 1},
                                                {48, 1}, {50, 1}, {60000, 1001}, {60, 1}};
                const double fps = double(info->rateNum) / info->rateDen;
                for (const auto& rate : kRates) {
                    const double standard = double(rate[0]) / rate[1];
                    if (std::abs(fps - standard) / standard < 0.0005) {
                        info->rateNum = rate[0];
                        info->rateDen = rate[1];
                        break;
                    }
                }
            }
            int sarNum = 1;
            int sarDen = 1;
            if (parseRational(stream.value(QStringLiteral("sample_aspect_ratio")).toString(), &sarNum, &sarDen) > 0) {
                info->sarNum = sarNum;
                info->sarDen = sarDen;
            }
            // ffprobe reports tt/tb (top coded first) and bb/bt as well as
            // tff/bff: all are interlaced
            const QString field = stream.value(QStringLiteral("field_order")).toString().toLower();
            if (field == QStringLiteral("tt") || field == QStringLiteral("tb") || field == QStringLiteral("tff")) {
                info->fieldOrder = QStringLiteral("tff");
            } else if (field == QStringLiteral("bb") || field == QStringLiteral("bt") || field == QStringLiteral("bff")) {
                info->fieldOrder = QStringLiteral("bff");
            }
        }
    }
    if (!haveVideo || info->width <= 0 || info->height <= 0) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not read a video stream from %1").arg(QDir::toNativeSeparators(file));
        }
        return false;
    }
    // an unknown duration is still playable; the scrub bar just stays off
    info->duration = qMax(info->duration, 0.0);
    return true;
}

VideoMode BackendController::nativePlayoutMode(const MediaInfo& media, const QString& device, QString* note) const {
    const QStringList supported = DeckLinkDiscovery::outputModeCodes(device);
    const VideoMode exact = VideoModes::forNative(media.width, media.height, media.rateNum, media.rateDen, media.fieldOrder);
    // no mode list (driver query failed): trust the broadcast table as before
    if (exact.isValid() && (supported.isEmpty() || supported.contains(exact.formatCode))) {
        return exact;
    }
    if (media.rateNum <= 0 || media.rateDen <= 0) {
        return {};
    }
    // keep the file's frame rate (no frame-rate conversion, the motion stays
    // native): the tallest raster the card offers that is not an upscale, or
    // failing that the smallest upscale
    const bool interlaced = !media.fieldOrder.isEmpty();
    const double fileAspect = media.height > 0 ? double(media.width) / media.height : 16.0 / 9.0;
    const auto shapeError = [&](const VideoMode& m) { return std::abs(double(m.width) / m.height - fileAspect); };
    const auto better = [&](const VideoMode& a, const VideoMode& b) {
        if (!b.isValid()) {
            return true;
        }
        const bool aFits = a.height <= media.height;
        const bool bFits = b.height <= media.height;
        if (aFits != bFits) {
            return aFits;
        }
        if (a.height != b.height) {
            return aFits ? a.height > b.height : a.height < b.height;
        }
        return shapeError(a) < shapeError(b);
    };
    VideoMode best;
    for (const QString& code : supported) {
        const VideoMode mode = VideoModes::forCode(code);
        if (!mode.isValid() || qint64(mode.rateNum) * media.rateDen != qint64(media.rateNum) * mode.rateDen) {
            continue;
        }
        if (mode.fieldOrder.isEmpty() == interlaced) {
            continue;
        }
        if (better(mode, best)) {
            best = mode;
        }
    }
    if (best.isValid() && note) {
        *note = exact.isValid() ? QStringLiteral("%1 is not supported by this card").arg(exact.formatCode)
                                : QStringLiteral("no broadcast mode at %1x%2").arg(media.width).arg(media.height);
    }
    return best;
}

// Positions are frame indices on the output timeline (the playout rate).
// Seeking to frame N uses the midpoint before it, so ffmpeg's accurate seek
// (which keeps frames with pts >= the seek time) starts exactly on frame N
// whatever the float rounding.
double BackendController::seekSecondsForFrame(qint64 frame) const {
    if (frame <= 0) {
        return 0.0;
    }
    const int num = m_playbackMode.rateNum > 0 ? m_playbackMode.rateNum : 25;
    const int den = m_playbackMode.rateNum > 0 ? m_playbackMode.rateDen : 1;
    return (double(frame) - 0.5) * den / num;
}

qint64 BackendController::wrapFrame(qint64 frame) const {
    if (m_playbackTotalFrames > 0) {
        frame %= m_playbackTotalFrames;
        if (frame < 0) {
            frame += m_playbackTotalFrames;
        }
    }
    return qMax<qint64>(frame, 0);
}

qint64 BackendController::clampFrame(qint64 frame) const {
    if (m_playbackTotalFrames > 0) {
        frame = qMin(frame, m_playbackTotalFrames - 1);
    }
    return qMax<qint64>(frame, 0);
}

// hold = pause: one frame (N) is repeated to the card with silent audio, so
// the card and the pane both show exactly the frame the transport is on.
// (Suspending the playout instead lets the card play out its 0.5 s preroll
// buffer first and stop ~25 frames past the frame on screen.)
bool BackendController::launchFileOutputProcess(qint64 frame, bool hold, QString* errorMessage) {
    frame = hold ? clampFrame(frame) : wrapFrame(frame);
    const double seekSeconds = seekSecondsForFrame(frame);
    if (s_testMode) {
        s_captured << (QStringLiteral("ffmpeg-ma %1-ss %2 -i %3 -f decklink %4")
                           .arg(hold ? QStringLiteral("(hold) ") : QStringLiteral("-stream_loop -1 "),
                                QString::number(seekSeconds, 'f', 6), m_playbackFile, m_playbackDevice));
        m_playbackStartFrame = frame;
        m_playbackCueFrame = frame;
        m_playbackHolding = hold;
        return true;
    }
    stopFeed(m_playoutFeed);

    // one process drives the card and the output pane: both outputs come
    // from the same decoded frames, so the pane cannot drift from the wire
    // No -re: the DeckLink muxer blocks once the card's buffer is full, so the
    // card's own clock paces the playout. -re adds a second (file) clock that
    // fights it - a 4K50 HEVC file then only reached ~34 fps on the wire
    // instead of 50.
    QStringList arguments{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                          QStringLiteral("-loglevel"), QStringLiteral("error")};
    if (!hold) {
        arguments << QStringLiteral("-stream_loop") << QStringLiteral("-1");
    }
    if (seekSeconds > 0.0) {
        arguments << QStringLiteral("-ss") << QString::number(seekSeconds, 'f', 6);
    }
    const int inputArgument = arguments.size();   // GPU decode options go here
    arguments << QStringLiteral("-i") << m_playbackFile;
    if (hold) {
        arguments << QStringLiteral("-f") << QStringLiteral("lavfi")
                  << QStringLiteral("-i") << QStringLiteral("anullsrc=r=48000:cl=stereo");
    }
    // card: conform once, straight into the card's 10-bit 4:2:2 (v210) in one
    // swscale pass, then split - the pane is scaled from that same frame. Field
    // marking is frame-level via setfield; no explicit format_code (the muxer
    // would then validate the container field order and reject the output).
    const int num = m_playbackMode.rateNum > 0 ? m_playbackMode.rateNum : 25;
    const int den = m_playbackMode.rateNum > 0 ? m_playbackMode.rateDen : 1;
    QString cardChain;
    if (hold) {
        // the first decoded frame (= frame N), repeated at the output rate
        cardChain = QStringLiteral("trim=end_frame=1,loop=loop=-1:size=1,setpts=N*%1/%2/TB").arg(den).arg(num);
    }
    if (!m_playbackFilter.isEmpty()) {
        cardChain += (cardChain.isEmpty() ? QString() : QStringLiteral(",")) + m_playbackFilter;
    }
    // the card's pixel format: 8-bit files go out as 8-bit 4:2:2 (uyvy422,
    // no loss) - well under half the CPU of building 10-bit v210 frames at
    // 4K; deeper files keep 10-bit v210. fast_bilinear only affects the
    // 4:2:0 -> 4:2:2 chroma upsampling here.
    const bool cardEightBit = !m_playbackMedia.highBitDepth;
    const QString cardFormat = cardEightBit ? QStringLiteral("scale=flags=fast_bilinear,format=uyvy422")
                                            : QStringLiteral("format=yuv422p10le");
    // the pane is split off before the card format: scaled from the
    // conformed frame, not from the 4:2:2 card frame
    const auto graphFor = [&](const QString& chain) {
        return QStringLiteral("[0:v:0]%1split=2[conformed][pane];[conformed]%2[card];[pane]scale=%3:%4:flags=fast_bilinear,format=bgra[view]")
            .arg(chain.isEmpty() ? QString() : chain + QLatin1Char(','), cardFormat)
            .arg(m_previewWidth)
            .arg(m_previewHeight);
    };
    const int graphArgument = arguments.size() + 1;
    arguments << QStringLiteral("-filter_complex") << graphFor(cardChain)
              << QStringLiteral("-map") << QStringLiteral("[card]")
              << QStringLiteral("-map") << (hold ? QStringLiteral("1:a:0") : QStringLiteral("0:a:0?"));
    if (hold) {
        arguments << QStringLiteral("-r") << QStringLiteral("%1/%2").arg(num).arg(den);
    }
    // the chosen file pair (a held frame plays silence)
    const QString audioPair = hold ? QString() : m_playbackAudioFilter;
    if (!audioPair.isEmpty()) {
        arguments << QStringLiteral("-af") << audioPair;
    }
    arguments << QStringLiteral("-c:v") << (cardEightBit ? QStringLiteral("wrapped_avframe") : QStringLiteral("v210"))
              << QStringLiteral("-c:a") << QStringLiteral("pcm_s16le")
              << QStringLiteral("-ar") << QStringLiteral("48000")
              << QStringLiteral("-ac") << QStringLiteral("2")
              << QStringLiteral("-preroll") << QString::number(kPlayoutPreroll, 'f', 2)
              << QStringLiteral("-f") << QStringLiteral("decklink") << m_playbackDevice
              << QStringLiteral("-map") << QStringLiteral("[view]")
              << QStringLiteral("-an")
              << QStringLiteral("-f") << QStringLiteral("rawvideo")
              << QStringLiteral("-flush_packets") << QStringLiteral("1")
              << QStringLiteral("pipe:1")
              // output level meters: the card's audio, downmixed the same way
              << QStringLiteral("-map") << (hold ? QStringLiteral("1:a:0") : QStringLiteral("0:a:0?"))
              << QStringLiteral("-ac") << QStringLiteral("2")
              << QStringLiteral("-af") << (audioPair.isEmpty() ? audioMeterFilter() : audioPair + QLatin1Char(',') + audioMeterFilter())
              << QStringLiteral("-f") << QStringLiteral("null") << QStringLiteral("-");

    FrameFeed::Attempt attempt;
    attempt.label = QStringLiteral("%1 %2 frame %3").arg(hold ? QStringLiteral("hold") : QStringLiteral("playout"), m_playbackMode.formatCode).arg(frame);
    attempt.arguments = arguments;
    QList<FrameFeed::Attempt> attempts;
    if (m_playbackGpuDecode) {
        // GPU decode first (frames come back to system memory for the filter
        // chain); a file / system the GPU decoder cannot handle ends before
        // its first frame and the software attempt below takes over
        FrameFeed::Attempt gpu = attempt;
        gpu.label += QStringLiteral(" gpu");
        QStringList decode{QStringLiteral("-hwaccel"), Platform::gpuDecodeMethod()};
        // frames stay on the GPU while a plain frame drop (50p -> 25p) runs,
        // so only the kept frames are copied back: half the copy and half the
        // conversion work for a 2:1 drop. (Not for a held frame: one frame.)
        const QString surface = Platform::gpuFrameFormat();
        if (!hold && !surface.isEmpty()) {
            QString drop;
            QString rest = m_playbackFilter;
            if (rest.startsWith(QStringLiteral("fps="))) {
                drop = rest.section(QLatin1Char(','), 0, 0) + QLatin1Char(',');
                rest = rest.section(QLatin1Char(','), 1);
            }
            const QString download = QStringLiteral("hwdownload,format=%1")
                                         .arg(m_playbackMedia.highBitDepth ? QStringLiteral("p010") : QStringLiteral("nv12"));
            decode << QStringLiteral("-hwaccel_output_format") << surface;
            gpu.arguments[graphArgument] = graphFor(drop + download + (rest.isEmpty() ? QString() : QLatin1Char(',') + rest));
        }
        for (int i = int(decode.size()) - 1; i >= 0; --i) {
            gpu.arguments.insert(inputArgument, decode.at(i));
        }
        attempts << gpu;
    }
    attempts << attempt;
    // a held frame is the same on the wire and in the pane: no preroll delay
    m_playoutFeed = startFeed(QStringLiteral("output"), attempts, m_previewWidth, m_previewHeight, hold ? 0 : m_playbackDelayFrames);

    // the card refuses a mode within the first second; report it instead of
    // leaving a dead transport
    QElapsedTimer startup;
    startup.start();
    while (startup.elapsed() < 1500 && m_playoutFeed && m_playoutFeed->isRunning() && !m_playoutFeed->isStreaming()) {
        QThread::msleep(25);
    }
    if (!m_playoutFeed || !m_playoutFeed->isRunning()) {
        const QString tail = m_playoutFeed ? m_playoutFeed->stderrTail().trimmed() : QString();
        stopFeed(m_playoutFeed);
        if (errorMessage) {
            *errorMessage = tail.isEmpty() ? QStringLiteral("The playout exited immediately.")
                                           : QStringLiteral("The playout failed: %1").arg(tail.section(QLatin1Char('\n'), -3));
        }
        return false;
    }
    m_playbackStartFrame = frame;
    m_playbackCueFrame = frame;
    m_playbackHolding = hold;
    if (hold) {
        emit outputStatus(QStringLiteral("holding %1 at frame %2").arg(QFileInfo(m_playbackFile).fileName()).arg(frame));
    } else {
        emit outputStatus(QStringLiteral("playing %1 (%2)").arg(QFileInfo(m_playbackFile).fileName(), m_playbackDescription));
    }
    return true;
}

bool BackendController::stopManagedFileOutputInternal(QString* errorMessage) {
    Q_UNUSED(errorMessage);
    if (m_playoutFeed) {
        stopFeed(m_playoutFeed);
        emit outputStatus(QStringLiteral("stopped"));
    }
    m_playbackHolding = false;
    m_testPlaybackActive = false;
    return true;
}

// the frame on the wire: frames the pane has shown (it is held back by the
// card preroll, so it shows what the card is outputting) from the start frame
qint64 BackendController::currentPlaybackFrame() const {
    if (m_playbackHolding || s_testMode) {
        return m_playbackCueFrame;
    }
    if (m_playoutFeed && m_playoutFeed->isRunning()) {
        return wrapFrame(m_playbackStartFrame + m_playoutFeed->framesDelivered());
    }
    return m_playbackCueFrame;
}

double BackendController::currentPlaybackSeconds() const {
    return currentPlaybackFrame() / (m_playbackFps > 0 ? m_playbackFps : 25.0);
}

bool BackendController::showPlayFrame(qint64 frame, QString* errorMessage) {
    if (s_testMode || m_playbackFile.isEmpty() || m_previewWidth <= 0 || m_previewHeight <= 0) {
        return true;
    }
    QStringList arguments{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                          QStringLiteral("-loglevel"), QStringLiteral("error"),
                          QStringLiteral("-ss"), QString::number(seekSecondsForFrame(frame), 'f', 6),
                          QStringLiteral("-i"), m_playbackFile,
                          QStringLiteral("-frames:v"), QStringLiteral("1")};
    arguments << previewPipeOutput(m_playbackFilter, m_previewWidth, m_previewHeight);
    QProcess extractor;
    hideConsole(&extractor);
    extractor.start(ffmpegPath(), arguments);
    if (!extractor.waitForFinished(10000)) {
        extractor.kill();
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not render frame %1.").arg(frame);
        }
        return false;
    }
    const QByteArray data = extractor.readAllStandardOutput();
    const qsizetype frameBytes = qsizetype(m_previewWidth) * m_previewHeight * 4;
    if (data.size() >= frameBytes) {
        QImage image(m_previewWidth, m_previewHeight, QImage::Format_RGB32);
        std::memcpy(image.bits(), data.constData(), size_t(frameBytes));
        emit outputFrame(image);
    }
    return true;
}

bool BackendController::togglePauseFileOutput() {
    if (s_testMode) {
        m_playbackHolding = !m_playbackHolding;
        return true;
    }
    if (!isFileOutputActive()) {
        // transport start: fresh playout, or resume from the cued / halted frame
        VrecordConfig config = m_playbackConfig;
        return startFileOutput(config, nullptr);
    }
    if (!m_playbackHolding) {
        // pause on the frame that is on the wire right now
        return launchFileOutputProcess(currentPlaybackFrame(), true, nullptr);
    }
    // resume with the frame after the held one
    return launchFileOutputProcess(m_playbackCueFrame + 1, false, nullptr);
}

bool BackendController::haltFileOutputForRelay() {
    if (!isFileOutputActive() || s_testMode) {
        return false;
    }
    const qint64 frame = currentPlaybackFrame();
    stopManagedFileOutputInternal(nullptr);
    m_playbackCueFrame = frame;
    m_playbackHolding = false;
    emit outputStatus(QStringLiteral("halted %1 at frame %2 - relay has the output").arg(QFileInfo(m_playbackFile).fileName()).arg(frame));
    releaseOutputClaim();
    return true;
}

bool BackendController::isFileOutputActive() const {
    return s_testMode ? m_testPlaybackActive : (m_playoutFeed && m_playoutFeed->isRunning());
}

bool BackendController::isFileOutputPaused() const {
    return isFileOutputActive() && m_playbackHolding;
}

bool BackendController::isFileOutputCued() const {
    return !isFileOutputActive() && !m_playbackFile.isEmpty() && m_playbackCueFrame > 0;
}

double BackendController::fileOutputPositionSeconds() const {
    double position = currentPlaybackSeconds();
    if (m_playbackDuration > 0) {
        position = qMin(position, m_playbackDuration);
    }
    return qMax(position, 0.0);
}

double BackendController::fileOutputDurationSeconds() const {
    return m_playbackDuration;
}

double BackendController::fileOutputFps() const {
    return m_playbackFps;
}

bool BackendController::stepFileOutput(int frames, QString* errorMessage) {
    if (frames == 0) {
        return true;
    }
    if (isFileOutputActive() && !m_playbackHolding) {
        // playing: jump by the frames and keep playing
        return launchFileOutputProcess(currentPlaybackFrame() + frames, false, errorMessage);
    }
    const qint64 target = clampFrame(m_playbackCueFrame + frames);
    if (isFileOutputActive() && m_playbackHolding) {
        // paused: the card and the pane move to the new frame
        return launchFileOutputProcess(target, true, errorMessage);
    }
    // cued / halted (relay may own the output): move the cue, show it in the pane
    m_playbackCueFrame = target;
    return showPlayFrame(target, errorMessage);
}

bool BackendController::seekFileOutput(double seconds, QString* errorMessage) {
    const qint64 target = clampFrame(qRound64(qMax(seconds, 0.0) * (m_playbackFps > 0 ? m_playbackFps : 25.0)));
    if (!isFileOutputActive() && !s_testMode) {
        if (m_playbackFile.isEmpty()) {
            if (errorMessage) {
                *errorMessage = QStringLiteral("Select a file and play it once first.");
            }
            return false;
        }
        // stopped / halted: cue the frame only - Play starts there
        m_playbackCueFrame = target;
        return showPlayFrame(target, errorMessage);
    }
    // playing keeps playing from there, paused stays paused on that frame
    return launchFileOutputProcess(target, m_playbackHolding, errorMessage);
}

// ---------------------------------------------------------------- connectors

bool BackendController::applyVideoOutputConnection(const VrecordConfig& config, QString* errorMessage, const VideoMode* mode,
                                                   QString* note) const {
    const QString connection = config.value(QStringLiteral("VIDEO_OUTPUT_CONNECTION_CHOICE")).trimmed();
    const bool autoConnection = connection.isEmpty() || connection == QStringLiteral("Auto");
    if (autoConnection && (!mode || !mode->isValid() || s_testMode)) {
        return true;
    }
    const QString outputDevice = deviceForOutput(config);
    if (outputDevice.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a hardware video output device first.");
        }
        return false;
    }
    const bool sd = mode && (mode->formatCode == QStringLiteral("ntsc") || mode->formatCode == QStringLiteral("pal"));
    if (autoConnection) {
        // Auto: the connectors follow the standard (an SD signal on the
        // analog outputs as well). Not fatal: the signal still plays on
        // whatever the card has on
        QString applied;
        QString error;
        const bool ok = DeckLinkDiscovery::applyOutputConnectionsForMode(outputDevice, sd, mode->height, &applied, &error);
        if (note) {
            *note = ok ? QStringLiteral("on %1").arg(applied) : QStringLiteral("connectors unchanged: %1").arg(error);
        }
        return true;
    }
    if (!DeckLinkDiscovery::applyOutputConnection(outputDevice, connection, errorMessage)) {
        return false;
    }
    if (note && mode && mode->isValid() && !DeckLinkDiscovery::connectionCarriesMode(connection, sd, mode->height)) {
        *note = QStringLiteral("%1 cannot carry %2 - it plays on the digital outputs only (Auto switches the connectors to the standard)")
                    .arg(connection, describeMode(mode->formatCode));
    }
    return true;
}

// ---------------------------------------------------------------- test signal

bool BackendController::stopTestSignalInternal(QString* errorMessage) {
    ++m_testSignalGeneration;   // cancels a start still in its settle / verify steps
    m_testSignalStarting = false;
    if (m_testSignalFeed) {
        stopFeed(m_testSignalFeed);
        emit outputStatus(QStringLiteral("stopped"));
    }
    if (!stopTrackedProcess(testSignalPidPath(), errorMessage)) {
        return false;
    }
    // the orphan sweep spawns PowerShell (0.3 s to several seconds): the CLI's
    // detached launcher needs it on every stop, the GUI's own feeds are its
    // children - sweep once per session there (leftovers of a crashed run)
    if (!s_testMode && (!m_managedOutputs || !m_orphansSwept)) {
        sweepOrphanedTestStreams(m_managedOutputs);
        m_orphansSwept = true;
    }
    return true;
}

// the test signal goes out in the output standard; on Auto, in the
// pattern's own standard (EBU bars: PAL), else the capture Standard (what
// the deck/monitor chain is set up for)
VideoMode BackendController::outputModeForTestSignal(const VrecordConfig& config) const {
    const QString outputStandard = config.value(QStringLiteral("OUTPUT_STANDARD_CHOICE")).trimmed();
    VideoMode mode;
    if (!outputStandard.isEmpty() && !outputStandard.startsWith(QStringLiteral("Auto"))) {
        mode = VideoModes::forStandard(outputStandard);
    }
    // Auto: a pattern that belongs to one standard goes out in it - EBU bars
    // are 625-line PAL bars, whatever the capture Standard is
    if (!mode.isValid() && isEbuPattern(config.value(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE")))) {
        mode = VideoModes::forStandard(QStringLiteral("PAL"));
    }
    if (!mode.isValid()) {
        mode = VideoModes::forStandard(config.value(QStringLiteral("STANDARD_CHOICE")).trimmed());
    }
    return mode.isValid() ? mode : VideoModes::forStandard(QStringLiteral("NTSC"));
}

bool BackendController::renderTestSignalStill(const VrecordConfig& config, TestSignalStill* still, QString* errorMessage) const {
    const auto fail = [errorMessage](const QString& message) {
        if (errorMessage) {
            *errorMessage = message;
        }
        return false;
    };
    if (!still) {
        return fail(QStringLiteral("no result to fill"));
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        return fail(QStringLiteral("ffmpeg not found at %1").arg(QDir::toNativeSeparators(ffmpegPath())));
    }
    const QString pattern = config.value(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE")).trimmed();
    VideoMode mode = outputModeForTestSignal(config);
    // a pattern specified at an HD / UHD raster is drawn there, as the card gets it
    const QString locked = lockedPatternSize(pattern);
    if (!locked.isEmpty() && mode.size() != locked) {
        const VideoMode lockedMode = VideoModes::forCode(locked.startsWith(QStringLiteral("3840")) ? QStringLiteral("4k30") : QStringLiteral("Hp30"));
        if (lockedMode.isValid()) {
            mode = lockedMode;
        }
    }
    const bool sd = mode.formatCode == QStringLiteral("ntsc") || mode.formatCode == QStringLiteral("pal");
    const double aspect = sd ? VideoModes::displayAspect(mode, config.value(QStringLiteral("ASPECT_RATIO_CHOICE")))
                             : (mode.height > 0 ? double(mode.width) / mode.height : 16.0 / 9.0);
    int width = 0;
    int height = 0;
    VideoModes::previewSize(mode.height, aspect, &width, &height);
    // the scope feed: SD at its own raster, HD halved (scopeFeedArguments)
    const int scopeWidth = sd ? mode.width : (mode.width / 2) & ~1;
    const int scopeHeight = sd ? mode.height : mode.height / 2;
    const QString chain = videoFilterChainForPattern(pattern, mode, Platform::resourcesDir(m_packageRoot)).join(QLatin1Char(','));
    const QString source = testVideoSourceForPattern(pattern, mode);
    QString stderrTail;
    const auto run = [this, &stderrTail](const QStringList& arguments, QByteArray* out, bool wantStderr) {
        QProcess ffmpeg;
        hideConsole(&ffmpeg);
        ffmpeg.start(ffmpegPath(), arguments);
        if (!ffmpeg.waitForFinished(20000)) {
            ffmpeg.kill();
            ffmpeg.waitForFinished(2000);
            stderrTail = QStringLiteral("ffmpeg did not finish within 20 s");
            return false;
        }
        const QByteArray err = ffmpeg.readAllStandardError();
        stderrTail = QString::fromUtf8(err).trimmed().section(QLatin1Char('\n'), -3);
        *out = wantStderr ? err : ffmpeg.readAllStandardOutput();
        return ffmpeg.exitStatus() == QProcess::NormalExit && ffmpeg.exitCode() == 0;
    };
    // one frame through the pattern's filters, then the given tail
    const auto frame = [&](const QString& tail, QByteArray* out) {
        return run({QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"),
                    QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), source,
                    QStringLiteral("-vf"), chain.isEmpty() ? tail : chain + QLatin1Char(',') + tail,
                    QStringLiteral("-frames:v"), QStringLiteral("1"), QStringLiteral("-an"),
                    QStringLiteral("-f"), QStringLiteral("rawvideo"), QStringLiteral("pipe:1")},
                   out, false);
    };

    // the output pane's picture: as launchManagedTestSignal scales it
    QByteArray data;
    const qsizetype pictureBytes = qsizetype(width) * height * 4;
    if (!frame(QStringLiteral("format=yuv422p10le,scale=%1:%2:flags=fast_bilinear,format=bgra").arg(width).arg(height), &data)
        || data.size() < pictureBytes) {
        return fail(QStringLiteral("could not draw %1 (%2)").arg(pattern, stderrTail));
    }
    QImage picture(width, height, QImage::Format_RGB32);
    std::memcpy(picture.bits(), data.constData(), size_t(pictureBytes));

    // the scopes' frame: yuv422p10le planes (little-endian samples)
    const qsizetype scopeBytes = Scopes::frameBytes(scopeWidth, scopeHeight, 10);
    const QString scopeTail = sd ? QStringLiteral("format=yuv422p10le")
                                 : QStringLiteral("scale=%1:%2:flags=neighbor,format=yuv422p10le").arg(scopeWidth).arg(scopeHeight);
    if (!frame(scopeTail, &data) || data.size() < scopeBytes) {
        return fail(QStringLiteral("could not draw %1 for the scopes (%2)").arg(pattern, stderrTail));
    }
    Scopes::Frame scope;
    scope.width = scopeWidth;
    scope.height = scopeHeight;
    scope.lines = mode.height == 576 ? 625 : (sd ? 525 : 0);
    scope.sourceWidth = mode.width;
    scope.displayAspect = sd ? aspect : 0.0;
    const size_t lumaSamples = size_t(scopeWidth) * size_t(scopeHeight);
    const size_t chromaSamples = size_t(scopeWidth / 2) * size_t(scopeHeight);
    scope.y.resize(lumaSamples);
    scope.cb.resize(chromaSamples);
    scope.cr.resize(chromaSamples);
    const char* planes = data.constData();
    std::memcpy(scope.y.data(), planes, lumaSamples * 2);
    std::memcpy(scope.cb.data(), planes + lumaSamples * 2, chromaSamples * 2);
    std::memcpy(scope.cr.data(), planes + (lumaSamples + chromaSamples) * 2, chromaSamples * 2);

    // the test tone's levels: astats over a fifth of a second
    QVector<float> peak;
    QVector<float> rms;
    const QString audio = config.value(QStringLiteral("TEST_SIGNAL_AUDIO_CHOICE")).trimmed();
    if (run({QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("info"),
             QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), testAudioSource(audio), QStringLiteral("-t"), QStringLiteral("0.2"),
             QStringLiteral("-af"), QStringLiteral("astats=measure_perchannel=Peak_level+RMS_level:measure_overall=none"),
             QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")},
            &data, true)) {
        static const QRegularExpression level(QStringLiteral("(Peak|RMS) level dB: (\\S+)"));
        auto it = level.globalMatch(QString::fromUtf8(data));
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            bool ok = false;
            const float db = match.captured(2).toFloat(&ok);
            (match.captured(1) == QStringLiteral("Peak") ? peak : rms) << (ok ? qMax(db, -120.0f) : -120.0f);
        }
    }

    still->mode = mode;
    still->picture = picture;
    still->scope = std::move(scope);
    still->peakDb = peak;
    still->rmsDb = rms;
    still->outputCaption = QStringLiteral("test signal: %1, %2").arg(pattern, describeMode(mode.formatCode));
    // a DeckLink input locked to this mode: the card's detected mode, as the
    // live preview's caption names it
    still->inputCaption = describeMode(mode.formatCode);
    return true;
}

// The test signal's card mode: the output standard (Auto: the capture
// Standard), or the raster a locked HD/UHD pattern is specified at - always
// one the card lists. A locked raster keeps its size at the highest rate of the
// same family the card supports (2160p50 -> 2160p25 on an Intensity Pro 4K);
// otherwise the playout fallback keeps the rate on a smaller raster.
VideoMode BackendController::cardModeForTestSignal(const VrecordConfig& config, const QString& pattern, const QString& device, QString* note) const {
    VideoMode wanted = outputModeForTestSignal(config);
    const QString locked = lockedPatternSize(pattern);
    if (!locked.isEmpty()) {
        wanted.width = locked.section(QLatin1Char('x'), 0, 0).toInt();
        wanted.height = locked.section(QLatin1Char('x'), 1, 1).toInt();
        wanted.fieldOrder.clear();   // locked patterns are progressive
        if (wanted.formatCode == QStringLiteral("ntsc") || wanted.formatCode == QStringLiteral("pal")) {
            // SD standard + HD pattern: 25 / 29.97 fps family
            wanted.rateNum = wanted.formatCode == QStringLiteral("pal") ? 25 : 30000;
            wanted.rateDen = wanted.formatCode == QStringLiteral("pal") ? 1 : 1001;
        }
    }
    return cardModeFor(wanted, device, note);
}

// The mode the card plays out for a wanted mode: the wanted one if the card
// lists it, else the same raster at the highest rate of the same family the
// card has (2160p50 -> 2160p25 on an Intensity Pro 4K), else the file-playout
// fallback: the card's tallest raster at the same rate (4K DCI 25 -> UHD 25).
VideoMode BackendController::cardModeFor(const VideoMode& wanted, const QString& device, QString* note) const {
    const QStringList supported = DeckLinkDiscovery::outputModeCodes(device);
    const auto same = [](const VideoMode& a, const VideoMode& b) {
        return a.width == b.width && a.height == b.height && qint64(a.rateNum) * b.rateDen == qint64(b.rateNum) * a.rateDen
               && a.fieldOrder.isEmpty() == b.fieldOrder.isEmpty();
    };
    VideoMode sameRaster;
    for (const QString& code : supported) {
        const VideoMode mode = VideoModes::forCode(code);
        if (!mode.isValid()) {
            continue;
        }
        if (same(mode, wanted)) {
            VideoMode exact = mode;
            exact.fieldOrder = wanted.fieldOrder;
            return exact;
        }
        // same raster and scan, a rate of the same family no higher than wanted
        if (mode.width == wanted.width && mode.height == wanted.height && mode.fieldOrder.isEmpty() == wanted.fieldOrder.isEmpty()
            && mode.fps() <= wanted.fps() + 0.01 && std::fmod(wanted.fps() + 0.01, mode.fps()) < 0.05
            && (!sameRaster.isValid() || mode.fps() > sameRaster.fps())) {
            sameRaster = mode;
        }
    }
    if (supported.isEmpty()) {
        return wanted;   // no mode list: try as requested
    }
    if (sameRaster.isValid()) {
        if (note) {
            *note = QStringLiteral("%1x%2 @ %3 is not supported by this card").arg(wanted.width).arg(wanted.height).arg(wanted.fps(), 0, 'f', 2);
        }
        return sameRaster;
    }
    MediaInfo media;
    media.width = wanted.width;
    media.height = wanted.height;
    media.rateNum = wanted.rateNum;
    media.rateDen = wanted.rateDen;
    media.fieldOrder = wanted.fieldOrder;
    const VideoMode fallback = nativePlayoutMode(media, device, note);
    return fallback.isValid() ? fallback : wanted;
}

bool BackendController::setTestSignalOutput(const VrecordConfig& config, bool enabled, QString* errorMessage) {
    if (!saveConfig(config, errorMessage)) {
        return false;
    }
    if (!enabled) {
        const bool ok = stopTestSignalInternal(errorMessage);
        releaseOutputClaim();
        return ok;
    }

    const QString outputDevice = deviceForOutput(config);
    if (outputDevice.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Select a hardware video output device first.");
        }
        return false;
    }
    if (!QFileInfo::exists(ffmpegPath())) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find ffmpeg backend at %1").arg(QDir::toNativeSeparators(ffmpegPath()));
        }
        return false;
    }
    if (!s_testMode && isShellRunning()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("The %1 session is using the card.").arg(m_shellMode);
        }
        return false;
    }

    const QString pattern = config.value(QStringLiteral("TEST_SIGNAL_PATTERN_CHOICE")).trimmed();
    const QString audio = config.value(QStringLiteral("TEST_SIGNAL_AUDIO_CHOICE")).trimmed();
    // the mode the card actually gets: the output standard, or the raster a
    // locked HD/UHD pattern is specified at - but only in a mode this card can
    // play out (an Intensity Pro 4K has UHD up to 30p, so 2160p50 -> 2160p25)
    QString modeNote;
    const VideoMode signalMode = cardModeForTestSignal(config, pattern, outputDevice, &modeNote);
    const QString audioSource = testAudioSource(audio);
    const QString videoSource = testVideoSourceForPattern(pattern, signalMode);
    const QStringList videoFilters = videoFilterChainForPattern(pattern, signalMode, Platform::resourcesDir(m_packageRoot));
    const QString requestedSize = signalMode.size();

    // the test signal owns the card output exclusively - tear the other
    // outputs down FIRST and let the driver settle, otherwise the connector
    // apply below hits the teardown race and silently fails (the new stream
    // then starts on a stale analog connector and the HDMI monitor stays dark)
    if (!s_testMode) {
        claimOutputFromPreview(outputDevice);
        stopManagedFileOutputInternal(nullptr);
    }
    stopTestSignalInternal(nullptr);
    const bool asyncStart = m_managedOutputs && !s_testMode;
    if (!s_testMode && !asyncStart) {
        QThread::msleep(400);
    }

    QString connectorNote;
    if (!asyncStart && !applyVideoOutputConnection(config, errorMessage, &signalMode, &connectorNote)) {
        return false;
    }
    if (!connectorNote.isEmpty()) {
        modeNote += (modeNote.isEmpty() ? QString() : QStringLiteral("; ")) + connectorNote;
    }

    // no -re: the DeckLink muxer's backpressure paces lavfi to the card clock
    QStringList head{QStringLiteral("-nostdin"), QStringLiteral("-hide_banner"),
                     QStringLiteral("-loglevel"), QStringLiteral("error"),
                     QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), videoSource,
                     QStringLiteral("-f"), QStringLiteral("lavfi"), QStringLiteral("-i"), audioSource};
    const QStringList cardOutput{QStringLiteral("-metadata"), QStringLiteral("comment=vrecord-test-signal"),
                                 QStringLiteral("-c:v"), QStringLiteral("v210"),
                                 QStringLiteral("-c:a"), QStringLiteral("pcm_s16le"),
                                 QStringLiteral("-ar"), QStringLiteral("48000"),
                                 QStringLiteral("-ac"), QStringLiteral("2"),
                                 QStringLiteral("-preroll"), QString::number(kPlayoutPreroll, 'f', 2),
                                 QStringLiteral("-f"), QStringLiteral("decklink"), outputDevice};
    // CLI (detached) form: card only
    QStringList arguments = head;
    arguments << QStringLiteral("-map") << QStringLiteral("0:v") << QStringLiteral("-map") << QStringLiteral("1:a");
    if (!videoFilters.isEmpty()) {
        arguments << QStringLiteral("-vf") << videoFilters.join(QLatin1Char(','));
    }
    arguments << cardOutput;

    if (s_testMode) {
        s_captured << (ffmpegPath() + QLatin1Char(' ') + arguments.join(QLatin1Char(' ')));
        return true;
    }

    if (asyncStart) {
        // GUI: the settle, launch and verify steps run off timers so the
        // window never blocks; the outcome arrives as testSignalResult
        m_pendingSignal = PendingTestSignal{config, signalMode, head, cardOutput, videoFilters, pattern, modeNote,
                                            !requestedSize.startsWith(QStringLiteral("720x"))};
        m_testSignalStarting = true;
        const quint64 generation = m_testSignalGeneration;
        emit outputStatus(QStringLiteral("test signal: starting %1").arg(describeMode(signalMode.formatCode)));
        QTimer::singleShot(400, this, [this, generation] { launchManagedTestSignal(generation, false); });
        return true;
    }

    // CLI (vsignal): detached process, verified synchronously
    const QString pidPath = testSignalPidPath();
    const auto launchSignal = [&]() -> bool {
        qint64 newPid = 0;
        if (!startDetachedProgramWithLog(ffmpegPath(), arguments, testSignalLogPath(), &newPid, errorMessage)) {
            return false;
        }
        QFile pidFile(pidPath);
        if (pidFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
            QTextStream out(&pidFile);
            out << newPid << '\n';
        }
        QThread::msleep(1500);
        if (!pidAlive(newPid)) {
            const QString logTail = lastLogLines(testSignalLogPath(), 1);
            QFile::remove(pidPath);
            if (errorMessage) {
                *errorMessage = logTail.isEmpty()
                    ? QStringLiteral("Test signal output exited immediately - see VrecordQt6-testsignal.log")
                    : QStringLiteral("Test signal output failed: %1").arg(logTail);
            }
            return false;
        }
        return true;
    };

    if (!launchSignal()) {
        return false;
    }

    // verify the card actually locked the requested raster: a silent connector
    // revert (teardown race) would stream the bars into a stale connector
    const bool requestedHD = !requestedSize.startsWith(QStringLiteral("720x"));
    if (requestedHD) {
        const QString activeMode = DeckLinkDiscovery::activeOutputModeFourCC(outputDevice, nullptr);
        if (activeMode == QStringLiteral("ntsc") || activeMode == QStringLiteral("pal")) {
            stopTrackedProcess(pidPath, nullptr);
            QThread::msleep(400);
            if (!applyVideoOutputConnection(config, errorMessage, &signalMode)) {
                return false;
            }
            if (!launchSignal()) {
                return false;
            }
        }
    }
    emit outputStatus(QStringLiteral("test signal: %1, %2%3").arg(pattern, describeMode(signalMode.formatCode),
                                                                   modeNote.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(modeNote)));
    return true;
}

// GUI test signal, step 2 (after the outputs settled): connector, then one
// process for the card and the output pane, both from the same frames
void BackendController::launchManagedTestSignal(quint64 generation, bool retried) {
    if (generation != m_testSignalGeneration) {
        return;   // stopped / restarted meanwhile
    }
    const PendingTestSignal& job = m_pendingSignal;
    QString error;
    m_testSignalConnectorNote.clear();
    if (!applyVideoOutputConnection(job.config, &error, &job.mode, &m_testSignalConnectorNote)) {
        failManagedTestSignal(generation, error);
        return;
    }
    const VideoMode& signalMode = job.mode;
    const double aspect = (signalMode.formatCode == QStringLiteral("ntsc") || signalMode.formatCode == QStringLiteral("pal"))
                              ? VideoModes::displayAspect(signalMode, job.config.value(QStringLiteral("ASPECT_RATIO_CHOICE")))
                              : (signalMode.height > 0 ? double(signalMode.width) / signalMode.height : 16.0 / 9.0);
    int width = 0;
    int height = 0;
    VideoModes::previewSize(signalMode.height, aspect, &width, &height);
    QString chain = job.videoFilters.join(QLatin1Char(','));
    chain += (chain.isEmpty() ? QString() : QStringLiteral(",")) + QStringLiteral("format=yuv422p10le");
    FrameFeed::Attempt attempt;
    attempt.label = QStringLiteral("test signal %1 %2").arg(signalMode.formatCode, signalMode.size());
    attempt.arguments = job.head;
    attempt.arguments << QStringLiteral("-filter_complex")
                      << QStringLiteral("[0:v]%1,split=2[card][pane];[pane]scale=%2:%3:flags=fast_bilinear,format=bgra[view]")
                             .arg(chain).arg(width).arg(height)
                      << QStringLiteral("-map") << QStringLiteral("[card]") << QStringLiteral("-map") << QStringLiteral("1:a")
                      << job.cardOutput
                      << QStringLiteral("-map") << QStringLiteral("[view]") << QStringLiteral("-an")
                      << QStringLiteral("-f") << QStringLiteral("rawvideo") << QStringLiteral("-flush_packets") << QStringLiteral("1")
                      << QStringLiteral("pipe:1")
                      << QStringLiteral("-map") << QStringLiteral("1:a") << QStringLiteral("-af") << audioMeterFilter()
                      << QStringLiteral("-f") << QStringLiteral("null") << QStringLiteral("-");
    m_testSignalFeed = startFeed(QStringLiteral("output"), {attempt}, width, height, qRound(2.0 * kPlayoutPreroll * signalMode.fps()));
    QTimer::singleShot(1500, this, [this, generation, retried] { verifyManagedTestSignal(generation, retried); });
}

// step 3: still running, and the card on the requested raster?
void BackendController::verifyManagedTestSignal(quint64 generation, bool retried) {
    if (generation != m_testSignalGeneration) {
        return;
    }
    const PendingTestSignal& job = m_pendingSignal;
    if (!m_testSignalFeed || !m_testSignalFeed->isRunning()) {
        const QString tail = m_testSignalFeed ? m_testSignalFeed->stderrTail().trimmed() : QString();
        stopFeed(m_testSignalFeed);
        failManagedTestSignal(generation, tail.isEmpty() ? QStringLiteral("Test signal output exited immediately.")
                                                         : QStringLiteral("Test signal output failed (%1): %2").arg(describeMode(job.mode.formatCode),
                                                                                                                   tail.section(QLatin1Char('\n'), -3)));
        return;
    }
    if (job.requestedHD && !retried) {
        const QString activeMode = DeckLinkDiscovery::activeOutputModeFourCC(deviceForOutput(job.config), nullptr);
        if (activeMode == QStringLiteral("ntsc") || activeMode == QStringLiteral("pal")) {
            // teardown race hit: re-apply the connector and relaunch once
            stopFeed(m_testSignalFeed);
            QTimer::singleShot(400, this, [this, generation] { launchManagedTestSignal(generation, true); });
            return;
        }
    }
    m_testSignalStarting = false;
    QString notes = job.modeNote;
    if (!m_testSignalConnectorNote.isEmpty()) {
        notes += (notes.isEmpty() ? QString() : QStringLiteral("; ")) + m_testSignalConnectorNote;
    }
    emit outputStatus(QStringLiteral("test signal: %1, %2%3").arg(job.pattern, describeMode(job.mode.formatCode),
                                                                   notes.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(notes)));
    emit testSignalResult(true, {});
}

void BackendController::failManagedTestSignal(quint64 generation, const QString& message) {
    if (generation != m_testSignalGeneration) {
        return;
    }
    m_testSignalStarting = false;
    releaseOutputClaim();
    emit testSignalResult(false, message);
}

// ---------------------------------------------------------------- helpers

void BackendController::setTestMode(bool enabled) {
    s_testMode = enabled;
}

bool BackendController::testMode() {
    return s_testMode;
}

QStringList BackendController::capturedCommands() {
    return s_captured;
}

void BackendController::clearCaptured() {
    s_captured.clear();
}

bool BackendController::capturedAnyContaining(const QString& needle) {
    for (const QString& command : s_captured) {
        if (command.contains(needle)) {
            return true;
        }
    }
    return false;
}

bool BackendController::startDetachedProgramWithLog(const QString& program, const QStringList& arguments, const QString& logPath, qint64* pid, QString* errorMessage) const {
    if (s_testMode) {
        s_captured << (program + QLatin1Char(' ') + arguments.join(QLatin1Char(' ')));
        if (pid) {
            *pid = -1;
        }
        return true;
    }
    const QString bashPath = Platform::findBash();
    if (bashPath.isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Could not find bash for backend launch. %1").arg(Platform::bashMissingHint());
        }
        return false;
    }
    QStringList commandParts;
    commandParts << quoteForBash(toBashPath(program));
    for (const QString& argument : arguments) {
        commandParts << quoteForBash(argument);
    }
#ifdef Q_OS_WIN
    const QString commandLine = QStringLiteral("export PATH='/usr/bin:/ucrt64/bin:$PATH'; %1 > %2 2>&1")
                                    .arg(commandParts.join(QLatin1Char(' ')),
                                         quoteForBash(toBashPath(logPath)));
    const QString bashMode = QStringLiteral("-lc");
#else
    // exec: the tracked PID is the program itself, not a waiting shell
    const QString commandLine = QStringLiteral("export PATH=%1; exec %2 > %3 2>&1")
                                    .arg(quoteForBash(Platform::childPath(m_packageRoot, qEnvironmentVariable("PATH"))),
                                         commandParts.join(QLatin1Char(' ')),
                                         quoteForBash(logPath));
    const QString bashMode = QStringLiteral("-c");
#endif
    if (!QProcess::startDetached(QDir::toNativeSeparators(bashPath),
                                 {bashMode, commandLine},
                                 m_packageRoot,
                                 pid)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to launch Bash runner for %1").arg(QDir::toNativeSeparators(program));
        }
        return false;
    }
    return true;
}

QString BackendController::testSignalPidPath() const {
    return QDir(Platform::stateDir(m_packageRoot)).filePath(QStringLiteral("VrecordQt6-testsignal.pid"));
}

QString BackendController::testSignalLogPath() const {
    return QDir(Platform::stateDir(m_packageRoot)).filePath(QStringLiteral("VrecordQt6-testsignal.log"));
}

bool BackendController::stopTrackedProcess(const QString& pidFilePath, QString* errorMessage) const {
    if (s_testMode) {
        s_captured << QStringLiteral("taskkill /PID <tracked:%1> /T /F").arg(QDir::toNativeSeparators(pidFilePath));
        return true;
    }
    QFile pidFile(pidFilePath);
    if (!pidFile.exists()) {
        return true;
    }
    if (!pidFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Failed to read PID file %1").arg(QDir::toNativeSeparators(pidFilePath));
        }
        return false;
    }
    const QString pid = QString::fromUtf8(pidFile.readAll()).trimmed();
    pidFile.close();
    if (!pid.isEmpty()) {
        Platform::killTree(pid.toLongLong());
    }
    QFile::remove(pidFilePath);
    return true;
}

// ---------------------------------------------------------------- VBI lines

int BackendController::deckLinkVbiRows(const VrecordConfig& config, const QString& formatCode) const {
    if (config.value(QStringLiteral("DECKLINK_VBI_FRAME")) != QStringLiteral("true")) {
        return 0;
    }
    const int rows = VideoModes::deckLinkVbiRows(formatCode);
    return rows > 0 && ffmpegHasDemuxerOption(QStringLiteral("decklink"), QStringLiteral("vbi_frame")) ? rows : 0;
}

// DECKLINK_VBI_LINE_1-3 ("Off" or 1-30): the VBI lines the card carries
// into the captured picture (DeckLinkVbiLineHold). Kept while
// the same lines on the same card are asked for again (preview -> record)
void BackendController::holdVbiLines(const VrecordConfig& config) {
    std::array<int, 3> wanted{{0, 0, 0}};
    bool any = false;
    for (int i = 0; i < 3; ++i) {
        const int line = config.value(QStringLiteral("DECKLINK_VBI_LINE_%1").arg(i + 1)).toInt();   // "Off" -> 0
        wanted[size_t(i)] = line >= 1 && line <= 30 ? line : 0;
        any = any || wanted[size_t(i)] > 0;
    }
    const QString device = config.value(QStringLiteral("DECKLINK_INPUT_CHOICE")).trimmed();
    if (!any || device.isEmpty()) {
        if (m_vbiHold) {
            m_vbiHold.reset();
            emit vbiLinesStatus(QStringLiteral("VBI lines: off (the card's VBI line mapping is back as it was)"));
        }
        m_vbiRequested = wanted;
        return;
    }
    if (m_vbiHold && m_vbiHold->deviceName() == device && m_vbiRequested == wanted) {
        return;
    }
    m_vbiHold.reset();
    m_vbiRequested = wanted;
    QString error;
    m_vbiHold = DeckLinkDiscovery::holdVbiLines(device, wanted, &error);
    const auto text = [](const std::array<int, 3>& lines) {
        QStringList parts;
        for (int line : lines) {
            parts << (line > 0 ? QString::number(line) : QStringLiteral("off"));
        }
        return parts.join(QStringLiteral(" / "));
    };
    if (m_vbiHold) {
        emit vbiLinesStatus(QStringLiteral("VBI lines %1 carried into the picture on %2 (the card reads back %3)")
                                .arg(text(wanted), device, text(m_vbiHold->lines())));
    } else {
        emit vbiLinesStatus(QStringLiteral("VBI lines %1 not set: %2").arg(text(wanted), error));
    }
}

void BackendController::releaseVbiLinesIfIdle() {
    if (!m_vbiHold || isShellRunning() || isVideoPreviewActive()) {
        return;
    }
    m_vbiHold.reset();
    emit vbiLinesStatus(QStringLiteral("VBI lines released (the card's VBI line mapping is back as it was)"));
}
