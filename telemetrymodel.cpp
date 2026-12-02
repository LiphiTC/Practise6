#include "telemetrymodel.h"
#include <cmath>

TelemetryModel::TelemetryModel(QObject* parent) : QObject(parent) {}
double TelemetryModel::latitude() const { return m_latitude; }
double TelemetryModel::longitude() const { return m_longitude; }
double TelemetryModel::altitude() const { return m_altitude; }
double TelemetryModel::climbRate() const { return m_climbRate; }
bool TelemetryModel::hasTelemetry() const { return m_lastUpdate.isValid(); }
QDateTime TelemetryModel::lastUpdate() const { return m_lastUpdate; }
int TelemetryModel::systemId() const { return m_systemId; }
int TelemetryModel::boardMode() const { return m_boardMode; }
bool TelemetryModel::hasSensorFailure() const { return m_sensorFailure; }
bool TelemetryModel::isAutonomous() const { return m_autonomous; }
void TelemetryModel::updateTelemetry(quint8 systemId, double latitude, double longitude, double altitude, double climbRate)
{
    // Диапазоны уже проверены валидатором: здесь второй проверки нет.
    if (!m_hasHome) {
        m_hasHome = true;
        m_homeLatitude = latitude;
        m_homeLongitude = longitude;
    }
    m_systemId = systemId;
    m_latitude = latitude;
    m_longitude = longitude;
    m_altitude = altitude;
    m_climbRate = climbRate;
    m_lastUpdate = QDateTime::currentDateTime();
    emit telemetryChanged(m_latitude, m_longitude, m_altitude, m_climbRate);
}
void TelemetryModel::updateStatus(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous)
{
    m_systemId = systemId;
    // HEARTBEAT приходит раз в секунду; сигналы — только при изменении.
    if (boardMode != m_boardMode) {
        m_boardMode = boardMode;
        emit boardModeChanged(m_boardMode);
    }
    if (autonomous != m_autonomous) {
        m_autonomous = autonomous;
        emit autonomousChanged(m_autonomous);
    }
    if (sensorFailure != m_sensorFailure) {
        m_sensorFailure = sensorFailure;
        if (m_sensorFailure) emit faultDetected(QString("Отказ сенсора на борту sysid=%1").arg(systemId));
        else emit faultCleared();
    }
}
Point3D TelemetryModel::localPosition() const
{
    if (!m_hasHome) return {};
    // Локальная плоская аппроксимация: достаточно для площадки в сотни метров.
    constexpr double metersPerDegree = 111320.0;
    constexpr double pi = 3.141592653589793;
    const double north = (m_latitude - m_homeLatitude) * metersPerDegree;
    const double east = (m_longitude - m_homeLongitude) * metersPerDegree * std::cos(m_homeLatitude * pi / 180.0);
    return {east, north, m_altitude};
}
