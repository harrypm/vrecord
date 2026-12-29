/*
 * VrecordQt6 scopes - the hub (see ScopeHub.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeHub.h"

#include "ScopeFeed.h"
#include "ScopeRenderers.h"
#include "ScopeWidgets.h"

#include <QTimer>

#include <algorithm>
#include <cmath>

void ScopeRenderWorker::render(const QVector<Job>& jobs, bool force) {
    const bool fresh = m_feed->latest(&m_frame, &m_sequence);
    if (fresh || force) {
        for (const Job& job : jobs) {
            emit rendered(job.key, Scopes::render(m_frame, job.settings, job.size));
        }
    }
    emit finished();
}

ScopeHub::ScopeHub(QObject* parent) : QObject(parent) {
    m_feed = new ScopeFeed(this);
    m_worker = new ScopeRenderWorker(m_feed);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &ScopeRenderWorker::rendered, this, [this](quintptr key, const QImage& image) {
        const auto it = m_views.constFind(key);
        if (it != m_views.constEnd() && it->view && it->visible) {
            it->view->setImage(image);
        }
    });
    connect(m_worker, &ScopeRenderWorker::finished, this, [this] {
        m_busy = false;
        if (m_pending) {
            const bool force = m_pendingForce;
            m_pending = false;
            m_pendingForce = false;
            schedule(force);
        }
    });
    connect(m_feed, &ScopeFeed::frameArrived, this, [this] { schedule(false); }, Qt::QueuedConnection);
    m_thread.setObjectName(QStringLiteral("scope render"));
    m_thread.start();

    m_statusTimer = new QTimer(this);
    m_statusTimer->setInterval(1000);
    connect(m_statusTimer, &QTimer::timeout, this, &ScopeHub::updateStatus);
    m_statusTimer->start();
    m_countClock.start();
}

ScopeHub::~ScopeHub() {
    m_thread.quit();
    m_thread.wait(3000);
}

bool ScopeHub::start() {
    return m_feed->startListening();
}

QString ScopeHub::feedUrl() const {
    return m_feed->url();
}

void ScopeHub::expect(int width, int height, int sourceWidth, int sourceHeight, int bits, int vbiRows) {
    m_width = sourceWidth;
    m_height = sourceHeight;
    m_vbiRows = std::max(0, vbiRows);
    m_lines = ScopeFeed::linesFor(sourceHeight - m_vbiRows);
    m_feed->expect(width, height, sourceWidth, sourceHeight, bits, m_vbiRows);
}

void ScopeHub::setSource(int sourceWidth, int sourceHeight, int vbiRows) {
    m_width = sourceWidth;
    m_height = sourceHeight;
    m_vbiRows = std::max(0, vbiRows);
    m_lines = ScopeFeed::linesFor(sourceHeight - m_vbiRows);
    m_feed->setSource(sourceWidth, sourceHeight, m_vbiRows);
    refresh();
}

void ScopeHub::setDisplayAspect(double aspect) {
    if (aspect <= 0.0 || std::abs(aspect - m_displayAspect) < 1e-6) {
        return;
    }
    m_displayAspect = aspect;
    m_feed->setDisplayAspect(aspect);
    refresh();
}

void ScopeHub::inject(const Scopes::Frame& frame) {
    m_width = frame.width;
    m_height = frame.height;
    m_lines = frame.lines;
    m_vbiRows = frame.vbiRows;
    ++m_injectedFrames;
    m_feed->inject(frame);
}

bool ScopeHub::currentFrame(Scopes::Frame* out) const {
    quint64 sequence = 0;
    return m_feed->latest(out, &sequence);
}

quint64 ScopeHub::framesReceived() const {
    return m_feed->framesReceived();
}

void ScopeHub::setView(ScopeView* view, const Scopes::Settings& settings, const QSize& size, bool visible) {
    Entry& entry = m_views[quintptr(view)];
    entry.view = view;
    entry.settings = settings;
    entry.size = size;
    entry.visible = visible;
    if (visible) {
        schedule(true);   // shown, resized or a setting changed: draw it now, also without new frames
    }
}

void ScopeHub::removeView(ScopeView* view) {
    m_views.remove(quintptr(view));
}

void ScopeHub::refresh() {
    schedule(true);
}

void ScopeHub::schedule(bool force) {
    if (m_busy) {
        m_pending = true;
        m_pendingForce = m_pendingForce || force;
        return;
    }
    QVector<ScopeRenderWorker::Job> jobs;
    for (auto it = m_views.cbegin(); it != m_views.cend(); ++it) {
        if (it->view && it->visible && it->size.width() > 8 && it->size.height() > 8) {
            jobs.push_back({it.key(), it->settings, it->size});
        }
    }
    if (jobs.isEmpty()) {
        // nobody looks: still take the frame, so the next look starts fresh
        return;
    }
    m_busy = true;
    ScopeRenderWorker* worker = m_worker;
    QMetaObject::invokeMethod(worker, [worker, jobs, force] { worker->render(jobs, force); }, Qt::QueuedConnection);
}

void ScopeHub::updateStatus() {
    // frames drawn from: the feed's, and injected ones (--screenshots sends
    // its test signal frame at the signal's rate); framesReceived() stays the
    // feed's own count
    const quint64 received = m_feed->framesReceived() + m_injectedFrames;
    const double seconds = m_countClock.restart() / 1000.0;
    const double rate = seconds > 0.0 ? (received - m_countedFrames) / seconds : 0.0;
    m_countedFrames = received;
    QString text;
    if (rate < 0.5) {
        text = QStringLiteral("No picture: the scopes follow the live input preview");
    } else {
        const QString standard = m_lines == 625 ? QStringLiteral("625 lines (PAL)")
                                 : m_lines == 525 ? QStringLiteral("525 lines (NTSC)")
                                                  : QStringLiteral("HD, half size");
        // with the VBI lines: "720x608 (32 VBI rows + 576), 625 lines (PAL)"
        const QString size = m_vbiRows > 0 && m_lines
            ? QStringLiteral("%1x%2 (%3 VBI rows + %4)").arg(m_width).arg(m_height).arg(m_vbiRows).arg(m_height - m_vbiRows)
            : QStringLiteral("%1x%2").arg(m_width).arg(m_height);
        text = QStringLiteral("%1, %2 - %3 frames/s").arg(size, standard).arg(rate, 0, 'f', 1);
    }
    if (text != m_status) {
        m_status = text;
        emit statusChanged(text);
    }
}
