#pragma once

#include "protocolheader.h"
#include <QByteArray>
#include <QString>

struct ProtocolPacket {
    quint8 version = myproto::VERSION;
    quint16 seq = 0;
    quint8 sysid = 0;
    quint8 msgid = 0;
    QByteArray payload;
};
// double для координат: в пакет помещается и заведомо неверная широта 999.0.
struct TelemetryPayload {
    double latitude = 0.0;
    double longitude = 0.0;
    float altitude = 0.0f;
    float climbRate = 0.0f;
};
struct HeartbeatPayload {
    quint8 boardMode = myproto::IDLE;
    quint8 status = 0;
};
struct CommandPayload {
    quint8 command = 0;
    float param = 0.0f;
};
struct CommandAckPayload {
    quint8 command = 0;
    quint8 result = myproto::ACCEPTED;
};
// CMD_REGISTRATION и REGISTRATION_ACK: IPv4-адрес и порт НСУ.
struct RegistrationPayload {
    quint32 address = 0;
    quint16 port = 0;
};

// Сборка и проверка кадров MyProtocol. Общий код эмулятора и НСУ, без сокетов.
class MyProtocolParser {
public:
    // CRC-16/CCITT-FALSE: полином 0x1021, начальное значение 0xFFFF, без отражения.
    static quint16 crc16(const QByteArray& data, quint16 crc = 0xFFFF);
    // Контрольная сумма готового кадра: заголовок без поля checksum + полезная нагрузка.
    static quint16 checksum(const QByteArray& datagram);
    static QByteArray pack(const ProtocolPacket& packet);
    static bool isValid(const QByteArray& data);
    // Пустая строка — пакет корректен, иначе причина отказа.
    static QString validationError(const QByteArray& data);
    static bool parse(const QByteArray& data, ProtocolPacket& packet, QString* error = nullptr);
    // Ожидаемая длина полезной нагрузки, -1 — неизвестный msgid.
    static int payloadLength(quint8 msgid);
    // Сколько пакетов пропущено между двумя 16-битными seq; после 65535 идёт 0.
    static int lostBetween(quint16 previous, quint16 current);
    static constexpr int maxCountedGap = 1000;

    static QByteArray encode(const TelemetryPayload& message);
    static QByteArray encode(const HeartbeatPayload& message);
    static QByteArray encode(const CommandPayload& message);
    static QByteArray encode(const CommandAckPayload& message);
    static QByteArray encode(const RegistrationPayload& message);
    static TelemetryPayload decodeTelemetry(const QByteArray& payload);
    static HeartbeatPayload decodeHeartbeat(const QByteArray& payload);
    static CommandPayload decodeCommand(const QByteArray& payload);
    static CommandAckPayload decodeCommandAck(const QByteArray& payload);
    static RegistrationPayload decodeRegistration(const QByteArray& payload);

    static QString messageName(int msgid);
    static QString commandName(int command);
    static QString resultName(int result);
    static QString resultText(int result);
    static QString boardModeName(int boardMode);
};
