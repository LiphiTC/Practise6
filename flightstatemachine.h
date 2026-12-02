#pragma once

#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>

// Режимы полёта НСУ (задание 1), порядок как в PDF.
enum class FlightMode { Idle, Armed, Takeoff, Cruise, Return, Land, Fault };
Q_DECLARE_METATYPE(FlightMode)

// Формальная модель состояний вместо разрозненных проверок «если».
// Любая смена режима проходит таблицу allowed(); запрещённый переход отклоняется с причиной.
// Команда оператора меняет режим сразу, но остаётся неподтверждённой до COMMAND_ACK:
// без подтверждения борта режим возвращается к прежнему. Пока шаг не подтверждён, следующий не принимается.
class FlightStateMachine : public QObject {
    Q_OBJECT
public:
    explicit FlightStateMachine(QObject* parent = nullptr);
    FlightMode mode() const;
    bool hasPendingCommand() const;
    int pendingCommand() const;
    static QString modeName(FlightMode mode);
    // Команда MyProtocol, которую должен подтвердить борт; -1 — переход только автоматический.
    static int commandFor(FlightMode next);
    // Режимы, куда оператор может перейти командой из from (подсказка «Доступно» в окне).
    static QList<FlightMode> operatorTargets(FlightMode from);
public slots:
    bool requestTransition(FlightMode next, bool linkOk = true, bool navOk = true);
    // CMD_AUTONOMOUS режим не меняет, но тоже решается автоматом: в Fault доступна только посадка.
    bool requestAutonomy();
    // fault_detected модели (отказ сенсора) → Fault.
    void onFault(const QString& reason);
    // Фактический режим борта из HEARTBEAT завершает взлёт, посадку и автономный возврат.
    void onBoardMode(int boardMode);
    void onCommandConfirmed(int command);
    void onCommandFailed(int command, const QString& reason);
    void onCommandAcknowledged(int command, bool accepted, const QString& text);
signals:
    void modeChanged(FlightMode mode);
    void transitionAccepted(FlightMode from, FlightMode to, const QString& cause);
    // Для отклонённой CMD_AUTONOMOUS режим не меняется: from == to.
    void transitionRejected(FlightMode from, FlightMode to, const QString& reason);
    void transitionReverted(FlightMode from, FlightMode to, const QString& reason);
private:
    static bool allowed(FlightMode from, FlightMode to);
    static QString rejection(FlightMode from, FlightMode to);
    bool automaticTransition(FlightMode next, const QString& cause);
    void followBoard();
    void setMode(FlightMode next, const QString& cause);
    FlightMode m_current = FlightMode::Idle;
    FlightMode m_pendingTarget = FlightMode::Idle;
    FlightMode m_revertMode = FlightMode::Idle;
    int m_pendingCommand = -1;
    // Последний режим борта из HEARTBEAT, -1 — ещё неизвестен.
    int m_boardMode = -1;
};
