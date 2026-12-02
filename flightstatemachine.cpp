#include "flightstatemachine.h"
#include "myprotocolparser.h"
#include <QStringList>

FlightStateMachine::FlightStateMachine(QObject* parent) : QObject(parent)
{
    // Нужна Qt 5 для QSignalSpy и очередей; Qt 6 регистрирует тип сам.
    qRegisterMetaType<FlightMode>("FlightMode");
}
FlightMode FlightStateMachine::mode() const { return m_current; }
bool FlightStateMachine::hasPendingCommand() const { return m_pendingCommand >= 0; }
int FlightStateMachine::pendingCommand() const { return m_pendingCommand; }
QString FlightStateMachine::modeName(FlightMode mode)
{
    switch (mode) {
    case FlightMode::Idle: return "Idle";
    case FlightMode::Armed: return "Armed";
    case FlightMode::Takeoff: return "Takeoff";
    case FlightMode::Cruise: return "Cruise";
    case FlightMode::Return: return "Return";
    case FlightMode::Land: return "Land";
    case FlightMode::Fault: return "Fault";
    }
    return "?";
}
int FlightStateMachine::commandFor(FlightMode next)
{
    switch (next) {
    case FlightMode::Armed: return myproto::CMD_ARM;
    case FlightMode::Takeoff: return myproto::CMD_TAKEOFF;
    case FlightMode::Return: return myproto::CMD_RETURN;
    case FlightMode::Land: return myproto::CMD_LAND;
    default: return -1;
    }
}
QList<FlightMode> FlightStateMachine::operatorTargets(FlightMode from)
{
    QList<FlightMode> result;
    for (const FlightMode next : {FlightMode::Armed, FlightMode::Takeoff, FlightMode::Return, FlightMode::Land})
        if (allowed(from, next)) result << next;
    return result;
}
bool FlightStateMachine::allowed(FlightMode from, FlightMode to)
{
    // Таблица разрешённых переходов из PDF без изменений.
    switch (from) {
    case FlightMode::Idle: return to == FlightMode::Armed;
    case FlightMode::Armed: return to == FlightMode::Takeoff || to == FlightMode::Fault;
    case FlightMode::Takeoff: return to == FlightMode::Cruise || to == FlightMode::Fault;
    case FlightMode::Cruise: return to == FlightMode::Return || to == FlightMode::Land || to == FlightMode::Fault;
    case FlightMode::Return: return to == FlightMode::Land;
    case FlightMode::Land: return to == FlightMode::Idle;
    case FlightMode::Fault: return to == FlightMode::Land;  // только посадка
    }
    return false;
}
QString FlightStateMachine::rejection(FlightMode from, FlightMode to)
{
    return QString("Переход %1 → %2 запрещён").arg(modeName(from), modeName(to));
}
bool FlightStateMachine::requestTransition(FlightMode next, bool linkOk, bool navOk)
{
    const FlightMode from = m_current;
    if (!allowed(from, next)) {
        emit transitionRejected(from, next, rejection(from, next));
        return false;
    }
    // Автомат помнит один неподтверждённый шаг: при отказе второго откат вернул бы
    // режим, которого борт так и не принял.
    if (hasPendingCommand()) {
        emit transitionRejected(from, next, rejection(from, next) + ": ожидается подтверждение "
                                + MyProtocolParser::commandName(m_pendingCommand));
        return false;
    }
    // Вариант 1 задания 1: взлёт только при связи и достоверной навигации.
    if (next == FlightMode::Takeoff) {
        QStringList failed;
        if (!linkOk) failed << "нет связи";
        if (!navOk) failed << "навигация недостоверна";
        if (!failed.isEmpty()) {
            emit transitionRejected(from, next, rejection(from, next) + ": " + failed.join(", "));
            return false;
        }
    }
    m_revertMode = from;
    m_pendingTarget = next;
    m_pendingCommand = commandFor(next);
    setMode(next, "команда оператора");
    return true;
}
bool FlightStateMachine::requestAutonomy()
{
    if (m_current != FlightMode::Fault) return true;
    emit transitionRejected(m_current, m_current, "CMD_AUTONOMOUS в режиме Fault запрещена: доступна только посадка");
    return false;
}
void FlightStateMachine::onFault(const QString& reason)
{
    automaticTransition(FlightMode::Fault, reason);
}
void FlightStateMachine::onBoardMode(int boardMode)
{
    m_boardMode = boardMode;
    followBoard();
}
void FlightStateMachine::followBoard()
{
    // Автомат догоняет фактический режим борта только разрешёнными таблицей шагами: HEARTBEAT
    // теряется при обрыве канала, COMMAND_ACK — в эфире, а борт тем временем летит дальше.
    // Например, автономный RTL мог начаться ещё при наборе высоты: Takeoff → Cruise → Return.
    const bool flying = m_boardMode == myproto::TAKEOFF || m_boardMode == myproto::CRUISE || m_boardMode == myproto::RTL;
    const bool climbed = m_boardMode == myproto::CRUISE || m_boardMode == myproto::RTL;
    if (m_current == FlightMode::Armed && flying)
        automaticTransition(FlightMode::Takeoff, "борт взлетает (" + MyProtocolParser::boardModeName(m_boardMode) + ")");
    if (m_current == FlightMode::Takeoff && climbed)
        automaticTransition(FlightMode::Cruise, m_boardMode == myproto::CRUISE ? "борт набрал высоту (CRUISE)"
                                                                               : "борт прекратил набор высоты (RTL)");
    if (m_current == FlightMode::Cruise && m_boardMode == myproto::RTL)
        automaticTransition(FlightMode::Return, "борт выполняет RTL");
    if (m_current == FlightMode::Land && m_boardMode == myproto::IDLE)
        automaticTransition(FlightMode::Idle, "борт на земле (IDLE)");
}
void FlightStateMachine::onCommandConfirmed(int command)
{
    if (command < 0 || command != m_pendingCommand) return;
    m_pendingCommand = -1;
    // Борт мог уже быть в итоговом режиме (посадка на земле): HEARTBEAT о смене тогда не придёт.
    followBoard();
}
void FlightStateMachine::onCommandFailed(int command, const QString& reason)
{
    if (command < 0 || command != m_pendingCommand) return;
    m_pendingCommand = -1;
    // Откат только если режим всё ещё тот, что запросила команда: не затираем Fault и автоматические переходы.
    // Неподтверждённый переход не состоялся, поэтому возврат не проходит таблицу allowed().
    if (m_current != m_pendingTarget) return;
    const FlightMode from = m_current;
    m_current = m_revertMode;
    emit modeChanged(m_current);
    emit transitionReverted(from, m_current, reason);
    // Потерян только COMMAND_ACK, а команда выполнена: режим борта вернёт автомат вперёд.
    followBoard();
}
void FlightStateMachine::onCommandAcknowledged(int command, bool accepted, const QString& text)
{
    if (accepted) onCommandConfirmed(command);
    else onCommandFailed(command, text);
}
bool FlightStateMachine::automaticTransition(FlightMode next, const QString& cause)
{
    if (m_current == next) return false;
    if (!allowed(m_current, next)) {
        emit transitionRejected(m_current, next, rejection(m_current, next) + " (" + cause + ")");
        return false;
    }
    m_pendingCommand = -1;
    setMode(next, cause);
    return true;
}
void FlightStateMachine::setMode(FlightMode next, const QString& cause)
{
    const FlightMode from = m_current;
    m_current = next;
    emit modeChanged(m_current);
    emit transitionAccepted(from, m_current, cause);
}
