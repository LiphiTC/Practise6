#pragma once

#include "flightstatemachine.h"
#include "linkmonitor.h"
#include <QDateTime>
#include <QMainWindow>
#include <QtCharts/QChart>
#include <QtCharts/QLineSeries>
#include <QtCharts/QValueAxis>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
QT_CHARTS_USE_NAMESPACE
#endif

QT_BEGIN_NAMESPACE
namespace Ui { class MainWindow; }
QT_END_NAMESPACE
class CommandTracker;
class FlightAudio;
class MyProtocolManager;
class Scene3D;
class TelemetryModel;
class TelemetryValidator;
class UavSimulator;

// Представление НСУ: только виджеты и реакция на сигналы модели и сетевого слоя.
// Проверок диапазонов, CRC и таблицы переходов здесь нет.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;
    static constexpr int chartPointLimit = 300;
    static constexpr int tableRowLimit = 200;
    static constexpr int logLimit = 500;
private slots:
    void onStartLinkClicked();
    void onStopLinkClicked();
    void onArmClicked();
    void onTakeoffClicked();
    void onLandClicked();
    void onStopClicked();
    void onAutonomousClicked();
    void onStartUavClicked();
    void onDisconnectUavClicked();
    void onModeChanged(FlightMode mode);
    void onTransitionAccepted(FlightMode from, FlightMode to, const QString& cause);
    void onTransitionRejected(FlightMode from, FlightMode to, const QString& reason);
    void onTransitionReverted(FlightMode from, FlightMode to, const QString& reason);
    void onLinkStateChanged(LinkState state);
    void onPacketReceived();
    void onPacketsLost(quint64 count, quint64 total);
    void onPacketRejected(quint64 errors, const QString& reason);
    void onRegistered(quint8 systemId);
    void onProtocolError(const QString& message);
    void onTelemetryChanged(double latitude, double longitude, double altitude, double climbRate);
    void updateChart(double latitude, double longitude, double altitude, double climbRate);
    void updateTable(double latitude, double longitude, double altitude, double climbRate);
    void updateScene(double latitude, double longitude, double altitude, double climbRate);
    void onBoardModeChanged(int boardMode);
    void onAutonomousChanged(bool autonomous);
    void onFaultDetected(const QString& reason);
    void onFaultCleared();
    void onTelemetryRejected(quint8 systemId, const QString& reason);
    void onQuarantineStarted(quint8 systemId, int durationMs, const QString& reason);
    void onQuarantineEnded(quint8 systemId, quint64 ignored);
    void onCommandSent(int command, double param);
    void onCommandResent(int command, double param, int attempt);
    void onCommandAcknowledged(int command, bool accepted, const QString& text);
    void onCommandTimedOut(int command, const QString& reason);
    void onUavRunningChanged(bool running);
    void onUavRegistered(const QString& address, quint16 port);
    void onUavCommandReceived(int command, int result);
    void onUavAutonomyChanged(bool autonomous);
    void onUavRestoreAttempt(int attempt);
private:
    enum class Severity { Info, Warning, Critical };
    void requestMode(FlightMode next, const QString& caption);
    bool confirmIfDegraded(const QString& caption);
    bool commandsAvailable() const;
    void updateCommandButtons();
    void refreshQuality();
    void refreshVehicle();
    void refreshAutonomy();
    void setDataTrust(const QString& text, const QString& color);
    void logCommand(const QString& text);
    void log(Severity severity, int systemId, const QString& category, const QString& message);
    int vehicleId() const;

    Ui::MainWindow* ui;
    TelemetryModel* m_telemetryModel;
    TelemetryValidator* m_validator;
    MyProtocolManager* m_protocolManager;
    LinkMonitor* m_linkMonitor;
    CommandTracker* m_commandTracker;
    FlightStateMachine* m_stateMachine;
    UavSimulator* m_uavSimulator;
    FlightAudio* m_audio;
    Scene3D* m_scene;
    QChart* m_chart;
    QLineSeries* m_altitudeSeries;
    QValueAxis* m_timeAxis;
    QValueAxis* m_altitudeAxis;
    QDateTime m_chartStart;
    QDateTime m_lastTableRow;
    QDateTime m_lastRoutePoint;
    bool m_everConnected = false;
    bool m_autonomyEnabled = false;
};
