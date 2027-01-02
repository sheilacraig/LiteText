#include "bootstrap/BenchHooks.h"
#include "bootstrap/CliOptions.h"
#include "core/storage/AppPaths.h"
#include "ui/MainWindow.h"
#include "ui/icons/AppIcons.h"

#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QTemporaryDir>
#include <optional>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QMessageBox>
#include <QStatusBar>
#include <QTimer>
#include <cstdio>
#include "core/text/LiteralMatcher.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

bool startupStdioAvailable() {
#ifdef _WIN32
    for (const DWORD id : {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE}) {
        const HANDLE handle = GetStdHandle(id);
        if (!handle || handle == INVALID_HANDLE_VALUE) continue;
        SetLastError(ERROR_SUCCESS);
        const DWORD type = GetFileType(handle);
        if (type != FILE_TYPE_UNKNOWN || GetLastError() == ERROR_SUCCESS) return true;
    }
    return false;
#else
    return true;
#endif
}

void showStartupUsage(const QString& title, const QString& text, QMessageBox::Icon icon, bool error) {
    const QByteArray utf8 = text.toUtf8();
    if (startupStdioAvailable()) {
        std::fputs(utf8.constData(), error ? stderr : stdout);
        return;
    }
    QMessageBox box(icon, title, text, QMessageBox::Ok);
    box.setTextFormat(Qt::PlainText);
    box.exec();
}

} // namespace

int main(int argc, char* argv[]) {
#ifdef _WIN32
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)) return 1;
#endif
    litetext::initializeLiteralMatching();
    QApplication app(argc, argv);
    std::optional<QTemporaryDir> temporaryProfile;
#ifdef _WIN32
    HANDLE runningMutex = nullptr;
    const auto closeRunningMutex = qScopeGuard([&] {
        if (runningMutex) CloseHandle(runningMutex);
    });
#endif
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);
    app.setApplicationName(QStringLiteral("LiteText"));
    app.setOrganizationName(QStringLiteral("LiteText"));
    app.setApplicationVersion(QStringLiteral("0.3.0"));

    app.setFont(QFont(QStringLiteral("Microsoft YaHei UI"), 9));
    app.setWindowIcon(litetext::AppIcons::appIcon());

    const litetext::CliOptions opts = litetext::CliOptions::parse(app.arguments());
    if (opts.showHelp) {
        showStartupUsage(QStringLiteral("LiteText 用法"), litetext::CliOptions::usageText(),
                         QMessageBox::Information, false);
        return 0;
    }
    if (!opts.error.isEmpty()) {
        const QString message = opts.error + QLatin1Char('\n') + litetext::CliOptions::usageText();
        showStartupUsage(QStringLiteral("LiteText 启动失败"), message, QMessageBox::Warning, true);
        return 2;
    }
    if (!opts.portableDir.isEmpty()) {
        litetext::AppPaths::setPortableBaseDir(opts.portableDir);
    } else if (!opts.shouldLoadPersistedSettings()) {
        if (!temporaryProfile.emplace().isValid()) return 1;
        litetext::AppPaths::setPortableBaseDir(temporaryProfile->path());
    }
#ifdef _WIN32
    if (opts.shouldLoadPersistedSettings()) {
        runningMutex = CreateMutexW(nullptr, FALSE, L"Local\\LiteText_Running");
    }
#endif

    litetext::MainWindow window(opts.shouldLoadPersistedSettings());

    const bool interactiveOpen = opts.shouldLoadPersistedSettings();
    QStringList invalidFiles;
    for (const QString& filePath : opts.filesToOpen) {
        const QString reason = litetext::CliOptions::fileArgumentError(filePath);
        if (reason.isEmpty()) {
            if (interactiveOpen) window.requestOpenFile(filePath);
            else window.openFile(filePath, false);
        } else {
            invalidFiles.append(QStringLiteral("• %1（%2）")
                                    .arg(QDir::toNativeSeparators(filePath), reason));
        }
    }

    litetext::BenchHooks::installIfRequested(app, window, opts);

    window.show();
    if (interactiveOpen && !invalidFiles.isEmpty()) {
        const QString message = QStringLiteral("以下命令行路径无法打开：\n%1")
                                    .arg(invalidFiles.join(QLatin1Char('\n')));
        if (startupStdioAvailable())
            std::fprintf(stderr, "%s\n", message.toUtf8().constData());
        window.statusBar()->showMessage(message, 15000);
        QTimer::singleShot(0, &window, [&window, message]() {
            QMessageBox box(QMessageBox::Warning, QStringLiteral("部分文件无法打开"), message,
                            QMessageBox::Ok, &window);
            box.setTextFormat(Qt::PlainText);
            box.exec();
        });
    }
    return app.exec();
}
