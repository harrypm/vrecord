#pragma once

// FrameFeed runs one ffmpeg process whose stdout carries raw BGRA frames of a
// fixed size (-f rawvideo -pix_fmt bgra pipe:1) and hands the newest frame to
// the GUI as fast as ffmpeg produces it: no fps decimation, no image files on
// disk, no polling timer. The same ffmpeg process can also drive the DeckLink
// (input capture or output playout), so the pane shows exactly the frames the
// card is taking in or sending out.
//
// A feed can carry several launch attempts (e.g. input autodetect, then the
// explicit format code): when a process ends before delivering its first
// frame the next attempt is started.

#include <QImage>
#include <QList>
#include <QMutex>
#include <QStringList>
#include <QThread>
#include <QVector>

#include <atomic>
#include <deque>

class FrameFeed : public QThread {
    Q_OBJECT
public:
    struct Attempt {
        QString label;
        QStringList arguments;
        // a program whose output is ffmpeg's input (its stdout piped to
        // ffmpeg's stdin; ffmpeg reads pipe:0): the GV-USB2 direct's
        // gvusb2-capture, the AJA cards' vrecord-aja. Its messages join
        // ffmpeg's (and come one by one through sourceMessage); it is asked
        // to stop first, then ends with ffmpeg
        QString sourceProgram;
        QStringList sourceArguments;
    };

    FrameFeed(const QString& program, const QList<Attempt>& attempts, int width, int height, QObject* parent = nullptr);
    ~FrameFeed() override;

    // hold the frames back by this many frames before showing them (the
    // DeckLink output preroll, so the pane matches what is on the wire)
    void setDisplayDelayFrames(int frames) { m_delayFrames = qMax(0, frames); }
    // append every launch (command line) and its outcome to this file
    void setLogPath(const QString& path) { m_logPath = path; }

    void stop();
    QImage takeFrame();
    qint64 framesDelivered() const { return m_framesDelivered.load(); }
    qint64 processId() const { return m_pid.load(); }
    bool isStreaming() const { return m_streaming.load(); }
    QString stderrTail() const;
    int frameWidth() const { return m_width; }

signals:
    void frameReady();                       // coalesced: call takeFrame()
    void streaming(const QString& label);    // first frame of an attempt arrived
    void attemptFailed(const QString& label, const QString& message);
    void ended(bool hadFrames, const QString& message);  // process gone (not on stop())
    // a DeckLink capture's frames carry (false) or carry again (true) a
    // source: ffmpeg's "No input signal detected" / "Input returned"
    void inputSignal(bool present);
    // the input's own picture size, from ffmpeg's input stream line (only
    // with -loglevel info): once per launch
    void sourceRaster(int width, int height);
    // the running input changed its picture size and ffmpeg follows it
    // (dshow allow_format_change: "video format change: 720x576"); the
    // output is scaled as before, so the feed runs on
    void sourceFormatChanged(int width, int height);
    // per-channel audio levels in dBFS (only for commands that meter audio)
    void audioLevels(const QVector<float>& peakDb, const QVector<float>& rmsDb);
    // one line of the source program's messages (whole lines, trimmed)
    void sourceMessage(const QString& line);
    // ffmpeg-ma's DeckLink VBI frame (vbi_frame, vrecord patch 0104) says
    // which VBI lines the card gives, from "VBI frame: " on: on the first
    // frame with a signal and whenever that changes
    void vbiFrameReport(const QString& text);

protected:
    void run() override;

private:
    void deliver(const QImage& frame);
    void appendStderr(const QByteArray& data);
    void appendSourceMessages(const QByteArray& data, bool flush = false);
    void log(const QString& line) const;

    const QString m_program;
    const QList<Attempt> m_attempts;
    const int m_width;
    const int m_height;
    int m_delayFrames = 0;
    QString m_logPath;
    std::atomic<bool> m_stopRequested{false};
    std::atomic<bool> m_pending{false};
    std::atomic<bool> m_streaming{false};
    std::atomic<qint64> m_framesDelivered{0};
    std::atomic<qint64> m_framesReceived{0};
    std::atomic<qint64> m_pid{0};
    mutable QMutex m_mutex;
    QImage m_latest;
    QByteArray m_stderrTail;
    std::deque<QImage> m_delayQueue;
    QByteArray m_stderrLine;          // partial stderr line (worker thread only)
    QByteArray m_sourceLine;          // partial source message line (worker thread only)
    bool m_outputSection = false;     // past ffmpeg's "Output #" header (worker thread only)
    bool m_rasterReported = false;    // sourceRaster sent for this launch (worker thread only)
    QVector<float> m_blockPeak;       // astats block being parsed
    QVector<float> m_blockRms;
};
