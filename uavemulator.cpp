// Отдельное приложение «Эмулятор БПЛА»: тот же UavSimulator, что встроен в НСУ.
// Адрес НСУ здесь не вводится (вариант 3 задания 4): эмулятор слушает свой порт и ждёт
// CMD_REGISTRATION. В НСУ укажите «Порт БПЛА» = порту эмулятора и откройте канал.
#include "uavsimulator.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCommandLineParser>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>

namespace {
QPushButton* button(const QString& text, QBoxLayout* layout)
{
    auto* result = new QPushButton(text);
    layout->addWidget(result);
    return result;
}
QSpinBox* spin(int minimum, int maximum, int value)
{
    auto* result = new QSpinBox;
    result->setRange(minimum, maximum);
    result->setValue(value);
    return result;
}
}

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    QCommandLineParser options;
    options.setApplicationDescription("Эмулятор БПЛА MyProtocol: ждёт CMD_REGISTRATION от НСУ");
    options.addHelpOption();
    const QCommandLineOption sysidOption("sysid", "System ID борта (1–254).", "N", "1");
    // 14552: не конфликтует со встроенным эмулятором НСУ (14551).
    const QCommandLineOption portOption("port", "Локальный UDP-порт борта.", "P", "14552");
    const QCommandLineOption startOption("start", "Начать сразу после запуска.");
    options.addOptions({sysidOption, portOption, startOption});
    options.process(app);

    QWidget window;
    window.setWindowTitle("Практика №6 — Эмулятор БПЛА · MyProtocol / UDP");
    window.resize(500, 600);
    auto* simulator = new UavSimulator(&window);
    auto* layout = new QVBoxLayout(&window);
    layout->addWidget(new QLabel("<b>Эмулятор БПЛА</b> — TELEMETRY 10 Гц, HEARTBEAT 1 Гц, COMMAND_ACK; "
                                 "передача только после CMD_REGISTRATION"));
    auto* form = new QFormLayout;
    auto* localPort = spin(1, 65535, options.value(portOption).toInt());
    auto* systemId = spin(1, 254, options.value(sysidOption).toInt());
    form->addRow("Порт БПЛА:", localPort);
    form->addRow("System ID:", systemId);
    layout->addLayout(form);
    auto* run = new QHBoxLayout;
    auto* start = button("Старт", run);
    auto* stop = button("Отключить БПЛА", run);
    layout->addLayout(run);
    auto* faults = new QGridLayout;
    auto* corruptCoords = new QPushButton("Испортить координаты");
    auto* badPackets = spin(1, 10, 1);
    badPackets->setPrefix("пакетов: ");
    auto* jump = new QPushButton("Прыжок высоты");
    auto* corrupt = new QPushButton("Повредить пакет");
    auto* drop = new QPushButton("Пропустить 3 пакета");
    auto* broken = new QCheckBox("Обрыв канала");
    auto* sensor = new QCheckBox("Отказ сенсора");
    auto* ackPolicy = new QComboBox;
    ackPolicy->addItems({"ACK 100 % — отвечать всегда", "ACK 50 % — ненадёжный канал", "ACK 0 % — не отвечать"});
    faults->addWidget(corruptCoords, 0, 0);
    faults->addWidget(badPackets, 0, 1);
    faults->addWidget(jump, 1, 0);
    faults->addWidget(corrupt, 1, 1);
    faults->addWidget(drop, 2, 0);
    faults->addWidget(broken, 2, 1);
    faults->addWidget(sensor, 3, 0);
    faults->addWidget(ackPolicy, 3, 1);
    layout->addLayout(faults);
    auto* state = new QLabel("Остановлен");
    state->setWordWrap(true);
    layout->addWidget(state);
    auto* log = new QListWidget;
    log->setWordWrap(true);
    layout->addWidget(log, 1);
    stop->setEnabled(false);

    auto write = [log](const QString& message) {
        log->addItem(QString("[%1] %2").arg(QTime::currentTime().toString("hh:mm:ss.zzz"), message));
        log->scrollToBottom();
    };
    QObject::connect(start, &QPushButton::clicked, &window, [=] {
        simulator->setLocalPort(static_cast<quint16>(localPort->value()));
        simulator->setSystemId(static_cast<quint8>(systemId->value()));
        simulator->start();
    });
    QObject::connect(stop, &QPushButton::clicked, simulator, &UavSimulator::stop);
    QObject::connect(corruptCoords, &QPushButton::clicked, &window, [=] {
        simulator->corruptCoordinates(badPackets->value());
        write(QString("Следующие пакеты TELEMETRY (%1 шт.): широта 999.0").arg(badPackets->value()));
    });
    QObject::connect(jump, &QPushButton::clicked, &window, [=] {
        simulator->injectAltitudeJump();
        write("Следующий пакет TELEMETRY: высота +800 м");
    });
    QObject::connect(corrupt, &QPushButton::clicked, &window, [=] {
        simulator->corruptNextPacket();
        write("Следующий пакет: инвертирован байт полезной нагрузки после CRC");
    });
    QObject::connect(drop, &QPushButton::clicked, &window, [=] {
        simulator->dropNextPackets(3);
        write("Три следующих пакета не будут отправлены");
    });
    QObject::connect(broken, &QCheckBox::toggled, simulator, &UavSimulator::setLinkBroken);
    QObject::connect(sensor, &QCheckBox::toggled, simulator, &UavSimulator::setSensorFailure);
    QObject::connect(ackPolicy, qOverload<int>(&QComboBox::currentIndexChanged), &window, [=](int index) {
        const int policies[] = {100, 50, 0};
        simulator->setAckProbability(policies[std::clamp(index, 0, 2)]);
        write(QString("Ответ на команды с вероятностью %1 %").arg(simulator->ackProbability()));
    });
    QObject::connect(simulator, &UavSimulator::runningChanged, &window, [=](bool running) {
        start->setEnabled(!running);
        stop->setEnabled(running);
        localPort->setEnabled(!running);
        systemId->setEnabled(!running);
        write(running ? QString("Старт: порт %1, ожидание CMD_REGISTRATION").arg(simulator->localPort())
                      : QString("Остановлен: передачи нет, регистрация забыта"));
    });
    QObject::connect(simulator, &UavSimulator::registered, &window, [=](const QString& address, quint16 port) {
        write(QString("CMD_REGISTRATION: НСУ %1:%2, начата передача").arg(address).arg(port));
    });
    QObject::connect(simulator, &UavSimulator::commandReceived, &window, [=](int command, int result) {
        write(MyProtocolParser::commandName(command) + " → "
              + (result < 0 ? QString("потеряна в канале, COMMAND_ACK не отправлен") : MyProtocolParser::resultName(result)));
    });
    QObject::connect(simulator, &UavSimulator::gcsLinkChanged, &window, [=](bool connected) {
        write(connected ? "НСУ снова на связи" : "От НСУ ничего нет 3 с");
    });
    QObject::connect(simulator, &UavSimulator::autonomyChanged, &window, [=](bool autonomous) {
        write(autonomous ? "Автономный режим: RTL на прежней высоте" : "Автономный режим завершён командой НСУ");
    });
    QObject::connect(simulator, &UavSimulator::restoreAttempt, &window, [=](int attempt) {
        write(QString("Попытка восстановить канал №%1").arg(attempt));
    });
    QObject::connect(simulator, &UavSimulator::errorOccurred, &window, write);
    auto* refresh = new QTimer(&window);
    QObject::connect(refresh, &QTimer::timeout, &window, [=] {
        state->setText(QString("%1 · %2 · высота %3 м · до дома %4 м%5")
            .arg(!simulator->isRunning() ? "Остановлен"
                 : simulator->isRegistered() ? QString("НСУ %1:%2").arg(simulator->stationAddress()).arg(simulator->stationPort())
                                             : QString("Ждёт регистрации"))
            .arg(MyProtocolParser::boardModeName(simulator->boardMode()))
            .arg(simulator->altitude(), 0, 'f', 1).arg(simulator->distanceFromHome(), 0, 'f', 0)
            .arg(QString(simulator->isAutonomous() ? " · автономно" : "") + (simulator->isLinkBroken() ? " · обрыв канала" : "")));
    });
    refresh->start(200);
    window.show();
    // --start: сразу начать (удобно для запуска из скрипта).
    if (options.isSet(startOption)) start->click();
    return app.exec();
}
