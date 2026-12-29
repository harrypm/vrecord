/*
 * VrecordQt6 scopes - the feed: the live preview's ffmpeg sends the input's
 * decoded picture, unscaled 4:2:2 10-bit (yuv422p10le), to a local TCP port
 * (an extra output of the preview command: tcp://127.0.0.1:<port>). This
 * thread takes it in as fast as it comes - ffmpeg must never wait for it,
 * or the preview would stall - and keeps the newest complete frame for the
 * scopes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "ScopeTypes.h"

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QThread>
#include <QWaitCondition>

#include <atomic>

class ScopeFeed : public QThread {
    Q_OBJECT
public:
    explicit ScopeFeed(QObject* parent = nullptr);
    ~ScopeFeed() override;

    // listens on 127.0.0.1 (a free port); false when it cannot
    bool startListening();
    QString url() const;   // "tcp://127.0.0.1:<port>", empty when not listening

    // the raster of the frames the next connection sends, and the source's
    // size as known; call before ffmpeg starts. SD comes as 720 x 576 (720 x
    // 608 with the VBI rows) with the source's lines at the top: the frames
    // are cut to its height. vbiRows: the source's top rows that are VBI
    // lines on the feed (0: the picture only)
    void expect(int width, int height, int sourceWidth, int sourceHeight, int bits, int vbiRows = 0);
    // the source's real size (opened, or switched PAL <-> NTSC while it runs)
    void setSource(int sourceWidth, int sourceHeight, int vbiRows = 0);
    // the standard of an SD picture this many rows high: 625, 525, 0 = not SD
    static int linesFor(int pictureHeight);
    // an SD picture's display aspect (the capture's Aspect choice), carried
    // by its frames (Scopes::Frame::displayAspect) for the picker's Video
    void setDisplayAspect(double aspect);

    // the newest frame, when newer than *sequence (which it then updates)
    bool latest(Scopes::Frame* out, quint64* sequence) const;
    // as if it had arrived (screenshots, the self-test)
    void inject(const Scopes::Frame& frame);
    quint64 framesReceived() const { return m_received; }

signals:
    void frameArrived();

protected:
    void run() override;

private:
    void publish(const char* data, int width, int height, int bits);

    std::atomic<bool> m_stop{false};
    mutable QMutex m_mutex;
    QWaitCondition m_listenDone;
    bool m_listenFinished = false;
    quint16 m_port = 0;
    // expected raster
    int m_width = 0;
    int m_height = 0;
    int m_sourceWidth = 720;
    int m_sourceHeight = 576;
    int m_sourceVbiRows = 0;
    int m_bits = 10;
    double m_displayAspect = 4.0 / 3.0;
    // newest frame
    QByteArray m_latest;
    int m_latestWidth = 0;
    int m_latestHeight = 0;
    int m_latestBits = 10;
    quint64 m_sequence = 0;
    Scopes::Frame m_injected;
    bool m_haveInjected = false;
    std::atomic<quint64> m_received{0};
};
