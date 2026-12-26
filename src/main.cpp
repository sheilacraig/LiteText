#include "bootstrap/BenchHooks.h"
#include "bootstrap/CliOptions.h"
#include "core/storage/AppPaths.h"
#include "ui/MainWindow.h"
#include "ui/icons/AppIcons.h"

#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QApplication>
#include <QFileInfo>
#include <QFont>
#include <cstdio>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);
    app.setApplicationName(QStringLiteral("LiteText"));
    app.setOrganizationName(QStringLiteral("LiteText"));
    app.setApplicationVersion(QStringLiteral("0.1.1"));

    app.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 9));
    app.setWindowIcon(litetext::AppIcons::appIcon());

    const litetext::CliOptions opts = litetext::CliOptions::parse(app.arguments());
    if (!opts.error.isEmpty()) {
        std::fprintf(stderr, "%s\n", opts.error.toUtf8().constData());
        std::fputs("LiteText [--portable-dir DIR] [--screenshot FILE] [--bench-startup] "
                   "[--bench-idle SECONDS] [--] [FILES...]\n", stderr);
        return 2;
    }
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
