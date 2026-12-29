/*
 * VrecordQt6 scopes - the hub: owns the feed and a render thread, and keeps
 * every visible scope view drawn. A new frame (or a changed setting / size)
 * sends one job per visible view to the render thread; while it renders,
 * newer frames only mark it to run again, so a slow pass skips frames
 * instead of queueing them.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ScopeTypes.h"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QThread>

class ScopeFeed;
class ScopeView;
class QTimer;

class ScopeRenderWorker : public QObject {
    Q_OBJECT
public:
    struct Job {
        quintptr key = 0;
        Scopes::Settings settings;
        QSize size;
    };
    explicit ScopeRenderWorker(ScopeFeed* feed) : m_feed(feed) {}
    // in the render thread
    void render(const QVector<Job>& jobs, bool force);

signals:
    void rendered(quintptr key, const QImage& image);
    void finished();

private:
    ScopeFeed* m_feed;
    Scopes::Frame m_frame;
    quint64 m_sequence = 0;
};

class ScopeHub : public QObject {
    Q_OBJECT
public:
    explicit ScopeHub(QObject* parent = nullptr);
    ~ScopeHub() override;

    bool start();                 // the feed listens; false: no scopes
    QString feedUrl() const;      // for the preview command (empty: none)
    // vbiRows: the source's top rows that are VBI lines (ScopeFeed::expect)
    void expect(int width, int height, int sourceWidth, int sourceHeight, int bits, int vbiRows);
    void setSource(int sourceWidth, int sourceHeight, int vbiRows);
    // an SD picture's display aspect (4:3 / 16:9), for the picker's Video
    void setDisplayAspect(double aspect);
    void inject(const Scopes::Frame& frame);
    bool currentFrame(Scopes::Frame* out) const;
    quint64 framesReceived() const;

    // a view to keep drawn (hidden views are not drawn)
    void setView(ScopeView* view, const Scopes::Settings& settings, const QSize& size, bool visible);
    void removeView(ScopeView* view);
    void refresh();               // draw the visible views again

    QString status() const { return m_status; }

signals:
    void statusChanged(const QString& text);

private:
    void schedule(bool force);
    void updateStatus();

    struct Entry {
        QPointer<ScopeView> view;
        Scopes::Settings settings;
        QSize size;
        bool visible = false;
    };
    ScopeFeed* m_feed = nullptr;
    QThread m_thread;
    ScopeRenderWorker* m_worker = nullptr;
    QHash<quintptr, Entry> m_views;
    bool m_busy = false;
    bool m_pending = false;
    bool m_pendingForce = false;
    // frames per second for the status line
    QTimer* m_statusTimer = nullptr;
    quint64 m_countedFrames = 0;
    quint64 m_injectedFrames = 0;
    QElapsedTimer m_countClock;
    int m_width = 0;
    int m_height = 0;
    int m_lines = 625;
    int m_vbiRows = 0;
    double m_displayAspect = 4.0 / 3.0;
    QString m_status;
};
