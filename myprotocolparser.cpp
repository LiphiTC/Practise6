#include "myprotocolparser.h"
#include <QDataStream>
#include <QIODevice>

namespace {
quint8 byteAt(const QByteArray& data, int index) { return static_cast<quint8>(data.at(index)); }
template<typename Fill> QByteArray write(Fill fill)
{
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    fill(stream);
    return bytes;
}
// Короткая полезная нагрузка дополняется нулями: разбор не читает за пределы буфера.
template<typename Fill> void read(QByteArray payload, int length, Fill fill)
{
    if (payload.size() < length) payload.append(QByteArray(length - payload.size(), '\0'));
    QDataStream stream(payload);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    fill(stream);
}
}

quint16 MyProtocolParser::crc16(const QByteArray& data, quint16 crc)
{
    for (const char value : data) {
        crc ^= static_cast<quint16>(static_cast<quint8>(value) << 8);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? static_cast<quint16>((crc << 1) ^ 0x1021) : static_cast<quint16>(crc << 1);
    }
    return crc;
}
quint16 MyProtocolParser::checksum(const QByteArray& datagram)
{
    return crc16(datagram.mid(myproto::HEADER_LEN), crc16(datagram.left(myproto::CHECKSUM_OFFSET)));
}
int MyProtocolParser::payloadLength(quint8 msgid)
{
    switch (msgid) {
    case myproto::HEARTBEAT: return 2;
    case myproto::TELEMETRY: return 24;
    case myproto::COMMAND: return 5;
    case myproto::COMMAND_ACK: return 2;
    case myproto::CMD_REGISTRATION: return 6;
    case myproto::REGISTRATION_ACK: return 6;
    case myproto::GCS_HEARTBEAT: return 0;
    }
    return -1;
}
int MyProtocolParser::lostBetween(quint16 previous, quint16 current)
{
    // Беззнаковая 16-битная разность сама учитывает переход 65535 → 0.
    const int gap = static_cast<quint16>(current - previous - 1);
    // Огромный разрыв — перезапуск отправителя или повтор пакета, а не потеря.
    return gap < maxCountedGap ? gap : 0;
}
QByteArray MyProtocolParser::pack(const ProtocolPacket& packet)
{
    const QByteArray payload = packet.payload.left(255);
    QByteArray data;
    data.append(static_cast<char>(myproto::MAGIC));
    data.append(static_cast<char>(packet.version));
    data.append(static_cast<char>(payload.size()));
    data.append(static_cast<char>(packet.seq & 0xFF));
    data.append(static_cast<char>(packet.seq >> 8));
    data.append(static_cast<char>(packet.sysid));
    data.append(static_cast<char>(packet.msgid));
    data.append(2, '\0');
    data.append(payload);
    const quint16 crc = checksum(data);
    data[myproto::CHECKSUM_OFFSET] = static_cast<char>(crc & 0xFF);
    data[myproto::CHECKSUM_OFFSET + 1] = static_cast<char>(crc >> 8);
    return data;
}
bool MyProtocolParser::isValid(const QByteArray& data) { return validationError(data).isEmpty(); }
QString MyProtocolParser::validationError(const QByteArray& data)
{
    if (data.size() < myproto::HEADER_LEN)
        return QString("Слишком короткий пакет: %1 байт, заголовок — %2").arg(data.size()).arg(myproto::HEADER_LEN);
    if (byteAt(data, 0) != myproto::MAGIC)
        return QString("Неверный маркер 0x%1 вместо 0x%2")
            .arg(byteAt(data, 0), 2, 16, QChar('0')).arg(myproto::MAGIC, 2, 16, QChar('0'));
    // Вариант 1 задания 4 не выбран: пакет другой версии отклоняется с причиной, а не разбирается.
    if (byteAt(data, 1) != myproto::VERSION)
        return QString("Неподдерживаемая версия протокола %1").arg(byteAt(data, 1));
    const int length = byteAt(data, 2);
    if (data.size() != myproto::HEADER_LEN + length)
        return QString("Длина датаграммы %1 байт не совпадает с полем len=%2").arg(data.size()).arg(length);
    // CRC проверяется до разбора msgid: повреждённый байт заголовка — тоже ошибка CRC.
    const quint16 received = static_cast<quint16>(byteAt(data, myproto::CHECKSUM_OFFSET)
                                                  | byteAt(data, myproto::CHECKSUM_OFFSET + 1) << 8);
    const quint16 expected = checksum(data);
    if (received != expected)
        return QString("Неверная контрольная сумма CRC-16: 0x%1 вместо 0x%2")
            .arg(received, 4, 16, QChar('0')).arg(expected, 4, 16, QChar('0'));
    const quint8 msgid = byteAt(data, 6);
    const int expectedLength = payloadLength(msgid);
    if (expectedLength < 0) return QString("Неизвестный тип сообщения msgid=%1").arg(msgid);
    if (length != expectedLength)
        return QString("Неверная длина полезной нагрузки %1: %2 байт вместо %3")
            .arg(messageName(msgid)).arg(length).arg(expectedLength);
    return {};
}
bool MyProtocolParser::parse(const QByteArray& data, ProtocolPacket& packet, QString* error)
{
    const QString reason = validationError(data);
    if (error) *error = reason;
    if (!reason.isEmpty()) return false;
    packet.version = byteAt(data, 1);
    packet.seq = static_cast<quint16>(byteAt(data, 3) | byteAt(data, 4) << 8);
    packet.sysid = byteAt(data, 5);
    packet.msgid = byteAt(data, 6);
    packet.payload = data.mid(myproto::HEADER_LEN);
    return true;
}

