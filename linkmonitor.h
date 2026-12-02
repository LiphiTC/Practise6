#pragma once

#include <QElapsedTimer>
#include <QMetaType>
#include <QObject>

class QTimer;

enum class LinkState { Normal, Degraded, Lost, Recovering };
Q_DECLARE_METATYPE(LinkState)

// Иерархия реакций на потерю связи (задание 3): тишина > 1 с — Degraded, > 3 с — Lost;
// после возобновления пакетов — Recovering, и только через 1 с устойчивого приёма — Normal.
class LinkMonitor : public QObject {
    Q_OBJECT
public:
    explicit LinkMonitor(QObject* parent = nullptr);
    LinkState state() const;
    bool isLinkOk() const;
    // Сколько миллисекунд нет пакетов; -1 — пакетов ещё не было.
    qint64 silenceMs() const;
    static constexpr int degradedAfterMs = 1000;
    static constexpr int lostAfterMs = 3000;
    static constexpr int recoveryMs = 1000;
    static constexpr int checkIntervalMs = 250;
public slots:
    void onPacketReceived();
    void check();
    // Канал закрыт оператором: связи нет до первого пакета.
    void reset();
signals:
    void linkStateChanged(LinkState state);
private:
    void setState(LinkState next);
    QTimer* m_checkTimer = nullptr;
    QElapsedTimer m_silence;
    QElapsedTimer m_recovery;
    LinkState m_state = LinkState::Lost;  // до первого пакета связи нет
};
