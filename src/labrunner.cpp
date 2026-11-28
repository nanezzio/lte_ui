#include "labrunner.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QRegularExpression>

namespace
{
const auto ip = QStringLiteral("/usr/sbin/ip");
const auto nsenter = QStringLiteral("/usr/bin/nsenter");
const QDir srsRan(QDir(QStringLiteral(LTE_LAB_SOURCE_DIR)).filePath("deps/srsRAN_4G"));
constexpr int enbTx = 2000;
constexpr int enbRx = 2001;

// Проверяет всю строку, а не отдельный фрагмент.
bool matches(const QString& pattern, const QString& value)
{
    return QRegularExpression(QRegularExpression::anchoredPattern(pattern)).match(value).hasMatch();
}

// Проверяет, что SGi имеет адрес .1 в частной подсети IPv4.
bool privateGateway(const QString& address)
{
    const auto parts = address.split('.');
    if (parts.size() != 4 || parts[3] != "1")
        return false;
    for (const auto& part : parts) {
        const int octet = part.toInt();
        if (octet < 0 || octet > 255 || QString::number(octet) != part)
            return false;
    }
    const int second = parts[1].toInt();
    return parts[0] == "10" || (parts[0] == "172" && second >= 16 && second <= 31)
           || (parts[0] == "192" && second == 168);
}

// Записывает конфиг и проверяет, что записаны все байты.
bool writeFile(const QString& path, const QByteArray& text)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush();
}

// Строит путь к программе внутри сборки подмодуля.
QString binary(const QString& name)
{
    return srsRan.filePath(QString("build/%1/src/%1").arg(name));
}

// Задаёт порты ZeroMQ и общую частоту отсчётов для станции и UE.
QStringList radioArgs(int tx, int rx, const QString& name)
{
    return {"--rf.device_name=zmq",
            QString("--rf.device_args=tx_port=tcp://127.0.0.1:%1,rx_port=tcp://127.0.0.1:%2,"
                    "id=%3,base_srate=23040000").arg(tx).arg(rx).arg(name),
            "--log.filename=stdout", "--log.all_level=warning"};
}
}

// Подключает обработчики процессов и таймеры запуска, проверки и остановки.
LabRunner::LabRunner(QObject* parent) : QObject(parent)
{
    connect(&session, &QProcess::readyReadStandardOutput, this, [this] {
        if (stopping || !labPid.isEmpty() || !session.canReadLine())
            return;
        labPid = QString::fromUtf8(session.readLine()).trimmed();
        if (matches("[1-9][0-9]*", labPid))
            startEpc();
        else
            fail(tr("Не удалось создать изолированную сеть."));
    });
    connect(&session, &QProcess::readyReadStandardError, this, [this] {
        emit log("LAB", QString::fromUtf8(session.readAllStandardError()).trimmed());
    });
    connect(&session, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            fail(session.errorString());
    });
    connect(&session, &QProcess::finished, this, [this] {
        if (!stopping) {
            failed = true;
            emit log("LAB", tr("Изолированный стенд завершился неожиданно."));
        }
        finish();
    });
    connect(&refresh, &QTimer::timeout, this, &LabRunner::checkAddresses);
    startupDeadline.setSingleShot(true);
    connect(&startupDeadline, &QTimer::timeout, this, [this] {
        for (const auto& ue : ues) {
            if (ue.ready()) {
                emit log("LAB", tr("Не все UE успели подключиться. Подключённые UE можно проверить пингом."));
                return;
            }
        }
        fail(tr("Стенд не запустился или ни один UE не подключился. Проверь журнал."));
    });
    stopDeadline.setSingleShot(true);
    connect(&stopDeadline, &QTimer::timeout, &session, &QProcess::kill);
    connect(&probe, &QProcess::finished, this, &LabRunner::readAddresses);
    connect(&pingProcess, &QProcess::finished, this, [this](int code, QProcess::ExitStatus result) {
        if (!stopping)
            emit pingFinished(code == 0 && result == QProcess::NormalExit,
                              pingLabel + '\n' + QString::fromUtf8(pingProcess.readAllStandardOutput()));
    });
    connect(&pingProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (!stopping && error == QProcess::FailedToStart)
            emit pingFinished(false, pingProcess.errorString());
    });
}