QByteArray MyProtocolParser::encode(const TelemetryPayload& message)
{
    return write([&](QDataStream& stream) {
        // Точность QDataStream общая для float и double, поэтому переключается явно.
        stream.setFloatingPointPrecision(QDataStream::DoublePrecision);
        stream << message.latitude << message.longitude;
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        stream << message.altitude << message.climbRate;
    });
}
QByteArray MyProtocolParser::encode(const HeartbeatPayload& message)
{
    return write([&](QDataStream& stream) { stream << message.boardMode << message.status; });
}
QByteArray MyProtocolParser::encode(const CommandPayload& message)
{
    return write([&](QDataStream& stream) { stream << message.command << message.param; });
}
QByteArray MyProtocolParser::encode(const CommandAckPayload& message)
{
    return write([&](QDataStream& stream) { stream << message.command << message.result; });
}
QByteArray MyProtocolParser::encode(const RegistrationPayload& message)
{
    return write([&](QDataStream& stream) { stream << message.address << message.port; });
}
TelemetryPayload MyProtocolParser::decodeTelemetry(const QByteArray& payload)
{
    TelemetryPayload message;
    read(payload, payloadLength(myproto::TELEMETRY), [&](QDataStream& stream) {
        stream.setFloatingPointPrecision(QDataStream::DoublePrecision);
        stream >> message.latitude >> message.longitude;
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        stream >> message.altitude >> message.climbRate;
    });
    return message;
}
HeartbeatPayload MyProtocolParser::decodeHeartbeat(const QByteArray& payload)
{
    HeartbeatPayload message;
    read(payload, payloadLength(myproto::HEARTBEAT), [&](QDataStream& stream) {
        stream >> message.boardMode >> message.status;
    });
    return message;
}
CommandPayload MyProtocolParser::decodeCommand(const QByteArray& payload)
{
    CommandPayload message;
    read(payload, payloadLength(myproto::COMMAND), [&](QDataStream& stream) { stream >> message.command >> message.param; });
    return message;
}
CommandAckPayload MyProtocolParser::decodeCommandAck(const QByteArray& payload)
{
    CommandAckPayload message;
    read(payload, payloadLength(myproto::COMMAND_ACK), [&](QDataStream& stream) {
        stream >> message.command >> message.result;
    });
    return message;
}
RegistrationPayload MyProtocolParser::decodeRegistration(const QByteArray& payload)
{
    RegistrationPayload message;
    read(payload, payloadLength(myproto::CMD_REGISTRATION), [&](QDataStream& stream) {
        stream >> message.address >> message.port;
    });
    return message;
}

QString MyProtocolParser::messageName(int msgid)
{
    switch (msgid) {
    case myproto::HEARTBEAT: return "HEARTBEAT";
    case myproto::TELEMETRY: return "TELEMETRY";
    case myproto::COMMAND: return "COMMAND";
    case myproto::COMMAND_ACK: return "COMMAND_ACK";
    case myproto::CMD_REGISTRATION: return "CMD_REGISTRATION";
    case myproto::REGISTRATION_ACK: return "REGISTRATION_ACK";
    case myproto::GCS_HEARTBEAT: return "GCS_HEARTBEAT";
    }
    return QString("MSG %1").arg(msgid);
}
QString MyProtocolParser::commandName(int command)
{
    switch (command) {
    case myproto::CMD_ARM: return "CMD_ARM";
    case myproto::CMD_TAKEOFF: return "CMD_TAKEOFF";
    case myproto::CMD_LAND: return "CMD_LAND";
    case myproto::CMD_RETURN: return "CMD_RETURN";
    case myproto::CMD_AUTONOMOUS: return "CMD_AUTONOMOUS";
    }
    return QString("CMD %1").arg(command);
}
QString MyProtocolParser::resultName(int result)
{
    switch (result) {
    case myproto::ACCEPTED: return "ACCEPTED";
    case myproto::DENIED: return "DENIED";
    case myproto::UNSUPPORTED: return "UNSUPPORTED";
    }
    return QString("RESULT %1").arg(result);
}
QString MyProtocolParser::resultText(int result)
{
    switch (result) {
    case myproto::ACCEPTED: return "Команда принята";
    case myproto::DENIED: return "Команда отклонена";
    case myproto::UNSUPPORTED: return "Команда не поддерживается";
    }
    return "Неизвестный результат";
}
QString MyProtocolParser::boardModeName(int boardMode)
{
    static const char* names[] = {"IDLE", "ARMED", "TAKEOFF", "CRUISE", "RTL", "LAND"};
    return boardMode >= 0 && boardMode < 6 ? names[boardMode] : QString("—");
}
