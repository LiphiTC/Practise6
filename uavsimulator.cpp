#include "uavsimulator.h"
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>
#include <algorithm>
#include <cmath>

namespace {
constexpr double homeLatitude = 55.752220;
constexpr double homeLongitude = 37.615560;
constexpr double metersPerDegree = 111320.0;
constexpr double pi = 3.141592653589793;
constexpr double orbitRadius = 60.0;
constexpr double orbitSpeed = 6.0;
constexpr double climbRate = 5.0;
constexpr double landingRate = 3.0;
constexpr double returnSpeed = 5.0;
constexpr double airborneAltitude = 0.05;
constexpr double maxTakeoffAltitude = 500.0;
}

UavSimulator::UavSimulator(QObject* parent) : QObject(parent), m_random(QRandomGenerator::global()->generate())
{
    m_timer = new QTimer(this);
    m_timer->setObjectName("telemetryTimer");
    m_timer->setInterval(telemetryIntervalMs);
    connect(m_timer, &QTimer::timeout, this, &UavSimulator::onTick);
}
bool UavSimulator::isRunning() const { return m_udpSocket != nullptr; }
bool UavSimulator::isRegistered() const { return m_registered; }
void UavSimulator::setLocalPort(quint16 port) { m_localPort = port; }
quint16 UavSimulator::localPort() const { return m_udpSocket ? m_udpSocket->localPort() : m_localPort; }
void UavSimulator::setSystemId(quint8 systemId) { m_systemId = systemId; }
quint8 UavSimulator::systemId() const { return m_systemId; }
QString UavSimulator::stationAddress() const { return m_registered ? m_stationAddress.toString() : QString(); }
quint16 UavSimulator::stationPort() const { return m_registered ? m_stationPort : 0; }
double UavSimulator::altitude() const { return m_altitude; }
double UavSimulator::distanceFromHome() const { return std::hypot(m_north, m_east); }
int UavSimulator::boardMode() const { return m_boardMode; }
bool UavSimulator::isAutonomyEnabled() const { return m_autonomyEnabled; }
bool UavSimulator::isAutonomous() const { return m_autonomous; }
bool UavSimulator::hasGcsLink() const { return m_gcsLink; }
quint16 UavSimulator::sequence() const { return m_sequence; }
void UavSimulator::corruptCoordinates(int count) { m_badCoordinates = std::max(0, count); }
void UavSimulator::injectAltitudeJump() { m_altitudeJump = true; }
void UavSimulator::corruptNextPacket() { m_corruptNextPacket = true; }
void UavSimulator::dropNextPackets(int count) { m_dropPackets = std::max(0, count); }
void UavSimulator::setLinkBroken(bool broken) { m_linkBroken = broken; }
bool UavSimulator::isLinkBroken() const { return m_linkBroken; }
void UavSimulator::setAckProbability(int percent) { m_ackProbability = std::clamp(percent, 0, 100); }
int UavSimulator::ackProbability() const { return m_ackProbability; }
void UavSimulator::setRandomSeed(quint32 seed) { m_random.seed(seed); }
void UavSimulator::setSensorFailure(bool failed)
{
    if (m_sensorFailure == failed) return;
    m_sensorFailure = failed;
    sendHeartbeat();
}
bool UavSimulator::start()
{
    stop();
    m_udpSocket = new QUdpSocket(this);
    // Известный порт: на него НСУ присылает CMD_REGISTRATION и команды.
    if (!m_udpSocket->bind(QHostAddress::AnyIPv4, m_localPort, QUdpSocket::DontShareAddress)) {
        emit errorOccurred(QString("Эмулятор не открыл UDP-порт %1: %2").arg(m_localPort).arg(m_udpSocket->errorString()));
        delete m_udpSocket;
        m_udpSocket = nullptr;
        return false;
    }
    connect(m_udpSocket, &QUdpSocket::readyRead, this, &UavSimulator::onReadyRead);
    m_tick = 0;
    m_timer->start();
    emit runningChanged(true);
    return true;
}
void UavSimulator::stop()
{
    if (!m_udpSocket) return;
    m_timer->stop();
    m_udpSocket->close();
    m_udpSocket->deleteLater();
    m_udpSocket = nullptr;
    // Как перезагрузка радиомодема: адрес НСУ забыт, полёт и нумерация seq сохраняются.
    m_registered = false;
    m_gcsLink = false;
    emit runningChanged(false);
}
void UavSimulator::onTick()
{
    advance(telemetryIntervalMs / 1000.0);
    checkAutonomy();
    if (m_tick++ % 10 == 0) sendHeartbeat();
    sendTelemetry();
}
void UavSimulator::advance(double dt)
{
    m_climbRate = 0.0;
    switch (m_boardMode) {
    case myproto::TAKEOFF: {
        const double step = std::clamp(m_targetAltitude - m_altitude, 0.0, climbRate * dt);
        m_altitude += step;
        m_climbRate = step / dt;
        if (m_altitude >= m_targetAltitude - 0.01) setBoardMode(myproto::CRUISE);
        break;
    }
    case myproto::CRUISE:
        m_phase = std::fmod(m_phase + orbitSpeed / orbitRadius * dt, 2 * pi);
        m_north = m_orbitNorth + orbitRadius * std::sin(m_phase);
        m_east = m_orbitEast + orbitRadius * std::cos(m_phase);
        break;
    case myproto::RTL: {
        // Домой по прямой на прежней высоте, над домом — зависание.
        const double distance = std::hypot(m_north, m_east);
        const double step = returnSpeed * dt;
        if (distance <= step) {
            m_north = 0.0;
            m_east = 0.0;
        } else {
            m_north -= m_north / distance * step;
            m_east -= m_east / distance * step;
        }
        break;
    }
    case myproto::LAND: {
        const double step = std::min(landingRate * dt, m_altitude);
        m_altitude -= step;
        m_climbRate = -step / dt;
        if (m_altitude <= 0.0) {
            m_altitude = 0.0;
            setBoardMode(myproto::IDLE);
        }
        break;
    }
    default:
        break;
    }
}
void UavSimulator::checkAutonomy()
{
    if (!m_registered || !m_gcsContact.isValid()) return;
    if (m_gcsLink && m_gcsContact.elapsed() > autonomyTimeoutMs) {
        m_gcsLink = false;
        m_restoreAttempts = 0;
        m_lastAttempt.start();
        emit gcsLinkChanged(false);
        const bool flying = m_boardMode == myproto::TAKEOFF || m_boardMode == myproto::CRUISE || m_boardMode == myproto::RTL;
        if (m_autonomyEnabled && flying) {
            // Вариант 3 задания 3: без НСУ борт сам летит домой на прежней высоте.
            m_autonomous = true;
            emit autonomyChanged(true);
            setBoardMode(myproto::RTL);
        }
    }
    if (!m_gcsLink && m_autonomous && m_lastAttempt.elapsed() >= restoreAttemptMs) {
        // Попытка восстановить канал — внеочередной HEARTBEAT; при обрыве он не дойдёт.
        m_lastAttempt.start();
        sendHeartbeat();
        emit restoreAttempt(++m_restoreAttempts);
    }
}
void UavSimulator::setBoardMode(int boardMode)
{
    if (boardMode == m_boardMode) return;
    m_boardMode = boardMode;
    if (m_boardMode == myproto::CRUISE) {
        // Круг радиусом 60 м начинается из текущей точки, без скачка координат.
        m_orbitNorth = m_north;
        m_orbitEast = m_east - orbitRadius;
        m_phase = 0.0;
    }
    emit boardModeChanged(m_boardMode);
    // Смена режима сообщается сразу, не дожидаясь планового HEARTBEAT.
    sendHeartbeat();
}
void UavSimulator::sendTelemetry()
{
    if (!m_registered) return;
    TelemetryPayload telemetry;
    telemetry.latitude = homeLatitude + m_north / metersPerDegree;
    telemetry.longitude = homeLongitude + m_east / (metersPerDegree * std::cos(homeLatitude * pi / 180));
    telemetry.altitude = static_cast<float>(m_altitude);
    telemetry.climbRate = static_cast<float>(m_climbRate);
    if (m_badCoordinates > 0) {
        --m_badCoordinates;
        telemetry.latitude = badLatitude;
    }
    if (m_altitudeJump) {
        m_altitudeJump = false;
        telemetry.altitude = static_cast<float>(m_altitude + altitudeJump);
    }
    sendMessage(myproto::TELEMETRY, MyProtocolParser::encode(telemetry));
}
void UavSimulator::sendHeartbeat()
{
    HeartbeatPayload heartbeat;
    heartbeat.boardMode = static_cast<quint8>(m_boardMode);
    heartbeat.status = static_cast<quint8>((m_sensorFailure ? myproto::STATUS_SENSOR_FAILURE : 0)
                                           | (m_autonomous ? myproto::STATUS_AUTONOMOUS : 0));
    sendMessage(myproto::HEARTBEAT, MyProtocolParser::encode(heartbeat));
}
void UavSimulator::sendMessage(quint8 msgid, const QByteArray& payload)
{
    if (!m_udpSocket || !m_registered) return;
    ProtocolPacket packet;
    packet.seq = m_sequence++;
    packet.sysid = m_systemId;
    packet.msgid = msgid;
    packet.payload = payload;
    // Обрыв канала и пропуск: пакет «ушёл в эфир», номер seq израсходован — НСУ увидит разрыв.
    if (m_linkBroken) return;
    if (m_dropPackets > 0) {
        --m_dropPackets;
        return;
    }
    QByteArray datagram = MyProtocolParser::pack(packet);
    // Байт полезной нагрузки портится после расчёта CRC — как помеха в радиоканале.
    if (m_corruptNextPacket && !payload.isEmpty()) {
        datagram[myproto::HEADER_LEN] = static_cast<char>(static_cast<quint8>(datagram.at(myproto::HEADER_LEN)) ^ 0xFF);
        m_corruptNextPacket = false;
    }
    if (m_udpSocket->writeDatagram(datagram, m_stationAddress, m_stationPort) == -1)
        emit errorOccurred("Эмулятор: ошибка отправки — " + m_udpSocket->errorString());
}
void UavSimulator::onReadyRead()
{
    while (m_udpSocket && m_udpSocket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_udpSocket->receiveDatagram();
        // При обрыве канала до борта ничего не доходит.
        if (!datagram.isValid() || m_linkBroken) continue;
        ProtocolPacket packet;
        QString error;
        if (!MyProtocolParser::parse(datagram.data(), packet, &error)) {
            emit errorOccurred("Эмулятор: пакет НСУ отброшен — " + error);
            continue;
        }
        handlePacket(packet);
    }
}
void UavSimulator::handlePacket(const ProtocolPacket& packet)
{
    if (packet.msgid == myproto::CMD_REGISTRATION) {
        const RegistrationPayload registration = MyProtocolParser::decodeRegistration(packet.payload);
        if (registration.address == 0 || registration.port == 0) {
            emit errorOccurred("Эмулятор: CMD_REGISTRATION без адреса НСУ");
            return;
        }
        // Отвечать — на адрес из полезной нагрузки, а не на адрес отправителя датаграммы.
        const QHostAddress address(registration.address);
        const bool changed = !m_registered || address != m_stationAddress || registration.port != m_stationPort;
        m_stationAddress = address;
        m_stationPort = registration.port;
        if (!m_registered) m_gcsLink = true;
        m_registered = true;
        m_gcsContact.start();
        sendMessage(myproto::REGISTRATION_ACK, MyProtocolParser::encode(registration));
        if (changed) {
            emit registered(m_stationAddress.toString(), m_stationPort);
            sendHeartbeat();
        }
    }
    // Без регистрации борт не знает, куда отвечать: команды и GCS_HEARTBEAT игнорируются.
    if (!m_registered) return;
    m_gcsContact.start();
    if (!m_gcsLink) {
        m_gcsLink = true;
        emit gcsLinkChanged(true);
    }
    if (packet.msgid == myproto::COMMAND) handleCommand(MyProtocolParser::decodeCommand(packet.payload));
}
void UavSimulator::handleCommand(const CommandPayload& command)
{
    // «Потерянная в радиоканале» команда не выполняется и не подтверждается.
    if (static_cast<int>(m_random.bounded(100u)) >= m_ackProbability) {
        emit commandReceived(command.command, -1);
        return;
    }
    CommandAckPayload ack;
    ack.command = command.command;
    ack.result = execute(command);
    sendMessage(myproto::COMMAND_ACK, MyProtocolParser::encode(ack));
    emit commandReceived(ack.command, ack.result);
}
quint8 UavSimulator::execute(const CommandPayload& command)
{
    const bool airborne = m_altitude > airborneAltitude || m_boardMode == myproto::TAKEOFF;
    quint8 result = myproto::DENIED;
    switch (command.command) {
    case myproto::CMD_ARM:
        // С отказавшим сенсором борт не армируется.
        if ((m_boardMode == myproto::IDLE || m_boardMode == myproto::ARMED) && !m_sensorFailure) {
            setBoardMode(myproto::ARMED);
            result = myproto::ACCEPTED;
        }
        break;
    case myproto::CMD_TAKEOFF:
        if (m_boardMode == myproto::ARMED && !m_sensorFailure && command.param > 0 && command.param <= maxTakeoffAltitude) {
            m_targetAltitude = command.param;
            setBoardMode(myproto::TAKEOFF);
            result = myproto::ACCEPTED;
        } else if ((m_boardMode == myproto::TAKEOFF || m_boardMode == myproto::CRUISE) && command.param == m_targetAltitude) {
            // Повтор уже выполненной команды (потерялся COMMAND_ACK) подтверждается снова, как ARM в ARMED:
            // отказ заставил бы НСУ откатить режим, пока борт набирает высоту.
            result = myproto::ACCEPTED;
        }
        break;
    case myproto::CMD_LAND:
        // На земле посадка означает снятие с охраны.
        setBoardMode(airborne ? myproto::LAND : myproto::IDLE);
        result = myproto::ACCEPTED;
        break;
    case myproto::CMD_RETURN:
        if (airborne && m_boardMode != myproto::LAND) {
            setBoardMode(myproto::RTL);
            result = myproto::ACCEPTED;
        }
        break;
    case myproto::CMD_AUTONOMOUS:
        m_autonomyEnabled = true;
        result = myproto::ACCEPTED;
        break;
    default:
        result = myproto::UNSUPPORTED;
        break;
    }
    // Новая команда оператора: управление снова у НСУ.
    if (result == myproto::ACCEPTED && command.command != myproto::CMD_AUTONOMOUS && m_autonomous) {
        m_autonomous = false;
        emit autonomyChanged(false);
        sendHeartbeat();
    }
    return result;
}
