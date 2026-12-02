#pragma once

#include <QElapsedTimer>
#include <QMap>
#include <QObject>
#include <QString>

class QTimer;

// Подтверждение критичных команд: ожидание COMMAND_ACK 1 с, всего 3 попытки
// (первая отправка и два повтора), затем «Подтверждение не получено».
// Сам трекер в сеть не пишет: commandSent и resendCommand подключаются к MyProtocolManager.
class CommandTracker : public QObject {
    Q_OBJECT
public:
    explicit CommandTracker(QObject* parent = nullptr);
    bool isPending(int command) const;
    int pendingCount() const;
    // Номер последней попытки ожидающей команды, 0 — команда не ожидает ответа.
    int attempts(int command) const;
    static constexpr int ackTimeoutMs = 1000;
    static constexpr int maxAttempts = 3;
    static constexpr int checkIntervalMs = 100;
public slots:
    void sendCommand(int command, double param = 0.0);
    void onAckReceived(int command, int result);
    void checkPending();
    void cancelAll(const QString& reason);
signals:
    void commandSent(int command, double param);
    void resendCommand(int command, double param, int attempt);
    void commandAcknowledged(int command, bool accepted, const QString& text);
    void commandTimedOut(int command, const QString& reason);
private:
    struct Pending {
        QElapsedTimer timer;
        double param = 0.0;
        int attempts = 0;
    };
    QMap<int, Pending> m_pending;
    QTimer* m_checkTimer = nullptr;
};
