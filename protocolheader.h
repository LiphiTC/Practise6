#pragma once

#include <QtGlobal>

// Заголовок учебного протокола MyProtocol (задание 4). Структура описывает формат кадра,
// но в сеть пишется по полям в little-endian: memcpy упакованной структуры зависел бы
// от порядка байтов процессора.
#pragma pack(push, 1)
struct ProtocolHeader {
    quint8 magic;      // 0xA6 — маркер MyProtocol
    quint8 version;    // версия протокола
    quint8 len;        // длина полезной нагрузки
    quint16 seq;       // порядковый номер, 16 бит
    quint8 sysid;      // отправитель
    quint8 msgid;      // тип сообщения
    quint16 checksum;  // CRC-16/CCITT-FALSE
};
#pragma pack(pop)
static_assert(sizeof(ProtocolHeader) == 9, "MyProtocol header is 9 bytes");

namespace myproto {
constexpr quint8 MAGIC = 0xA6;
constexpr quint8 VERSION = 1;
constexpr int HEADER_LEN = static_cast<int>(sizeof(ProtocolHeader));
// Смещение поля checksum: CRC считается по заголовку без него и по полезной нагрузке.
constexpr int CHECKSUM_OFFSET = 7;
// НСУ, как в MAVLink, имеет sysid 255.
constexpr quint8 STATION_SYSID = 255;
enum MessageId : quint8 {
    HEARTBEAT = 1,         // борт → НСУ, 1 Гц: режим и флаги состояния
    TELEMETRY = 2,         // борт → НСУ, 10 Гц: координаты и высота
    COMMAND = 3,           // НСУ → борт
    COMMAND_ACK = 4,       // борт → НСУ
    CMD_REGISTRATION = 5,  // НСУ → борт: адрес и порт для ответов (вариант 3)
    REGISTRATION_ACK = 6,  // борт → НСУ
    GCS_HEARTBEAT = 7      // НСУ → борт, 1 Гц: борт узнаёт о потере связи
};
enum Command : quint8 {
    CMD_ARM = 1,
    CMD_TAKEOFF = 2,
    CMD_LAND = 3,
    CMD_RETURN = 4,
    CMD_AUTONOMOUS = 5     // разрешить RTL при потере связи (вариант 3 задания 3)
};
enum Result : quint8 {
    ACCEPTED = 0,
    DENIED = 1,
    UNSUPPORTED = 2
};
enum BoardMode : quint8 {
    IDLE = 0,
    ARMED = 1,
    TAKEOFF = 2,
    CRUISE = 3,
    RTL = 4,
    LAND = 5
};
enum StatusFlag : quint8 {
    STATUS_SENSOR_FAILURE = 0x01,
    STATUS_AUTONOMOUS = 0x02
};
}