// Проверяет настройки, готовит конфиги и создаёт изолированную сеть.
void LabRunner::start(const LabSettings& options)
{
    if (active)
        return;
    settings = options;
    failed = stopping = false;
    labPid.clear();
    ues.clear();
    if (!privateGateway(settings.gateway)) {
        fail(tr("SGi: укажи частный IPv4, оканчивающийся на .1, например 172.16.0.1."));
        return;
    }
    if (!matches("[A-Za-z0-9][A-Za-z0-9.-]{0,62}", settings.apn)) {
        fail(tr("APN: от 1 до 63 символов; разрешены латинские буквы, цифры, дефис и точка."));
        return;
    }
    if (settings.count < 1 || settings.count > LabSettings::maxUes) {
        fail(tr("Число UE должно быть от 1 до %1 (предел srsENB).").arg(LabSettings::maxUes));
        return;
    }
    if (settings.prb != 25 && settings.prb != 50) {
        fail(tr("Выбери ширину соты: 25 или 50 PRB."));
        return;
    }
    if (!QFileInfo(srsRan.filePath("CMakeLists.txt")).isFile()) {
        fail(tr("Подмодуль srsRAN не загружен. Выполни git submodule update --init --recursive."));
        return;
    }
    for (const auto& name : {QString("srsepc"), QString("srsenb"), QString("srsue")}) {
        const auto path = binary(name);
        if (!QFileInfo(path).isExecutable()) {
            fail(tr("Подмодуль srsRAN не собран: нет %1. См. README.").arg(path));
            return;
        }
    }
    if (settings.count > 1 &&
        !QFileInfo(QCoreApplication::applicationDirPath() + "/lte-lab-broker").isExecutable()) {
        fail(tr("Не найден lte-lab-broker. Собери проект целиком."));
        return;
    }
    if (const auto error = prepareFiles(); !error.isEmpty()) {
        fail(error);
        return;
    }

    // Настраиваем отдельную сеть и возвращаем PID для nsenter.
    // При закрытии ввода cat завершится, а Linux остановит процессы стенда.
    const QString setup = QStringLiteral(
        "set -e\n"
        "PATH=/usr/sbin:/usr/bin:/bin\n"
        "IFS=' ' read -r host_pid rest </proc/self/stat\n"
        "mount -t tmpfs tmpfs /run\n"
        "ip link set lo up\n"
        "sysctl -qw net.ipv4.ip_forward=1 net.ipv4.conf.all.send_redirects=0 "
        "net.ipv4.conf.default.send_redirects=0\n"
        "for ue do ip netns add \"$ue\"; ip -n \"$ue\" link set lo up; done\n"
        "printf '%s\\n' \"$host_pid\"\n"
        "exec cat >/dev/null\n");
    QStringList args{"--user", "--map-root-user", "--mount", "--propagation", "private", "--net",
                     "--pid", "--fork", "--kill-child", "/bin/sh", "-c", setup, "lte-lab"};
    for (const auto& ue : ues)
        args << ue.name;
    active = true;
    emit runningChanged(true);
    emit status(tr("Подготовка сети…"));
    for (int i = 0; i < ues.size(); ++i)
        emit ueChanged(i, ues[i].imsi, {}, false);
    startupDeadline.start(90000);
    session.start("/usr/bin/unshare", args);
}

// Копирует шаблоны и создаёт конфиг и запись в базе для каждого UE.
QString LabRunner::prepareFiles()
{
    files = std::make_unique<QTemporaryDir>();
    if (!files->isValid())
        return tr("Не удалось создать временную папку.");
    const QDir work(files->path());
    const QStringList templates{"srsepc/epc.conf", "srsenb/enb.conf", "srsenb/rr.conf",
                                "srsenb/sib.conf", "srsenb/rb.conf"};
    for (const auto& path : templates) {
        if (!QFile::copy(srsRan.filePath(path + ".example"), work.filePath(QFileInfo(path).fileName())))
            return tr("В подмодуле нет доступного шаблона %1.example.").arg(path);
    }
    QByteArray database;
    for (int i = 0; i < settings.count; ++i) {
        const auto name = QString("ue%1").arg(i + 1);
        const auto imsi = QString("00101%1").arg(i + 1, 10, 10, QLatin1Char('0'));
        QString key;
        for (int word = 0; word < 4; ++word)
            key += QString("%1").arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0'));
        const auto ueConfig = QString("[rf]\ntx_gain = 80\n[usim]\nmode = soft\nalgo = xor\n"
                                      "imsi = %1\nimei = %2\nk = %3\n")
                                  .arg(imsi, QString::number(353490069873310LL + i), key);
        if (!work.mkdir(name) || !writeFile(work.filePath(name + "/ue.conf"), ueConfig.toUtf8()))
            return tr("Не удалось записать конфигурацию %1.").arg(name);
        // IPv4 абонента: первые три октета SGi, последний = 10 + i.
        const auto address = settings.gateway.section('.', 0, 2) + "." + QString::number(10 + i);
        database += QString("%1,xor,%2,%3,opc,%4,8000,000000000000,7,%5\n")
                        .arg(name, imsi, key, QString(32, '0'), address).toUtf8();
        ues.append({name, imsi, {}, false});
    }
    if (!writeFile(work.filePath("user_db.csv"), database))
        return tr("Не удалось записать базу абонентов.");
    return {};
}

