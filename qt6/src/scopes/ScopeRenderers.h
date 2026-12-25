/*
 * VrecordQt6 scopes - renderers.
 *
 * Each scope draws a whole image (trace, graticule, axes, labels) of the
 * size it is shown at, so the work runs off the GUI thread (ScopeHub's
 * worker) and the view only puts the image up. The drawing is tbc-tools'
 * tbc-analyse code (waveformmonitorwidget.cpp, vectorscopedialog.cpp,
 * tbcsource.cpp's RGB parade), see each .cpp for what changed for vrecord.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ScopeTypes.h"

#include <QImage>
#include <QPointF>
#include <QSize>

namespace Scopes {

QImage renderWaveform(const Frame& frame, const Settings& settings, const QSize& size);
QImage renderVectorscope(const Frame& frame, const Settings& settings, const QSize& size);
QImage renderRgbParade(const Frame& frame, const Settings& settings, const QSize& size);
// the picture itself (VideoPicture.cpp): the largest image of its display
// aspect that fits in size
QImage renderVideo(const Frame& frame, const Settings& settings, const QSize& size);

// the scope settings.type picks
QImage render(const Frame& frame, const Settings& settings, const QSize& size);

// self-test helpers: where the vectorscope plots a Cb/Cr pair and where the
// graticule puts a colour bar's target, on its 1024 x 1024 canvas
QPointF vectorscopePoint(int cb10, int cr10, int lines);
QPointF vectorscopeTarget(double r, double g, double b, int lines);
// the waveform monitor's IRE for a 10-bit luma code (NTSC: black at 7.5 IRE)
double waveformIre(int y10, int lines);

}  // namespace Scopes
