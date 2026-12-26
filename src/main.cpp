#include "gui/IconFactory.h"
#include "gui/MainWindow.h"

#include <QApplication>
#include <QFont>
#include <QStyleFactory>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("TopoDia"));
    app.setOrganizationName(QStringLiteral("TopoDia"));
    app.setWindowIcon(railweave::gui::IconFactory::makeAppIcon());
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QFont font = app.font();
    font.setPointSize(9);
    app.setFont(font);

    railweave::gui::MainWindow window;
    window.show();

    if (argc > 1) {
        window.openProjectFile(QString::fromLocal8Bit(argv[1]));
    }

    return app.exec();
}
