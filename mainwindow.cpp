#include "mainwindow.h"
#include "commandtracker.h"
#include "flightaudio.h"
#include "myprotocolmanager.h"
#include "scene3d.h"
#include "telemetrymodel.h"
#include "telemetryvalidator.h"
#include "uavsimulator.h"
#include <QHeaderView>
#include <QMessageBox>
#include <QStatusBar>
#include <QTime>
#include <QtCharts/QChartView>
#include <algorithm>
#include "ui_mainwindow.h"

namespace {
const QString uavName = "UAV";
const QString gray = "#7d8590";
const QString yellow = "#e8b90e";
const QString green = "#27946f";
const QString amber = "#d07618";
const QString red = "#d43b3b";
const QString blue = "#278bc4";
// Цветная плашка режима и состояния связи; на жёлтом фоне текст тёмный.
QString chip(const QString& color)
{
    return QString("background-color: %1; color: %2; border-radius: 6px; padding: 6px;")
        .arg(color, color == yellow ? "#2b2b2b" : "white");
}
QString textColor(const QString& color) { return QString("color: %1; font-weight: bold;").arg(color); }
// Вариант 3 задания 1: Idle — серый, Armed — жёлтый, полётные режимы — зелёный, Fault — красный.
QString modeColor(FlightMode mode)
{
    switch (mode) {
    case FlightMode::Idle: return gray;
    case FlightMode::Armed: return yellow;
    case FlightMode::Fault: return red;
    default: return green;
    }
}
QString buttonCaption(FlightMode mode)
{
    switch (mode) {
    case FlightMode::Armed: return "«Армировать»";
    case FlightMode::Takeoff: return "«Взлёт»";
    case FlightMode::Return: return "«Стоп»";
    case FlightMode::Land: return "«Посадка»";
    default: return FlightStateMachine::modeName(mode);
    }
}
// Площадка Scene3D 600 × 400 м, дом — в её центре.
Point3D scenePoint(const Point3D& local) { return {300 + local.x, 200 + local.y, local.z}; }
// Вероятность ответа эмулятора в порядке пунктов comboAckPolicy.
constexpr int ackPolicies[] = {100, 50, 0};
}

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent), ui(new Ui::MainWindow)
{
    ui->setupUi(this);
    m_telemetryModel = new TelemetryModel(this);
    m_telemetryModel->setObjectName("telemetryModel");
    m_validator = new TelemetryValidator(this);
    m_validator->setObjectName("telemetryValidator");
    m_protocolManager = new MyProtocolManager(this);
    m_protocolManager->setObjectName("protocolManager");
    m_linkMonitor = new LinkMonitor(this);
    m_linkMonitor->setObjectName("linkMonitor");
    m_commandTracker = new CommandTracker(this);
    m_commandTracker->setObjectName("commandTracker");
    m_stateMachine = new FlightStateMachine(this);
    m_stateMachine->setObjectName("stateMachine");
    m_uavSimulator = new UavSimulator(this);
    m_uavSimulator->setObjectName("uavSimulator");
    m_audio = new FlightAudio(this);

    m_altitudeSeries = new QLineSeries();
    m_altitudeSeries->setName("Высота после валидации, м");
    m_altitudeSeries->setPen(QPen(QColor(blue), 2));
    m_chart = new QChart();
    m_chart->addSeries(m_altitudeSeries);
    m_chart->setTitle("Высота БПЛА");
    m_chart->legend()->setVisible(true);
    m_chart->legend()->setAlignment(Qt::AlignBottom);
    m_chart->setAnimationOptions(QChart::NoAnimation);
    m_timeAxis = new QValueAxis(m_chart);
    m_timeAxis->setTitleText("Время приёма, с");
    m_timeAxis->setRange(0, 10);
    m_altitudeAxis = new QValueAxis(m_chart);
    m_altitudeAxis->setTitleText("м");
    m_altitudeAxis->setRange(0, 10);
    m_chart->addAxis(m_timeAxis, Qt::AlignBottom);
    m_chart->addAxis(m_altitudeAxis, Qt::AlignLeft);
    m_altitudeSeries->attachAxis(m_timeAxis);
    m_altitudeSeries->attachAxis(m_altitudeAxis);
    ui->chartView->setChart(m_chart);
    ui->chartView->setRenderHint(QPainter::Antialiasing);

    ui->tableTelemetry->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_scene = new Scene3D(ui->sceneHost);
    ui->sceneLayout->addWidget(m_scene);
    m_scene->setDrone(uavName, {}, QColor(blue));
    m_scene->setSelected(uavName);
    m_scene->setTarget(300, 200, ui->spinTakeoffAltitude->value());
    ui->splitter->setSizes({460, 860});
    ui->rightSplitter->setSizes({450, 360});
    ui->btnStopLink->setEnabled(false);
    ui->btnDisconnectUav->setEnabled(false);
    updateCommandButtons();

    // Цепочка данных: сеть → валидатор → модель. Отбракованное до модели не доходит.
    connect(m_protocolManager, &MyProtocolManager::telemetryReceived, m_validator, &TelemetryValidator::onTelemetry);
    connect(m_protocolManager, &MyProtocolManager::heartbeatReceived, m_validator, &TelemetryValidator::onHeartbeat);
    connect(m_validator, &TelemetryValidator::telemetryValidated, m_telemetryModel, &TelemetryModel::updateTelemetry);
    connect(m_validator, &TelemetryValidator::heartbeatValidated, m_telemetryModel, &TelemetryModel::updateStatus);
    connect(m_protocolManager, &MyProtocolManager::packetReceived, m_linkMonitor, &LinkMonitor::onPacketReceived);
    // Команды: трекер повторяет, менеджер отправляет, ответ возвращается в трекер и автомат.
    connect(m_commandTracker, &CommandTracker::commandSent, m_protocolManager, &MyProtocolManager::transmitCommand);
    connect(m_commandTracker, &CommandTracker::resendCommand, m_protocolManager, &MyProtocolManager::transmitCommand);
    connect(m_protocolManager, &MyProtocolManager::commandAckReceived, m_commandTracker, &CommandTracker::onAckReceived);
    connect(m_commandTracker, &CommandTracker::commandAcknowledged, m_stateMachine, &FlightStateMachine::onCommandAcknowledged);
    connect(m_commandTracker, &CommandTracker::commandTimedOut, m_stateMachine, &FlightStateMachine::onCommandFailed);
    // Шаг 3 задания 1: fault_detected модели → Fault; режим борта завершает взлёт, посадку и RTL.
    connect(m_telemetryModel, &TelemetryModel::faultDetected, m_stateMachine, &FlightStateMachine::onFault);
    connect(m_telemetryModel, &TelemetryModel::boardModeChanged, m_stateMachine, &FlightStateMachine::onBoardMode);

    // Окно только подписано на результаты.
    connect(m_stateMachine, &FlightStateMachine::modeChanged, this, &MainWindow::onModeChanged);
    connect(m_stateMachine, &FlightStateMachine::transitionAccepted, this, &MainWindow::onTransitionAccepted);
    connect(m_stateMachine, &FlightStateMachine::transitionRejected, this, &MainWindow::onTransitionRejected);
    connect(m_stateMachine, &FlightStateMachine::transitionReverted, this, &MainWindow::onTransitionReverted);
    connect(m_linkMonitor, &LinkMonitor::linkStateChanged, this, &MainWindow::onLinkStateChanged);
    connect(m_protocolManager, &MyProtocolManager::packetReceived, this, &MainWindow::onPacketReceived);
    connect(m_protocolManager, &MyProtocolManager::packetsLost, this, &MainWindow::onPacketsLost);
    connect(m_protocolManager, &MyProtocolManager::packetRejected, this, &MainWindow::onPacketRejected);
    connect(m_protocolManager, &MyProtocolManager::registered, this, &MainWindow::onRegistered);
    connect(m_protocolManager, &MyProtocolManager::errorOccurred, this, &MainWindow::onProtocolError);
    connect(m_telemetryModel, &TelemetryModel::telemetryChanged, this, &MainWindow::onTelemetryChanged);
    connect(m_telemetryModel, &TelemetryModel::telemetryChanged, this, &MainWindow::updateChart);
    connect(m_telemetryModel, &TelemetryModel::telemetryChanged, this, &MainWindow::updateTable);
    connect(m_telemetryModel, &TelemetryModel::telemetryChanged, this, &MainWindow::updateScene);
    connect(m_telemetryModel, &TelemetryModel::boardModeChanged, this, &MainWindow::onBoardModeChanged);
    connect(m_telemetryModel, &TelemetryModel::autonomousChanged, this, &MainWindow::onAutonomousChanged);
    connect(m_telemetryModel, &TelemetryModel::faultDetected, this, &MainWindow::onFaultDetected);
    connect(m_telemetryModel, &TelemetryModel::faultCleared, this, &MainWindow::onFaultCleared);
    connect(m_validator, &TelemetryValidator::telemetryRejected, this, &MainWindow::onTelemetryRejected);
    connect(m_validator, &TelemetryValidator::quarantineStarted, this, &MainWindow::onQuarantineStarted);
    connect(m_validator, &TelemetryValidator::quarantineEnded, this, &MainWindow::onQuarantineEnded);
    connect(m_validator, &TelemetryValidator::dataIgnored, this, &MainWindow::refreshQuality);
    connect(m_commandTracker, &CommandTracker::commandSent, this, &MainWindow::onCommandSent);
    connect(m_commandTracker, &CommandTracker::resendCommand, this, &MainWindow::onCommandResent);
    connect(m_commandTracker, &CommandTracker::commandAcknowledged, this, &MainWindow::onCommandAcknowledged);
    connect(m_commandTracker, &CommandTracker::commandTimedOut, this, &MainWindow::onCommandTimedOut);
    connect(m_uavSimulator, &UavSimulator::runningChanged, this, &MainWindow::onUavRunningChanged);
    connect(m_uavSimulator, &UavSimulator::registered, this, &MainWindow::onUavRegistered);
    connect(m_uavSimulator, &UavSimulator::commandReceived, this, &MainWindow::onUavCommandReceived);
    connect(m_uavSimulator, &UavSimulator::autonomyChanged, this, &MainWindow::onUavAutonomyChanged);
    connect(m_uavSimulator, &UavSimulator::restoreAttempt, this, &MainWindow::onUavRestoreAttempt);
    connect(m_uavSimulator, &UavSimulator::gcsLinkChanged, this, [this](bool connected) {
        log(connected ? Severity::Info : Severity::Warning, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
            connected ? "Борт снова слышит НСУ" : "Борт: от НСУ ничего нет 3 с");
    });
    connect(m_uavSimulator, &UavSimulator::errorOccurred, this, [this](const QString& message) {
        ui->labelUavStatus->setText(message);
        log(Severity::Warning, m_uavSimulator->systemId(), "ЭМУЛЯТОР", message);
    });

    connect(ui->btnStartLink, &QPushButton::clicked, this, &MainWindow::onStartLinkClicked);
    connect(ui->btnStopLink, &QPushButton::clicked, this, &MainWindow::onStopLinkClicked);
    connect(ui->btnArm, &QPushButton::clicked, this, &MainWindow::onArmClicked);
    connect(ui->btnTakeoff, &QPushButton::clicked, this, &MainWindow::onTakeoffClicked);
    connect(ui->btnLand, &QPushButton::clicked, this, &MainWindow::onLandClicked);
    connect(ui->btnStop, &QPushButton::clicked, this, &MainWindow::onStopClicked);
    connect(ui->btnAutonomous, &QPushButton::clicked, this, &MainWindow::onAutonomousClicked);
    connect(ui->btnStartUav, &QPushButton::clicked, this, &MainWindow::onStartUavClicked);
    connect(ui->btnDisconnectUav, &QPushButton::clicked, this, &MainWindow::onDisconnectUavClicked);
    connect(ui->btnCorruptCoords, &QPushButton::clicked, this, [this] {
        m_uavSimulator->corruptCoordinates(ui->spinBadPackets->value());
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
            QString("Следующие пакеты TELEMETRY (%1 шт.): широта 999.0").arg(ui->spinBadPackets->value()));
    });
    connect(ui->btnAltitudeJump, &QPushButton::clicked, this, [this] {
        m_uavSimulator->injectAltitudeJump();
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР", "Следующий пакет TELEMETRY: высота +800 м за один тик");
    });
    connect(ui->btnCorruptPacket, &QPushButton::clicked, this, [this] {
        m_uavSimulator->corruptNextPacket();
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
            "Следующий пакет: инвертирован байт полезной нагрузки после расчёта CRC");
    });
    connect(ui->btnDropPackets, &QPushButton::clicked, this, [this] {
        m_uavSimulator->dropNextPackets(3);
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР", "Три следующих пакета не будут отправлены (seq израсходованы)");
    });
    connect(ui->checkSensorFailure, &QCheckBox::toggled, m_uavSimulator, &UavSimulator::setSensorFailure);
    connect(ui->checkLinkBroken, &QCheckBox::toggled, this, [this](bool broken) {
        m_uavSimulator->setLinkBroken(broken);
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
            broken ? "Обрыв канала: пакеты не проходят ни в одну сторону, борт продолжает полёт" : "Радиоканал снова работает");
    });
    connect(ui->comboAckPolicy, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        m_uavSimulator->setAckProbability(ackPolicies[std::clamp(index, 0, 2)]);
        log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
            QString("Ответ на команды с вероятностью %1 %").arg(m_uavSimulator->ackProbability()));
    });
    connect(ui->checkSound, &QCheckBox::toggled, m_audio, &FlightAudio::set_enabled);
    connect(ui->spinTakeoffAltitude, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double altitude) {
        m_scene->setTarget(300, 200, altitude);
    });
    connect(ui->zoomInButton, &QPushButton::clicked, this, [this] { m_scene->zoom(0.8f); });
    connect(ui->zoomOutButton, &QPushButton::clicked, this, [this] { m_scene->zoom(1.25f); });
    connect(ui->focusButton, &QPushButton::clicked, m_scene, &Scene3D::focusDrone);
    connect(ui->overviewButton, &QPushButton::clicked, m_scene, &Scene3D::resetCamera);
    log(Severity::Info, myproto::STATION_SYSID, "НСУ", "Готова: режим Idle, связь Lost. Откройте канал — НСУ зарегистрируется на борту");
}

