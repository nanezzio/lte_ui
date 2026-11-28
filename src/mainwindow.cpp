#include "mainwindow.h"
#include "ui_mainwindow.h"

#include <QCloseEvent>
#include <QHeaderView>
#include <QRegularExpression>

// Настраивает форму и связывает её с контроллером стенда.
MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent), ui(std::make_unique<Ui::MainWindow>())
{
    ui->setupUi(this);
    ui->prb->addItem(tr("25 PRB (5 МГц)"), 25);
    ui->prb->addItem(tr("50 PRB (10 МГц)"), 50);
    ui->prb->setCurrentIndex(1);
    ui->ueHint->setText(tr("Число UE меняется до запуска (1–%1)").arg(LabSettings::maxUes));
    ui->table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);

    // Действия пользователя: изменить число UE, запустить стенд или выполнить пинг.
    connect(ui->addButton, &QPushButton::clicked, this, [this] { ++ueCount; resetRows(); });
    connect(ui->removeButton, &QPushButton::clicked, this, [this] { --ueCount; resetRows(); });
    connect(ui->startButton, &QPushButton::clicked, this, &MainWindow::start);
    connect(ui->stopButton, &QPushButton::clicked, this, &MainWindow::stop);
    connect(ui->pingButton, &QPushButton::clicked, this, &MainWindow::ping);
    connect(ui->from, &QComboBox::currentIndexChanged, this, &MainWindow::updateButtons);
    connect(ui->to, &QComboBox::currentIndexChanged, this, &MainWindow::updateButtons);

    // Сигналы LabRunner обновляют статус, журнал и строки абонентов.
    connect(&runner, &LabRunner::status, ui->status, &QLabel::setText);
    connect(&runner, &LabRunner::log, this, [this](const QString& source, const QString& text) {
        ui->journal->appendPlainText(QString("[%1] %2").arg(source, text));
    });
    connect(&runner, &LabRunner::ueChanged, this, [this](int row, const QString& imsi, const QString& ip, bool ready) {
        const auto name = ui->table->item(row, 0)->text();
        if (ready)
            attached.insert(name);
        else
            attached.remove(name);
        ui->table->item(row, 1)->setText(imsi);
        ui->table->item(row, 2)->setText(ip.isEmpty() ? QString("—") : ip);
        ui->table->item(row, 3)->setText(ready ? tr("Подключён") : tr("Подключается…"));
        updateButtons();
    });
    connect(&runner, &LabRunner::runningChanged, this, [this](bool running) {
        if (!running) {
            stopping = pendingPing = false;
            attached.clear();
            for (int row = 0; row < ui->table->rowCount(); ++row) {
                ui->table->item(row, 2)->setText("—");
                ui->table->item(row, 3)->setText(tr("Остановлен"));
            }
        }
        updateButtons();
        if (!running && closeWhenStopped)
            close();
    });
    // Из вывода ping берём число ответов, потери и среднее время ответа.
    connect(&runner, &LabRunner::pingFinished, this, [this](bool ok, const QString& output) {
        pendingPing = false;
        auto summary = ok ? tr("Связь работает") : tr("Пинг не прошёл");
        static const QRegularExpression packets(
            R"((\d+) packets transmitted, (\d+) received, ([\d.]+)% packet loss)");
        static const QRegularExpression latency(R"(rtt min/avg/max/mdev = [\d.]+/([\d.]+)/)");
        const auto counts = packets.match(output);
        const auto rtt = latency.match(output);
        if (counts.hasMatch())
            summary += tr(" · Ответов: %1/%2 · Потери: %3%")
                           .arg(counts.captured(2), counts.captured(1), counts.captured(3));
        if (rtt.hasMatch())
            summary += tr(" · Средний RTT: %1 мс").arg(rtt.captured(1));
        ui->pingResult->setText(summary);
        ui->journal->appendPlainText("[PING] " + output);
        updateButtons();
    });
    resetRows();
}

MainWindow::~MainWindow() = default;

// При закрытии окна сначала дожидается остановки стенда.
void MainWindow::closeEvent(QCloseEvent* event)
{
    if (!runner.isRunning()) {
        event->accept();
        return;
    }
    closeWhenStopped = true;
    stop();
    event->ignore();
}

// Создаёт строки UE заново и обновляет списки отправителя и получателя.
void MainWindow::resetRows()
{
    ui->from->clear();
    ui->to->clear();
    ui->table->setRowCount(ueCount);
    for (int row = 0; row < ueCount; ++row) {
        const auto name = QString("ue%1").arg(row + 1);
        ui->from->addItem(name);
        ui->to->addItem(name);
        const QStringList values{name, "—", "—", tr("Настроен")};
        for (int col = 0; col < values.size(); ++col)
            ui->table->setItem(row, col, new QTableWidgetItem(values[col]));
    }
    ui->to->addItem("EPC");
    ui->to->setCurrentIndex(1);
    updateButtons();
}

// Разрешает только действия, доступные в текущем состоянии стенда.
void MainWindow::updateButtons()
{
    const bool running = runner.isRunning();
    ui->startButton->setEnabled(!running);
    ui->stopButton->setEnabled(running && !stopping);
    ui->settingsBox->setEnabled(!running);
    ui->addButton->setEnabled(!running && ueCount < LabSettings::maxUes);
    ui->removeButton->setEnabled(!running && ueCount > 1);
    const auto from = ui->from->currentText();
    const auto to = ui->to->currentText();
    ui->pingButton->setEnabled(running && !stopping && !pendingPing && from != to &&
                               attached.contains(from) && (to == "EPC" || attached.contains(to)));
}

// Собирает настройки из формы и передаёт их LabRunner.
void MainWindow::start()
{
    ui->journal->clear();
    ui->pingResult->clear();
    resetRows();
    runner.start({ui->gateway->text().trimmed(), ui->apn->text().trimmed(),
                  ui->prb->currentData().toInt(), ueCount});
}

// Запрашивает остановку и блокирует повторное нажатие кнопки.
void MainWindow::stop()
{
    stopping = true;
    runner.stop();
    updateButtons();
}

// Запускает проверку для выбранной пары и ждёт сигнал с результатом.
void MainWindow::ping()
{
    pendingPing = true;
    ui->pingResult->setText(tr("Проверка…"));
    updateButtons();
    runner.ping(ui->from->currentText(), ui->to->currentText());
}