// Передаёт nsenter PID стенда и, при необходимости, рабочую папку.
QStringList LabRunner::enterArgs(const QString& cwd) const
{
    QStringList args{"--target", labPid, "--user", "--preserve-credentials", "--mount", "--net", "--pid"};
    if (!cwd.isEmpty())
        args << "--wd=" + cwd;
    return args << "--";
}

// Запускает процесс внутри стенда и читает его вывод построчно.
void LabRunner::launch(const QString& name, const QString& program, const QStringList& args, const QString& cwd)
{
    auto* process = new QProcess(this);
    processes << process;
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process, name] {
        while (process->canReadLine())
            handleLine(name, QString::fromUtf8(process->readLine()).trimmed());
    });
    connect(process, &QProcess::errorOccurred, this, [this, name, process](QProcess::ProcessError error) {
        if (!stopping && error == QProcess::FailedToStart)
            fail(name + ": " + process->errorString());
    });
    connect(process, &QProcess::finished, this, [this, name, process](int code) {
        const auto last = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
        if (!last.isEmpty())
            emit log(name, last);
        if (!stopping)
            fail(tr("%1 завершился (код %2).").arg(name).arg(code));
    });
    process->start(nsenter, enterArgs(cwd) + QStringList{"/usr/bin/stdbuf", "-oL", "-eL", program} + args);
}

// Запускает ядро с выбранными APN и адресом SGi.
void LabRunner::startEpc()
{
    emit status(tr("Запуск ядра…"));
    launch("EPC", binary("srsepc"),
           {"epc.conf", "--mme.apn=" + settings.apn, "--spgw.sgi_if_addr=" + settings.gateway,
            "--log.filename=stdout", "--log.all_level=warning"}, files->path());
}

// Запускает станцию, все UE и брокер, если UE больше одного.
void LabRunner::startRadios()
{
    emit status(tr("Запуск соты и UE…"));
    launch("eNB", binary("srsenb"),
           QStringList{"enb.conf", "--enb.n_prb=" + QString::number(settings.prb)}
               + radioArgs(enbTx, enbRx, "enb"), files->path());
    QStringList brokerPorts{QString::number(enbTx), QString::number(enbRx)};
    const bool direct = ues.size() == 1;
    for (int i = 0; i < ues.size(); ++i) {
        const auto& name = ues[i].name;
        // Один UE соединяется со станцией напрямую; иначе каждому UE выделяем пару портов.
        const int tx = direct ? enbRx : 2101 + 10 * i;
        const int rx = direct ? enbTx : 2100 + 10 * i;
        brokerPorts << QString::number(tx) << QString::number(rx);
        launch(name, binary("srsue"),
               QStringList{"ue.conf", "--rat.eutra.dl_earfcn=3350", "--nas.apn=" + settings.apn,
                           "--nas.apn_protocol=ipv4", "--gw.netns=" + name}
                   + radioArgs(tx, rx, name), files->filePath(name));
    }
    if (!direct)
        launch("RF", QCoreApplication::applicationDirPath() + "/lte-lab-broker", brokerPorts, files->path());
    refresh.start(750);
}

