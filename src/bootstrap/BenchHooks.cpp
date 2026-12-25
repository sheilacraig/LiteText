#include "BenchHooks.h"
#include "core/document/IEditorView.h"
#include "core/platform/ProcessMetrics.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiSidebar.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPixmap>
#include <QTimer>

#include <chrono>
#include <cstdio>

namespace litetext {

namespace {

void writeJsonLine(const QJsonObject& obj) {
    const QByteArray out = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    std::fwrite(out.constData(), 1, static_cast<size_t>(out.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

} // namespace

void BenchHooks::installIfRequested(QApplication& app, MainWindow& window, const CliOptions& opts) {
    if (!opts.screenshotPath.isEmpty()) {
        if (auto* v = window.currentView()) {
            v->setInitialContent(
                QStringLiteral("【词条示例】\r\n今日天气晴郎，适合校对字词典与语料清洗。\r\n扩展汉字：𠀀　表情：😀👨‍👩‍👧‍👦\r\n").toUtf8(),
                true);
        }
        window.findReplaceBar()->openReplace(QStringLiteral("晴郎"));
        auto* sb = window.ensureAiSidebar();
        sb->show();

        const QString outPath = opts.screenshotPath;
        QObject::connect(&window, &MainWindow::firstPaintReady, &app, [&app, &window, outPath]() {
            QTimer::singleShot(80, &app, [&app, &window, outPath]() {
                window.grab().save(outPath);
                app.quit();
            });
        });
        return;
    }

    if (opts.benchStartup) {
        QObject::connect(&window, &MainWindow::firstPaintReady, &app, [&app, &window]() {
            window.repaint();
            const double ageMs = ProcessMetrics::processAgeMs();
            const auto snap = ProcessMetrics::captureCurrentProcess();
            QJsonObject obj;
            obj.insert(QStringLiteral("startupMs"), ageMs);
            obj.insert(QStringLiteral("workingSetBytes"), static_cast<qint64>(snap.workingSetBytes));
            obj.insert(QStringLiteral("peakWorkingSetBytes"), static_cast<qint64>(snap.peakWorkingSetBytes));
            obj.insert(QStringLiteral("privateCommitBytes"), static_cast<qint64>(snap.privateCommitBytes));
            obj.insert(QStringLiteral("handleCount"), static_cast<int>(snap.handleCount));
            writeJsonLine(obj);
            app.quit();
        });
        return;
    }

    if (opts.benchIdleSeconds > 0 && opts.benchIdleSeconds <= CliOptions::maxIdleSeconds) {
        const int idleSec = opts.benchIdleSeconds;
        QObject::connect(&window, &MainWindow::firstPaintReady, &app, [&app, idleSec]() {
            const int settleMs = idleSec >= 30 ? 10000 : 1000;
            QTimer::singleShot(settleMs, &app, [&app, idleSec]() {
                const auto before = ProcessMetrics::captureCurrentProcess();
                QTimer::singleShot(std::chrono::seconds(idleSec), &app, [&app, before, idleSec]() {
                    const auto after = ProcessMetrics::captureCurrentProcess();
                    const double deltaCpuMs = after.cpuTimeMs - before.cpuTimeMs;
                    const double cpuPctOneCore = (deltaCpuMs / (idleSec * 1000.0)) * 100.0;
                    const uint64_t deltaWriteOps =
                        (after.ioWriteOps >= before.ioWriteOps) ? (after.ioWriteOps - before.ioWriteOps) : 0;
                    const uint64_t deltaWriteBytes =
                        (after.ioWriteBytes >= before.ioWriteBytes) ? (after.ioWriteBytes - before.ioWriteBytes) : 0;
                    const uint64_t deltaOtherBytes =
                        (after.ioOtherBytes >= before.ioOtherBytes) ? (after.ioOtherBytes - before.ioOtherBytes) : 0;
                    QJsonObject obj;
                    obj.insert(QStringLiteral("idleSeconds"), idleSec);
                    obj.insert(QStringLiteral("deltaCpuMs"), deltaCpuMs);
                    obj.insert(QStringLiteral("cpuPctOneCore"), cpuPctOneCore);
                    obj.insert(QStringLiteral("workingSetBytes"), static_cast<qint64>(after.workingSetBytes));
                    obj.insert(QStringLiteral("handleCount"), static_cast<int>(after.handleCount));
                    obj.insert(QStringLiteral("deltaIoWriteOps"), static_cast<qint64>(deltaWriteOps));
                    obj.insert(QStringLiteral("deltaIoWriteBytes"), static_cast<qint64>(deltaWriteBytes));
                    obj.insert(QStringLiteral("deltaIoOtherBytes"), static_cast<qint64>(deltaOtherBytes));
                    obj.insert(QStringLiteral("activeTcpConnections"), static_cast<int>(after.activeTcpConnections));
                    writeJsonLine(obj);
                    app.quit();
                });
            });
        });
    }
}

} // namespace litetext
