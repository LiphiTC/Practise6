#pragma once

#include "myprotocolparser.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QObject>

class QTimer;
class QUdpSocket;

// Сетевой слой НСУ на MyProtocol (в PDF — MavlinkManager или MyProtocolManager).
// Полудуплексный канал ответа (вариант 3 задания 4): борт не знает адрес НСУ, поэтому при
// старте НСУ шлёт CMD_REGISTRATION со своим адресом и портом и повторяет его раз в секунду,
// пока от борта ничего не приходит. Повторы команд — забота CommandTracker, здесь только отправка.
class MyProtocolManager : public QObject {
    Q_OBJECT
public:
    explicit MyProtocolManager(QObject* parent = nullptr);
    bool start(quint16 listenPort, const QString& vehicleAddress, quint16 vehiclePort,
               const QString& replyAddress = "127.0.0.1");
    void stop();
    bool isListening() const;
    quint16 listenPort() const;
    bool isRegistered() const;
    int lastSystemId() const;
    quint64 receivedPackets() const;
    quint64 lostPackets() const;
    quint64 errorPackets() const;
    quint64 registrationsSent() const;
    QDateTime lastPacketTime() const;
    static constexpr int registrationIntervalMs = 1000;
    static constexpr int heartbeatIntervalMs = 1000;
public slots:
    void transmitCommand(int command, double param);
signals:
    // Каждый корректный пакет — для LinkMonitor.
    void packetReceived();
    void packetRejected(quint64 errors, const QString& reason);
    void packetsLost(quint64 count, quint64 total);
    void registered(quint8 systemId);
    void telemetryReceived(quint8 systemId, double latitude, double longitude, double altitude, double climbRate);
    void heartbeatReceived(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous);
    // Команда первой: сигнал напрямую подключается к CommandTracker::onAckReceived(int, int).
    void commandAckReceived(int command, int result, quint8 systemId);
    void errorOccurred(const QString& message);
private slots:
    void onReadyRead();
    void onTimer();
private:
    void processDatagram(const QByteArray& data);
    void sendRegistration();
    void sendMessage(quint8 msgid, const QByteArray& payload);
    QUdpSocket* m_udpSocket = nullptr;
    QTimer* m_timer = nullptr;
    QHostAddress m_vehicleAddress;
    quint16 m_vehiclePort = 0;
    QHostAddress m_replyAddress;
    QElapsedTimer m_silence;
    QDateTime m_lastPacketTime;
    QHash<quint8, quint16> m_lastSequence;
    quint16 m_sequence = 0;
    int m_lastSystemId = 0;
    bool m_registered = false;
    quint64 m_receivedPackets = 0;
    quint64 m_lostPackets = 0;
    quint64 m_errorPackets = 0;
    quint64 m_registrationsSent = 0;
};
