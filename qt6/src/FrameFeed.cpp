#include "FrameFeed.h"

#include "Platform.h"

#include <QDateTime>
#include <QFile>
#include <QMutexLocker>
#include <QProcess>
#include <QRegularExpression>

#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
#ifdef Q_OS_WIN
// every feed process joins one kill-on-close job: if the GUI dies, Windows
// tears the ffmpeg children down with it instead of leaving an orphan that
// keeps holding the DeckLink (the next launch would fail to open the card)
HANDLE feedJob() {
    static HANDLE job = [] {
        HANDLE handle = CreateJobObjectW(nullptr, nullptr);
        if (handle) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(handle, JobObjectExtendedLimitInformation, &info, sizeof(info));
        }
        return handle;
    }();
    return job;
}

void joinFeedJob(qint64 pid) {
    HANDLE job = feedJob();
    if (!job || pid <= 0) {
        return;
    }
    HANDLE process = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (process) {
        AssignProcessToJobObject(job, process);
        CloseHandle(process);
    }
}
#endif

// The line that says why ffmpeg ended. An input that does not open ends in
// ffmpeg's wrap-up ("Error opening input: I/O error", "Error opening input
// file ...", "Error opening input files: I/O error"), which says nothing:
// DirectShow gives I/O error for a device name that is not there and for a
// device another program is using alike. The reason is the line above it
// ("Could not find video device with name [..]", "Could not run graph
// (sometimes caused by a device already in use by other application)"),
// so that line is taken when it reads as an error (seen 2026-12-09: a
// window showed only "I/O error" for both)
QString lastMeaningfulLine(const QByteArray& tail) {
    static const QRegularExpression context(QStringLiteral("^\\[[^\\]]*@ (?:0x)?[0-9a-fA-F]+\\]\\s*"));
    static const QRegularExpression reasonWords(QStringLiteral("could not|cannot|can't|unable|failed|error|not found|denied|in use|busy|invalid|no such"),
                                                QRegularExpression::CaseInsensitiveOption);
    const QStringList lines = QString::fromUtf8(tail).split(QRegularExpression(QStringLiteral("[\r\n]+")), Qt::SkipEmptyParts);
    QString wrapUp;
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        QString line = it->trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("frame="))) {
            continue;
        }
        line.remove(context);
        if (line.startsWith(QStringLiteral("Error opening input"))) {
            if (wrapUp.isEmpty()) {
                wrapUp = line;
            }
            continue;
        }
        if (wrapUp.isEmpty() || reasonWords.match(line).hasMatch()) {
            return line;
        }
        return wrapUp;
    }
    return wrapUp;
}
}

FrameFeed::FrameFeed(const QString& program, const QList<Attempt>& attempts, int width, int height, QObject* parent)
    : QThread(parent)
    , m_program(program)
    , m_attempts(attempts)
    , m_width(width)
    , m_height(height) {}

FrameFeed::~FrameFeed() {
    stop();
}

void FrameFeed::stop() {
    m_stopRequested = true;
    if (isRunning()) {
        wait(5000);
    }
}

QImage FrameFeed::takeFrame() {
    QMutexLocker lock(&m_mutex);
    m_pending = false;
    return m_latest;
}

QString FrameFeed::stderrTail() const {
    QMutexLocker lock(&m_mutex);
    return QString::fromUtf8(m_stderrTail);
}

