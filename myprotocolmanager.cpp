#include "myprotocolmanager.h"
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>

MyProtocolManager::MyProtocolManager(QObject* parent) : QObject(parent)
{
    m_timer = new QTimer(this);
    m_timer->setObjectName("registrationTimer");
    m_timer->setInterval(registrationIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &MyProtocolManager::onTimer);
}
bool MyProtocolManager::isListening() const { return m_udpSocket != nullptr; }
quint16 MyProtocolManager::listenPort() const { return m_udpSocket ? m_udpSocket->localPort() : 0; }
bool MyProtocolManager::isRegistered() const { return m_registered; }
int MyProtocolManager::lastSystemId() const { return m_lastSystemId; }
quint64 MyProtocolManager::receivedPackets() const { return m_receivedPackets; }
quint64 MyProtocolManager::lostPackets() const { return m_lostPackets; }
quint64 MyProtocolManager::errorPackets() const { return m_errorPackets; }
quint64 MyProtocolManager::registrationsSent() const { return m_registrationsSent; }
QDateTime MyProtocolManager::lastPacketTime() const { return m_lastPacketTime; }
bool MyProtocolManager::start(quint16 listenPort, const QString& vehicleAddress, quint16 vehiclePort,
                              const QString& replyAddress)
{
    stop();
    const QHostAddress vehicle(vehicleAddress);
    const QHostAddress reply(replyAddress);
    if (vehicle.isNull() || vehiclePort == 0) {
        emit errorOccurred(QString("Неверный адрес БПЛА: %1:%2").arg(vehicleAddress).arg(vehiclePort));
        return false;
    }
    // В CMD_REGISTRATION помещается только IPv4-адрес.
    if (reply.protocol() != QAbstractSocket::IPv4Protocol) {
        emit errorOccurred("Адрес НСУ для ответа должен быть IPv4: " + replyAddress);
        return false;
    }
    m_udpSocket = new QUdpSocket(this);
    // DontShareAddress: вторая НСУ на том же порту получит ошибку, а не половину пакетов.
    if (!m_udpSocket->bind(QHostAddress::AnyIPv4, listenPort, QUdpSocket::DontShareAddress)) {
        emit errorOccurred(QString("Не удалось открыть UDP-порт %1: %2").arg(listenPort).arg(m_udpSocket->errorString()));
        delete m_udpSocket;
        m_udpSocket = nullptr;
        return false;
    }
    connect(m_udpSocket, &QUdpSocket::readyRead, this, &MyProtocolManager::onReadyRead);
    m_vehicleAddress = vehicle;
    m_vehiclePort = vehiclePort;
    m_replyAddress = reply;
    m_timer->start();
    sendRegistration();
    return true;
}
void MyProtocolManager::stop()
{
    m_timer->stop();
    if (m_udpSocket) {
        m_udpSocket->close();
        m_udpSocket->deleteLater();
        m_udpSocket = nullptr;
    }
    m_registered = false;
    m_silence.invalidate();
    m_lastSequence.clear();
}
void MyProtocolManager::onTimer()
{
    // Пока от борта тишина, регистрация повторяется: перезапущенный эмулятор её забыл.
    if (!m_silence.isValid() || m_silence.elapsed() > registrationIntervalMs) sendRegistration();
    // GCS_HEARTBEAT — по нему борт понимает, что НСУ на связи (автономный RTL при потере).
    sendMessage(myproto::GCS_HEARTBEAT, QByteArray());
}
void MyProtocolManager::sendRegistration()
{
    RegistrationPayload registration;
    registration.address = m_replyAddress.toIPv4Address();
    registration.port = listenPort();
    sendMessage(myproto::CMD_REGISTRATION, MyProtocolParser::encode(registration));
    ++m_registrationsSent;
}
void MyProtocolManager::transmitCommand(int command, double param)
{
    if (!m_udpSocket) {
        emit errorOccurred("UDP-порт НСУ закрыт: " + MyProtocolParser::commandName(command) + " не отправлена");
        return;
    }
    CommandPayload payload;
    payload.command = static_cast<quint8>(command);
    payload.param = static_cast<float>(param);
    sendMessage(myproto::COMMAND, MyProtocolParser::encode(payload));
}
void MyProtocolManager::sendMessage(quint8 msgid, const QByteArray& payload)
{
    if (!m_udpSocket) return;
    ProtocolPacket packet;
    packet.seq = m_sequence++;
    packet.sysid = myproto::STATION_SYSID;
    packet.msgid = msgid;
    packet.payload = payload;
    // Успешный writeDatagram() — передача сетевому стеку, а не доставка: подтверждает только ACK.
    if (m_udpSocket->writeDatagram(MyProtocolParser::pack(packet), m_vehicleAddress, m_vehiclePort) == -1)
        emit errorOccurred("Ошибка отправки " + MyProtocolParser::messageName(msgid) + ": " + m_udpSocket->errorString());
}
void MyProtocolManager::onReadyRead()
{
    // Все ожидающие датаграммы за один вызов; сокет может закрыться в обработчике сигнала.
    while (m_udpSocket && m_udpSocket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_udpSocket->receiveDatagram();
        if (datagram.isValid()) processDatagram(datagram.data());
    }
}
void MyProtocolManager::processDatagram(const QByteArray& data)
{
    ProtocolPacket packet;
    QString error;
    if (!MyProtocolParser::parse(data, packet, &error)) {
        // Повреждённые данные не применяются; следующий корректный пакет обрабатывается как обычно.
        ++m_errorPackets;
        emit packetRejected(m_errorPackets, error);
        return;
    }
    ++m_receivedPackets;
    m_silence.start();
    m_lastPacketTime = QDateTime::currentDateTime();
    m_lastSystemId = packet.sysid;
    // Потери по 16-битному seq, отдельно для каждого отправителя.
    const auto last = m_lastSequence.constFind(packet.sysid);
    if (last != m_lastSequence.constEnd()) {
        const int lost = MyProtocolParser::lostBetween(*last, packet.seq);
        if (lost > 0) {
            m_lostPackets += static_cast<quint64>(lost);
            emit packetsLost(static_cast<quint64>(lost), m_lostPackets);
        }
    }
    m_lastSequence[packet.sysid] = packet.seq;
    emit packetReceived();
    switch (packet.msgid) {
    case myproto::TELEMETRY: {
        const TelemetryPayload telemetry = MyProtocolParser::decodeTelemetry(packet.payload);
        emit telemetryReceived(packet.sysid, telemetry.latitude, telemetry.longitude, telemetry.altitude, telemetry.climbRate);
        break;
    }
    case myproto::HEARTBEAT: {
        const HeartbeatPayload heartbeat = MyProtocolParser::decodeHeartbeat(packet.payload);
        emit heartbeatReceived(packet.sysid, heartbeat.boardMode, heartbeat.status & myproto::STATUS_SENSOR_FAILURE,
                               heartbeat.status & myproto::STATUS_AUTONOMOUS);
        break;
    }
    case myproto::COMMAND_ACK: {
        const CommandAckPayload ack = MyProtocolParser::decodeCommandAck(packet.payload);
        emit commandAckReceived(ack.command, ack.result, packet.sysid);
        break;
    }
    case myproto::REGISTRATION_ACK:
        m_registered = true;
        emit registered(packet.sysid);
        break;
    default:
        break;
    }
}
