/*
 * VrecordQt6 - MISRC GUI stop link (MISRC GUI's "stop callout").
 *
 * MISRC GUI announces every recording stop to the capture apps on the same
 * machine over TCP 127.0.0.1:28092, with the trigger that caused it (level =
 * level autostop at tape end, dropout, timer, manual, ...). This client
 * connects to it, reports those stops (stopReceived), and announces
 * vrecord's own stops the same way, so MISRC GUI can follow them when its
 * "Follow external stop" toggle is on.
 *
 * Protocol v1 (MISRC GUI misrc_gui/net/gui_stop_callout.h): text lines,
 * LF terminated, at most 255 bytes, first word the message:
 *   hello app=<id> proto=1          each side on connect
 *   stop app=<id> reason=<reason>   <id> stopped recording because <reason>
 * MISRC_STOP_CALLOUT_PORT overrides the port (0 turns the link off).
 */
#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

class QTcpSocket;
class QTimer;

class MisrcStopLink : public QObject {
    Q_OBJECT
public:
    enum class State { Off, Waiting, Linked, PortBusy };

    explicit MisrcStopLink(QObject* parent = nullptr);
    ~MisrcStopLink() override;

    static constexpr quint16 kDefaultPort = 28092;
    static constexpr const char* kAppId = "vrecord-qt6";
    // the port from MISRC_STOP_CALLOUT_PORT, else kDefaultPort (0: off)
    static quint16 configuredPort();

    // Reasons MISRC GUI sends, grouped as vrecord's settings offer them:
    // level, dropout, timer, manual, and other (remote, external, capture,
    // disk, error, exit and anything newer).
    static QString reasonGroup(const QString& reason);
    static QStringList reasonGroups();

    void setPort(quint16 port);   // tests; takes effect on the next connect
    quint16 port() const { return m_port; }
    void setEnabled(bool enabled);
    bool isEnabled() const { return m_enabled; }
    State state() const { return m_state; }
    bool isLinked() const { return m_state == State::Linked; }
    QString peerName() const { return m_peer; }
    QString statusText() const;

    // "stop app=vrecord-qt6 reason=<reason>"; false when not linked. With
    // flushMs the bytes are pushed out before returning (closing window).
    bool announceStop(const QString& reason, int flushMs = 0);

signals:
    void stopReceived(const QString& app, const QString& reason);
    void stateChanged();

private:
    void connectNow();
    void dropLink(State next, int retryMs);
    void readLines();
    void handleLine(const QString& line);
    void setState(State state);

    QTcpSocket* m_socket = nullptr;
    QTimer* m_retryTimer = nullptr;
    QTimer* m_helloTimer = nullptr;
    quint16 m_port = kDefaultPort;
    bool m_enabled = false;
    State m_state = State::Off;
    QString m_peer;
    QByteArray m_rx;
};
