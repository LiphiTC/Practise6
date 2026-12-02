#include "commandtracker.h"
#include "flightstatemachine.h"
#include "linkmonitor.h"
#include "myprotocolmanager.h"
#include "myprotocolparser.h"
#include "telemetrymodel.h"
#include "telemetryvalidator.h"
#include "uavsimulator.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QNetworkDatagram>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QUdpSocket>
#include <cmath>
#include <limits>

namespace {
void check(bool condition, const char* message) { if (!condition) qFatal("FAILED: %s", message); }
QByteArray frame(quint16 seq, quint8 msgid, const QByteArray& payload, quint8 sysid = 1)
{
    ProtocolPacket packet;
    packet.seq = seq;
    packet.sysid = sysid;
    packet.msgid = msgid;
    packet.payload = payload;
    return MyProtocolParser::pack(packet);
}
quint8 byteAt(const QByteArray& data, int index) { return static_cast<quint8>(data.at(index)); }
// Приводит новый автомат в нужный режим только разрешёнными переходами; каждую команду борт подтвердил.
void driveTo(FlightStateMachine& machine, FlightMode mode)
{
    auto request = [&](FlightMode next) {
        machine.requestTransition(next);
        machine.onCommandConfirmed(FlightStateMachine::commandFor(next));
    };
    if (mode == FlightMode::Idle) return;
    request(FlightMode::Armed);
    if (mode == FlightMode::Fault) machine.onFault("отказ для теста");
    if (mode == FlightMode::Armed || mode == FlightMode::Fault) return;
    request(FlightMode::Takeoff);
    if (mode == FlightMode::Takeoff) return;
    machine.onBoardMode(myproto::CRUISE);
    if (mode == FlightMode::Return) request(FlightMode::Return);
    if (mode == FlightMode::Land) request(FlightMode::Land);
}
FlightMode modeAt(const QSignalSpy& spy, int index) { return spy.at(index).at(0).value<FlightMode>(); }
LinkState linkAt(const QSignalSpy& spy, int index) { return spy.at(index).at(0).value<LinkState>(); }
}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    using Parser = MyProtocolParser;

    // ---- Задание 4: заголовок, CRC-16, разбор и отказы парсера ----
    check(sizeof(ProtocolHeader) == 9 && myproto::HEADER_LEN == 9, "ProtocolHeader is packed to 9 bytes");
    check(Parser::crc16("123456789") == 0x29B1, "CRC-16/CCITT-FALSE check value 0x29B1");
    HeartbeatPayload heartbeat;
    heartbeat.boardMode = myproto::CRUISE;
    heartbeat.status = myproto::STATUS_AUTONOMOUS;
    const QByteArray heartbeatFrame = frame(0x1234, myproto::HEARTBEAT, Parser::encode(heartbeat));
    // Эталон посчитан независимой реализацией CRC на Python: обе стороны обязаны получить одно значение.
    check(heartbeatFrame == QByteArray::fromHex("a6010234120101e5200302"), "HEARTBEAT frame bytes and CRC 0x20E5");
    check(Parser::checksum(heartbeatFrame) == 0x20E5, "checksum skips its own field");
    ProtocolPacket packet;
    QString error;
    check(Parser::parse(heartbeatFrame, packet, &error) && error.isEmpty() && packet.seq == 0x1234 && packet.sysid == 1
        && packet.msgid == myproto::HEARTBEAT && packet.version == 1, "parse HEARTBEAT header");
    const HeartbeatPayload decodedHeartbeat = Parser::decodeHeartbeat(packet.payload);
    check(decodedHeartbeat.boardMode == myproto::CRUISE && decodedHeartbeat.status == myproto::STATUS_AUTONOMOUS,
        "HEARTBEAT roundtrip");
    TelemetryPayload telemetry;
    telemetry.latitude = 55.75222;
    telemetry.longitude = 37.61556;
    telemetry.altitude = 42.5f;
    telemetry.climbRate = -1.5f;
    const QByteArray telemetryFrame = frame(0xFFFF, myproto::TELEMETRY, Parser::encode(telemetry));
    check(telemetryFrame.size() == 9 + 24 && byteAt(telemetryFrame, 2) == 24 && Parser::checksum(telemetryFrame) == 0x092D,
        "TELEMETRY: 24-byte payload, CRC equals the Python reference");
    check(Parser::parse(telemetryFrame, packet) && packet.seq == 0xFFFF, "parse TELEMETRY");
    const TelemetryPayload decodedTelemetry = Parser::decodeTelemetry(packet.payload);
    check(decodedTelemetry.latitude == 55.75222 && decodedTelemetry.longitude == 37.61556
        && decodedTelemetry.altitude == 42.5f && decodedTelemetry.climbRate == -1.5f, "TELEMETRY roundtrip");
    telemetry.latitude = UavSimulator::badLatitude;
    check(Parser::parse(frame(1, myproto::TELEMETRY, Parser::encode(telemetry)), packet)
        && Parser::decodeTelemetry(packet.payload).latitude == 999.0, "latitude 999.0 fits into the packet");
    CommandPayload command;
    command.command = myproto::CMD_TAKEOFF;
    command.param = 30.0f;
    check(Parser::parse(frame(2, myproto::COMMAND, Parser::encode(command), 255), packet) && packet.sysid == 255,
        "parse COMMAND");
    const CommandPayload decodedCommand = Parser::decodeCommand(packet.payload);
    check(decodedCommand.command == myproto::CMD_TAKEOFF && decodedCommand.param == 30.0f, "COMMAND roundtrip");
    CommandAckPayload ack;
    ack.command = myproto::CMD_TAKEOFF;
    ack.result = myproto::DENIED;
    check(Parser::parse(frame(3, myproto::COMMAND_ACK, Parser::encode(ack)), packet), "parse COMMAND_ACK");
    check(Parser::decodeCommandAck(packet.payload).command == myproto::CMD_TAKEOFF
        && Parser::decodeCommandAck(packet.payload).result == myproto::DENIED, "COMMAND_ACK roundtrip");
    RegistrationPayload registration;
    registration.address = QHostAddress("127.0.0.1").toIPv4Address();
    registration.port = 14540;
    for (const quint8 msgid : {myproto::CMD_REGISTRATION, myproto::REGISTRATION_ACK}) {
        check(Parser::parse(frame(4, msgid, Parser::encode(registration), 255), packet), "parse registration");
        const RegistrationPayload decoded = Parser::decodeRegistration(packet.payload);
        check(QHostAddress(decoded.address).toString() == "127.0.0.1" && decoded.port == 14540, "registration roundtrip");
    }
    check(Parser::parse(frame(5, myproto::GCS_HEARTBEAT, QByteArray(), 255), packet) && packet.payload.isEmpty(),
        "GCS_HEARTBEAT has an empty payload");

    check(Parser::validationError(heartbeatFrame.left(8)).contains("короткий"), "short packet rejected");
    QByteArray badMagic = heartbeatFrame;
    badMagic[0] = static_cast<char>(0xFD);
    check(Parser::validationError(badMagic).contains("маркер 0xfd"), "foreign marker rejected");
    // Пакет версии 2 с дополнительным полем: парсер версии 1 корректно отказывается, а не «падает».
    ProtocolPacket version2;
    version2.version = 2;
    version2.msgid = myproto::TELEMETRY;
    version2.payload = Parser::encode(telemetry) + QByteArray(4, '\x7f');
    check(Parser::validationError(Parser::pack(version2)) == "Неподдерживаемая версия протокола 2", "version 2 refused");
    check(Parser::validationError(telemetryFrame.left(telemetryFrame.size() - 1)).contains("len=24"), "truncated datagram");
    check(Parser::validationError(telemetryFrame + QByteArray(1, '\0')).contains("не совпадает"), "extra byte rejected");
    check(Parser::validationError(frame(6, 99, QByteArray(3, '\1'))) == "Неизвестный тип сообщения msgid=99", "unknown msgid");
    check(Parser::validationError(frame(7, myproto::TELEMETRY, QByteArray(23, '\0'))).contains("23 байт вместо 24"),
        "wrong payload size for msgid");
    QByteArray flippedPayload = telemetryFrame;
    flippedPayload[myproto::HEADER_LEN] = static_cast<char>(byteAt(flippedPayload, myproto::HEADER_LEN) ^ 0xFF);
    check(Parser::validationError(flippedPayload).startsWith("Неверная контрольная сумма CRC-16"), "payload byte fails CRC");
    QByteArray flippedSeq = heartbeatFrame;
    flippedSeq[3] = static_cast<char>(byteAt(flippedSeq, 3) ^ 0x01);
    check(!Parser::isValid(flippedSeq) && Parser::validationError(flippedSeq).contains("CRC-16"), "header bit fails CRC");
    // 16-битный seq: после 65535 идёт 0, после 10 пришёл 13 — потеряны 11 и 12.
    check(Parser::lostBetween(10, 11) == 0 && Parser::lostBetween(10, 13) == 2 && Parser::lostBetween(10, 14) == 3,
        "2 and 3 lost in a row");
    check(Parser::lostBetween(65535, 0) == 0 && Parser::lostBetween(65534, 1) == 2 && Parser::lostBetween(65535, 3) == 3,
        "16-bit wrap-around");
    check(Parser::lostBetween(5, 5) == 0 && Parser::lostBetween(100, 50) == 0 && Parser::lostBetween(0, 30000) == 0,
        "duplicates, reordering and restarts are not losses");
    check(Parser::messageName(myproto::CMD_REGISTRATION) == "CMD_REGISTRATION" && Parser::commandName(2) == "CMD_TAKEOFF"
        && Parser::resultText(myproto::DENIED) == "Команда отклонена" && Parser::boardModeName(4) == "RTL", "names");

    // ---- Задание 1: таблица переходов 7×7 ровно как в PDF ----
    const FlightMode modes[] = {FlightMode::Idle, FlightMode::Armed, FlightMode::Takeoff, FlightMode::Cruise,
                                FlightMode::Return, FlightMode::Land, FlightMode::Fault};
    const bool table[7][7] = {
        // Idle Armed Takeoff Cruise Return Land Fault
        {false, true, false, false, false, false, false},   // Idle
        {false, false, true, false, false, false, true},    // Armed
        {false, false, false, true, false, false, true},    // Takeoff
        {false, false, false, false, true, true, true},     // Cruise
        {false, false, false, false, false, true, false},   // Return
        {true, false, false, false, false, false, false},   // Land
        {false, false, false, false, false, true, false},   // Fault
    };
    int allowedCount = 0;
    for (int from = 0; from < 7; ++from) {
        for (int to = 0; to < 7; ++to) {
            FlightStateMachine machine;
            driveTo(machine, modes[from]);
            check(machine.mode() == modes[from], "machine driven to the source mode");
            QSignalSpy rejected(&machine, &FlightStateMachine::transitionRejected);
            QSignalSpy changed(&machine, &FlightStateMachine::modeChanged);
            const bool accepted = machine.requestTransition(modes[to], true, true);
            check(accepted == table[from][to], "transition matches the PDF table");
            check(machine.mode() == (accepted ? modes[to] : modes[from]), "mode follows the decision");
            check(changed.size() == (accepted ? 1 : 0) && rejected.size() == (accepted ? 0 : 1), "one signal per decision");
            if (!accepted) {
                const QString expected = QString("Переход %1 → %2 запрещён")
                    .arg(FlightStateMachine::modeName(modes[from]), FlightStateMachine::modeName(modes[to]));
                check(rejected.last()[2].toString() == expected && rejected.last()[0].value<FlightMode>() == modes[from]
                    && rejected.last()[1].value<FlightMode>() == modes[to], "rejection names both modes");
            }
            allowedCount += accepted ? 1 : 0;
        }
    }
    check(allowedCount == 11, "exactly 11 allowed transitions");
    check(FlightStateMachine::operatorTargets(FlightMode::Fault) == QList<FlightMode>{FlightMode::Land}
        && FlightStateMachine::operatorTargets(FlightMode::Idle) == QList<FlightMode>{FlightMode::Armed}
        && FlightStateMachine::operatorTargets(FlightMode::Cruise) == (QList<FlightMode>{FlightMode::Return, FlightMode::Land}),
        "operator targets come from the table");

    // Вариант 1: предварительные условия взлёта.
    {
        FlightStateMachine machine;
        QSignalSpy rejected(&machine, &FlightStateMachine::transitionRejected);
        machine.requestTransition(FlightMode::Takeoff, true, true);
        check(rejected.last()[2].toString() == "Переход Idle → Takeoff запрещён", "takeoff from Idle rejected");
        machine.requestTransition(FlightMode::Armed);
        // Второй шаг — только после ответа на первый: иначе при отказе обоих автомат вернулся бы в Armed с IDLE-бортом.
        check(!machine.requestTransition(FlightMode::Takeoff, true, true)
            && rejected.last()[2].toString() == "Переход Armed → Takeoff запрещён: ожидается подтверждение CMD_ARM"
            && machine.mode() == FlightMode::Armed && machine.pendingCommand() == myproto::CMD_ARM,
            "no second operator step before the first is confirmed");
        machine.onCommandConfirmed(myproto::CMD_ARM);
        check(!machine.requestTransition(FlightMode::Takeoff, false, true)
            && rejected.last()[2].toString() == "Переход Armed → Takeoff запрещён: нет связи", "takeoff needs link");
        check(!machine.requestTransition(FlightMode::Takeoff, true, false)
            && rejected.last()[2].toString() == "Переход Armed → Takeoff запрещён: навигация недостоверна", "takeoff needs nav");
        check(!machine.requestTransition(FlightMode::Takeoff, false, false)
            && rejected.last()[2].toString().endsWith("нет связи, навигация недостоверна"), "both preconditions listed");
        check(machine.mode() == FlightMode::Armed && machine.requestTransition(FlightMode::Takeoff, true, true)
            && machine.pendingCommand() == myproto::CMD_TAKEOFF, "takeoff with link and navigation");
    }
    // Откат неподтверждённой команды и автоматические переходы.
    {
        FlightStateMachine machine;
        QSignalSpy reverted(&machine, &FlightStateMachine::transitionReverted);
        QSignalSpy changed(&machine, &FlightStateMachine::modeChanged);
        QSignalSpy accepted(&machine, &FlightStateMachine::transitionAccepted);
        machine.requestTransition(FlightMode::Armed);
        machine.onCommandAcknowledged(myproto::CMD_ARM, true, "Команда принята");
        check(machine.mode() == FlightMode::Armed && !machine.hasPendingCommand(), "ARM confirmed");
        machine.requestTransition(FlightMode::Takeoff);
        machine.onCommandFailed(myproto::CMD_LAND, "чужая команда");
        check(machine.mode() == FlightMode::Takeoff && machine.hasPendingCommand(), "failure of another command ignored");
        machine.onCommandFailed(myproto::CMD_TAKEOFF, "Подтверждение не получено");
        check(machine.mode() == FlightMode::Armed && reverted.size() == 1 && modeAt(changed, changed.size() - 1) == FlightMode::Armed
            && reverted.last()[0].value<FlightMode>() == FlightMode::Takeoff
            && reverted.last()[2].toString() == "Подтверждение не получено", "unconfirmed takeoff returns to Armed");
        machine.requestTransition(FlightMode::Takeoff);
        machine.onFault("Отказ сенсора");
        machine.onCommandFailed(myproto::CMD_TAKEOFF, "Подтверждение не получено");
        check(machine.mode() == FlightMode::Fault && reverted.size() == 1, "fault is not undone by a late timeout");
        check(accepted.last()[2].toString() == "Отказ сенсора", "automatic transition keeps its cause");
        // Шаг 3 задания 1: из Fault «Взлёт» отклоняется, «Посадка» принимается.
        QSignalSpy rejected(&machine, &FlightStateMachine::transitionRejected);
        check(!machine.requestTransition(FlightMode::Takeoff) && rejected.last()[2].toString() == "Переход Fault → Takeoff запрещён",
            "takeoff from Fault rejected");
        check(machine.requestTransition(FlightMode::Land) && machine.mode() == FlightMode::Land, "landing from Fault accepted");
        machine.onBoardMode(myproto::ARMED);
        check(machine.mode() == FlightMode::Land, "board ARMED does not finish landing");
        machine.onBoardMode(myproto::IDLE);
        check(machine.mode() == FlightMode::Idle && !machine.hasPendingCommand(), "board IDLE finishes landing");
        machine.onFault("Отказ сенсора");
        check(machine.mode() == FlightMode::Idle && rejected.last()[2].toString() == "Переход Idle → Fault запрещён (Отказ сенсора)",
            "Idle → Fault is not in the PDF table");
        machine.requestTransition(FlightMode::Armed);
        machine.onCommandAcknowledged(myproto::CMD_ARM, false, "Команда отклонена");
        check(machine.mode() == FlightMode::Idle && reverted.last()[2].toString() == "Команда отклонена", "DENIED ARM reverts");
        machine.requestTransition(FlightMode::Armed);
        machine.onCommandConfirmed(myproto::CMD_ARM);
        machine.onBoardMode(myproto::ARMED);
        machine.requestTransition(FlightMode::Takeoff);
        machine.onBoardMode(myproto::TAKEOFF);
        check(machine.mode() == FlightMode::Takeoff, "board still climbing");
        machine.onBoardMode(myproto::CRUISE);
        check(machine.mode() == FlightMode::Cruise && !machine.hasPendingCommand(), "board CRUISE completes takeoff");
        machine.onBoardMode(myproto::RTL);
        check(machine.mode() == FlightMode::Return, "autonomous RTL of the board → Return");
        // Посадка, когда борт уже на земле: HEARTBEAT о смене не придёт, завершает её подтверждение команды.
        FlightStateMachine ground;
        driveTo(ground, FlightMode::Fault);
        ground.onBoardMode(myproto::IDLE);
        check(ground.requestTransition(FlightMode::Land) && ground.mode() == FlightMode::Land, "Fault → Land");
        ground.onCommandConfirmed(myproto::CMD_LAND);
        check(ground.mode() == FlightMode::Idle && !ground.hasPendingCommand(), "confirmed landing of an IDLE board → Idle");
    }
    // Автомат догоняет борт разрешёнными шагами, если HEARTBEAT или COMMAND_ACK потерялись.
    {
        // Автономный RTL начался ещё при наборе высоты (обрыв канала во время взлёта).
        FlightStateMachine climbing;
        driveTo(climbing, FlightMode::Takeoff);
        QSignalSpy accepted(&climbing, &FlightStateMachine::transitionAccepted);
        QSignalSpy rejected(&climbing, &FlightStateMachine::transitionRejected);
        climbing.onBoardMode(myproto::RTL);
        check(climbing.mode() == FlightMode::Return && accepted.size() == 2 && rejected.isEmpty()
            && accepted.at(0)[2].toString() == "борт прекратил набор высоты (RTL)" && modeAt(accepted, 0) == FlightMode::Takeoff
            && accepted.at(1)[2].toString() == "борт выполняет RTL", "board RTL during the climb → Takeoff → Cruise → Return");
        check(climbing.requestTransition(FlightMode::Land), "after it the operator can land");
        // CMD_TAKEOFF выполнен, но все COMMAND_ACK потеряны: откат в Armed и сразу снова Takeoff по HEARTBEAT.
        FlightStateMachine lostAck;
        driveTo(lostAck, FlightMode::Armed);
        QSignalSpy reverted(&lostAck, &FlightStateMachine::transitionReverted);
        QSignalSpy followed(&lostAck, &FlightStateMachine::transitionAccepted);
        lostAck.requestTransition(FlightMode::Takeoff);
        lostAck.onBoardMode(myproto::TAKEOFF);
        lostAck.onCommandFailed(myproto::CMD_TAKEOFF, "Подтверждение не получено");
        check(reverted.size() == 1 && lostAck.mode() == FlightMode::Takeoff
            && followed.last()[2].toString() == "борт взлетает (TAKEOFF)", "lost ACK, board climbs: Armed → Takeoff again");
        // HEARTBEAT взлёта тоже потерян: борт сообщает уже CRUISE.
        FlightStateMachine lateHeartbeat;
        driveTo(lateHeartbeat, FlightMode::Armed);
        lateHeartbeat.onBoardMode(myproto::CRUISE);
        check(lateHeartbeat.mode() == FlightMode::Cruise, "Armed + board CRUISE → Takeoff → Cruise");
        // Из Fault режим борта автомат не уводит: Fault → Return таблица не разрешает.
        FlightStateMachine fault;
        driveTo(fault, FlightMode::Fault);
        fault.onBoardMode(myproto::RTL);
        check(fault.mode() == FlightMode::Fault, "board RTL does not leave Fault");
    }
    // «Автономный режим» (CMD_AUTONOMOUS) режим не меняет, но в Fault отклоняется: доступна только посадка.
    {
        FlightStateMachine machine;
        QSignalSpy rejected(&machine, &FlightStateMachine::transitionRejected);
        QSignalSpy changed(&machine, &FlightStateMachine::modeChanged);
        check(machine.requestAutonomy() && rejected.isEmpty() && changed.isEmpty(), "autonomy allowed in Idle, mode unchanged");
        driveTo(machine, FlightMode::Fault);
        const int changes = changed.size();
        check(!machine.requestAutonomy() && machine.mode() == FlightMode::Fault && changed.size() == changes
            && rejected.last()[2].toString() == "CMD_AUTONOMOUS в режиме Fault запрещена: доступна только посадка"
            && modeAt(rejected, rejected.size() - 1) == FlightMode::Fault, "autonomy rejected in Fault");
    }

    // ---- Задание 2: TelemetryValidator ----
    {
        TelemetryValidator validator;
        QSignalSpy validated(&validator, &TelemetryValidator::telemetryValidated);
        QSignalSpy rejected(&validator, &TelemetryValidator::telemetryRejected);
        QSignalSpy started(&validator, &TelemetryValidator::quarantineStarted);
        QSignalSpy ignored(&validator, &TelemetryValidator::dataIgnored);
        QSignalSpy heartbeats(&validator, &TelemetryValidator::heartbeatValidated);
        check(!validator.isNavigationOk(1), "no data — navigation not trusted");
        validator.onTelemetry(1, 55.75, 37.61, 0.0, 0.0);
        check(validated.size() == 1 && validator.isNavigationOk(1), "valid sample passes");
        validator.onTelemetry(1, 999.0, 37.61, 0.0, 0.0);
        check(validated.size() == 1 && rejected.size() == 1 && rejected.last()[1].toString().contains("широта 999.000000°"),
            "latitude 999 rejected");
        validator.onTelemetry(1, 55.75, 37.61, 0.5, 5.0);
        validator.onTelemetry(1, 55.75, 180.5, 0.5, 0.0);
        validator.onTelemetry(1, 55.75, 37.61, -1.0, 0.0);
        check(started.isEmpty(), "two invalid in a row are not enough");
        validator.onTelemetry(1, std::numeric_limits<double>::quiet_NaN(), 37.61, 1.0, 0.0);
        check(validated.size() == 2 && rejected.size() == 4 && started.size() == 1, "three invalid in a row → quarantine");
        check(rejected.at(1)[1].toString().contains("долгота 180.500000°") && rejected.at(2)[1].toString().contains("высота -1.0 м")
            && rejected.at(3)[1].toString().contains("нечисловое"), "range reasons");
        check(validator.check(3, 1.0, 1.0, 5001.0).contains("высота 5001.0 м (допустимо 0…5000 м)")
            && validator.check(3, 90.0, -180.0, 5000.0).isEmpty(), "altitude range and inclusive limits");
        // Карантин: данные игнорируются, свой sysid и только он.
        check(!validator.isTrusted(1) && !validator.isNavigationOk(1) && started.last()[1].toInt() == 10000
            && validator.quarantineDuration() == TelemetryValidator::defaultQuarantineMs,
            "untrusted for 10 s by default");
        validator.onTelemetry(1, 55.75, 37.61, 0.5, 0.0);
        validator.onHeartbeat(1, myproto::ARMED, true, false);
        check(validated.size() == 2 && heartbeats.isEmpty() && ignored.size() == 2 && validator.ignoredCount() == 2,
            "quarantined data ignored, counted");
        validator.onTelemetry(2, 10.0, 20.0, 100.0, 0.0);
        validator.onHeartbeat(2, myproto::CRUISE, false, false);
        check(validated.size() == 3 && heartbeats.size() == 1 && validator.isTrusted(2), "other sysid unaffected");
        // Длительность сокращена только для теста; 10 с проверяет window_tests.
        TelemetryValidator shortValidator;
        shortValidator.setQuarantineDuration(400);
        QSignalSpy shortStarted(&shortValidator, &TelemetryValidator::quarantineStarted);
        QSignalSpy shortEnded(&shortValidator, &TelemetryValidator::quarantineEnded);
        QSignalSpy shortValidated(&shortValidator, &TelemetryValidator::telemetryValidated);
        shortValidator.onTelemetry(1, 999.0, 0.0, 0.0, 0.0);
        shortValidator.onTelemetry(1, 999.0, 0.0, 0.0, 0.0);
        shortValidator.onTelemetry(1, 1.0, 1.0, 1.0, 0.0);
        shortValidator.onTelemetry(1, 999.0, 0.0, 0.0, 0.0);
        shortValidator.onTelemetry(1, 999.0, 0.0, 0.0, 0.0);
        check(shortStarted.isEmpty() && shortValidated.size() == 1, "a valid packet breaks the series");
        QElapsedTimer quarantine;
        quarantine.start();
        shortValidator.onTelemetry(1, 999.0, 0.0, 0.0, 0.0);
        check(shortStarted.size() == 1 && shortStarted.last()[1].toInt() == 400, "third invalid in a row");
        shortValidator.onTelemetry(1, 1.0, 1.0, 1.0, 0.0);
        check(QTest::qWaitFor([&] { return shortEnded.size() == 1; }, 3000) && quarantine.elapsed() >= 380,
            "quarantine ends after its duration");
        check(shortEnded.last()[1].toULongLong() == 1 && shortValidator.isTrusted(1), "ignored count reported");
        shortValidator.onTelemetry(1, 1.0, 1.0, 300.0, 0.0);
        check(shortValidated.size() == 2, "after quarantine the jump reference starts anew");
        // Скачок высоты: 0 → 800 м за один тик невозможен; следующий нормальный пакет принимается.
        TelemetryValidator jumps;
        QSignalSpy jumpRejected(&jumps, &TelemetryValidator::telemetryRejected);
        QSignalSpy jumpValidated(&jumps, &TelemetryValidator::telemetryValidated);
        jumps.onTelemetry(1, 55.75, 37.61, 0.0, 0.0);
        jumps.onTelemetry(1, 55.75, 37.61, 800.0, 0.0);
        check(jumpRejected.size() == 1 && jumpRejected.last()[1].toString().startsWith("Физически невозможный скачок высоты: 0.0 → 800.0 м"),
            "0 → 800 m rejected as impossible");
        jumps.onTelemetry(1, 55.75, 37.61, 0.5, 5.0);
        check(jumpValidated.size() == 2, "normal climb 0.5 m per tick accepted");
        jumps.onTelemetry(1, 55.75, 37.61, 12.5, 0.0);
        check(jumpRejected.size() == 2, "12 m within 0.1 s rejected");
        QTest::qWait(1000);
        jumps.onTelemetry(1, 55.75, 37.61, 12.5, 0.0);
        check(jumpValidated.size() == 3, "12 m after a 1 s gap is physically possible (dt-aware)");
        check(jumps.acceptedCount() == 3 && jumps.rejectedCount() == 2, "counters");
        // Свежесть по PDF: не старше 2000 мс.
        const QDateTime now = QDateTime::currentDateTime();
        check(jumps.isFresh(now) && jumps.isFresh(now.addMSecs(-1500)) && !jumps.isFresh(now.addMSecs(-2500))
            && !jumps.isFresh(QDateTime()), "freshness ≤ 2000 ms");
    }

    // ---- TelemetryModel ----
    {
        TelemetryModel model;
        QSignalSpy telemetryChanged(&model, &TelemetryModel::telemetryChanged);
        QSignalSpy modeChanged(&model, &TelemetryModel::boardModeChanged);
        QSignalSpy fault(&model, &TelemetryModel::faultDetected);
        QSignalSpy cleared(&model, &TelemetryModel::faultCleared);
        QSignalSpy autonomous(&model, &TelemetryModel::autonomousChanged);
        check(!model.hasTelemetry() && model.boardMode() == -1, "empty model");
        model.updateTelemetry(1, 55.75222, 37.61556, 10.0, 2.0);
        model.updateTelemetry(1, 55.75222 + 100 / 111320.0, 37.61556, 20.0, 2.0);
        check(telemetryChanged.size() == 2 && model.hasTelemetry() && model.systemId() == 1 && model.climbRate() == 2.0,
            "telemetry stored");
        check(std::abs(model.localPosition().y - 100) < 0.01 && std::abs(model.localPosition().x) < 0.01
            && model.localPosition().z == 20, "local position from home");
        model.updateStatus(1, myproto::ARMED, false, false);
        model.updateStatus(1, myproto::ARMED, false, false);
        model.updateStatus(1, myproto::ARMED, true, false);
        model.updateStatus(1, myproto::ARMED, true, false);
        check(modeChanged.size() == 1 && fault.size() == 1 && fault.last()[0].toString() == "Отказ сенсора на борту sysid=1",
            "fault_detected only on the rising edge");
        model.updateStatus(1, myproto::RTL, false, true);
        check(cleared.size() == 1 && autonomous.size() == 1 && model.isAutonomous() && modeChanged.size() == 2, "status changes");
    }

    // ---- Задание 3: LinkMonitor с настоящими интервалами ----
    {
        LinkMonitor monitor;
        QSignalSpy states(&monitor, &LinkMonitor::linkStateChanged);
        check(monitor.state() == LinkState::Lost && !monitor.isLinkOk() && monitor.silenceMs() == -1, "Lost before first packet");
        QTimer feed;
        feed.setInterval(100);
        QObject::connect(&feed, &QTimer::timeout, &monitor, &LinkMonitor::onPacketReceived);
        QElapsedTimer stage;
        stage.start();
        monitor.onPacketReceived();
        feed.start();
        check(states.size() == 1 && linkAt(states, 0) == LinkState::Recovering, "first packet → Recovering");
        check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Normal; }, 3000) && stage.elapsed() >= 1000,
            "steady packets for 1 s → Normal");
        feed.stop();
        stage.start();
        check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Degraded; }, 3000), "silence → Degraded");
        const qint64 degradedAt = stage.elapsed();
        check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Lost; }, 5000), "silence → Lost");
        const qint64 lostAt = stage.elapsed();
        check(degradedAt >= 900 && degradedAt <= 1800 && lostAt >= 2900 && lostAt <= 4000, "Degraded at ~1 s, Lost at ~3 s");
        qInfo("LinkMonitor: Degraded after %lld ms, Lost after %lld ms", degradedAt, lostAt);
        monitor.onPacketReceived();
        check(monitor.state() == LinkState::Recovering && !monitor.isLinkOk(), "packet after Lost → Recovering, not Normal");
        feed.start();
        check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Normal; }, 3000) && monitor.isLinkOk(), "→ Normal");
        const QList<LinkState> expected{LinkState::Recovering, LinkState::Normal, LinkState::Degraded, LinkState::Lost,
                                        LinkState::Recovering, LinkState::Normal};
        check(states.size() == expected.size(), "exact sequence length");
        for (int i = 0; i < expected.size(); ++i) check(linkAt(states, i) == expected[i], "exact state sequence");
        feed.stop();
        check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Degraded; }, 3000), "Degraded again");
        monitor.onPacketReceived();
        check(monitor.state() == LinkState::Recovering, "Degraded + packet → Recovering");
        monitor.reset();
        check(monitor.state() == LinkState::Lost && monitor.silenceMs() == -1, "reset → Lost");
        QTest::qWait(400);
        check(monitor.state() == LinkState::Lost, "reset monitor stays Lost");
    }

    // ---- Задание 4: CommandTracker, 3 попытки и тайм-аут ----
    {
        CommandTracker tracker;
        QSignalSpy sent(&tracker, &CommandTracker::commandSent);
        QSignalSpy resent(&tracker, &CommandTracker::resendCommand);
        QSignalSpy acknowledged(&tracker, &CommandTracker::commandAcknowledged);
        QSignalSpy timedOut(&tracker, &CommandTracker::commandTimedOut);
        QElapsedTimer timer;
        timer.start();
        tracker.sendCommand(myproto::CMD_TAKEOFF, 30.0);
        check(sent.size() == 1 && sent.last()[1].toDouble() == 30.0 && tracker.isPending(myproto::CMD_TAKEOFF)
            && tracker.attempts(myproto::CMD_TAKEOFF) == 1, "first attempt");
        check(QTest::qWaitFor([&] { return resent.size() == 1; }, 3000) && timer.elapsed() >= 1000, "resend after 1 s");
        check(resent.last()[1].toDouble() == 30.0 && resent.last()[2].toInt() == 2, "resend repeats the parameter");
        check(QTest::qWaitFor([&] { return resent.size() == 2; }, 3000) && timer.elapsed() >= 2000, "third attempt after 2 s");
        check(QTest::qWaitFor([&] { return !timedOut.isEmpty(); }, 3000), "timeout reported");
        const qint64 timeoutAt = timer.elapsed();
        check(timeoutAt >= 3000 && timeoutAt <= 4500 && resent.size() == 2 && timedOut.last()[0].toInt() == myproto::CMD_TAKEOFF
            && timedOut.last()[1].toString() == "Подтверждение не получено" && !tracker.isPending(myproto::CMD_TAKEOFF),
            "«Подтверждение не получено» after the third attempt");
        qInfo("CommandTracker: timeout after %lld ms, 3 attempts", timeoutAt);
        tracker.sendCommand(myproto::CMD_ARM);
        tracker.onAckReceived(myproto::CMD_ARM, myproto::ACCEPTED);
        check(acknowledged.size() == 1 && acknowledged.last()[1].toBool() && acknowledged.last()[2].toString() == "Команда принята"
            && tracker.pendingCount() == 0, "ACK clears the command");
        tracker.onAckReceived(myproto::CMD_ARM, myproto::ACCEPTED);
        check(acknowledged.size() == 1, "duplicate ACK ignored");
        tracker.sendCommand(myproto::CMD_LAND);
        tracker.sendCommand(myproto::CMD_RETURN);
        check(QTest::qWaitFor([&] { return resent.size() == 4; }, 3000) && tracker.attempts(myproto::CMD_LAND) == 2,
            "independent commands resent");
        tracker.onAckReceived(myproto::CMD_LAND, myproto::DENIED);
        check(!acknowledged.last()[1].toBool() && acknowledged.last()[2].toString() == "Команда отклонена"
            && tracker.isPending(myproto::CMD_RETURN), "DENIED is an answer too");
        tracker.cancelAll("Канал закрыт");
        check(tracker.pendingCount() == 0 && timedOut.last()[1].toString() == "Канал закрыт", "cancel all");
        QTest::qWait(1300);
        check(resent.size() == 4 && timedOut.size() == 2, "nothing pending after ACK and cancel");
    }

    // ---- Сеть: рукопожатие CMD_REGISTRATION (вариант 3 задания 4) ----
    {
        UavSimulator uav;
        uav.setLocalPort(0);
        QSignalSpy registeredSpy(&uav, &UavSimulator::registered);
        QSignalSpy commands(&uav, &UavSimulator::commandReceived);
        check(uav.start() && uav.isRunning() && uav.localPort() != 0, "emulator binds its known port");
        QUdpSocket sender;
        QUdpSocket station;
        check(sender.bind(QHostAddress::LocalHost, 0) && station.bind(QHostAddress::LocalHost, 0), "raw sockets");
        // Команда без регистрации: борт не знает, куда отвечать.
        sender.writeDatagram(frame(0, myproto::COMMAND, Parser::encode(command), 255), QHostAddress::LocalHost, uav.localPort());
        QTest::qWait(1200);
        // Адрес station борту ещё не сообщён; что он ничего никуда не отправил, показывает seq:
        // номер расходуется на каждый отправленный пакет, а REGISTRATION_ACK ниже — с seq 0.
        check(!sender.hasPendingDatagrams() && commands.isEmpty() && !uav.isRegistered() && uav.sequence() == 0,
            "no registration — nothing sent, commands ignored");
        RegistrationPayload toStation;
        toStation.address = QHostAddress("127.0.0.1").toIPv4Address();
        toStation.port = station.localPort();
        sender.writeDatagram(frame(1, myproto::CMD_REGISTRATION, Parser::encode(toStation), 255), QHostAddress::LocalHost,
                             uav.localPort());
        check(QTest::qWaitFor([&] { return station.hasPendingDatagrams(); }, 2000), "emulator answers the registered address");
        check(Parser::parse(station.receiveDatagram().data(), packet) && packet.msgid == myproto::REGISTRATION_ACK
            && packet.seq == 0 && Parser::decodeRegistration(packet.payload).port == station.localPort(),
            "REGISTRATION_ACK is the very first packet of the board (seq 0)");
        check(registeredSpy.size() == 1 && registeredSpy.last()[1].toUInt() == station.localPort() && uav.isRegistered(),
            "registered signal");
        QList<int> kinds;
        check(QTest::qWaitFor([&] {
            while (station.hasPendingDatagrams())
                if (Parser::parse(station.receiveDatagram().data(), packet)) kinds << packet.msgid;
            return kinds.contains(myproto::TELEMETRY) && kinds.contains(myproto::HEARTBEAT);
        }, 2000), "after registration: HEARTBEAT and TELEMETRY");
        check(!sender.hasPendingDatagrams(), "payload address wins over the datagram sender");
        uav.stop();
        check(!uav.isRegistered(), "stop forgets the registration");
    }

    // ---- Сеть: НСУ + эмулятор, вся цепочка модели как в MainWindow ----
    MyProtocolManager manager;
    TelemetryValidator validator;
    TelemetryModel model;
    LinkMonitor monitor;
    CommandTracker tracker;
    FlightStateMachine machine;
    QObject::connect(&manager, &MyProtocolManager::telemetryReceived, &validator, &TelemetryValidator::onTelemetry);
    QObject::connect(&manager, &MyProtocolManager::heartbeatReceived, &validator, &TelemetryValidator::onHeartbeat);
    QObject::connect(&validator, &TelemetryValidator::telemetryValidated, &model, &TelemetryModel::updateTelemetry);
    QObject::connect(&validator, &TelemetryValidator::heartbeatValidated, &model, &TelemetryModel::updateStatus);
    QObject::connect(&manager, &MyProtocolManager::packetReceived, &monitor, &LinkMonitor::onPacketReceived);
    QObject::connect(&manager, &MyProtocolManager::commandAckReceived, &tracker, &CommandTracker::onAckReceived);
    QObject::connect(&tracker, &CommandTracker::commandSent, &manager, &MyProtocolManager::transmitCommand);
    QObject::connect(&tracker, &CommandTracker::resendCommand, &manager, &MyProtocolManager::transmitCommand);
    QObject::connect(&tracker, &CommandTracker::commandAcknowledged, &machine, &FlightStateMachine::onCommandAcknowledged);
    QObject::connect(&tracker, &CommandTracker::commandTimedOut, &machine, &FlightStateMachine::onCommandFailed);
    QObject::connect(&model, &TelemetryModel::faultDetected, &machine, &FlightStateMachine::onFault);
    QObject::connect(&model, &TelemetryModel::boardModeChanged, &machine, &FlightStateMachine::onBoardMode);
    auto operatorCommand = [&](FlightMode next, double param = 0.0) {
        const bool accepted = machine.requestTransition(next, monitor.isLinkOk(), validator.isNavigationOk(1));
        if (accepted) tracker.sendCommand(FlightStateMachine::commandFor(next), param);
        return accepted;
    };
    QSignalSpy managerErrors(&manager, &MyProtocolManager::errorOccurred);
    manager.transmitCommand(myproto::CMD_ARM, 0);
    check(managerErrors.last()[0].toString().startsWith("UDP-порт НСУ закрыт"), "no command without UDP port");
    check(!manager.start(0, "not an address", 14551) && managerErrors.last()[0].toString().contains("Неверный адрес БПЛА"),
        "invalid vehicle address");
    check(!manager.start(0, "127.0.0.1", 14551, "::1") && managerErrors.last()[0].toString().contains("IPv4"),
        "reply address must be IPv4");

    UavSimulator uav;
    uav.setLocalPort(0);
    // Зерно подобрано так, чтобы при 50 % встретились все исходы: ответ сразу, после повтора и тайм-аут.
    uav.setRandomSeed(14);
    check(uav.start(), "emulator start");
    // Порт борта известен НСУ заранее: перезапуск эмулятора — на тот же порт.
    uav.setLocalPort(uav.localPort());
    QSignalSpy registered(&manager, &MyProtocolManager::registered);
    QSignalSpy rejectedPackets(&manager, &MyProtocolManager::packetRejected);
    QSignalSpy lostSignals(&manager, &MyProtocolManager::packetsLost);
    QSignalSpy linkStates(&monitor, &LinkMonitor::linkStateChanged);
    QSignalSpy modelTelemetry(&model, &TelemetryModel::telemetryChanged);
    QSignalSpy validatorRejected(&validator, &TelemetryValidator::telemetryRejected);
    QSignalSpy uavCommands(&uav, &UavSimulator::commandReceived);
    QSignalSpy acknowledged(&tracker, &CommandTracker::commandAcknowledged);
    QSignalSpy timedOut(&tracker, &CommandTracker::commandTimedOut);
    QSignalSpy resent(&tracker, &CommandTracker::resendCommand);
    check(manager.start(0, "127.0.0.1", uav.localPort()) && manager.isListening() && manager.registrationsSent() == 1,
        "station binds and sends CMD_REGISTRATION");
    const quint16 stationPort = manager.listenPort();
    MyProtocolManager busy;
    QSignalSpy busyErrors(&busy, &MyProtocolManager::errorOccurred);
    check(!busy.start(stationPort, "127.0.0.1", uav.localPort()) && busyErrors.last()[0].toString().contains(QString::number(stationPort)),
        "busy port reported");
    check(QTest::qWaitFor([&] { return registered.size() == 1 && manager.isRegistered(); }, 3000), "REGISTRATION_ACK received");
    check(uav.stationPort() == stationPort && uav.stationAddress() == "127.0.0.1", "emulator learned the station address");
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Normal; }, 4000), "link Recovering → Normal");
    check(linkAt(linkStates, 0) == LinkState::Recovering && model.hasTelemetry() && model.boardMode() == myproto::IDLE
        && model.altitude() == 0.0, "telemetry and HEARTBEAT reach the model");
    check(manager.lostPackets() == 0 && manager.errorPackets() == 0, "clean channel");

    // Повреждённый байт полезной нагрузки: CRC отбраковывает, счётчик ошибок +1, работа продолжается.
    const quint64 receivedBeforeCorruption = manager.receivedPackets();
    uav.corruptNextPacket();
    check(QTest::qWaitFor([&] { return manager.errorPackets() == 1; }, 2000), "corrupted packet counted");
    check(rejectedPackets.last()[0].toULongLong() == 1 && rejectedPackets.last()[1].toString().contains("CRC-16"),
        "rejected by CRC");
    check(QTest::qWaitFor([&] { return manager.receivedPackets() > receivedBeforeCorruption + 3; }, 2000)
        && monitor.state() == LinkState::Normal, "work continues after a corrupted packet");
    // Повреждённый пакет израсходовал seq — он виден и как потерянный.
    check(manager.lostPackets() == 1, "corrupted packet is also a seq gap");
    // Пропуск трёх пакетов подряд.
    const quint64 receivedBeforeDrop = manager.receivedPackets();
    uav.dropNextPackets(3);
    check(QTest::qWaitFor([&] { return manager.receivedPackets() > receivedBeforeDrop + 2; }, 2000), "stream continues");
    check(manager.lostPackets() == 4 && lostSignals.last()[0].toULongLong() == 3, "3 skipped packets counted (16-bit seq)");
    // Широта 999.0: пакет отбракован валидатором, модель не изменена.
    const int telemetryBefore = modelTelemetry.size();
    uav.corruptCoordinates(1);
    check(QTest::qWaitFor([&] { return validatorRejected.size() == 1; }, 2000), "bad coordinates rejected");
    check(validatorRejected.last()[1].toString().contains("широта 999.000000°"), "reason names the latitude");
    check(QTest::qWaitFor([&] { return modelTelemetry.size() > telemetryBefore + 3; }, 2000), "flow continues");
    for (const QList<QVariant>& sample : modelTelemetry)
        check(std::abs(sample[0].toDouble()) <= 90.0, "model never received latitude 999");
    uav.injectAltitudeJump();
    check(QTest::qWaitFor([&] { return validatorRejected.size() == 2; }, 2000)
        && validatorRejected.last()[1].toString().contains("0.0 → 800.0 м"), "0 → 800 m rejected");
    check(model.altitude() == 0.0 && validator.isTrusted(1), "two isolated errors are no quarantine");

    // ACK 100 %: Idle → Armed.
    check(operatorCommand(FlightMode::Armed), "Idle → Armed");
    check(QTest::qWaitFor([&] { return acknowledged.size() == 1; }, 2000) && acknowledged.last()[1].toBool(), "CMD_ARM ACK");
    check(uav.boardMode() == myproto::ARMED && machine.mode() == FlightMode::Armed && !machine.hasPendingCommand(), "armed");
    // ACK 0 %: три копии CMD_TAKEOFF, «Подтверждение не получено», режим возвращается в Armed.
    uav.setAckProbability(0);
    const int copiesBefore = uavCommands.size();
    QElapsedTimer noAck;
    noAck.start();
    check(operatorCommand(FlightMode::Takeoff, 10.0) && machine.mode() == FlightMode::Takeoff, "Armed → Takeoff requested");
    check(QTest::qWaitFor([&] { return timedOut.size() == 1; }, 6000), "takeoff not confirmed");
    const qint64 noAckMs = noAck.elapsed();
    check(noAckMs >= 2900 && noAckMs <= 4500 && timedOut.last()[1].toString() == "Подтверждение не получено", "after ~3 s");
    check(uavCommands.size() - copiesBefore == 3 && uavCommands.last()[0].toInt() == myproto::CMD_TAKEOFF
        && uavCommands.last()[1].toInt() == -1, "emulator saw exactly 3 copies of CMD_TAKEOFF");
    check(machine.mode() == FlightMode::Armed && uav.boardMode() == myproto::ARMED, "mode returned to Armed, board on the ground");
    qInfo("No ACK: 3 copies, timeout after %lld ms", noAckMs);
    // ACK 50 %: каждая команда либо подтверждена с одной из трёх попыток, либо снята после третьей.
    // Повторный CMD_ARM не меняет режим борта и автомата, поэтому годится для серии.
    uav.setAckProbability(50);
    int confirmed = 0;
    int confirmedAfterResend = 0;
    int unconfirmed = 0;
    int copiesTotal = 0;
    for (int i = 0; i < 6; ++i) {
        const int copies = uavCommands.size();
        const int resends = resent.size();
        const int acks = acknowledged.size();
        const int timeouts = timedOut.size();
        tracker.sendCommand(myproto::CMD_ARM);
        check(QTest::qWaitFor([&] { return acknowledged.size() + timedOut.size() == acks + timeouts + 1; }, 6000),
            "50 %: decided");
        const int seen = uavCommands.size() - copies;
        copiesTotal += seen;
        check(seen == resent.size() - resends + 1 && seen >= 1 && seen <= 3, "50 %: one copy per attempt");
        if (acknowledged.size() == acks + 1) {
            // Подтверждена последняя копия, все предыдущие «потерялись».
            check(uavCommands.last()[1].toInt() == myproto::ACCEPTED, "50 %: answered copy accepted");
            for (int copy = copies; copy < uavCommands.size() - 1; ++copy)
                check(uavCommands.at(copy)[1].toInt() == -1, "50 %: earlier copies lost");
            ++confirmed;
            if (seen > 1) ++confirmedAfterResend;
        } else {
            check(seen == 3 && uavCommands.last()[1].toInt() == -1, "50 %: timeout only after 3 lost copies");
            ++unconfirmed;
        }
    }
    check(confirmedAfterResend >= 1 && unconfirmed >= 1, "50 %: a resend rescued a command, another was lost 3 times");
    qInfo("ACK 50 %%: 6 commands, %d copies, %d confirmed (%d after resend), %d unconfirmed",
          copiesTotal, confirmed, confirmedAfterResend, unconfirmed);
    check(uav.boardMode() == myproto::ARMED && machine.mode() == FlightMode::Armed && !uav.isAutonomyEnabled(),
        "repeated CMD_ARM changes nothing");

    // Полёт 1: взлёт, «Стоп» (CMD_RETURN → RTL), посадка.
    uav.setAckProbability(100);
    const int takeoffCopies = uavCommands.size();
    check(operatorCommand(FlightMode::Takeoff, 10.0), "takeoff with link and navigation");
    // Та же команда ещё раз — как повтор CommandTracker после потерянного COMMAND_ACK:
    // борт уже в TAKEOFF и подтверждает её снова, а не отклоняет (иначе НСУ откатила бы режим в Armed).
    manager.transmitCommand(myproto::CMD_TAKEOFF, 10.0);
    check(QTest::qWaitFor([&] { return uavCommands.size() == takeoffCopies + 2; }, 2000)
        && uavCommands.at(takeoffCopies)[1].toInt() == myproto::ACCEPTED && uavCommands.last()[1].toInt() == myproto::ACCEPTED
        && uav.boardMode() == myproto::TAKEOFF, "repeated CMD_TAKEOFF is accepted again");
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Cruise; }, 6000), "board CRUISE → Cruise");
    check(model.altitude() > 9.0 && uav.boardMode() == myproto::CRUISE, "climbed to 10 m");
    QTest::qWait(1500);
    const double away = uav.distanceFromHome();
    check(away > 3.0 && operatorCommand(FlightMode::Return), "Cruise → Return («Стоп»)");
    check(QTest::qWaitFor([&] { return uav.boardMode() == myproto::RTL; }, 2000), "board RTL");
    QTest::qWait(500);
    check(uav.distanceFromHome() < away && std::abs(uav.altitude() - 10.0) < 0.1, "RTL: towards home at the same altitude");
    check(operatorCommand(FlightMode::Land), "Return → Land");
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Idle; }, 8000) && uav.altitude() == 0.0, "landed → Idle");

    // Полёт 2: автономный режим (вариант 3 задания 3); канал рвётся ещё при наборе высоты.
    // Обрыв в Cruise (Cruise → Return) проходит window_tests.
    check(operatorCommand(FlightMode::Armed), "armed again");
    check(QTest::qWaitFor([&] { return !tracker.isPending(myproto::CMD_ARM) && uav.boardMode() == myproto::ARMED; }, 2000),
        "board armed, ACK received");
    check(!uav.isAutonomyEnabled(), "autonomy is off until the special command");
    const int acksBefore = acknowledged.size();
    check(machine.requestAutonomy(), "the state machine allows CMD_AUTONOMOUS in Armed");
    tracker.sendCommand(myproto::CMD_AUTONOMOUS);
    check(QTest::qWaitFor([&] { return acknowledged.size() == acksBefore + 1; }, 2000) && uav.isAutonomyEnabled(),
        "CMD_AUTONOMOUS accepted");
    QSignalSpy autonomy(&uav, &UavSimulator::autonomyChanged);
    QSignalSpy gcsLink(&uav, &UavSimulator::gcsLinkChanged);
    QElapsedTimer brokenFor;
    qint64 autonomyAt = -1;
    QList<qint64> attemptAt;
    QObject::connect(&uav, &UavSimulator::autonomyChanged, &app, [&](bool on) { if (on) autonomyAt = brokenFor.elapsed(); });
    QObject::connect(&uav, &UavSimulator::restoreAttempt, &app, [&] { attemptAt << brokenFor.elapsed(); });
    check(operatorCommand(FlightMode::Takeoff, 30.0), "second takeoff, 30 m");
    check(QTest::qWaitFor([&] { return !tracker.isPending(myproto::CMD_TAKEOFF) && model.boardMode() == myproto::TAKEOFF; }, 2000)
        && machine.mode() == FlightMode::Takeoff, "climb confirmed");
    const quint64 lostBeforeBreak = manager.lostPackets();
    QSignalSpy machineAccepted(&machine, &FlightStateMachine::transitionAccepted);
    brokenFor.start();
    uav.setLinkBroken(true);
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Lost; }, 5000), "station: Lost");
    check(QTest::qWaitFor([&] { return autonomy.size() == 1; }, 3000) && autonomy.last()[0].toBool()
        && uav.boardMode() == myproto::RTL && !gcsLink.last()[0].toBool() && !uav.hasGcsLink(),
        "board: no GCS for 3 s → autonomous RTL");
    // Последний GCS_HEARTBEAT дошёл не раньше чем за 1 с до обрыва: RTL через 2–3 с после обрыва.
    check(autonomyAt >= 1900 && autonomyAt <= 3600, "autonomy only after 3 s without the station");
    const double altitudeAtLoss = uav.altitude();
    const double distanceAtLoss = uav.distanceFromHome();
    check(altitudeAtLoss > 5.0 && altitudeAtLoss < 29.0 && distanceAtLoss > 1.0, "RTL started during the climb, away from home");
    qInfo("Autonomy: RTL %lld ms after the channel broke, climb interrupted at %.1f m", autonomyAt, altitudeAtLoss);
    // Попытки восстановить канал — каждые 2 с: ждём две и меряем интервал между ними.
    check(QTest::qWaitFor([&] { return attemptAt.size() >= 2; }, 6000), "board periodically tries to restore the link");
    const qint64 attemptPeriod = attemptAt.at(1) - attemptAt.at(0);
    check(attemptAt.at(0) - autonomyAt >= 1900 && attemptPeriod >= 1900 && attemptPeriod <= 2600, "restore attempts every 2 s");
    qInfo("Autonomy: restore attempts %lld and %lld ms after the break (period %lld ms)", attemptAt.at(0), attemptAt.at(1),
          attemptPeriod);
    check(uav.distanceFromHome() < distanceAtLoss && std::abs(uav.altitude() - altitudeAtLoss) < 0.01,
        "flies home by itself, holds altitude");
    uav.setLinkBroken(false);
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Normal; }, 5000), "station: Recovering → Normal");
    // Пока канала не было, НСУ видела Takeoff; HEARTBEAT RTL доводит автомат разрешёнными шагами.
    check(QTest::qWaitFor([&] {
        return uav.hasGcsLink() && gcsLink.last()[0].toBool() && model.isAutonomous() && model.boardMode() == myproto::RTL
            && machine.mode() == FlightMode::Return;
    }, 2500), "station sees «autonomous RTL», Takeoff → Cruise → Return");
    check(machineAccepted.size() == 2 && machineAccepted.at(0)[2].toString() == "борт прекратил набор высоты (RTL)"
        && machineAccepted.at(1)[2].toString() == "борт выполняет RTL", "only allowed automatic steps");
    check(manager.lostPackets() > lostBeforeBreak + 20, "packets sent into the broken channel are counted as lost");
    check(operatorCommand(FlightMode::Land), "operator command takes control back");
    check(QTest::qWaitFor([&] { return !model.isAutonomous(); }, 2000), "autonomous flag cleared");
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Idle; }, 10000), "landed");

    // Отказ сенсора: Armed → Fault; с отказом борт не армируется.
    check(operatorCommand(FlightMode::Armed), "arm for the sensor test");
    check(QTest::qWaitFor([&] { return uav.boardMode() == myproto::ARMED && !machine.hasPendingCommand(); }, 2000), "armed");
    uav.setSensorFailure(true);
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Fault; }, 2500), "sensor failure → Fault");
    check(operatorCommand(FlightMode::Land), "only landing from Fault");
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Idle; }, 3000), "Fault → Land → Idle");
    check(operatorCommand(FlightMode::Armed), "Idle → Armed requested with failed sensor");
    check(QTest::qWaitFor([&] { return machine.mode() == FlightMode::Idle; }, 2000)
        && !acknowledged.last()[1].toBool() && acknowledged.last()[2].toString() == "Команда отклонена",
        "board denies ARM, station reverts to Idle");
    uav.setSensorFailure(false);

    // Остановка эмулятора: Degraded через 1 с, Lost через 3 с; повторный запуск — регистрация заново.
    QElapsedTimer stopped;
    stopped.start();
    uav.stop();
    const quint64 registrationsAtStop = manager.registrationsSent();
    const quint16 sequenceAtStop = uav.sequence();
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Degraded; }, 3000) && stopped.elapsed() >= 900,
        "Degraded after 1 s");
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Lost; }, 5000) && stopped.elapsed() >= 2900,
        "Lost after 3 s");
    // Пока борт молчит, НСУ повторяет регистрацию раз в секунду — счёт идёт от остановки эмулятора.
    check(QTest::qWaitFor([&] { return manager.registrationsSent() >= registrationsAtStop + 2; }, 2000),
        "station keeps re-sending CMD_REGISTRATION while the board is silent");
    const quint64 registrationsBefore = manager.registrationsSent();
    const quint64 lostBeforeRestart = manager.lostPackets();
    check(uav.start(), "emulator restart");
    check(QTest::qWaitFor([&] { return monitor.state() == LinkState::Normal; }, 5000), "Recovering → Normal after restart");
    check(registered.size() >= 2 && manager.registrationsSent() > registrationsBefore, "re-registered automatically");
    // Сброс seq в 0 НСУ сочла бы перезапуском без потерь, поэтому номер проверяется и у самого борта.
    check(uav.sequence() > sequenceAtStop && manager.lostPackets() == lostBeforeRestart,
        "restart continues the same seq: no reset, no gap");
    qInfo("Restart: seq %u at stop, %u after re-registration, lost unchanged", static_cast<unsigned>(sequenceAtStop),
          static_cast<unsigned>(uav.sequence()));
    manager.stop();
    check(!manager.isListening() && !manager.isRegistered(), "port closed");
    qInfo("All model and network checks passed");
}
