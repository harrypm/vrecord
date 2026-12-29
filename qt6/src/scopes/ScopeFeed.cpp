/*
 * VrecordQt6 scopes - the feed (see ScopeFeed.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ScopeFeed.h"

#include <QHostAddress>
#include <QMutexLocker>
#include <QTcpServer>
#include <QTcpSocket>

#include <algorithm>
#include <cstring>
#include <memory>

ScopeFeed::ScopeFeed(QObject* parent) : QThread(parent) {}

ScopeFeed::~ScopeFeed() {
    m_stop = true;
    if (isRunning()) {
        wait(3000);
    }
}

bool ScopeFeed::startListening() {
    if (isRunning()) {
        return m_port != 0;
    }
    m_stop = false;
    {
        QMutexLocker lock(&m_mutex);
        m_listenFinished = false;
        m_port = 0;
    }
    start();
    QMutexLocker lock(&m_mutex);
    while (!m_listenFinished) {
        m_listenDone.wait(&m_mutex, 5000);
        if (!m_listenFinished) {
            break;   // the thread did not report back in 5 s
        }
    }
    return m_port != 0;
}

QString ScopeFeed::url() const {
    QMutexLocker lock(&m_mutex);
    return m_port ? QStringLiteral("tcp://127.0.0.1:%1").arg(m_port) : QString();
}

void ScopeFeed::expect(int width, int height, int sourceWidth, int sourceHeight, int bits, int vbiRows) {
    QMutexLocker lock(&m_mutex);
    m_bits = bits > 8 ? 10 : 8;
    m_width = width;
    m_height = height;
    m_sourceWidth = sourceWidth > 0 ? sourceWidth : width;
    m_sourceHeight = sourceHeight > 0 ? sourceHeight : height;
    m_sourceVbiRows = std::max(0, vbiRows);
}

void ScopeFeed::setSource(int sourceWidth, int sourceHeight, int vbiRows) {
    QMutexLocker lock(&m_mutex);
    m_sourceWidth = sourceWidth;
    m_sourceHeight = sourceHeight;
    m_sourceVbiRows = std::max(0, vbiRows);
}

// the standard of an SD picture of this many rows: 625, 525, or 0 (not SD)
int ScopeFeed::linesFor(int pictureHeight) {
    return (pictureHeight >= 570 && pictureHeight <= 580) ? 625 : (pictureHeight >= 480 && pictureHeight <= 490) ? 525 : 0;
}

void ScopeFeed::setDisplayAspect(double aspect) {
    QMutexLocker lock(&m_mutex);
    m_displayAspect = aspect;
}

void ScopeFeed::inject(const Scopes::Frame& frame) {
    {
        QMutexLocker lock(&m_mutex);
        m_injected = frame;
        m_haveInjected = true;
        ++m_sequence;
    }
    emit frameArrived();
}

bool ScopeFeed::latest(Scopes::Frame* out, quint64* sequence) const {
    QMutexLocker lock(&m_mutex);
    if (m_sequence == *sequence) {
        return false;
    }
    if (m_haveInjected) {
        *out = m_injected;
        out->sequence = m_sequence;
        *sequence = m_sequence;
        return true;
    }
    const int width = m_latestWidth;
    const int height = m_latestHeight;
    const int bits = m_latestBits;
    if (width <= 0 || height <= 0 || m_latest.size() < Scopes::frameBytes(width, height, bits)) {
        return false;
    }
    // SD (720 x 576 on the feed, 720 x 608 with the VBI rows): the source's
    // own lines are the top ones, its VBI rows (if any) first
    const bool sd = width == 720 && (height == 576 || height == 608) && m_sourceHeight > 0 && m_sourceHeight <= height;
    const int lines = sd ? m_sourceHeight : height;
    const int vbiRows = sd && m_sourceVbiRows < lines ? m_sourceVbiRows : 0;
    out->width = width;
    out->height = lines;
    out->lines = linesFor(m_sourceHeight - vbiRows);
    out->vbiRows = out->lines ? vbiRows : 0;
    out->sourceWidth = sd ? 720 : m_sourceWidth;
    out->displayAspect = out->lines ? m_displayAspect : 0.0;
    out->sequence = m_sequence;
    const size_t luma = size_t(width) * size_t(height);
    const size_t chroma = size_t(width / 2) * size_t(height);
    out->y.resize(size_t(width) * size_t(lines));
    out->cb.resize(size_t(width / 2) * size_t(lines));
    out->cr.resize(size_t(width / 2) * size_t(lines));
    // Y plane, then Cb, then Cr: yuv422p10le little-endian 16-bit words, or
    // yuv422p bytes taken to 10-bit codes (x 4)
    const char* data = m_latest.constData();
    if (bits > 8) {
        std::memcpy(out->y.data(), data, out->y.size() * 2);
        std::memcpy(out->cb.data(), data + luma * 2, out->cb.size() * 2);
        std::memcpy(out->cr.data(), data + luma * 2 + chroma * 2, out->cr.size() * 2);
    } else {
        const auto widen = [](const char* from, std::vector<uint16_t>& to) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(from);
            for (size_t i = 0; i < to.size(); ++i) {
                to[i] = uint16_t(bytes[i]) << 2;
            }
        };
        widen(data, out->y);
        widen(data + luma, out->cb);
        widen(data + luma + chroma, out->cr);
    }
    *sequence = m_sequence;
    return true;
}

void ScopeFeed::publish(const char* data, int width, int height, int bits) {
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QByteArray(data, Scopes::frameBytes(width, height, bits));
        m_latestWidth = width;
        m_latestHeight = height;
        m_latestBits = bits;
        m_haveInjected = false;
        ++m_sequence;
    }
    ++m_received;
    emit frameArrived();
}

void ScopeFeed::run() {
    QTcpServer server;
    const bool listening = server.listen(QHostAddress::LocalHost, 0);
    {
        QMutexLocker lock(&m_mutex);
        m_port = listening ? server.serverPort() : 0;
        m_listenFinished = true;
        m_listenDone.wakeAll();
    }
    if (!listening) {
        return;
    }

    std::unique_ptr<QTcpSocket> socket;
    QByteArray buffer;
    int width = 0;
    int height = 0;
    int bits = 10;
    qsizetype bytes = 0;
    while (!m_stop) {
        // a preview (re)start connects anew: the newest connection is the feed
        if (server.waitForNewConnection(socket ? 0 : 100) || server.hasPendingConnections()) {
            while (server.hasPendingConnections()) {
                QTcpSocket* next = server.nextPendingConnection();
                next->setParent(nullptr);
                socket.reset(next);
            }
            buffer.clear();
            QMutexLocker lock(&m_mutex);
            width = m_width;
            height = m_height;
            bits = m_bits;
            bytes = (width > 1 && height > 0) ? Scopes::frameBytes(width, height, bits) : 0;
        }
        if (!socket) {
            continue;
        }
        if (!socket->waitForReadyRead(50)) {
            if (socket->state() != QAbstractSocket::ConnectedState) {
                socket.reset();
                buffer.clear();
            }
            continue;
        }
        buffer.append(socket->readAll());
        if (bytes <= 0) {
            buffer.clear();   // nothing expected: drain
            continue;
        }
        qsizetype offset = 0;
        while (buffer.size() - offset >= bytes) {
            // only the newest complete frame matters
            if (buffer.size() - offset < 2 * bytes) {
                publish(buffer.constData() + offset, width, height, bits);
            }
            offset += bytes;
        }
        if (offset > 0) {
            buffer.remove(0, offset);
        }
    }
}
