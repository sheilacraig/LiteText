#include "bootstrap/BenchHooks.h"
#include "bootstrap/CliOptions.h"
#include "core/storage/AppPaths.h"
#include "ui/MainWindow.h"
#include "ui/icons/AppIcons.h"

#include <QApplication>
#include <QFileInfo>
#include <QFont>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("LiteText"));
    app.setOrganizationName(QStringLiteral("LiteText"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));

    app.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 9));
    app.setWindowIcon(litetext::AppIcons::appIcon());

    const litetext::CliOptions opts = litetext::CliOptions::parse(app.arguments());
    if (!opts.portableDir.isEmpty()) {
        litetext::AppPaths::setPortableBaseDir(opts.portableDir);
    }

    litetext::MainWindow window(opts.shouldLoadPersistedSettings());

    const bool interactiveOpen = opts.shouldLoadPersistedSettings();
    for (const QString& filePath : opts.filesToOpen) {
        if (QFileInfo::exists(filePath)) {
            if (interactiveOpen) window.requestOpenFile(filePath);
            else window.openFile(filePath, false);
        }
    }

    litetext::BenchHooks::installIfRequested(app, window, opts);

    window.show();
    return app.exec();
}
