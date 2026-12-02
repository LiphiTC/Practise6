#pragma once

#include "myprotocolparser.h"
#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QRandomGenerator>

class QTimer;
class QUdpSocket;

// Эмулятор БПЛА на MyProtocol: TELEMETRY 10 Гц, HEARTBEAT 1 Гц, ответы COMMAND_ACK.
// Адрес НСУ эмулятору неизвестен: передача начинается только после CMD_REGISTRATION.
// Используется и окном НСУ, и отдельным приложением Practical_06_UavEmulator.
class UavSimulator : public QObject {
    Q_OBJECT
public:
    explicit UavSimulator(QObject* parent = nullptr);
    // Порт 0 — любой свободный. Повторный start() продолжает прежний полёт, но регистрацию забывает.
    bool start();
    void stop();
    bool isRunning() const;
    bool isRegistered() const;
    void setLocalPort(quint16 port);
    quint16 localPort() const;
    void setSystemId(quint8 systemId);
    quint8 systemId() const;
    QString stationAddress() const;
    quint16 stationPort() const;
    double altitude() const;
    double distanceFromHome() const;
    int boardMode() const;
    bool isAutonomyEnabled() const;
    bool isAutonomous() const;
    bool hasGcsLink() const;
    // Номер seq следующего пакета: расходуется только после регистрации, stop() его не сбрасывает.
    quint16 sequence() const;
    // Имитация отказов.
    void corruptCoordinates(int count);
    void injectAltitudeJump();
    void corruptNextPacket();
    void dropNextPackets(int count);
    void setSensorFailure(bool failed);
    void setLinkBroken(bool broken);
    bool isLinkBroken() const;
    // Вероятность ответа на команду, %: остальные команды «теряются в радиоканале».
    void setAckProbability(int percent);
    int ackProbability() const;
    void setRandomSeed(quint32 seed);
    static constexpr int telemetryIntervalMs = 100;
    static constexpr int autonomyTimeoutMs = 3000;
    static constexpr int restoreAttemptMs = 2000;
    static constexpr double badLatitude = 999.0;
    static constexpr double altitudeJump = 800.0;
signals:
    void runningChanged(bool running);
    void registered(const QString& address, quint16 port);
    // result = -1: команда «потеряна», не выполнена и не подтверждена.
    void commandReceived(int command, int result);
    void boardModeChanged(int boardMode);
    void gcsLinkChanged(bool connected);
    void autonomyChanged(bool autonomous);
    void restoreAttempt(int attempt);
    void errorOccurred(const QString& message);
private slots:
    void onReadyRead();
    void onTick();
private:
    void advance(double dt);
    void checkAutonomy();
    void setBoardMode(int boardMode);
    void sendTelemetry();
    void sendHeartbeat();
    void sendMessage(quint8 msgid, const QByteArray& payload);
    void handlePacket(const ProtocolPacket& packet);
    void handleCommand(const CommandPayload& command);
    quint8 execute(const CommandPayload& command);
    QUdpSocket* m_udpSocket = nullptr;
    QTimer* m_timer = nullptr;
    QRandomGenerator m_random;
    QHostAddress m_stationAddress;
    quint16 m_stationPort = 0;
    quint16 m_localPort = 14551;
    quint8 m_systemId = 1;
    quint16 m_sequence = 0;
    bool m_registered = false;
    int m_boardMode = myproto::IDLE;
    double m_altitude = 0.0;
    double m_targetAltitude = 0.0;
    double m_climbRate = 0.0;
    double m_north = 0.0;
    double m_east = 0.0;
    double m_orbitNorth = 0.0;
    double m_orbitEast = 0.0;
    double m_phase = 0.0;
    int m_tick = 0;
    int m_badCoordinates = 0;
    bool m_altitudeJump = false;
    bool m_corruptNextPacket = false;
    int m_dropPackets = 0;
    bool m_sensorFailure = false;
    bool m_linkBroken = false;
    int m_ackProbability = 100;
    bool m_autonomyEnabled = false;
    bool m_autonomous = false;
    bool m_gcsLink = false;
    QElapsedTimer m_gcsContact;
    QElapsedTimer m_lastAttempt;
    int m_restoreAttempts = 0;
};
