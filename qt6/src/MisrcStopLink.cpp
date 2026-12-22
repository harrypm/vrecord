#include "MisrcStopLink.h"

#include <QHostAddress>
#include <QTcpSocket>
#include <QTimer>

namespace {

constexpr int kRetryMs = 2000;        // MISRC GUI not running yet: try again
constexpr int kHelloWaitMs = 3000;    // a listener that never says hello is not MISRC GUI
constexpr int kBusyRetryMs = 10000;   // the port belongs to another program
constexpr int kMaxLine = 255;

// protocol word: letters, digits, '.', '_', '-', at most 31 characters
QString word(const QString& text) {
    QString out;
    for (const QChar c : text) {
        if (out.size() >= 31) {
            break;
        }
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || c == QLatin1Char('.') || c == QLatin1Char('_')
            || c == QLatin1Char('-')) {
            out.append(c);
        }
    }
    return out;
}

QString field(const QStringList& words, const QString& key) {
    const QString prefix = key + QLatin1Char('=');
    for (const QString& w : words) {
        if (w.startsWith(prefix)) {
            return word(w.mid(prefix.size()));
        }
    }
    return QString();
}

}  // namespace

MisrcStopLink::MisrcStopLink(QObject* parent) : QObject(parent), m_port(configuredPort()) {
    m_socket = new QTcpSocket(this);
    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    m_helloTimer = new QTimer(this);
    m_helloTimer->setSingleShot(true);
    connect(m_retryTimer, &QTimer::timeout, this, &MisrcStopLink::connectNow);
    connect(m_helloTimer, &QTimer::timeout, this, [this] {
        dropLink(State::PortBusy, kBusyRetryMs);
    });
    connect(m_socket, &QTcpSocket::readyRead, this, &MisrcStopLink::readLines);
    connect(m_socket, &QTcpSocket::connected, this, [this] {
        m_rx.clear();
        m_socket->write(QStringLiteral("hello app=%1 proto=1\n").arg(QLatin1String(kAppId)).toUtf8());
        m_helloTimer->start(kHelloWaitMs);   // linked once MISRC GUI says hello
    });
    connect(m_socket, &QTcpSocket::disconnected, this, [this] {
        if (m_enabled && m_state != State::PortBusy) {
            dropLink(State::Waiting, kRetryMs);
        }
    });
    connect(m_socket, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (m_enabled && m_state != State::PortBusy) {
            dropLink(State::Waiting, kRetryMs);   // refused: MISRC GUI is not running
        }
    });
}

MisrcStopLink::~MisrcStopLink() {
    m_enabled = false;
    m_socket->abort();
}

quint16 MisrcStopLink::configuredPort() {
    bool ok = false;
    const int value = qEnvironmentVariableIntValue("MISRC_STOP_CALLOUT_PORT", &ok);
    if (ok && value >= 0 && value <= 65535) {
        return static_cast<quint16>(value);
    }
    return kDefaultPort;
}

QStringList MisrcStopLink::reasonGroups() {
    return {QStringLiteral("level"), QStringLiteral("dropout"), QStringLiteral("timer"), QStringLiteral("manual"),
            QStringLiteral("other")};
}

QString MisrcStopLink::reasonGroup(const QString& reason) {
    const QString r = reason.trimmed().toLower();
    if (r == QLatin1String("level") || r == QLatin1String("dropout") || r == QLatin1String("timer")
        || r == QLatin1String("manual")) {
        return r;
    }
    return QStringLiteral("other");
}

void MisrcStopLink::setPort(quint16 port) {
    m_port = port;
}

void MisrcStopLink::setEnabled(bool enabled) {
    if (enabled == m_enabled) {
        return;
    }
    m_enabled = enabled;
    if (!enabled || m_port == 0) {
        m_retryTimer->stop();
        m_helloTimer->stop();
        m_socket->abort();
        m_peer.clear();
        setState(State::Off);
        return;
    }
    setState(State::Waiting);
    connectNow();
}

void MisrcStopLink::connectNow() {
    if (!m_enabled || m_port == 0 || m_socket->state() != QAbstractSocket::UnconnectedState) {
        return;
    }
    if (m_state == State::PortBusy) {
        setState(State::Waiting);
    }
    m_socket->connectToHost(QHostAddress(QHostAddress::LocalHost), m_port);
}

void MisrcStopLink::dropLink(State next, int retryMs) {
    m_helloTimer->stop();
    m_peer.clear();
    m_rx.clear();
    setState(next);   // before abort: its disconnected signal sees the new state
    m_socket->abort();
    if (m_enabled) {
        m_retryTimer->start(retryMs);
    }
}

void MisrcStopLink::readLines() {
    m_rx.append(m_socket->readAll());
    for (;;) {
        const int nl = m_rx.indexOf('\n');
        if (nl < 0) {
            if (m_rx.size() > kMaxLine) {
                dropLink(State::Waiting, kRetryMs);   // no newline in 255 bytes: not this protocol
            }
            return;
        }
        QByteArray line = m_rx.left(nl);
        m_rx.remove(0, nl + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        handleLine(QString::fromUtf8(line));
        if (m_state == State::Off) {
            return;
        }
    }
}

void MisrcStopLink::handleLine(const QString& line) {
    const QStringList words = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (words.isEmpty()) {
        return;
    }
    if (words.first() == QLatin1String("hello")) {
        m_helloTimer->stop();
        m_peer = field(words, QStringLiteral("app"));
        setState(State::Linked);
        emit stateChanged();   // the peer name may have changed while linked
        return;
    }
    if (words.first() != QLatin1String("stop")) {
        return;
    }
    QString app = field(words, QStringLiteral("app"));
    QString reason = field(words, QStringLiteral("reason"));
    if (app.isEmpty()) {
        app = m_peer.isEmpty() ? QStringLiteral("unknown") : m_peer;
    }
    if (reason.isEmpty()) {
        reason = QStringLiteral("manual");
    }
    emit stopReceived(app, reason);
}

void MisrcStopLink::setState(State state) {
    if (state == m_state) {
        return;
    }
    m_state = state;
    emit stateChanged();
}

QString MisrcStopLink::statusText() const {
    switch (m_state) {
    case State::Off:
        return m_port == 0 ? QStringLiteral("Off (MISRC_STOP_CALLOUT_PORT=0)") : QStringLiteral("Off");
    case State::Waiting:
        return QStringLiteral("Waiting for MISRC GUI (127.0.0.1:%1)").arg(m_port);
    case State::PortBusy:
        return QStringLiteral("Port %1 is used by another program").arg(m_port);
    case State::Linked:
        return QStringLiteral("Linked with %1 (127.0.0.1:%2)")
            .arg(m_peer.isEmpty() ? QStringLiteral("MISRC GUI") : m_peer)
            .arg(m_port);
    }
    return QString();
}

bool MisrcStopLink::announceStop(const QString& reason, int flushMs) {
    if (m_state != State::Linked) {
        return false;
    }
    QString w = word(reason);
    if (w.isEmpty()) {
        w = QStringLiteral("manual");
    }
    m_socket->write(QStringLiteral("stop app=%1 reason=%2\n").arg(QLatin1String(kAppId), w).toUtf8());
    if (flushMs > 0) {
        m_socket->waitForBytesWritten(flushMs);
    } else {
        m_socket->flush();
    }
    return true;
}