// stderr carries ffmpeg's messages and, when the command meters audio, the
// astats blocks printed by ametadata (direct=1, so they arrive live):
//   frame:12 pts:... / lavfi.astats.<ch>.Peak_level=-12.3 / ...RMS_level=...
// Level lines become audioLevels(); everything else is kept as the tail.
void FrameFeed::appendStderr(const QByteArray& data) {
    if (data.isEmpty()) {
        return;
    }
    m_stderrLine.append(data);
    QByteArray messages;
    qsizetype start = 0;
    for (;;) {
        const qsizetype newline = m_stderrLine.indexOf('\n', start);
        if (newline < 0) {
            break;
        }
        const QByteArray line = m_stderrLine.mid(start, newline - start).trimmed();
        start = newline + 1;
        if (line.startsWith("lavfi.astats.")) {
            // lavfi.astats.<ch>.<key>=<value>
            const QList<QByteArray> parts = line.mid(13).split('=');
            const QList<QByteArray> head = parts.value(0).split('.');
            const int channel = head.value(0).toInt() - 1;
            if (channel >= 0 && channel < 32 && parts.size() == 2) {
                const QByteArray text = parts.at(1);
                const float value = text.contains("inf") ? -120.0f : text.toFloat();
                QVector<float>& target = head.value(1) == "RMS_level" ? m_blockRms : m_blockPeak;
                if (target.size() <= channel) {
                    target.resize(channel + 1, -120.0f);
                }
                target[channel] = value;
            }
        } else if (line.startsWith("frame:")) {
            if (!m_blockPeak.isEmpty()) {
                emit audioLevels(m_blockPeak, m_blockRms);
            }
            m_blockPeak.clear();
            m_blockRms.clear();
        } else if (line.contains("video format change: ")) {
            // "[dshow @ 0000020c..] video format change: 720x576" (ffmpeg-ma,
            // dshow allow_format_change): the device switched while running
            static const QRegularExpression changed(QStringLiteral("video format change: (\\d{2,5})x(\\d{2,5})"));
            const auto match = changed.match(QString::fromUtf8(line));
            if (match.hasMatch()) {
                emit sourceFormatChanged(match.captured(1).toInt(), match.captured(2).toInt());
            }
            messages.append(line).append('\n');
        } else if (!m_rasterReported && !m_outputSection && line.startsWith("Stream #0:") && line.contains(": Video: ")) {
            // "Stream #0:0: Video: rawvideo (UYVY / 0x59565955), uyvy422, 720x576, 25 fps"
            static const QRegularExpression raster(QStringLiteral("[ ,](\\d{2,5})x(\\d{2,5})[ ,\\[]"));
            const auto match = raster.match(QString::fromUtf8(line) + QLatin1Char(' '));
            if (match.hasMatch()) {
                m_rasterReported = true;
                emit sourceRaster(match.captured(1).toInt(), match.captured(2).toInt());
            }
            messages.append(line).append('\n');
        } else if (line.startsWith("Output #")) {
            m_outputSection = true;
            messages.append(line).append('\n');
        } else if (line.contains("No input signal detected")) {
            emit inputSignal(false);
        } else if (line.contains("- Input returned")) {
            emit inputSignal(true);
        } else if (const qsizetype vbi = line.indexOf("VBI frame: "); vbi >= 0) {
            emit vbiFrameReport(QString::fromUtf8(line.mid(vbi)));
            messages.append(line).append('\n');
        } else if (!line.isEmpty()) {
            messages.append(line).append('\n');
        }
    }
    m_stderrLine.remove(0, start);
    if (m_stderrLine.size() > 65536) {
        m_stderrLine.clear();   // no newline in a long binary-ish blob: drop it
    }
    if (messages.isEmpty()) {
        return;
    }
    QMutexLocker lock(&m_mutex);
    m_stderrTail.append(messages);
    if (m_stderrTail.size() > 16384) {
        m_stderrTail = m_stderrTail.right(16384);
    }
}

// a source process's messages: whole lines into the tail (the reason an
// attempt ended can be one of them), the feed log and sourceMessage - not
// through the ffmpeg parser, whose partial line they would split. A line
// can arrive in pieces: the rest waits for its newline (or the flush when
// the source has ended)
void FrameFeed::appendSourceMessages(const QByteArray& data, bool flush) {
    m_sourceLine.append(data);
    const qsizetype end = m_sourceLine.lastIndexOf('\n');
    QByteArray complete;
    if (end >= 0) {
        complete = m_sourceLine.left(end + 1);
        m_sourceLine.remove(0, end + 1);
    }
    if (flush && !m_sourceLine.isEmpty()) {
        complete.append(m_sourceLine).append('\n');
        m_sourceLine.clear();
    }
    if (complete.isEmpty()) {
        return;
    }
    for (const QByteArray& line : complete.split('\n')) {
        const QByteArray text = line.trimmed();
        if (!text.isEmpty()) {
            log(QStringLiteral("  %1").arg(QString::fromUtf8(text)));
            emit sourceMessage(QString::fromUtf8(text));
        }
    }
    QMutexLocker lock(&m_mutex);
    m_stderrTail.append(complete);
    if (m_stderrTail.size() > 16384) {
        m_stderrTail = m_stderrTail.right(16384);
    }
}

void FrameFeed::log(const QString& line) const {
    if (m_logPath.isEmpty()) {
        return;
    }
    QFile file(m_logPath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        file.write(QStringLiteral("%1 %2\n").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), line).toUtf8());
    }
}

void FrameFeed::deliver(const QImage& frame) {
    QImage shown = frame;
    ++m_framesReceived;
    if (m_delayFrames > 0) {
        m_delayQueue.push_back(frame);
        if (static_cast<int>(m_delayQueue.size()) <= m_delayFrames) {
            return;
        }
        shown = m_delayQueue.front();
        m_delayQueue.pop_front();
    }
    {
        QMutexLocker lock(&m_mutex);
        m_latest = shown;
    }
    ++m_framesDelivered;
    // coalesce: if the GUI has not picked up the previous frame yet it just
    // gets the newer one - a slow paint never backs the pipe (or the card) up
    if (!m_pending.exchange(true)) {
        emit frameReady();
    }
}

