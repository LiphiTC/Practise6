#include "commandtracker.h"
#include "myprotocolparser.h"
#include <QList>
#include <QTimer>

CommandTracker::CommandTracker(QObject* parent) : QObject(parent)
{
    m_checkTimer = new QTimer(this);
    m_checkTimer->setObjectName("ackCheckTimer");
    m_checkTimer->setInterval(checkIntervalMs);
    connect(m_checkTimer, &QTimer::timeout, this, &CommandTracker::checkPending);
}
bool CommandTracker::isPending(int command) const { return m_pending.contains(command); }
int CommandTracker::pendingCount() const { return static_cast<int>(m_pending.size()); }
int CommandTracker::attempts(int command) const
{
    const auto pending = m_pending.constFind(command);
    return pending == m_pending.constEnd() ? 0 : pending->attempts;
}
void CommandTracker::sendCommand(int command, double param)
{
    // Повторное нажатие той же кнопки начинает отсчёт попыток заново.
    Pending& pending = m_pending[command];
    pending.timer.start();
    pending.param = param;
    pending.attempts = 1;
    m_checkTimer->start();
    emit commandSent(command, param);
}
void CommandTracker::onAckReceived(int command, int result)
{
    // Ответ на уже подтверждённую или снятую команду ничего не меняет.
    if (!m_pending.remove(command)) return;
    if (m_pending.isEmpty()) m_checkTimer->stop();
    emit commandAcknowledged(command, result == myproto::ACCEPTED, MyProtocolParser::resultText(result));
}
void CommandTracker::checkPending()
{
    // В отличие от фрагмента PDF запись не удаляется после повтора: иначе ответ на повтор
    // некому было бы принять, а третья попытка никогда не наступила бы.
    struct Event {
        int command;
        double param;
        int attempt;
    };
    QList<Event> resends;
    QList<int> timeouts;
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->timer.elapsed() <= ackTimeoutMs) {
            ++it;
        } else if (it->attempts < maxAttempts) {
            ++it->attempts;
            it->timer.start();
            resends.append({it.key(), it->param, it->attempts});
            ++it;
        } else {
            timeouts.append(it.key());
            it = m_pending.erase(it);
        }
    }
    if (m_pending.isEmpty()) m_checkTimer->stop();
    // Сигналы — после обхода: обработчик может вызвать sendCommand() и изменить карту.
    for (const Event& event : resends) emit resendCommand(event.command, event.param, event.attempt);
    for (const int command : timeouts) emit commandTimedOut(command, "Подтверждение не получено");
}
void CommandTracker::cancelAll(const QString& reason)
{
    const QList<int> commands = m_pending.keys();
    m_pending.clear();
    m_checkTimer->stop();
    for (const int command : commands) emit commandTimedOut(command, reason);
}
