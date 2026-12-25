/*
 * File:        WaveformScope.cpp (VrecordQt6 scopes)
 * Purpose:     Waveform monitor raster, drawn into an image
 *
 * Ported from tbc-tools tbc-analyse waveformmonitorwidget.cpp and
 * waveformmonitordialog.cpp (GPL-3.0-or-later; tbc-analyse ported them from
 * decode-orc), the code MISRC GUI's WFM panel is ported from too: area-max
 * raster brightness with the (count x 5 x gain + 64) / 255 knee, phosphor
 * mode (green on black), intensity 0.1-10x (3.0x default), IRE / mV axis
 * with major ticks every 20 IRE / 100 mV, a 1-2-5 time axis (~7 divisions)
 * and the Blanking / Black / White / Peak level markers with tbc's dash
 * styles and alphas.
 *
 * Changed for vrecord:
 *  - input is the decoded luma (10-bit studio range, Y 64 = black, 940 =
 *    white) mapped onto tbc's 10-bit CVBS levels: black -> the system's
 *    black (PAL 256 = blanking; NTSC 282 = 7.5 IRE setup), white -> white
 *    (PAL 844, NTSC 800). The axis is tbc's Y-only framing (-100 mV to
 *    white + 100 mV); a decoded picture has no sync, so there is no Y+C
 *    channel and no sync-tip marker in range
 *  - time axis: Rec. 601 13.5 MHz samples, starting at the digital active
 *    line (625: 132 samples after 0H, 525: 122), so the labels are us after
 *    0H as in tbc-analyse; HD: 74.25 MHz, 192 samples, scaled with the feed
 *  - Range: Active video (the 704 / 1904 active samples) or Whole line
 *  - drawn into a QImage of the size shown (paintEvent -> render), off the
 *    GUI thread; the count buffer is one flat vector
 *  - a level label that would overprint the one below it (NTSC Blanking and
 *    Black, 7.5 IRE apart, in a short scope) goes to the right edge, or is
 *    left out when both sides are taken; its line is always drawn
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeRenderers.h"

#include "amplitude_conversion.h"
#include "cvbs_signal_constants.h"
#include "tbcmetadata.h"
#include "theme_color_tokens.h"

#include <QFontMetrics>
#include <QPainter>
#include <QPen>
#include <QRect>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

class WaveformMonitorRenderer {
public:
    void setData(const Scopes::Frame& frame, bool wholeLine);
    void setGain(double gain) { gain_ = std::clamp(gain, 0.1, 10.0); }
    void setPhosphorMode(bool enabled) { phosphor_mode_ = enabled; }
    void setAmplitudeUnit(tbc::amp::AmplitudeDisplayUnit unit) { amplitude_unit_ = unit; }
    QImage render(const QSize& size, const QPalette& palette);

private:
    void rebuildImage(const QRect& plot_area);
    void drawGrid(QPainter& painter, const QRect& plot_area) const;
    void drawYAxis(QPainter& painter, const QRect& plot_area) const;
    void drawXAxis(QPainter& painter, const QRect& plot_area) const;
    void drawLevelMarkers(QPainter& painter, const QRect& plot_area) const;
    int mvToPixelY(double mv, const QRect& plot_area) const;
    QRect plotArea() const;
    QColor displayBackground() const;
    QColor displayTrace() const;
    QColor displayAxis() const;
    QColor displayGrid() const;
    bool isDarkTheme() const { return palette_.color(QPalette::Window).lightness() < 128; }

    // Accumulation buffer: counts_[x_sample * y_bins_ + y_bin]
    std::vector<uint32_t> counts_;
    int x_samples_ = 0;
    int active_video_start_ = 0;
    double us_per_sample_ = 1000000.0 / 13500000.0;
    int y_bins_ = 0;
    double y_min_mv_ = -100.0;
    double y_max_mv_ = 800.0;
    static constexpr double kBinWidthMv = 1.0;
    double gain_ = 3.0;
    bool phosphor_mode_ = false;
    tbc::amp::AmplitudeDisplayUnit amplitude_unit_ = tbc::amp::AmplitudeDisplayUnit::IRE;
    QImage cached_image_;
    QSize size_;
    QPalette palette_;

    ::VideoSystem system_ = PAL;
    int32_t cvbs_sync_tip_10_ = 4;
    int32_t cvbs_blanking_10_ = 256;
    int32_t cvbs_white_10_ = 844;
    int32_t cvbs_black_10_ = 256;
    int32_t cvbs_peak_10_ = 1019;
    bool have_levels_ = false;

    static constexpr float kBrightnessBias = 64.0f;
    static constexpr int kLeftMargin = 55;
    static constexpr int kRightMargin = 10;
    static constexpr int kTopMargin = 15;
    static constexpr int kBottomMargin = 50;
};

QRect WaveformMonitorRenderer::plotArea() const {
    return QRect(kLeftMargin, kTopMargin, size_.width() - kLeftMargin - kRightMargin,
                 size_.height() - kTopMargin - kBottomMargin);
}

void WaveformMonitorRenderer::setData(const Scopes::Frame& frame, bool wholeLine) {
    system_ = frame.lines == 525 ? NTSC : PAL;
    cvbs_blanking_10_ = tbc::cvbs::cvbs_blanking(system_);
    cvbs_white_10_ = tbc::cvbs::cvbs_white(system_);
    cvbs_sync_tip_10_ = tbc::cvbs::cvbs_sync_tip(system_);
    cvbs_peak_10_ = tbc::cvbs::cvbs_peak(system_);
    cvbs_black_10_ = tbc::cvbs::cvbs_black(system_);
    have_levels_ = cvbs_white_10_ > cvbs_blanking_10_;

    // tbc-analyse's Y-only framing: the legal luma range with 100 mV margins
    const double amv = tbc::amp::active_video_mv(system_);
    y_min_mv_ = -100.0;
    y_max_mv_ = amv + 100.0;
    y_bins_ = static_cast<int>((y_max_mv_ - y_min_mv_) / kBinWidthMv) + 1;

    counts_.clear();
    x_samples_ = 0;
    if (!frame.isValid()) {
        return;
    }

    // the samples: SD 13.5 MHz from the digital active line; HD 74.25 MHz
    // scaled by the feed (it halves an HD picture)
    const bool sd = frame.lines == 625 || frame.lines == 525;
    const double scale = frame.sourceWidth > 0 ? double(frame.width) / frame.sourceWidth : 1.0;
    const double sampleRate = (sd ? 13500000.0 : 74250000.0) * scale;
    us_per_sample_ = 1000000.0 / sampleRate;
    const int lineStart = sd ? (frame.lines == 525 ? 122 : 132) : static_cast<int>(std::lround(192 * scale));

    // Active video: the active samples (Rec. 601: 704 of 720; HD 1904 of
    // 1920 - 8 a side); Whole line: every sample the feed carries
    const int edge = wholeLine ? 0 : std::max(0, static_cast<int>(std::lround(8 * scale)));
    const int active_start = std::min(edge, frame.width - 1);
    const int active_end = std::max(active_start, frame.width - 1 - edge);   // inclusive
    active_video_start_ = lineStart + active_start;
    x_samples_ = active_end - active_start + 1;
    counts_.assign(size_t(x_samples_) * size_t(y_bins_), 0);

    // 10-bit luma -> 10-bit CVBS level -> mV (tbc::amp, as tbc-analyse)
    const double slope = double(cvbs_white_10_ - cvbs_black_10_) / 876.0;
    std::vector<int> binOfCode(1024);
    for (int code = 0; code < 1024; ++code) {
        const int32_t raw10 = static_cast<int32_t>(std::lround(cvbs_black_10_ + (code - 64) * slope));
        const double mv = tbc::amp::samples10_to_mv(raw10, cvbs_blanking_10_, cvbs_white_10_, system_);
        binOfCode[size_t(code)] = static_cast<int>((mv - y_min_mv_) / kBinWidthMv);
    }
    for (int line = 0; line < frame.height; ++line) {
        const uint16_t* y = frame.yLine(line);
        for (int x = 0; x < x_samples_; ++x) {
            const int y_bin = binOfCode[std::min<size_t>(y[active_start + x], 1023)];
            if (y_bin >= 0 && y_bin < y_bins_) {
                counts_[size_t(x) * size_t(y_bins_) + size_t(y_bin)]++;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Color helpers
// ---------------------------------------------------------------------------

QColor WaveformMonitorRenderer::displayBackground() const {
    if (phosphor_mode_) return QColor(0, 0, 0);
    return palette_.color(QPalette::Base);
}

QColor WaveformMonitorRenderer::displayTrace() const {
    if (phosphor_mode_) return QColor(0, 230, 0);
    return theme_tokens::plotColor(theme_tokens::PlotColorToken::CompositePrimary, isDarkTheme());
}

QColor WaveformMonitorRenderer::displayAxis() const {
    if (phosphor_mode_) return Qt::white;
    return palette_.color(QPalette::WindowText);
}

QColor WaveformMonitorRenderer::displayGrid() const {
    if (phosphor_mode_) return QColor(55, 55, 55);
    return theme_tokens::gridLine(palette_);
}

// ---------------------------------------------------------------------------
// paintEvent -> render
// ---------------------------------------------------------------------------

QImage WaveformMonitorRenderer::render(const QSize& size, const QPalette& palette) {
    size_ = size;
    palette_ = palette;
    QImage image(size.expandedTo(QSize(1, 1)), QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);

    painter.fillRect(image.rect(), displayBackground());

    const QRect pa = plotArea();
    if (pa.width() < 8 || pa.height() < 8) return image;

    if (counts_.empty() || x_samples_ == 0 || y_bins_ == 0) {
        painter.setPen(displayAxis());
        painter.drawText(pa, Qt::AlignCenter, "No data");
        drawYAxis(painter, pa);
        drawXAxis(painter, pa);
        return image;
    }

    rebuildImage(pa);

    drawGrid(painter, pa);
    painter.drawImage(pa.topLeft(), cached_image_);

    drawLevelMarkers(painter, pa);
    drawYAxis(painter, pa);
    drawXAxis(painter, pa);
    return image;
}

// ---------------------------------------------------------------------------
// Image rebuild — area-max accumulation
// ---------------------------------------------------------------------------

void WaveformMonitorRenderer::rebuildImage(const QRect& pa) {
    if (pa.isEmpty() || x_samples_ == 0 || y_bins_ == 0) return;

    cached_image_ = QImage(pa.size(), QImage::Format_ARGB32_Premultiplied);
    cached_image_.fill(Qt::transparent);

    const int img_w = pa.width();
    const int img_h = pa.height();
    const size_t w = static_cast<size_t>(img_w);
    const size_t buf_sz = w * static_cast<size_t>(img_h);

    // Area-max mapping with a brightness knee (ITU-R BT.601 broadcast norm),
    // matching decode-orc's WaveformMonitorWidget.  Full saturation is reached
    // after ~(255 - kBrightnessBias) / (5*gain) occurrences.
    const float k = 5.0f * static_cast<float>(gain_);

    std::vector<float> bright(buf_sz, 0.0f);

    for (int px = 0; px < img_w; ++px) {
        const int xi_lo = static_cast<int>(static_cast<double>(px) / img_w * x_samples_);
        const int xi_hi = std::min(static_cast<int>(static_cast<double>(px + 1) / img_w * x_samples_), x_samples_ - 1);

        for (int py = 0; py < img_h; ++py) {
            const int yi_lo = static_cast<int>(static_cast<double>(img_h - py - 1) / img_h * y_bins_);
            const int yi_hi = std::min(static_cast<int>(static_cast<double>(img_h - py) / img_h * y_bins_), y_bins_ - 1);

            uint32_t max_count = 0;
            for (int xi = xi_lo; xi <= xi_hi; ++xi) {
                const uint32_t* col = counts_.data() + size_t(xi) * size_t(y_bins_);
                for (int yi = yi_lo; yi <= yi_hi; ++yi) {
                    max_count = std::max(max_count, col[static_cast<size_t>(yi)]);
                }
            }
            if (max_count == 0) continue;

            const float b = std::min(1.0f, (static_cast<float>(max_count) * k + kBrightnessBias) / 255.0f);
            bright[static_cast<size_t>(py) * w + static_cast<size_t>(px)] = b;
        }
    }

    const QColor back_color = displayBackground();
    const QColor plot_color = displayTrace();
    const float br = static_cast<float>(back_color.redF());
    const float bg = static_cast<float>(back_color.greenF());
    const float bb = static_cast<float>(back_color.blueF());
    const float pr = static_cast<float>(plot_color.redF());
    const float pg = static_cast<float>(plot_color.greenF());
    const float pb = static_cast<float>(plot_color.blueF());

    for (int py = 0; py < img_h; ++py) {
        const size_t row = static_cast<size_t>(py) * w;
        QRgb* line = reinterpret_cast<QRgb*>(cached_image_.scanLine(py));
        for (int px = 0; px < img_w; ++px) {
            const float b = bright[row + static_cast<size_t>(px)];
            if (b <= 0.0f) continue;
            const int cr = static_cast<int>((br + (pr - br) * b) * 255.0f);
            const int cg = static_cast<int>((bg + (pg - bg) * b) * 255.0f);
            const int cb = static_cast<int>((bb + (pb - bb) * b) * 255.0f);
            line[px] = qRgb(cr, cg, cb);
        }
    }
}

// ---------------------------------------------------------------------------
// Axis and markers
// ---------------------------------------------------------------------------

int WaveformMonitorRenderer::mvToPixelY(double mv, const QRect& pa) const {
    const double range = y_max_mv_ - y_min_mv_;
    if (range <= 0.0) return pa.center().y();
    const double t = (mv - y_min_mv_) / range;
    return pa.bottom() - static_cast<int>(t * pa.height());
}

void WaveformMonitorRenderer::drawYAxis(QPainter& painter, const QRect& pa) const {
    const QColor axis_color = displayAxis();
    painter.setPen(axis_color);

    painter.drawLine(pa.left(), pa.top(), pa.left(), pa.bottom());

    const QFontMetrics fm(painter.font());

    const int32_t blanking = cvbs_blanking_10_;
    const int32_t white = cvbs_white_10_;
    const ::VideoSystem sys = system_;

    const double tick_step = tbc::amp::amplitude_major_tick(amplitude_unit_);
    double min_dv, max_dv;
    if (amplitude_unit_ == tbc::amp::AmplitudeDisplayUnit::Millivolts) {
        min_dv = y_min_mv_;
        max_dv = y_max_mv_;
    } else {
        min_dv = tbc::amp::samples10_to_display(tbc::amp::mv_to_samples10(y_min_mv_, blanking, white, sys), blanking, white,
                                                sys, amplitude_unit_);
        max_dv = tbc::amp::samples10_to_display(tbc::amp::mv_to_samples10(y_max_mv_, blanking, white, sys), blanking, white,
                                                sys, amplitude_unit_);
    }

    const double first_tick = tbc::amp::snap_ceil(min_dv, tick_step);
    for (double dv = first_tick; dv <= max_dv + tick_step * 0.01; dv += tick_step) {
        double mv;
        if (amplitude_unit_ == tbc::amp::AmplitudeDisplayUnit::Millivolts) {
            mv = dv;
        } else {
            mv = tbc::amp::samples10_to_mv(tbc::amp::display_to_samples10(dv, blanking, white, sys, amplitude_unit_), blanking,
                                           white, sys);
        }
        const int py = mvToPixelY(mv, pa);
        if (py < pa.top() || py > pa.bottom()) continue;

        painter.drawLine(pa.left() - 4, py, pa.left(), py);

        const QString label = QString::number(static_cast<int>(std::round(dv)));
        const QRect lr(0, py - fm.height() / 2, kLeftMargin - 6, fm.height());
        painter.drawText(lr, Qt::AlignRight | Qt::AlignVCenter, label);
    }

    painter.save();
    painter.setPen(axis_color);
    painter.translate(12, pa.center().y());
    painter.rotate(-90);
    painter.drawText(QRect(-50, -10, 100, 20), Qt::AlignCenter,
                     QString::fromStdString(tbc::amp::amplitude_axis_title(amplitude_unit_)));
    painter.restore();
}

void WaveformMonitorRenderer::drawGrid(QPainter& painter, const QRect& pa) const {
    painter.setPen(QPen(displayGrid(), 1, Qt::SolidLine));

    const int32_t blanking = cvbs_blanking_10_;
    const int32_t white = cvbs_white_10_;
    const ::VideoSystem sys = system_;

    const double y_tick_step = tbc::amp::amplitude_major_tick(amplitude_unit_);
    double min_dv, max_dv;
    if (amplitude_unit_ == tbc::amp::AmplitudeDisplayUnit::Millivolts) {
        min_dv = y_min_mv_;
        max_dv = y_max_mv_;
    } else {
        min_dv = tbc::amp::samples10_to_display(tbc::amp::mv_to_samples10(y_min_mv_, blanking, white, sys), blanking, white,
                                                sys, amplitude_unit_);
        max_dv = tbc::amp::samples10_to_display(tbc::amp::mv_to_samples10(y_max_mv_, blanking, white, sys), blanking, white,
                                                sys, amplitude_unit_);
    }
    const double first_y = tbc::amp::snap_ceil(min_dv, y_tick_step);
    for (double dv = first_y; dv <= max_dv + y_tick_step * 0.01; dv += y_tick_step) {
        double mv;
        if (amplitude_unit_ == tbc::amp::AmplitudeDisplayUnit::Millivolts) {
            mv = dv;
        } else {
            mv = tbc::amp::samples10_to_mv(tbc::amp::display_to_samples10(dv, blanking, white, sys, amplitude_unit_), blanking,
                                           white, sys);
        }
        const int py = mvToPixelY(mv, pa);
        if (py < pa.top() || py > pa.bottom()) continue;
        painter.drawLine(pa.left(), py, pa.right(), py);
    }

    if (x_samples_ <= 0) return;

    const double start_us = active_video_start_ * us_per_sample_;
    const double end_us = (active_video_start_ + x_samples_) * us_per_sample_;
    const double total_us = end_us - start_us;
    const double raw_step = total_us / 7.0;
    const double mag = std::pow(10.0, std::floor(std::log10(raw_step)));
    double tick_us = mag;
    if (raw_step / mag >= 5.0) {
        tick_us = mag * 5.0;
    } else if (raw_step / mag >= 2.0) {
        tick_us = mag * 2.0;
    }
    const double first_tick = std::ceil(start_us / tick_us) * tick_us;
    for (double t = first_tick; t <= end_us + tick_us * 0.01; t += tick_us) {
        const int x_buf = static_cast<int>(std::round(t / us_per_sample_)) - active_video_start_;
        if (x_buf < 0 || x_buf >= x_samples_) continue;
        const int px = pa.left() + x_buf * pa.width() / x_samples_;
        if (px < pa.left() || px > pa.right()) continue;
        painter.drawLine(px, pa.top(), px, pa.bottom());
    }
}

void WaveformMonitorRenderer::drawXAxis(QPainter& painter, const QRect& pa) const {
    const QColor axis_color = displayAxis();
    painter.setPen(axis_color);

    painter.drawLine(pa.left(), pa.bottom(), pa.right(), pa.bottom());

    if (x_samples_ <= 0) return;

    const QFontMetrics fm(painter.font());

    const double start_us = active_video_start_ * us_per_sample_;
    const double end_us = (active_video_start_ + x_samples_) * us_per_sample_;
    const double total_us = end_us - start_us;
    const double raw_step = total_us / 7.0;
    const double mag = std::pow(10.0, std::floor(std::log10(raw_step)));
    double tick_us = mag;
    if (raw_step / mag >= 5.0) {
        tick_us = mag * 5.0;
    } else if (raw_step / mag >= 2.0) {
        tick_us = mag * 2.0;
    }
    const double first_tick = std::ceil(start_us / tick_us) * tick_us;
    for (double t = first_tick; t <= end_us + tick_us * 0.01; t += tick_us) {
        const int x_buf = static_cast<int>(std::round(t / us_per_sample_)) - active_video_start_;
        if (x_buf < 0 || x_buf >= x_samples_) continue;
        const int px = pa.left() + x_buf * pa.width() / x_samples_;
        if (px < pa.left() || px > pa.right()) continue;

        painter.drawLine(px, pa.bottom(), px, pa.bottom() + 4);

        const QString label = QString::number(t, 'f', 1);
        const int label_w = fm.horizontalAdvance(label);
        const QRect lr(px - label_w / 2, pa.bottom() + 5, label_w + 2, fm.height());
        painter.drawText(lr, Qt::AlignHCenter | Qt::AlignTop, label);
    }

    const QString title = QString::fromUtf8("Time (µs)");
    const int title_y = pa.bottom() + 5 + fm.height() + 2;
    painter.drawText(QRect(pa.left(), title_y, pa.width(), fm.height()), Qt::AlignHCenter | Qt::AlignTop, title);
}

void WaveformMonitorRenderer::drawLevelMarkers(QPainter& painter, const QRect& pa) const {
    if (!have_levels_) return;

    const ::VideoSystem sys = system_;
    const int32_t blanking = cvbs_blanking_10_;
    const int32_t white = cvbs_white_10_;

    struct LevelSpec {
        int32_t raw10;
        const char* name;
        Qt::PenStyle style;
        qreal alpha;
    };

    const LevelSpec levels[] = {
        {cvbs_sync_tip_10_, "Sync tip", Qt::DashLine, 0.60},
        {blanking, "Blanking", Qt::DashLine, 0.35},
        {(cvbs_black_10_ == blanking ? -1 : cvbs_black_10_), "Black", Qt::DashDotLine, 0.50},
        {white, "White", Qt::DashLine, 0.70},
        {cvbs_peak_10_, "Peak", Qt::DashLine, 0.55},
    };

    // the labels go up the plot with the levels: one too close above the
    // last on the left goes to the right edge, or is left out
    const QFontMetrics metrics = painter.fontMetrics();
    const int textHeight = metrics.height();
    int leftBaseline = std::numeric_limits<int>::max();
    int rightBaseline = std::numeric_limits<int>::max();
    for (const auto& lv : levels) {
        if (lv.raw10 < 0) continue;

        const double mv = tbc::amp::samples10_to_mv(lv.raw10, blanking, white, sys);
        const int py = mvToPixelY(mv, pa);
        if (py < pa.top() || py > pa.bottom()) continue;

        QColor lc;
        if (phosphor_mode_) {
            lc = QColor(255, 255, 255, static_cast<int>(255.0 * lv.alpha));
        } else {
            lc = theme_tokens::neutralLine(palette_, lv.alpha);
        }
        painter.setPen(QPen(lc, 1, lv.style));
        painter.drawLine(pa.left(), py, pa.right(), py);

        const std::string amp = tbc::amp::format_amplitude(lv.raw10, blanking, white, sys, amplitude_unit_);
        const QString label = QString::fromStdString(std::string(lv.name) + " (" + amp + ")");
        const int baseline = py - 3;
        painter.setPen(lc);
        if (leftBaseline - baseline >= textHeight) {
            painter.drawText(pa.left() + 5, baseline, label);
            leftBaseline = baseline;
        } else if (rightBaseline - baseline >= textHeight) {
            painter.drawText(pa.right() - 5 - metrics.horizontalAdvance(label), baseline, label);
            rightBaseline = baseline;
        }
    }
}

}  // namespace

namespace Scopes {

QImage renderWaveform(const Frame& frame, const Settings& settings, const QSize& size) {
    WaveformMonitorRenderer renderer;
    renderer.setGain(settings.wfmGain);
    renderer.setPhosphorMode(settings.wfmPhosphor);
    renderer.setAmplitudeUnit(settings.wfmMillivolts ? tbc::amp::AmplitudeDisplayUnit::Millivolts
                                                     : tbc::amp::AmplitudeDisplayUnit::IRE);
    renderer.setData(frame, settings.wfmWholeLine);
    return renderer.render(size, settings.palette);
}

double waveformIre(int y10, int lines) {
    const ::VideoSystem system = lines == 525 ? NTSC : PAL;
    const int32_t blanking = tbc::cvbs::cvbs_blanking(system);
    const int32_t white = tbc::cvbs::cvbs_white(system);
    const int32_t black = tbc::cvbs::cvbs_black(system);
    const int32_t raw10 = static_cast<int32_t>(std::lround(black + (y10 - 64) * double(white - black) / 876.0));
    return tbc::amp::samples10_to_ire(raw10, blanking, white);
}

}  // namespace Scopes
