#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>

class QTimer;

// «Не доверять одному пакету» (задание 2): стоит между разбором пакета и TelemetryModel.
// Проверяет диапазоны, физически невозможные скачки высоты и свежесть данных.
// Вариант 3: три некорректных пакета подряд от одного sysid — карантин источника на 10 с.
class TelemetryValidator : public QObject {
    Q_OBJECT
public:
    explicit TelemetryValidator(QObject* parent = nullptr);
    // Пустая строка — данные корректны, иначе причина отказа. Без побочных эффектов.
    QString check(quint8 systemId, double latitude, double longitude, double altitude) const;
    bool isFresh(const QDateTime& lastUpdate) const;
    bool isTrusted(quint8 systemId) const;
    // Навигация достоверна: источник не в карантине и последний принятый пакет свежий.
    bool isNavigationOk(quint8 systemId) const;
    QDateTime lastAccepted(quint8 systemId) const;
    void setQuarantineDuration(int milliseconds);
    int quarantineDuration() const;
    quint64 acceptedCount() const;
    quint64 rejectedCount() const;
    quint64 ignoredCount() const;
    static constexpr double maxClimbRate = 15.0;  // м/с — предел для данного аппарата
    static constexpr double minIntervalSec = 0.1;
    static constexpr double maxAltitude = 5000.0;
    static constexpr int freshnessMs = 2000;
    static constexpr int quarantineThreshold = 3;
    static constexpr int defaultQuarantineMs = 10000;
public slots:
    void onTelemetry(quint8 systemId, double latitude, double longitude, double altitude, double climbRate);
    void onHeartbeat(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous);
signals:
    void telemetryValidated(quint8 systemId, double latitude, double longitude, double altitude, double climbRate);
    void heartbeatValidated(quint8 systemId, int boardMode, bool sensorFailure, bool autonomous);
    // Аналог fault_detected("telemetry out of range") из PDF, но отдельный от отказа борта:
    // отбракованный пакет не переводит полёт в Fault.
    void telemetryRejected(quint8 systemId, const QString& reason);
    void dataIgnored(quint8 systemId, quint64 ignored);
    void quarantineStarted(quint8 systemId, int durationMs, const QString& reason);
    void quarantineEnded(quint8 systemId, quint64 ignoredDuringQuarantine);
private:
    struct Source {
        bool hasLast = false;
        double lastAltitude = 0.0;
        QElapsedTimer lastAcceptedTimer;
        QDateTime lastAccepted;
        int invalidInRow = 0;
        bool quarantined = false;
        quint64 ignoredInQuarantine = 0;
        QTimer* quarantineTimer = nullptr;
    };
    bool ignoreIfQuarantined(quint8 systemId);
    void startQuarantine(quint8 systemId, const QString& reason);
    void endQuarantine(quint8 systemId);
    QHash<quint8, Source> m_sources;
    int m_quarantineMs = defaultQuarantineMs;
    quint64 m_accepted = 0;
    quint64 m_rejected = 0;
    quint64 m_ignored = 0;
};