// По логам ядра запускает радио и отмечает подтверждения подключения.
void LabRunner::handleLine(const QString& name, const QString& line)
{
    if (line.isEmpty() || stopping)
        return;
    emit log(name, line);
    if (name == "EPC") {
        if (line == "SP-GW Initialized." && !refresh.isActive())
            startRadios();
        const auto prefix = QStringLiteral("Unpacked Attached Complete Message. IMSI ");
        if (line.startsWith(prefix)) {
            const auto imsi = line.mid(prefix.size()).rightJustified(15, '0');
            for (auto& ue : ues) {
                if (ue.imsi == imsi)
                    ue.coreReady = true;
            }
        }
    }
    for (auto& ue : ues) {
        if (ue.name != name)
            continue;
        if (line.contains("Network attach successful"))
            ue.attached = true;
        else if (line.contains("Attach Reject") || line.contains("Network detach successful"))
            ue.attached = ue.coreReady = false;
    }
}

// Запрашивает IPv4 интерфейса tun_srsue в пространстве каждого UE.
void LabRunner::checkAddresses()
{
    if (stopping || probe.state() != QProcess::NotRunning)
        return;
    const QString command = QStringLiteral(
        "PATH=/usr/sbin:/usr/bin:/bin; for ue do printf '%s %s\\n' \"$ue\" "
        "\"$(ip -n \"$ue\" -4 -o addr show dev tun_srsue 2>/dev/null)\"; done");
    auto args = enterArgs() + QStringList{"/bin/sh", "-c", command, "check-addresses"};
    for (const auto& ue : ues)
        args << ue.name;
    probe.start(nsenter, args);
}

// Читает найденные IP и передаёт обновлённые данные в таблицу окна.
void LabRunner::readAddresses()
{
    const auto text = QString::fromUtf8(probe.readAllStandardOutput());
    if (stopping)
        return;
    static const QRegularExpression address(R"(\binet ([0-9.]+)/)");
    const auto lines = text.split('\n');
    int connected = 0;
    for (int i = 0; i < ues.size(); ++i) {
        auto& ue = ues[i];
        ue.ip.clear();
        for (const auto& line : lines) {
            if (line.startsWith(ue.name + ' '))
                ue.ip = address.match(line).captured(1);
        }
        connected += ue.ready();
        emit ueChanged(i, ue.imsi, ue.ip, ue.ready());
    }
    emit status(tr("Подключено UE: %1/%2").arg(connected).arg(ues.size()));
    if (connected == ues.size())
        startupDeadline.stop();
}

// Отправляет четыре ICMP-запроса с интерфейса выбранного UE.
void LabRunner::ping(const QString& from, const QString& to)
{
    if (!active || stopping || pingProcess.state() != QProcess::NotRunning) {
        emit pingFinished(false, tr("Проверка сейчас недоступна."));
        return;
    }
    QString source;
    QString target = to == "EPC" ? settings.gateway : QString();
    for (const auto& ue : ues) {
        if (ue.ready() && ue.name == from)
            source = ue.ip;
        if (ue.ready() && ue.name == to)
            target = ue.ip;
    }
    if (source.isEmpty() || target.isEmpty() || from == to) {
        emit pingFinished(false, tr("Выбери подключённые устройства."));
        return;
    }
    pingLabel = QString("%1 → %2 (%3)").arg(from, to, target);
    pingProcess.setProcessChannelMode(QProcess::MergedChannels);
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("LC_ALL", "C");
    pingProcess.setProcessEnvironment(env);
    pingProcess.start(nsenter, enterArgs() + QStringList{ip, "netns", "exec", from, "/usr/bin/ping",
                                                       "-n", "-I", "tun_srsue", "-c", "4", "-W", "3", target});
}

// Останавливает опрос и закрывает ввод процесса, удерживающего стенд.
void LabRunner::stop()
{
    if (!active || stopping)
        return;
    stopping = true;
    startupDeadline.stop();
    refresh.stop();
    emit status(tr("Остановка…"));
    stopDeadline.start(3000);
    session.closeWriteChannel();
}

// Записывает ошибку и запускает очистку стенда.
void LabRunner::fail(const QString& reason)
{
    failed = true;
    emit log("ERROR", reason);
    if (active && session.state() != QProcess::NotRunning)
        stop();
    else
        finish();
}

// Убирает процессы, таймеры и временные файлы после остановки.
void LabRunner::finish()
{
    refresh.stop();
    startupDeadline.stop();
    stopDeadline.stop();
    stopping = true;
    for (auto* process : processes) {
        process->disconnect(this);
        process->deleteLater();
    }
    processes.clear();
    files.reset();
    active = false;
    emit status(failed ? tr("Ошибка — см. журнал") : tr("Остановлено"));
    emit runningChanged(false);
}
