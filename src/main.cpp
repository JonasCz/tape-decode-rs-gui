#include <QApplication>

#include "app/mainwindow.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
    QApplication::setOrganizationName(QStringLiteral("tape-decode-gui"));
    QApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
    MainWindow window;
    window.resize(1600, 950);
    window.show();
    return app.exec();
}