MainWindow::~MainWindow()
{
    m_audio->stop();
    delete ui;
}
void MainWindow::onStartLinkClicked()
{
    const quint16 port = static_cast<quint16>(ui->spinListenPort->value());
    const QString vehicle = QString("%1:%2").arg(ui->lineVehicleAddress->text()).arg(ui->spinVehiclePort->value());
    if (!m_protocolManager->start(port, ui->lineVehicleAddress->text(), static_cast<quint16>(ui->spinVehiclePort->value()),
                                  ui->lineReplyAddress->text()))
        return;
    ui->labelPort->setText(QString("UDP-порт %1 открыт").arg(port));
    ui->labelPort->setStyleSheet(textColor(green));
    ui->labelRegistration->setText(QString("CMD_REGISTRATION → %1, ответ на %2:%3").arg(vehicle, ui->lineReplyAddress->text()).arg(port));
    ui->labelRegistration->setStyleSheet(textColor(amber));
    ui->labelErrorStatus->setText("Ошибок нет");
    ui->labelErrorStatus->setStyleSheet("");
    for (QWidget* field : {static_cast<QWidget*>(ui->btnStartLink), static_cast<QWidget*>(ui->spinListenPort),
                           static_cast<QWidget*>(ui->lineVehicleAddress), static_cast<QWidget*>(ui->spinVehiclePort),
                           static_cast<QWidget*>(ui->lineReplyAddress)})
        field->setEnabled(false);
    ui->btnStopLink->setEnabled(true);
    log(Severity::Info, myproto::STATION_SYSID, "СВЯЗЬ",
        QString("UDP-порт %1 открыт, CMD_REGISTRATION отправлен борту %2").arg(port).arg(vehicle));
    updateCommandButtons();
}
void MainWindow::onStopLinkClicked()
{
    m_protocolManager->stop();
    m_commandTracker->cancelAll("Канал закрыт до получения подтверждения");
    m_linkMonitor->reset();
    ui->labelPort->setText("UDP-порт закрыт");
    ui->labelPort->setStyleSheet("");
    ui->labelRegistration->setText("Не отправлена");
    ui->labelRegistration->setStyleSheet("");
    for (QWidget* field : {static_cast<QWidget*>(ui->btnStartLink), static_cast<QWidget*>(ui->spinListenPort),
                           static_cast<QWidget*>(ui->lineVehicleAddress), static_cast<QWidget*>(ui->spinVehiclePort),
                           static_cast<QWidget*>(ui->lineReplyAddress)})
        field->setEnabled(true);
    ui->btnStopLink->setEnabled(false);
    log(Severity::Info, myproto::STATION_SYSID, "СВЯЗЬ", "UDP-порт закрыт оператором");
    updateCommandButtons();
}
void MainWindow::onArmClicked() { requestMode(FlightMode::Armed, "Армировать"); }
void MainWindow::onTakeoffClicked() { requestMode(FlightMode::Takeoff, "Взлёт"); }
void MainWindow::onLandClicked() { requestMode(FlightMode::Land, "Посадка"); }
// «Стоп» прерывает полёт возвратом домой (Cruise → Return, CMD_RETURN).
void MainWindow::onStopClicked() { requestMode(FlightMode::Return, "Стоп"); }
void MainWindow::onAutonomousClicked()
{
    if (!confirmIfDegraded("Автономный режим")) return;
    // Режим не меняется (команда лишь разрешает борту RTL при потере связи), но решает автомат:
    // в Fault он её отклонит, причина придёт сигналом transitionRejected.
    if (m_stateMachine->requestAutonomy()) m_commandTracker->sendCommand(myproto::CMD_AUTONOMOUS);
}
void MainWindow::requestMode(FlightMode next, const QString& caption)
{
    if (!confirmIfDegraded(caption)) return;
    // Решение принимает только модель состояний; причина отказа придёт сигналом transitionRejected.
    const bool linkOk = m_linkMonitor->isLinkOk();
    const bool navOk = m_validator->isNavigationOk(static_cast<quint8>(vehicleId()));
    if (!m_stateMachine->requestTransition(next, linkOk, navOk)) return;
    const double param = next == FlightMode::Takeoff ? ui->spinTakeoffAltitude->value() : 0.0;
    m_commandTracker->sendCommand(FlightStateMachine::commandFor(next), param);
}
bool MainWindow::confirmIfDegraded(const QString& caption)
{
    if (m_linkMonitor->state() != LinkState::Degraded) return true;
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        "Канал деградирует",
        QString("Канал деградирует: пакетов нет больше 1 с, данные могут быть устаревшими.\nОтправить команду «%1»?").arg(caption),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        log(Severity::Warning, vehicleId(), "КОМАНДА", QString("«%1» отменена оператором: канал деградирует").arg(caption));
        return false;
    }
    // Пока был открыт диалог, связь могла пропасть совсем — тогда кнопки уже заблокированы.
    if (!commandsAvailable()) {
        log(Severity::Warning, vehicleId(), "КОМАНДА", QString("«%1» не отправлена: связь потеряна во время подтверждения").arg(caption));
        return false;
    }
    log(Severity::Warning, vehicleId(), "КОМАНДА", QString("«%1» подтверждена оператором при деградации канала").arg(caption));
    return true;
}
bool MainWindow::commandsAvailable() const
{
    // Lost — связи нет; Recovering — данные ещё не проверены. В Degraded команды требуют подтверждения.
    const LinkState state = m_linkMonitor->state();
    return m_protocolManager->isListening() && (state == LinkState::Normal || state == LinkState::Degraded);
}
void MainWindow::updateCommandButtons()
{
    const bool enabled = commandsAvailable();
    for (QPushButton* button : {ui->btnArm, ui->btnTakeoff, ui->btnLand, ui->btnStop, ui->btnAutonomous})
        button->setEnabled(enabled);
}
void MainWindow::onModeChanged(FlightMode mode)
{
    // Вариант 3 задания 1: цвет меняется только здесь, по сигналу modeChanged, без опроса.
    ui->labelFlightMode->setText(FlightStateMachine::modeName(mode));
    ui->labelFlightMode->setStyleSheet(chip(modeColor(mode)));
    QStringList targets;
    for (const FlightMode next : FlightStateMachine::operatorTargets(mode)) targets << buttonCaption(next);
    if (targets.isEmpty()) ui->labelAllowedCommands->setText("Команд нет: режим сменится по данным борта");
    else if (targets.size() == 1) ui->labelAllowedCommands->setText("Доступна только команда " + targets.first());
    else ui->labelAllowedCommands->setText("Доступны команды: " + targets.join(", "));
}
void MainWindow::onTransitionAccepted(FlightMode from, FlightMode to, const QString& cause)
{
    const QString text = QString("Переход %1 → %2: %3")
        .arg(FlightStateMachine::modeName(from), FlightStateMachine::modeName(to), cause);
    ui->labelModeStatus->setText(text);
    ui->labelModeStatus->setStyleSheet(textColor(to == FlightMode::Fault ? red : green));
    log(to == FlightMode::Fault ? Severity::Critical : Severity::Info, vehicleId(), "РЕЖИМ", text);
    if (to == FlightMode::Fault) {
        statusBar()->showMessage("Fault: доступна только посадка", 5000);
        m_audio->alert();
    }
}
void MainWindow::onTransitionRejected(FlightMode, FlightMode, const QString& reason)
{
    // Шаг 2 задания 1: отклонённый переход — красным с причиной и в журнал.
    ui->labelModeStatus->setText(reason);
    ui->labelModeStatus->setStyleSheet(textColor(red));
    log(Severity::Warning, vehicleId(), "РЕЖИМ", "Отклонено: " + reason);
    statusBar()->showMessage(reason, 5000);
}
void MainWindow::onTransitionReverted(FlightMode from, FlightMode to, const QString& reason)
{
    const QString text = QString("%1 не подтверждён (%2): режим возвращён в %3")
        .arg(FlightStateMachine::modeName(from), reason, FlightStateMachine::modeName(to));
    ui->labelModeStatus->setText(text);
    ui->labelModeStatus->setStyleSheet(textColor(red));
    log(Severity::Warning, vehicleId(), "РЕЖИМ", text);
}
void MainWindow::onLinkStateChanged(LinkState state)
{
    switch (state) {
    case LinkState::Normal:
        ui->labelLinkState->setText("Связь в норме");
        ui->labelLinkState->setStyleSheet(chip(green));
        log(Severity::Info, vehicleId(), "СВЯЗЬ", m_everConnected ? "Связь восстановлена" : "Связь установлена");
        statusBar()->showMessage(m_everConnected ? "Связь восстановлена" : "Связь установлена", 5000);
        m_everConnected = true;
        // Надпись «Связь потеряна…» заменяется фактическим состоянием борта: autonomousChanged
        // приходит только при смене флага, а борт мог и не уйти в RTL (например, стоял на земле).
        refreshAutonomy();
        break;
    case LinkState::Degraded:
        ui->labelLinkState->setText("Канал деградирует");
        ui->labelLinkState->setStyleSheet(chip(yellow));
        log(Severity::Warning, vehicleId(), "СВЯЗЬ", "Канал деградирует: пакетов нет больше 1 с, команды — только с подтверждением");
        break;
    case LinkState::Lost:
        ui->labelLinkState->setText("Связь потеряна");
        ui->labelLinkState->setStyleSheet(chip(red));
        setDataTrust("Данные устарели: нет связи", gray);
        if (!m_protocolManager->isListening()) {
            log(Severity::Info, myproto::STATION_SYSID, "СВЯЗЬ", "Канал закрыт: связи с бортом нет");
            break;
        }
        log(Severity::Critical, vehicleId(), "СВЯЗЬ", "Связь потеряна: пакетов нет больше 3 с, команды заблокированы");
        statusBar()->showMessage("Связь потеряна: команды заблокированы");
        m_audio->alert();
        if (m_autonomyEnabled) {
            ui->labelAutonomy->setText("Связь потеряна: борт с разрешённой автономией уйдёт в RTL");
            ui->labelAutonomy->setStyleSheet(textColor(amber));
        }
        break;
    case LinkState::Recovering:
        ui->labelLinkState->setText("Восстановление, проверка данных");
        ui->labelLinkState->setStyleSheet(chip(blue));
        log(Severity::Info, vehicleId(), "СВЯЗЬ", "Пакеты снова поступают: восстановление, проверка актуальности данных");
        break;
    }
    updateCommandButtons();
}
void MainWindow::onPacketReceived()
{
    refreshQuality();
    ui->labelLastPacket->setText(m_protocolManager->lastPacketTime().toString("hh:mm:ss.zzz"));
}
void MainWindow::onPacketsLost(quint64 count, quint64 total)
{
    refreshQuality();
    log(Severity::Warning, vehicleId(), "ПОТЕРИ", QString("Пропуск в seq: потеряно %1 (всего %2)").arg(count).arg(total));
}
void MainWindow::onPacketRejected(quint64, const QString& reason)
{
    refreshQuality();
    ui->labelErrorStatus->setText("Пакет отбракован: " + reason);
    ui->labelErrorStatus->setStyleSheet(textColor(red));
    // sysid повреждённого пакета недостоверен: в журнал — «?».
    log(Severity::Warning, -1, "CRC", "Пакет отбракован, данные не применены: " + reason);
}
void MainWindow::onRegistered(quint8 systemId)
{
    ui->labelRegistration->setText(QString("Принята бортом sysid=%1, ответы на %2:%3")
        .arg(systemId).arg(ui->lineReplyAddress->text()).arg(m_protocolManager->listenPort()));
    ui->labelRegistration->setStyleSheet(textColor(green));
    log(Severity::Info, systemId, "РЕГИСТРАЦИЯ", "REGISTRATION_ACK: борт знает адрес НСУ и начал передачу");
}
void MainWindow::onProtocolError(const QString& message)
{
    ui->labelErrorStatus->setText(message);
    ui->labelErrorStatus->setStyleSheet(textColor(red));
    log(Severity::Warning, myproto::STATION_SYSID, "СЕТЬ", message);
}
void MainWindow::onTelemetryChanged(double latitude, double longitude, double altitude, double climbRate)
{
    ui->labelLatitude->setText(QString::number(latitude, 'f', 7));
    ui->labelLongitude->setText(QString::number(longitude, 'f', 7));
    ui->labelAltitude->setText(QString::number(altitude, 'f', 1) + " м");
    ui->labelClimbRate->setText(QString::number(climbRate, 'f', 1) + " м/с");
    setDataTrust("Данные достоверны", green);
    if (altitude > 0.5) m_audio->start();
    else m_audio->stop();
}
void MainWindow::updateChart(double, double, double altitude, double)
{
    // Ось времени — реальное время приёма; серия создана один раз и только дополняется.
    const QDateTime received = m_telemetryModel->lastUpdate();
    if (!m_chartStart.isValid()) m_chartStart = received;
    const double time = m_chartStart.msecsTo(received) / 1000.0;
    m_altitudeSeries->append(time, altitude);
    if (m_altitudeSeries->count() > chartPointLimit) m_altitudeSeries->remove(0);
    double high = 10;
    for (const QPointF& point : m_altitudeSeries->points()) high = std::max(high, point.y() * 1.1);
    const double begin = m_altitudeSeries->at(0).x();
    m_timeAxis->setRange(begin, std::max(begin + 10, time));
    m_altitudeAxis->setRange(0, high);
}
void MainWindow::updateTable(double latitude, double longitude, double altitude, double climbRate)
{
    // Не чаще одной строки в секунду и не больше 200 строк.
    const QDateTime received = m_telemetryModel->lastUpdate();
    if (m_lastTableRow.isValid() && m_lastTableRow.msecsTo(received) < 1000) return;
    m_lastTableRow = received;
    const int row = ui->tableTelemetry->rowCount();
    ui->tableTelemetry->insertRow(row);
    const QStringList values{received.toString("hh:mm:ss"), QString::number(m_telemetryModel->systemId()),
        QString::number(latitude, 'f', 7), QString::number(longitude, 'f', 7), QString::number(altitude, 'f', 1),
        QString::number(climbRate, 'f', 1), MyProtocolParser::boardModeName(m_telemetryModel->boardMode())};
    for (int column = 0; column < values.size(); ++column)
        ui->tableTelemetry->setItem(row, column, new QTableWidgetItem(values[column]));
    if (ui->tableTelemetry->rowCount() > tableRowLimit) ui->tableTelemetry->removeRow(0);
    ui->tableTelemetry->scrollToBottom();
}
void MainWindow::updateScene(double, double, double, double)
{
    const Point3D point = scenePoint(m_telemetryModel->localPosition());
    const QDateTime received = m_telemetryModel->lastUpdate();
    // Маркер движется с каждым пакетом, отрезок следа добавляется раз в секунду.
    if (!m_lastRoutePoint.isValid() || m_lastRoutePoint.msecsTo(received) >= 1000) {
        m_scene->appendRoutePoint(uavName, point);
        m_lastRoutePoint = received;
    } else {
        m_scene->setDronePosition(uavName, point);
    }
}
void MainWindow::onBoardModeChanged(int boardMode)
{
    refreshVehicle();
    log(Severity::Info, vehicleId(), "БОРТ", "Режим борта по HEARTBEAT: " + MyProtocolParser::boardModeName(boardMode));
}
void MainWindow::onAutonomousChanged(bool autonomous)
{
    refreshAutonomy();
    if (autonomous) {
        // Вариант 3 задания 3: НСУ показывает, что борт действует сам.
        log(Severity::Warning, vehicleId(), "АВТОНОМИЯ", ui->labelAutonomy->text());
        statusBar()->showMessage(ui->labelAutonomy->text(), 5000);
    } else {
        log(Severity::Info, vehicleId(), "АВТОНОМИЯ", "Автономный режим борта завершён: управление у НСУ");
    }
}
void MainWindow::onFaultDetected(const QString& reason)
{
    refreshVehicle();
    log(Severity::Critical, vehicleId(), "АВАРИЯ", reason);
}
void MainWindow::onFaultCleared()
{
    refreshVehicle();
    log(Severity::Info, vehicleId(), "БОРТ", "Сенсоры борта снова в норме");
}
void MainWindow::onTelemetryRejected(quint8 systemId, const QString& reason)
{
    refreshQuality();
    ui->labelErrorStatus->setText("Отбраковано валидатором: " + reason);
    ui->labelErrorStatus->setStyleSheet(textColor(red));
    log(Severity::Warning, systemId, "ВАЛИДАЦИЯ", "Пакет отбракован, модель не изменена: " + reason);
}
void MainWindow::onQuarantineStarted(quint8 systemId, int durationMs, const QString& reason)
{
    setDataTrust("Данные недоверенные", red);
    const QString text = QString("Три некорректных пакета подряд: источник недоверенный на %1 с, его данные игнорируются (%2)")
        .arg(durationMs / 1000.0, 0, 'f', 0).arg(reason);
    log(Severity::Critical, systemId, "КАРАНТИН", text);
    statusBar()->showMessage("Данные недоверенные: карантин источника", 5000);
}
void MainWindow::onQuarantineEnded(quint8 systemId, quint64 ignored)
{
    setDataTrust("Карантин снят, ожидание данных", gray);
    refreshQuality();
    log(Severity::Info, systemId, "КАРАНТИН", QString("Карантин снят: проигнорировано пакетов — %1").arg(ignored));
}
void MainWindow::onCommandSent(int command, double param)
{
    const QString name = MyProtocolParser::commandName(command);
    const QString detail = command == myproto::CMD_TAKEOFF ? QString(", высота %1 м").arg(param) : QString();
    ui->labelCommandStatus->setText(QString("Статус: %1 отправлена, ожидание COMMAND_ACK (попытка 1/%2)")
        .arg(name).arg(CommandTracker::maxAttempts));
    ui->labelCommandStatus->setStyleSheet(textColor(amber));
    logCommand(QString("%1%2: попытка 1/%3").arg(name, detail).arg(CommandTracker::maxAttempts));
    log(Severity::Info, vehicleId(), "КОМАНДА", "Отправлена " + name + detail);
}
void MainWindow::onCommandResent(int command, double, int attempt)
{
    const QString name = MyProtocolParser::commandName(command);
    const QString text = QString("нет COMMAND_ACK за 1 с — повтор, попытка %1/%2").arg(attempt).arg(CommandTracker::maxAttempts);
    ui->labelCommandStatus->setText(QString("Статус: %1 — %2").arg(name, text));
    ui->labelCommandStatus->setStyleSheet(textColor(amber));
    logCommand(name + ": " + text);
    log(Severity::Warning, vehicleId(), "КОМАНДА", name + ": " + text);
}
void MainWindow::onCommandAcknowledged(int command, bool accepted, const QString& text)
{
    const QString name = MyProtocolParser::commandName(command);
    ui->labelCommandStatus->setText(QString("Статус: %1 — %2").arg(name, text));
    ui->labelCommandStatus->setStyleSheet(textColor(accepted ? green : red));
    logCommand(QString("%1: COMMAND_ACK — %2").arg(name, text));
    log(accepted ? Severity::Info : Severity::Warning, vehicleId(), "КОМАНДА", name + ": " + text);
    if (command == myproto::CMD_AUTONOMOUS && accepted) {
        m_autonomyEnabled = true;
        refreshAutonomy();
    }
}
void MainWindow::onCommandTimedOut(int command, const QString& reason)
{
    const QString name = MyProtocolParser::commandName(command);
    ui->labelCommandStatus->setText(QString("Статус: %1 — %2").arg(name, reason));
    ui->labelCommandStatus->setStyleSheet(textColor(red));
    logCommand(QString("%1: %2 (попыток: %3)").arg(name, reason).arg(CommandTracker::maxAttempts));
    log(Severity::Critical, vehicleId(), "КОМАНДА", name + ": " + reason);
}
void MainWindow::onStartUavClicked()
{
    m_uavSimulator->setLocalPort(static_cast<quint16>(ui->spinUavPort->value()));
    m_uavSimulator->start();
}
void MainWindow::onDisconnectUavClicked()
{
    m_uavSimulator->stop();
}
void MainWindow::onUavRunningChanged(bool running)
{
    ui->btnStartUav->setEnabled(!running);
    ui->btnDisconnectUav->setEnabled(running);
    ui->spinUavPort->setEnabled(!running);
    const QString text = running ? QString("Эмулятор слушает порт %1 и ждёт CMD_REGISTRATION").arg(m_uavSimulator->localPort())
                                 : QString("Эмулятор остановлен: передачи нет, регистрация забыта");
    ui->labelUavStatus->setText(text);
    log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР", text);
}
void MainWindow::onUavRegistered(const QString& address, quint16 port)
{
    const QString text = QString("Эмулятор: порт %1 → НСУ %2:%3, телеметрия 10 Гц").arg(m_uavSimulator->localPort()).arg(address).arg(port);
    ui->labelUavStatus->setText(text);
    log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР", "CMD_REGISTRATION принят: ответы на " + address + ":" + QString::number(port));
}
void MainWindow::onUavCommandReceived(int command, int result)
{
    if (result >= 0) return;
    log(Severity::Warning, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
        QString("%1 «потеряна в канале»: не выполнена, COMMAND_ACK не отправлен (ответ с вероятностью %2 %)")
            .arg(MyProtocolParser::commandName(command)).arg(m_uavSimulator->ackProbability()));
}
void MainWindow::onUavAutonomyChanged(bool autonomous)
{
    log(Severity::Warning, m_uavSimulator->systemId(), "ЭМУЛЯТОР",
        autonomous ? "Борт: нет связи с НСУ больше 3 с — автономный режим, RTL на прежней высоте"
                   : "Борт: автономный режим завершён командой оператора");
}
void MainWindow::onUavRestoreAttempt(int attempt)
{
    log(Severity::Info, m_uavSimulator->systemId(), "ЭМУЛЯТОР", QString("Борт: попытка восстановить канал №%1").arg(attempt));
}
void MainWindow::refreshQuality()
{
    ui->labelQuality->setText(QString("Принято: %1 | Потеряно: %2 | Ошибки CRC/формата: %3 | Отклонено валидатором: %4 | "
                                      "Игнорировано (карантин): %5")
        .arg(m_protocolManager->receivedPackets()).arg(m_protocolManager->lostPackets())
        .arg(m_protocolManager->errorPackets()).arg(m_validator->rejectedCount()).arg(m_validator->ignoredCount()));
}
void MainWindow::refreshVehicle()
{
    const bool failure = m_telemetryModel->hasSensorFailure();
    ui->labelVehicle->setText(QString("sysid=%1 · борт %2 · %3").arg(m_telemetryModel->systemId())
        .arg(MyProtocolParser::boardModeName(m_telemetryModel->boardMode()), failure ? "ОТКАЗ СЕНСОРА" : "сенсоры в норме"));
    ui->labelVehicle->setStyleSheet(failure ? textColor(red) : QString());
}
void MainWindow::refreshAutonomy()
{
    if (m_telemetryModel->isAutonomous()) {
        ui->labelAutonomy->setText("Борт в автономном режиме: " + MyProtocolParser::boardModeName(m_telemetryModel->boardMode()));
        ui->labelAutonomy->setStyleSheet(textColor(amber));
    } else {
        ui->labelAutonomy->setText(m_autonomyEnabled ? "Разрешён: при потере связи борт выполнит RTL" : "Не включён");
        ui->labelAutonomy->setStyleSheet(textColor(blue));
    }
}
void MainWindow::setDataTrust(const QString& text, const QString& color)
{
    if (ui->labelDataTrust->text() == text) return;
    ui->labelDataTrust->setText(text);
    ui->labelDataTrust->setStyleSheet(textColor(color));
}
void MainWindow::logCommand(const QString& text)
{
    ui->listCommandLog->insertItem(0, QString("[%1] %2").arg(QTime::currentTime().toString("hh:mm:ss.zzz"), text));
    if (ui->listCommandLog->count() > logLimit) delete ui->listCommandLog->takeItem(ui->listCommandLog->count() - 1);
}
void MainWindow::log(Severity severity, int systemId, const QString& category, const QString& message)
{
    // Журнал: время, серьёзность, sysid и причина каждого значимого события.
    static const char* names[] = {"ИНФО", "ВНИМАНИЕ", "КРИТИЧНО"};
    const QString source = systemId > 0 ? QString::number(systemId) : systemId < 0 ? QString("?") : QString("—");
    auto* item = new QListWidgetItem(QString("[%1] %2 · sysid=%3 · %4 · %5")
        .arg(QTime::currentTime().toString("hh:mm:ss.zzz"), names[static_cast<int>(severity)], source, category, message),
        ui->listEventLog);
    if (severity == Severity::Warning) item->setForeground(QColor(amber));
    if (severity == Severity::Critical) item->setForeground(QColor(red));
    if (ui->listEventLog->count() > logLimit) delete ui->listEventLog->takeItem(0);
    ui->listEventLog->scrollToBottom();
}
int MainWindow::vehicleId() const
{
    // sysid последнего борта: из проверенных данных, иначе из заголовка последнего корректного пакета.
    return m_telemetryModel->systemId() > 0 ? m_telemetryModel->systemId() : m_protocolManager->lastSystemId();
}