void FrameFeed::run() {
    const qsizetype frameBytes = qsizetype(m_width) * m_height * 4;
    QString lastMessage;
    for (const Attempt& attempt : m_attempts) {
        if (m_stopRequested) {
            return;
        }
        {
            QMutexLocker lock(&m_mutex);
            m_stderrTail.clear();
        }
        m_delayQueue.clear();
        m_outputSection = false;
        m_rasterReported = false;
        m_sourceLine.clear();

        QProcess process;
        Platform::prepareChild(&process);
        process.setProcessChannelMode(QProcess::SeparateChannels);
        // a source process: its stdout is ffmpeg's stdin
        QProcess source;
        const bool piped = !attempt.sourceProgram.isEmpty();
        if (piped) {
            Platform::prepareChild(&source);
            source.setProcessChannelMode(QProcess::SeparateChannels);
            source.setStandardInputFile(QProcess::nullDevice());
            source.setStandardOutputProcess(&process);
            // its stdout goes to ffmpeg: what is read here is its messages
            source.setReadChannel(QProcess::StandardError);
        } else {
            process.setStandardInputFile(QProcess::nullDevice());
        }
        const auto quote = [](const QStringList& arguments) {
            QStringList quoted;
            for (const QString& argument : arguments) {
                quoted << (argument.contains(QLatin1Char(' ')) || argument.isEmpty() ? QStringLiteral("\"%1\"").arg(argument) : argument);
            }
            return quoted.join(QLatin1Char(' '));
        };
        if (piped) {
            log(QStringLiteral("[%1] source: %2 %3").arg(attempt.label, attempt.sourceProgram, quote(attempt.sourceArguments)));
            source.start(attempt.sourceProgram, attempt.sourceArguments);
            if (!source.waitForStarted(5000)) {
                lastMessage = QStringLiteral("could not start %1").arg(attempt.sourceProgram);
                emit attemptFailed(attempt.label, lastMessage);
                continue;
            }
        }
        log(QStringLiteral("[%1] start: %2 %3").arg(attempt.label, m_program, quote(attempt.arguments)));
        process.start(m_program, attempt.arguments);
        if (!process.waitForStarted(5000)) {
            lastMessage = QStringLiteral("could not start %1").arg(m_program);
            emit attemptFailed(attempt.label, lastMessage);
            if (piped) {
                source.kill();
                source.waitForFinished(3000);
            }
            continue;
        }
        m_pid = process.processId();
#ifdef Q_OS_WIN
        joinFeedJob(m_pid);
#endif

        QByteArray buffer;
        bool hadFrames = false;
        while (!m_stopRequested) {
            if (piped) {
                // the source's messages (why it could not open the device),
                // as they come: this thread has no event loop to read them
                source.waitForReadyRead(0);
                appendSourceMessages(source.readAllStandardError());
            }
            if (!process.waitForReadyRead(50)) {
                appendStderr(process.readAllStandardError());
                if (process.state() == QProcess::NotRunning) {
                    break;
                }
                continue;
            }
            buffer.append(process.readAllStandardOutput());
            appendStderr(process.readAllStandardError());
            if (buffer.size() < frameBytes) {
                continue;
            }
            // only the newest complete frame matters (unless frames are being
            // delayed to match the output preroll, then keep them all in order)
            qsizetype offset = 0;
            while (buffer.size() - offset >= frameBytes) {
                const bool newest = buffer.size() - offset < 2 * frameBytes;
                if (newest || m_delayFrames > 0) {
                    QImage frame(m_width, m_height, QImage::Format_RGB32);
                    std::memcpy(frame.bits(), buffer.constData() + offset, size_t(frameBytes));
                    deliver(frame);
                    if (!hadFrames) {
                        hadFrames = true;
                        m_streaming = true;
                        log(QStringLiteral("[%1] first frame %2x%3").arg(attempt.label).arg(m_width).arg(m_height));
                        emit streaming(attempt.label);
                    }
                }
                offset += frameBytes;
            }
            buffer.remove(0, offset);
        }

        if (piped) {
            // the source first: it ends by itself once ffmpeg is gone, but
            // only at its next write. Asked to stop, it lets the device go
            // cleanly (SIGTERM; on Windows the WM_CLOSE that terminate()
            // posts, which vrecord-aja watches for); killed after a second
            // if it does not
            source.terminate();
            if (!source.waitForFinished(1000)) {
                source.kill();
                source.waitForFinished(1000);
            }
            appendSourceMessages(source.readAllStandardError(), true);
        }
        if (m_stopRequested) {
            log(QStringLiteral("[%1] stopped after %2 frames").arg(attempt.label).arg(m_framesReceived.load()));
            process.kill();
            process.waitForFinished(3000);
            m_pid = 0;
            m_streaming = false;
            return;
        }
        process.waitForFinished(1000);
        appendStderr(process.readAllStandardError());
        m_pid = 0;
        m_streaming = false;
        {
            QMutexLocker lock(&m_mutex);
            lastMessage = lastMeaningfulLine(m_stderrTail);
        }
        if (lastMessage.isEmpty()) {
            lastMessage = QStringLiteral("ffmpeg exited with code %1").arg(process.exitCode());
        }
        log(QStringLiteral("[%1] exited (%2 frames): %3").arg(attempt.label).arg(m_framesReceived.load()).arg(lastMessage));
        if (hadFrames) {
            // a stream that was running and then stopped is a real end, not a
            // reason to try the next launch variant
            emit ended(true, lastMessage);
            return;
        }
        emit attemptFailed(attempt.label, lastMessage);
    }
    if (!m_stopRequested) {
        emit ended(false, lastMessage);
    }
}
