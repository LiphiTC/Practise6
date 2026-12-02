#include "commandtracker.h"
#include "flightstatemachine.h"
#include "linkmonitor.h"
#include "mainwindow.h"
#include "myprotocolmanager.h"
#include "telemetrymodel.h"
#include "telemetryvalidator.h"
#include "uavsimulator.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QLibraryInfo>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <QtCharts/QChartView>
#include <cmath>

namespace {
void check(bool condition, const char* message) { if (!condition) qFatal("FAILED: %s", message); }
template<typename T> T* child(MainWindow& window, const char* name)
{
    auto* result = window.findChild<T*>(name);
    check(result, name);
    return result;
}
const QString gray = "#7d8590";
const QString yellow = "#e8b90e";
const QString green = "#27946f";
const QString red = "#d43b3b";
const QString blue = "#278bc4";
}

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QTranslator translator;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QString translations = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
    const QString translations = QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
    if (translator.load(QLocale(QLocale::Russian), "qtbase", "_", translations)) app.installTranslator(&translator);
    MainWindow window;
    child<QCheckBox>(window, "checkSound")->setChecked(false);
    auto click = [&](const char* name) { child<QPushButton>(window, name)->click(); };
    auto label = [&](const char* name) { return child<QLabel>(window, name)->text(); };
    auto enabled = [&](const char* name) { return child<QPushButton>(window, name)->isEnabled(); };
    const char* commandButtons[] = {"btnArm", "btnTakeoff", "btnLand", "btnStop", "btnAutonomous"};
    auto commandsEnabled = [&](bool expected) {
        for (const char* name : commandButtons)
            if (enabled(name) != expected) return false;
        return true;
    };
    auto* modeLabel = child<QLabel>(window, "labelFlightMode");
    auto* modeStatus = child<QLabel>(window, "labelModeStatus");
    auto* linkLabel = child<QLabel>(window, "labelLinkState");
    auto* commandStatus = child<QLabel>(window, "labelCommandStatus");
    auto* eventLog = child<QListWidget>(window, "listEventLog");
    auto* commandLog = child<QListWidget>(window, "listCommandLog");
    auto* table = child<QTableWidget>(window, "tableTelemetry");
    auto* tabs = child<QTabWidget>(window, "viewTabs");
    auto* ackPolicy = child<QComboBox>(window, "comboAckPolicy");
    auto* badPackets = child<QSpinBox>(window, "spinBadPackets");
    auto* manager = child<MyProtocolManager>(window, "protocolManager");
    auto* model = child<TelemetryModel>(window, "telemetryModel");
    auto* validator = child<TelemetryValidator>(window, "telemetryValidator");
    auto* monitor = child<LinkMonitor>(window, "linkMonitor");
    auto* tracker = child<CommandTracker>(window, "commandTracker");
    auto* machine = child<FlightStateMachine>(window, "stateMachine");
    auto* uav = child<UavSimulator>(window, "uavSimulator");
    auto* chart = child<QChartView>(window, "chartView");
    auto* series = static_cast<QLineSeries*>(chart->chart()->series().first());
    auto logHas = [&](const QString& text) {
        for (int i = 0; i < eventLog->count(); ++i)
            if (eventLog->item(i)->text().contains(text)) return true;
        return false;
    };
    const QString screenshots = qEnvironmentVariable("GROUNDSTATION_SCREENSHOTS");
    auto* controls = child<QScrollArea>(window, "scrollControls");
    // emulatorPanel: левая панель прокручена к эмулятору, иначе он за краем окна.
    auto screenshot = [&](const QString& name, bool emulatorPanel = false) {
        if (screenshots.isEmpty()) return;
        QDir().mkpath(screenshots);
        window.show();
        QApplication::processEvents();
        if (emulatorPanel) controls->ensureWidgetVisible(child<QGroupBox>(window, "groupEmulator"), 0, 0);
        QApplication::processEvents();
        check(window.grab().save(screenshots + "/" + name + ".png"), "save screenshot");
        controls->verticalScrollBar()->setValue(0);
    };
    // Ответ оператора на модальный диалог подтверждения.
    QString dialogText;
    auto answer = [&](QMessageBox::StandardButton button, const QString& capture = QString()) {
        QTimer::singleShot(0, &window, [&, button, capture] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            check(box, "confirmation dialog shown");
            dialogText = box->text();
            if (!capture.isEmpty() && !screenshots.isEmpty()) check(box->grab().save(screenshots + "/" + capture + ".png"), "save dialog");
            box->button(button)->click();
        });
    };
    check(QFile::exists(":/assets/drone_sound.mp3") && QFile::exists(":/assets/critical.mp3")
        && !QPixmap(":/assets/drone.jpg").isNull(), "assets embedded");
    // Порты теста 36xxx: не мешают запущенной НСУ (14540) и эмуляторам (14551/14552).
    child<QSpinBox>(window, "spinListenPort")->setValue(36540);
    child<QSpinBox>(window, "spinVehiclePort")->setValue(36551);
    child<QSpinBox>(window, "spinUavPort")->setValue(36551);
    window.resize(1320, 900);

    // Сценарий 1 / тест 1. Запуск без эмулятора: Idle, связь Lost, команды заблокированы.
    check(machine->mode() == FlightMode::Idle && modeLabel->text() == "Idle" && modeLabel->styleSheet().contains(gray),
        "1: Idle, gray indicator");
    check(monitor->state() == LinkState::Lost && linkLabel->text() == "Связь потеряна" && linkLabel->styleSheet().contains(red),
        "1: link Lost, red");
    check(commandsEnabled(false), "1: all command buttons blocked");
    screenshot("01_start_idle_lost");
    click("btnStartLink");
    check(manager->isListening() && label("labelPort") == "UDP-порт 36540 открыт"
        && label("labelRegistration").startsWith("CMD_REGISTRATION → 127.0.0.1:36551, ответ на 127.0.0.1:36540"),
        "1: port open, CMD_REGISTRATION sent");
    QTest::qWait(1500);
    check(monitor->state() == LinkState::Lost && commandsEnabled(false) && manager->registrationsSent() >= 2,
        "1: without the emulator link stays Lost, registration repeated");

    // Сценарий 2. Запуск эмулятора: связь Normal; Armed только после явной команды оператора.
    QElapsedTimer flight;
    flight.start();
    click("btnStartUav");
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Восстановление, проверка данных"; }, 4000)
        && linkLabel->styleSheet().contains(blue) && commandsEnabled(false), "2: first packets → Recovering, still blocked");
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь в норме"; }, 4000) && linkLabel->styleSheet().contains(green),
        "2: link Normal");
    check(commandsEnabled(true) && logHas("Связь установлена") && label("labelRegistration").startsWith("Принята бортом sysid=1"),
        "2: commands available, registration accepted");
    check(logHas("CMD_REGISTRATION принят: ответы на 127.0.0.1:36540") && label("labelDataTrust") == "Данные достоверны"
        && label("labelLatitude").startsWith("55.75"), "2: emulator registered, validated telemetry shown");
    check(machine->mode() == FlightMode::Idle, "2: no automatic arming");
    // Тест 2. «Взлёт» из Idle — переход отклонён с причиной.
    QSignalSpy sent(tracker, &CommandTracker::commandSent);
    click("btnTakeoff");
    check(modeStatus->text() == "Переход Idle → Takeoff запрещён" && modeStatus->styleSheet().contains(red)
        && logHas("ВНИМАНИЕ · sysid=1 · РЕЖИМ · Отклонено: Переход Idle → Takeoff запрещён"), "test 2: rejected with reason");
    check(machine->mode() == FlightMode::Idle && sent.isEmpty(), "test 2: nothing sent");
    screenshot("02_takeoff_from_idle_rejected");
    click("btnArm");
    // Цвет сменился синхронно в обработчике сигнала modeChanged — без таймера опроса.
    check(modeLabel->text() == "Armed" && modeLabel->styleSheet().contains(yellow), "2: Armed, yellow at once");
    check(QTest::qWaitFor([&] { return commandStatus->text() == "Статус: CMD_ARM — Команда принята"; }, 2000)
        && commandStatus->styleSheet().contains(green), "2: CMD_ARM acknowledged");
    check(QTest::qWaitFor([&] { return model->boardMode() == myproto::ARMED; }, 2000)
        && label("labelAllowedCommands") == "Доступна только команда «Взлёт»", "2: board ARMED, only takeoff allowed");
    screenshot("02_armed_normal");

    // Сценарий 3–4 / тест 3. «Взлёт» разрешён и отправлен; эмулятор не отвечает — 3 попытки.
    // Политика 0 %: при 50 % три потери подряд случаются лишь в 1/8 запусков.
    ackPolicy->setCurrentIndex(2);
    check(uav->ackProbability() == 0, "emulator stops answering");
    child<QDoubleSpinBox>(window, "spinTakeoffAltitude")->setValue(30);
    QSignalSpy uavCommands(uav, &UavSimulator::commandReceived);
    QSignalSpy resends(tracker, &CommandTracker::resendCommand);
    QElapsedTimer noAck;
    noAck.start();
    click("btnTakeoff");
    check(modeLabel->text() == "Takeoff" && modeLabel->styleSheet().contains(green), "3: transition to Takeoff accepted");
    check(sent.size() == 2 && sent.last()[0].toInt() == myproto::CMD_TAKEOFF && sent.last()[1].toDouble() == 30.0
        && commandStatus->text() == "Статус: CMD_TAKEOFF отправлена, ожидание COMMAND_ACK (попытка 1/3)", "3: CMD_TAKEOFF sent");
    screenshot("03_takeoff_sent");
    check(QTest::qWaitFor([&] { return commandStatus->text() == "Статус: CMD_TAKEOFF — Подтверждение не получено"; }, 6000),
        "4: «Подтверждение не получено»");
    const qint64 noAckMs = noAck.elapsed();
    check(noAckMs >= 2900 && noAckMs <= 5000 && commandStatus->styleSheet().contains(red), "test 3: after the third attempt");
    check(resends.size() == 2 && uavCommands.size() == 3, "test 3: exactly 3 copies reached the emulator");
    for (const QList<QVariant>& copy : uavCommands)
        check(copy[0].toInt() == myproto::CMD_TAKEOFF && copy[1].toInt() == -1, "test 3: every copy unanswered");
    check(machine->mode() == FlightMode::Armed && modeLabel->text() == "Armed" && modeLabel->styleSheet().contains(yellow)
        && modeStatus->text() == "Takeoff не подтверждён (Подтверждение не получено): режим возвращён в Armed",
        "4: mode returned to Armed");
    check(commandLog->item(0)->text().endsWith("CMD_TAKEOFF: Подтверждение не получено (попыток: 3)")
        && commandLog->item(1)->text().endsWith("попытка 3/3") && commandLog->item(2)->text().endsWith("попытка 2/3"),
        "4: command journal shows all attempts");
    qInfo("Scenario 4: 3 attempts, «Подтверждение не получено» after %lld ms", noAckMs);
    screenshot("04_no_ack_three_attempts");
    ackPolicy->setCurrentIndex(0);

    // Сценарий 5 / тест 4. Широта 999.0: пакет отбракован, счётчик растёт, модель не изменена.
    QSignalSpy modelTelemetry(model, &TelemetryModel::telemetryChanged);
    badPackets->setValue(1);
    click("btnCorruptCoords");
    check(QTest::qWaitFor([&] { return validator->rejectedCount() == 1; }, 2000), "5: bad coordinates rejected");
    check(label("labelErrorStatus").contains("широта 999.000000°") && logHas("ВАЛИДАЦИЯ · Пакет отбракован, модель не изменена")
        && label("labelQuality").contains("Отклонено валидатором: 1"), "5: error counter and journal");
    check(QTest::qWaitFor([&] { return modelTelemetry.size() > 5; }, 2000), "5: work continues");
    for (const QList<QVariant>& sample : modelTelemetry)
        check(std::abs(sample[0].toDouble()) <= 90.0, "test 4: the model never saw latitude 999");
    check(machine->mode() == FlightMode::Armed && validator->isTrusted(1) && label("labelDataTrust") == "Данные достоверны",
        "5: no fault, no quarantine after one bad packet");
    screenshot("05_bad_coordinates");
    // Тест 5. Прыжок высоты 0 → 800 м — отклонён как невозможный скачок.
    click("btnAltitudeJump");
    check(QTest::qWaitFor([&] { return validator->rejectedCount() == 2; }, 2000), "test 5: jump rejected");
    check(label("labelErrorStatus").contains("Физически невозможный скачок высоты: 0.0 → 800.0 м") && model->altitude() == 0.0,
        "test 5: reason and model untouched");
    screenshot("05_altitude_jump");
    // Тест 8. Повреждённый байт: CRC отбраковывает, счётчик ошибок +1, работа продолжается.
    const quint64 receivedBeforeCrc = manager->receivedPackets();
    click("btnCorruptPacket");
    check(QTest::qWaitFor([&] { return manager->errorPackets() == 1; }, 2000), "test 8: CRC error counted");
    check(label("labelQuality").contains("Ошибки CRC/формата: 1")
        && label("labelErrorStatus").startsWith("Пакет отбракован: Неверная контрольная сумма CRC-16")
        && logHas("sysid=? · CRC · Пакет отбракован, данные не применены"), "test 8: shown and logged");
    check(QTest::qWaitFor([&] { return manager->receivedPackets() > receivedBeforeCrc + 3; }, 2000)
        && monitor->state() == LinkState::Normal, "test 8: work continues");
    screenshot("08_crc_error", true);
    // Задание 4, шаг 3: пропуск трёх пакетов подряд по 16-битному seq.
    const quint64 lostBefore = manager->lostPackets();
    click("btnDropPackets");
    check(QTest::qWaitFor([&] { return manager->lostPackets() == lostBefore + 3; }, 2000) && logHas("Пропуск в seq: потеряно 3"),
        "3 lost packets counted");

    // Сценарий 6 / тест 6. Три некорректных пакета подряд — карантин 10 с, «Данные недоверенные».
    QSignalSpy quarantineStarted(validator, &TelemetryValidator::quarantineStarted);
    QSignalSpy quarantineEnded(validator, &TelemetryValidator::quarantineEnded);
    // Длительность меряется между самими сигналами: отрисовка окна не искажает замер.
    QElapsedTimer quarantine;
    qint64 quarantineMs = -1;
    QObject::connect(validator, &TelemetryValidator::quarantineStarted, &window, [&] { quarantine.start(); });
    QObject::connect(validator, &TelemetryValidator::quarantineEnded, &window, [&] { quarantineMs = quarantine.elapsed(); });
    badPackets->setValue(3);
    click("btnCorruptCoords");
    check(QTest::qWaitFor([&] { return quarantineStarted.size() == 1; }, 2000), "6: quarantine started");
    check(label("labelDataTrust") == "Данные недоверенные" && child<QLabel>(window, "labelDataTrust")->styleSheet().contains(red)
        && logHas("КРИТИЧНО · sysid=1 · КАРАНТИН · Три некорректных пакета подряд: источник недоверенный на 10 с"),
        "6: untrusted, journal record");
    check(QTest::qWaitFor([&] { return validator->ignoredCount() > 5; }, 2000)
        && label("labelQuality").contains(QString("Игнорировано (карантин): %1").arg(validator->ignoredCount())),
        "6: data ignored and counted");
    // Пока данные недоверенные, взлёт запрещён: навигация недостоверна (вариант 1).
    click("btnTakeoff");
    check(modeStatus->text() == "Переход Armed → Takeoff запрещён: навигация недостоверна" && machine->mode() == FlightMode::Armed,
        "6: takeoff refused without trusted navigation");
    screenshot("06_quarantine");
    check(QTest::qWaitFor([&] { return quarantineEnded.size() == 1; }, 14000), "6: quarantine ends");
    check(quarantineMs >= 9900 && quarantineMs <= 11500, "test 6: quarantine lasts 10 s");
    check(QTest::qWaitFor([&] { return label("labelDataTrust") == "Данные достоверны"; }, 2000) && logHas("Карантин снят"),
        "6: trusted again");
    qInfo("Scenario 6: quarantine %lld ms, ignored %llu packets", quarantineMs,
          static_cast<unsigned long long>(quarantineEnded.last()[1].toULongLong()));

    // Сценарий 7 / тест 7. Остановка эмулятора: Degraded через 1 с, Lost через 3 с.
    QElapsedTimer silence;
    silence.start();
    click("btnDisconnectUav");
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Канал деградирует"; }, 3000), "7: Degraded");
    const qint64 degradedMs = silence.elapsed();
    check(degradedMs >= 900 && degradedMs <= 1800 && linkLabel->styleSheet().contains(yellow)
        && logHas("ВНИМАНИЕ · sysid=1 · СВЯЗЬ · Канал деградирует"), "test 7: Degraded after 1 s, logged");
    check(commandsEnabled(true), "7: Degraded still allows confirmed commands");
    // Сценарий 8. «Взлёт» без связи: подтверждение оператора, затем отказ модели состояний.
    answer(QMessageBox::Yes, "07_degraded_confirm");
    click("btnTakeoff");
    check(dialogText.contains("Канал деградирует") && dialogText.contains("«Взлёт»"), "8: QMessageBox::question shown");
    check(modeStatus->text().startsWith("Переход Armed → Takeoff запрещён: нет связи") && modeStatus->styleSheet().contains(red)
        && machine->mode() == FlightMode::Armed, "8: rejected by the state machine, reason in the status");
    check(logHas("«Взлёт» подтверждена оператором при деградации канала"), "8: confirmation logged");
    screenshot("08_takeoff_rejected_no_link");
    if (monitor->state() == LinkState::Degraded) {
        answer(QMessageBox::No);
        click("btnLand");
        check(logHas("«Посадка» отменена оператором: канал деградирует") && machine->mode() == FlightMode::Armed,
            "8: «Нет» cancels the command");
    }
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь потеряна"; }, 5000), "7: Lost");
    const qint64 lostMs = silence.elapsed();
    check(lostMs >= 2900 && lostMs <= 4500 && linkLabel->styleSheet().contains(red), "test 7: Lost after 3 s");
    check(commandsEnabled(false) && logHas("КРИТИЧНО · sysid=1 · СВЯЗЬ · Связь потеряна: пакетов нет больше 3 с, команды заблокированы")
        && window.statusBar()->currentMessage().contains("Связь потеряна"), "7: commands blocked, both stages in the journal");
    check(label("labelDataTrust") == "Данные устарели: нет связи", "7: data marked stale");
    qInfo("Scenario 7: Degraded after %lld ms, Lost after %lld ms", degradedMs, lostMs);
    screenshot("07_link_lost");

    // Сценарий 9 / тест 10. Повторный запуск: Recovering, Normal, кнопки разблокированы.
    QSignalSpy states(monitor, &LinkMonitor::linkStateChanged);
    QElapsedTimer restart;
    restart.start();
    click("btnStartUav");
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Восстановление, проверка данных"; }, 4000)
        && linkLabel->styleSheet().contains(blue) && commandsEnabled(false), "9: Recovering, commands still blocked");
    const qint64 recoveringMs = restart.elapsed();
    screenshot("09_recovering");
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь в норме"; }, 4000), "9: Normal");
    const qint64 normalMs = restart.elapsed();
    check(commandsEnabled(true) && logHas("ИНФО · sysid=1 · СВЯЗЬ · Связь восстановлена")
        && window.statusBar()->currentMessage() == "Связь восстановлена", "test 10: unblocked, «Связь восстановлена»");
    check(states.size() == 2 && states.at(0)[0].value<LinkState>() == LinkState::Recovering
        && states.at(1)[0].value<LinkState>() == LinkState::Normal && normalMs - recoveringMs >= 900, "test 10: Recovering → Normal");
    qInfo("Scenario 9: Recovering after %lld ms, Normal after %lld ms", recoveringMs, normalMs);
    screenshot("09_link_restored");

    // Сценарий 10 / тест 9. Отказ сенсора: Fault, доступна только «Посадка».
    child<QCheckBox>(window, "checkSensorFailure")->setChecked(true);
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Fault; }, 3000), "10: sensor failure → Fault");
    check(modeLabel->text() == "Fault" && modeLabel->styleSheet().contains(red)
        && label("labelAllowedCommands") == "Доступна только команда «Посадка»"
        && logHas("КРИТИЧНО · sysid=1 · АВАРИЯ · Отказ сенсора на борту sysid=1") && label("labelVehicle").contains("ОТКАЗ СЕНСОРА"),
        "10: red Fault, only landing");
    click("btnTakeoff");
    check(modeStatus->text() == "Переход Fault → Takeoff запрещён", "test 9: takeoff from Fault rejected");
    click("btnArm");
    check(modeStatus->text() == "Переход Fault → Armed запрещён", "test 9: arming from Fault rejected");
    click("btnStop");
    check(modeStatus->text() == "Переход Fault → Return запрещён" && machine->mode() == FlightMode::Fault,
        "test 9: return from Fault rejected");
    // «Автономный режим» режим не меняет, но тоже проходит через автомат и в Fault не отправляется.
    const int sentBeforeAutonomy = sent.size();
    click("btnAutonomous");
    check(modeStatus->text() == "CMD_AUTONOMOUS в режиме Fault запрещена: доступна только посадка"
        && modeStatus->styleSheet().contains(red) && sent.size() == sentBeforeAutonomy && !tracker->isPending(myproto::CMD_AUTONOMOUS)
        && logHas("ВНИМАНИЕ · sysid=1 · РЕЖИМ · Отклонено: CMD_AUTONOMOUS в режиме Fault запрещена"),
        "test 9: autonomous mode from Fault rejected, nothing sent");
    screenshot("10_fault_only_land");
    click("btnLand");
    check(machine->mode() == FlightMode::Land && modeLabel->styleSheet().contains(green), "test 9: landing accepted");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Idle; }, 4000) && modeLabel->styleSheet().contains(gray),
        "10: landed → Idle");
    child<QCheckBox>(window, "checkSensorFailure")->setChecked(false);
    check(QTest::qWaitFor([&] { return !model->hasSensorFailure(); }, 3000) && logHas("Сенсоры борта снова в норме"), "sensors ok");

    // Дополнительно: полёт, отбраковка в полёте, автономный RTL при обрыве (вариант 3 задания 3).
    child<QDoubleSpinBox>(window, "spinTakeoffAltitude")->setValue(10);
    click("btnArm");
    check(QTest::qWaitFor([&] { return !tracker->isPending(myproto::CMD_ARM) && model->boardMode() == myproto::ARMED; }, 3000),
        "armed for the flight");
    click("btnAutonomous");
    check(machine->mode() == FlightMode::Armed, "CMD_AUTONOMOUS does not change the mode");
    check(QTest::qWaitFor([&] { return label("labelAutonomy") == "Разрешён: при потере связи борт выполнит RTL"; }, 2000)
        && uav->isAutonomyEnabled(), "autonomy allowed by the special command");
    // Обрыв на земле: борт не взлетел и в RTL не уходит; после восстановления надпись о потере связи снимается.
    child<QCheckBox>(window, "checkLinkBroken")->setChecked(true);
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь потеряна"; }, 5000)
        && label("labelAutonomy") == "Связь потеряна: борт с разрешённой автономией уйдёт в RTL", "ground: Lost");
    child<QCheckBox>(window, "checkLinkBroken")->setChecked(false);
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь в норме"; }, 5000) && !uav->isAutonomous()
        && uav->boardMode() == myproto::ARMED && machine->mode() == FlightMode::Armed, "ground: link back, still Armed");
    check(label("labelAutonomy") == "Разрешён: при потере связи борт выполнит RTL", "ground: autonomy label is current again");
    click("btnTakeoff");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Cruise; }, 6000) && model->altitude() > 9.0,
        "takeoff → board CRUISE → Cruise");
    check(label("labelAllowedCommands") == "Доступны команды: «Стоп», «Посадка»", "cruise: stop or land");
    const quint64 rejectedInFlight = validator->rejectedCount();
    badPackets->setValue(1);
    click("btnCorruptCoords");
    check(QTest::qWaitFor([&] { return validator->rejectedCount() == rejectedInFlight + 1; }, 2000), "bad packet in flight");
    QTest::qWait(1500);
    check(machine->mode() == FlightMode::Cruise && model->altitude() > 9.0 && validator->isTrusted(1),
        "5: the flight is not interrupted by a rejected packet");
    screenshot("11_cruise");
    child<QCheckBox>(window, "checkLinkBroken")->setChecked(true);
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь потеряна"; }, 5000)
        && label("labelAutonomy") == "Связь потеряна: борт с разрешённой автономией уйдёт в RTL", "broken channel → Lost");
    check(QTest::qWaitFor([&] { return uav->isAutonomous() && uav->boardMode() == myproto::RTL; }, 3000),
        "board switched itself to RTL");
    check(QTest::qWaitFor([&] { return logHas("Борт: попытка восстановить канал №1"); }, 3500), "board tries to restore the link");
    const double distanceAtRestore = uav->distanceFromHome();
    child<QCheckBox>(window, "checkLinkBroken")->setChecked(false);
    check(QTest::qWaitFor([&] { return linkLabel->text() == "Связь в норме"; }, 5000), "link back to Normal");
    check(QTest::qWaitFor([&] { return label("labelAutonomy") == "Борт в автономном режиме: RTL"; }, 3000)
        && logHas("ВНИМАНИЕ · sysid=1 · АВТОНОМИЯ · Борт в автономном режиме: RTL"), "station shows «Борт в автономном режиме: RTL»");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Return; }, 2000)
        && modeStatus->text() == "Переход Cruise → Return: борт выполняет RTL", "Cruise → Return from the board mode");
    check(uav->distanceFromHome() < distanceAtRestore + 0.01 && std::abs(model->altitude() - 10.0) < 0.2,
        "RTL holds altitude and heads home");
    tabs->setCurrentIndex(0);
    screenshot("12_autonomous_rtl");
    click("btnLand");
    check(QTest::qWaitFor([&] { return label("labelAutonomy") == "Разрешён: при потере связи борт выполнит RTL"; }, 3000),
        "operator command ends the autonomous mode");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Idle; }, 8000), "landed after RTL");
    // «Стоп» в полёте: Cruise → Return (CMD_RETURN), затем посадка.
    click("btnArm");
    check(QTest::qWaitFor([&] { return !tracker->isPending(myproto::CMD_ARM) && model->boardMode() == myproto::ARMED; }, 3000),
        "armed again");
    click("btnTakeoff");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Cruise; }, 6000), "second cruise");
    click("btnStop");
    check(machine->mode() == FlightMode::Return, "«Стоп» → Return");
    check(QTest::qWaitFor([&] { return commandStatus->text() == "Статус: CMD_RETURN — Команда принята"; }, 2000)
        && uav->boardMode() == myproto::RTL, "CMD_RETURN acknowledged, board RTL");
    click("btnLand");
    check(QTest::qWaitFor([&] { return machine->mode() == FlightMode::Idle; }, 8000), "landed after «Стоп»");

    // Журнал: время, серьёзность, sysid и причина у каждой записи («?» — только у пакета с неверным CRC).
    const QRegularExpression entry("^\\[\\d\\d:\\d\\d:\\d\\d\\.\\d{3}\\] (ИНФО|ВНИМАНИЕ|КРИТИЧНО) · sysid=(\\d+|\\?) · \\S+ · .+$");
    for (int i = 0; i < eventLog->count(); ++i)
        check(entry.match(eventLog->item(i)->text()).hasMatch(), "journal entry has time, severity, sysid and reason");
    // Таблица: не чаще одной строки в секунду.
    const double seconds = flight.elapsed() / 1000.0;
    check(table->rowCount() >= 10 && table->rowCount() <= seconds + 1, "table rate is at most 1 row per second");
    bool cruiseRow = false;
    for (int row = 0; row < table->rowCount(); ++row) {
        check(table->item(row, 1)->text() == "1" && table->item(row, 6)->text() != "—", "table: sysid and board mode");
        cruiseRow = cruiseRow || table->item(row, 6)->text() == "CRUISE";
    }
    check(cruiseRow, "table shows the flight");
    tabs->setCurrentIndex(1);
    screenshot("13_telemetry_table");
    tabs->setCurrentIndex(0);
    // История графика ограничена: серия переиспользуется, точек не больше 300.
    const auto* firstSeries = series;
    for (int i = 0; i < 400; ++i) model->updateTelemetry(1, 55.75222, 37.61556, i % 50, 0.0);
    check(firstSeries == chart->chart()->series().first() && series->count() == MainWindow::chartPointLimit,
        "chart history limited to 300 points");
    check(table->rowCount() <= MainWindow::tableRowLimit, "table history limited");
    // Закрытие канала оператором.
    click("btnStopLink");
    check(!manager->isListening() && linkLabel->text() == "Связь потеряна" && commandsEnabled(false)
        && label("labelPort") == "UDP-порт закрыт" && logHas("Канал закрыт: связи с бортом нет"), "port closed");
    window.close();
    qInfo("All window checks passed (%lld s)", flight.elapsed() / 1000);
}
