#include "Benchmarks.h"
#include "BenchSupport.h"
#include "ScrollBench.h"
#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QApplication>
#include <QDir>
#include <QSysInfo>
#include <cstdio>
#include <vector>

using namespace litetext::bench;

namespace {

struct GateCheck {
    QString name;
    QString detail;
    bool passed = false;
};

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);
    if (app.arguments().contains(QStringLiteral("--scroll-file"))) return runScrollBenchmark(app.arguments());

    // Defaults conform strictly to Phase 1 Acceptance Spec (60s idle, 20 cycles x 10s wait).
    // Use --quick for rapid developer smoke runs.
    int idleSeconds = 60;
    int leakCycles = 20;
    int cycleWaitMs = 10000;
    bool quickMode = false;
    bool coldStartupCertified = false;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--quick")) {
            quickMode = true;
            idleSeconds = 5;
            leakCycles = 4;
            cycleWaitMs = 500;
        } else if (arg == QStringLiteral("--acceptance")) {
            quickMode = false;
            idleSeconds = 60;
            leakCycles = 20;
            cycleWaitMs = 10000;
        } else if (arg == QStringLiteral("--cold-startup")) {
            coldStartupCertified = true;
        } else if (arg == QStringLiteral("--idle-seconds") && i + 1 < argc) {
            idleSeconds = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (arg == QStringLiteral("--cycles") && i + 1 < argc) {
            leakCycles = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (arg == QStringLiteral("--cycle-wait-ms") && i + 1 < argc) {
            cycleWaitMs = QString::fromLocal8Bit(argv[++i]).toInt();
        }
    }

    std::vector<GateCheck> gates;
    const RecordGate recordGate = [&gates](const QString& name, bool ok, const QString& detail) {
        gates.push_back(GateCheck{name, detail, ok});
    };

    std::printf("=== LiteText Phase 1 Performance Benchmark & Release Gate (P01-P09) ===\n");
    std::printf("Mode: %s | Idle=%ds | LeakCycles=%d x %dms | ColdCertified=%s\n",
                quickMode ? "QUICK" : "FULL ACCEPTANCE",
                idleSeconds,
                leakCycles,
                cycleWaitMs,
                coldStartupCertified ? "YES" : "FIRST-RUN");
    std::printf("OS: %s | Arch: %s | Logical Cores: %d\n\n",
                qPrintable(QSysInfo::prettyProductName()),
                qPrintable(QSysInfo::currentCpuArchitecture()),
                QThread::idealThreadCount());

    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString appExe = QDir(exeDir).filePath(QStringLiteral("LiteText.exe"));

    measureStartup(appExe, coldStartupCertified, recordGate);
    measureAiStreaming(recordGate);

    QTemporaryDir tempDir;
    const QString path2 = QDir(tempDir.path()).filePath(QStringLiteral("dict_2mb.txt"));
    const QString path10 = QDir(tempDir.path()).filePath(QStringLiteral("dict_10mb.txt"));
    const QString path100 = QDir(tempDir.path()).filePath(QStringLiteral("dict_100mb.txt"));
    generateChineseDictFile(path2, 2'000'000);
    generateChineseDictFile(path10, 10'000'000);
    generateChineseDictFile(path100, 100'000'000);

    measureFileOpen(path10, path100, recordGate);
    if (!measureInteraction(path2, path10, path100, recordGate)) return 1;
    if (!measureSearchReplace(tempDir, recordGate)) return 1;
    measureIdle(appExe, idleSeconds, recordGate);
    if (!measureResourceReuse(path100, leakCycles, cycleWaitMs, recordGate)) return 1;
    if (!measureMatchCount(tempDir, recordGate)) return 1;
    measureSave(tempDir, path100, recordGate);

    std::printf("\n=== Release Gate Summary ===\n");
    int passedCount = 0;
    for (const auto& g : gates) {
        if (g.passed) ++passedCount;
        std::printf("  [%s] %-24s : %s\n",
                    g.passed ? "PASS" : "FAIL",
                    qPrintable(g.name),
                    qPrintable(g.detail));
    }
    const bool allPassed = (passedCount == static_cast<int>(gates.size()));
    std::printf("\n=== Benchmark Result: %s (%d/%d gates passed) ===\n",
                allPassed ? "PASS" : "FAIL",
                passedCount,
                static_cast<int>(gates.size()));
    return allPassed ? 0 : 1;
}
