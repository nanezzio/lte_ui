#pragma once

#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>

// Параметры стенда, которые главное окно передаёт при запуске.
struct LabSettings {
    // Предел SRSENB_MAX_UES из srsenb/hdr/common/common_enb.h.
    static constexpr int maxUes = 64;

    QString gateway;
    QString apn;
    int prb;
    int count;
};

// Запускает готовые программы srsRAN и проверяет связь между UE.
class LabRunner final : public QObject
{
    Q_OBJECT

public:
    explicit LabRunner(QObject* parent = nullptr);

    bool isRunning() const { return active; }
    void start(const LabSettings& settings);
    void stop();
    void ping(const QString& from, const QString& to);

signals:
    // События для окна: журнал, состояние, адреса UE и результат пинга.
    void log(const QString& source, const QString& text);
    void status(const QString& text);
    void ueChanged(int row, const QString& imsi, const QString& ip, bool attached);
    void pingFinished(bool ok, const QString& output);
    void runningChanged(bool running);

private:
    struct Ue {
        QString name, imsi, ip;
        bool attached = false;
        bool coreReady = false;
        // Для проверки связи нужны подтверждения от UE и ядра, а также IPv4.
        bool ready() const { return attached && coreReady && !ip.isEmpty(); }
    };

    QString prepareFiles();
    void startEpc();
    void startRadios();
    void launch(const QString& name, const QString& program, const QStringList& args, const QString& cwd);
    void handleLine(const QString& name, const QString& line);
    void checkAddresses();
    void readAddresses();
    void fail(const QString& reason);
    void finish();
    QStringList enterArgs(const QString& cwd = {}) const;

    LabSettings settings;
    std::unique_ptr<QTemporaryDir> files;
    QList<Ue> ues;
    QList<QProcess*> processes;
    // Процессы для изоляции стенда, чтения адресов и запуска ping.
    QProcess session, probe, pingProcess;
    QTimer refresh, startupDeadline, stopDeadline;
    QString labPid;
    QString pingLabel;
    bool active = false;
    bool stopping = false;
    bool failed = false;
};
