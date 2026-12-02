#pragma once

#include "point3d.h"
#include <QDateTime>
#include <QObject>
#include <QString>

// Последнее известное состояние БПЛА. Получает только данные, прошедшие TelemetryValidator;
// не знает ни о сокетах, ни о виджетах.
class TelemetryModel : public QObject {
    Q_OBJECT
public:
    explicit TelemetryModel(QObject* parent = nullptr);
    double latitude() const;
    double longitude() const;
    double altitude() const;
    double climbRate() const;
    bool hasTelemetry() const;
    QDateTime lastUpdate() const;
    int systemId() const;
    int boardMode() const;
    bool hasSensorFailure() const;
    bool isAutonomous() const;
    // Метры на восток / север / вверх от первой полученной точки (дом).
    Point3D localPosition() const;
public slots:
    void updateTelemetry(quint8 systemId, double latitude, double longitude, double altitude, double climbRate);
    void updateStatus(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous);
signals:
    void telemetryChanged(double latitude, double longitude, double altitude, double climbRate);
    void boardModeChanged(int boardMode);
    void autonomousChanged(bool autonomous);
    // fault_detected из PDF: отказ сенсора появился (только по фронту, а не каждую секунду).
    void faultDetected(const QString& reason);
    void faultCleared();
private:
    double m_latitude = 0.0;
    double m_longitude = 0.0;
    double m_altitude = 0.0;
    double m_climbRate = 0.0;
    QDateTime m_lastUpdate;
    int m_systemId = 0;
    int m_boardMode = -1;
    bool m_sensorFailure = false;
    bool m_autonomous = false;
    bool m_hasHome = false;
    double m_homeLatitude = 0.0;
    double m_homeLongitude = 0.0;
};
