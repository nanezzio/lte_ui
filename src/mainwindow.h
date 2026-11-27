#pragma once

#include "labrunner.h"

#include <QMainWindow>
#include <QSet>
#include <memory>

namespace Ui { class MainWindow; }

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void resetRows();
    void updateButtons();
    void start();
    void stop();
    void ping();

    std::unique_ptr<Ui::MainWindow> ui;
    LabRunner runner;
    QSet<QString> attached;
    int ueCount = 2;
    bool pendingPing = false;
    bool stopping = false;
    bool closeWhenStopped = false;
};
