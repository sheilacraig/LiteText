#include "Benchmarks.h"
#include "BenchSupport.h"
#include "ScrollBench.h"
#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QApplication>
#include "core/storage/AppPaths.h"
#include <QDir>
#include <QSysInfo>
#include <cstdio>
#include <limits>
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
    const auto args = app.arguments();
    QTemporaryDir profile;
    if (!profile.isValid()) return 1;
    litetext::AppPaths::setPortableBaseDir(profile.path());
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);
    if (app.arguments().contains(QStringLiteral("--scroll-file"))) return runScrollBenchmark(app.arguments());

    // Defaults conform strictly to Phase 1 Acceptance Spec (60s idle, 20 cycles x 10s wait).
    // Use --quick for rapid developer smoke runs.
    int idleSeconds = 60;
    int leakCycles = 20;
    int cycleWaitMs = 10000;
    bool quickMode = false;
    bool coldStartupAttested = false;

    for (int i = 1; i < args.size(); ++i) {
        const QString arg = args.at(i);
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
        } else if (arg == "--cold-startup" || arg == "--cold-startup-attested") {
            coldStartupAttested = true;
        } else if (arg == "--idle-seconds" || arg == "--cycles" || arg == "--cycle-wait-ms") {
            bool ok = false;
            const int value = i + 1 < args.size() ? args.at(++i).toInt(&ok) : 0;
            const int min = arg == "--cycle-wait-ms" ? 0 : 1;
            const int max = arg == "--idle-seconds" ? std::numeric_limits<int>::max() / 1000 - 30
                                                   : std::numeric_limits<int>::max() - 1;
            if (!ok || value < min || value > max) {
                std::fprintf(stderr, "%s requires an integer in [%d, %d]\n", qPrintable(arg), min, max);
                return 2;
            }
            if (arg == "--idle-seconds") idleSeconds = value;
            else if (arg == "--cycles") leakCycles = value;
            else cycleWaitMs = value;
        } else {
            std::fprintf(stderr, "Unknown benchmark option: %s\n", qPrintable(arg));
            return 2;
        }
    }

    std::vector<GateCheck> gates;
    const RecordGate recordGate = [&gates](const QString& name, bool ok, const QString& detail) {
        gates.push_back(GateCheck{name, detail, ok});
    };

    std::printf("=== LiteText Phase 1 Performance Benchmark & Release Gate (P01-P09) ===\n");
    std::printf("Mode: %s | Idle=%ds | LeakCycles=%d x %dms | ColdStartup=%s\n",
                quickMode ? "QUICK" : "FULL ACCEPTANCE",
                idleSeconds,
                leakCycles,
                cycleWaitMs,
                coldStartupAttested ? "operator_attested" : "unverified");
    std::printf("OS: %s | Arch: %s | Logical Cores: %d\n\n",
                qPrintable(QSysInfo::prettyProductName()),
                qPrintable(QSysInfo::currentCpuArchitecture()),
                QThread::idealThreadCount());

    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString appExe = QDir(exeDir).filePath(QStringLiteral("LiteText.exe"));

    measureStartup(appExe, coldStartupAttested, recordGate);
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
