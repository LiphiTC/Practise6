#include "telemetryvalidator.h"
#include <QTimer>
#include <algorithm>
#include <cmath>

TelemetryValidator::TelemetryValidator(QObject* parent) : QObject(parent) {}
int TelemetryValidator::quarantineDuration() const { return m_quarantineMs; }
void TelemetryValidator::setQuarantineDuration(int milliseconds) { m_quarantineMs = std::max(1, milliseconds); }
quint64 TelemetryValidator::acceptedCount() const { return m_accepted; }
quint64 TelemetryValidator::rejectedCount() const { return m_rejected; }
quint64 TelemetryValidator::ignoredCount() const { return m_ignored; }
bool TelemetryValidator::isFresh(const QDateTime& lastUpdate) const
{
    return lastUpdate.isValid() && lastUpdate.msecsTo(QDateTime::currentDateTime()) <= freshnessMs;
}
bool TelemetryValidator::isTrusted(quint8 systemId) const
{
    const auto source = m_sources.constFind(systemId);
    return source == m_sources.constEnd() || !source->quarantined;
}
bool TelemetryValidator::isNavigationOk(quint8 systemId) const
{
    return isTrusted(systemId) && isFresh(lastAccepted(systemId));
}
QDateTime TelemetryValidator::lastAccepted(quint8 systemId) const
{
    const auto source = m_sources.constFind(systemId);
    return source == m_sources.constEnd() ? QDateTime() : source->lastAccepted;
}
QString TelemetryValidator::check(quint8 systemId, double latitude, double longitude, double altitude) const
{
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || !std::isfinite(altitude))
        return "Телеметрия вне диапазона: нечисловое значение";
    // Вне физических пределов.
    if (std::abs(latitude) > 90.0) return QString("Телеметрия вне диапазона: широта %1° вне ±90°").arg(latitude, 0, 'f', 6);
    if (std::abs(longitude) > 180.0) return QString("Телеметрия вне диапазона: долгота %1° вне ±180°").arg(longitude, 0, 'f', 6);
    if (altitude < 0.0 || altitude > maxAltitude)
        return QString("Телеметрия вне диапазона: высота %1 м (допустимо 0…%2 м)").arg(altitude, 0, 'f', 1).arg(maxAltitude);
    const auto source = m_sources.constFind(systemId);
    if (source != m_sources.constEnd() && source->hasLast) {
        // Интервал — от последнего принятого пакета, а не фиксированные 0,1 с из PDF:
        // после паузы в канале аппарат честно успевает сменить высоту сильнее.
        const double interval = std::max(source->lastAcceptedTimer.elapsed() / 1000.0, minIntervalSec);
        const double jump = std::abs(altitude - source->lastAltitude);
        if (jump > maxClimbRate * interval)
            return QString("Физически невозможный скачок высоты: %1 → %2 м за %3 с (предел %4 м)")
                .arg(source->lastAltitude, 0, 'f', 1).arg(altitude, 0, 'f', 1)
                .arg(interval, 0, 'f', 2).arg(maxClimbRate * interval, 0, 'f', 1);
    }
    return {};
}
void TelemetryValidator::onTelemetry(quint8 systemId, double latitude, double longitude, double altitude, double climbRate)
{
    if (ignoreIfQuarantined(systemId)) return;
    Source& source = m_sources[systemId];
    const QString reason = check(systemId, latitude, longitude, altitude);
    if (!reason.isEmpty()) {
        // Некорректный пакет не доходит до модели и не становится точкой отсчёта скачков.
        ++m_rejected;
        emit telemetryRejected(systemId, reason);
        if (++source.invalidInRow >= quarantineThreshold) startQuarantine(systemId, reason);
        return;
    }
    ++m_accepted;
    source.invalidInRow = 0;
    source.hasLast = true;
    source.lastAltitude = altitude;
    source.lastAcceptedTimer.start();
    source.lastAccepted = QDateTime::currentDateTime();
    emit telemetryValidated(systemId, latitude, longitude, altitude, climbRate);
}
void TelemetryValidator::onHeartbeat(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous)
{
    // Недоверенный источник игнорируется полностью, включая его сообщения о состоянии.
    if (ignoreIfQuarantined(systemId)) return;
    emit heartbeatValidated(systemId, boardMode, sensorFailure, autonomous);
}
bool TelemetryValidator::ignoreIfQuarantined(quint8 systemId)
{
    const auto source = m_sources.find(systemId);
    if (source == m_sources.end() || !source->quarantined) return false;
    ++m_ignored;
    ++source->ignoredInQuarantine;
    emit dataIgnored(systemId, m_ignored);
    return true;
}
void TelemetryValidator::startQuarantine(quint8 systemId, const QString& reason)
{
    Source& source = m_sources[systemId];
    source.quarantined = true;
    source.invalidInRow = 0;
    source.ignoredInQuarantine = 0;
    if (!source.quarantineTimer) {
        source.quarantineTimer = new QTimer(this);
        source.quarantineTimer->setObjectName("quarantineTimer");
        source.quarantineTimer->setSingleShot(true);
        // Грубый таймер Qt может сработать на 5 % раньше — карантин был бы короче 10 с.
        source.quarantineTimer->setTimerType(Qt::PreciseTimer);
        connect(source.quarantineTimer, &QTimer::timeout, this, [this, systemId] { endQuarantine(systemId); });
    }
    source.quarantineTimer->start(m_quarantineMs);
    emit quarantineStarted(systemId, m_quarantineMs, reason);
}
void TelemetryValidator::endQuarantine(quint8 systemId)
{
    Source& source = m_sources[systemId];
    source.quarantined = false;
    // После карантина отсчёт скачков начинается заново: старая высота уже не опора.
    source.hasLast = false;
    emit quarantineEnded(systemId, source.ignoredInQuarantine);
}
