#include "mainwindow.h"

#include <QApplication>

// Создаёт приложение Qt, показывает окно и запускает обработку событий.
int main(int argc, char* argv[])
{
    QApplication app(argc, argv);
    MainWindow window;
    window.show();
    return app.exec();
}
