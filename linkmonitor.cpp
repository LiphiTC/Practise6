#include "linkmonitor.h"
#include <QTimer>

LinkMonitor::LinkMonitor(QObject* parent) : QObject(parent)
{
    qRegisterMetaType<LinkState>("LinkState");
    // Проверка 4 раза в секунду: ступени 1 с и 3 с видны с точностью 0,25 с, а не 1 с.
    m_checkTimer = new QTimer(this);
    m_checkTimer->setObjectName("linkCheckTimer");
    m_checkTimer->setInterval(checkIntervalMs);
    connect(m_checkTimer, &QTimer::timeout, this, &LinkMonitor::check);
    m_checkTimer->start();
}
LinkState LinkMonitor::state() const { return m_state; }
bool LinkMonitor::isLinkOk() const { return m_state == LinkState::Normal; }
qint64 LinkMonitor::silenceMs() const { return m_silence.isValid() ? m_silence.elapsed() : -1; }
void LinkMonitor::onPacketReceived()
{
    m_silence.start();
    if (m_state == LinkState::Lost || m_state == LinkState::Degraded) {
        // Данные снова идут, но их актуальность ещё проверяется.
        m_recovery.start();
        setState(LinkState::Recovering);
    } else if (m_state == LinkState::Recovering && m_recovery.elapsed() >= recoveryMs) {
        setState(LinkState::Normal);
    }
}
void LinkMonitor::check()
{
    if (!m_silence.isValid()) return;
    const qint64 ms = m_silence.elapsed();
    LinkState next = m_state;
    if (ms > lostAfterMs) next = LinkState::Lost;
    else if (ms > degradedAfterMs) next = LinkState::Degraded;
    else if (m_state == LinkState::Recovering && m_recovery.elapsed() >= recoveryMs) next = LinkState::Normal;
    setState(next);
}
void LinkMonitor::reset()
{
    m_silence.invalidate();
    setState(LinkState::Lost);
}
void LinkMonitor::setState(LinkState next)
{
    if (next == m_state) return;
    m_state = next;
    emit linkStateChanged(m_state);
}
