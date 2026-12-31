#include "Benchmarks.h"
#include "core/storage/AppPaths.h"
#include "BenchSupport.h"
#include "ui/MainWindow.h"
#include "core/platform/ProcessMetrics.h"
#include "core/document/IEditorView.h"
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QtTest/QTest>
#include <algorithm>
#include <cstdio>

namespace litetext::bench {

void measureStartup(const QString& appExe, bool coldStartupAttested, const RecordGate& recordGate) {
    if (QFileInfo::exists(appExe)) {
        double firstLaunchMs = -1.0;
        std::vector<double> warmStartups;
        int64_t maxWs = 0;
        int completedRuns = 0;

        for (int run = 0; run < 4; ++run) {
            QProcess proc;
            proc.start(appExe, {QStringLiteral("--portable-dir"), AppPaths::portableBaseDir(), QStringLiteral("--bench-startup")});
            if (proc.waitForFinished(15000) && proc.exitCode() == 0) {
                const QByteArray out = proc.readAllStandardOutput().trimmed();
                const QJsonObject obj = QJsonDocument::fromJson(out).object();
                if (obj.contains(QStringLiteral("startupMs"))) {
                    const double ms = obj.value(QStringLiteral("startupMs")).toDouble();
                    const int64_t ws = obj.value(QStringLiteral("workingSetBytes")).toInteger();
                    if (run == 0) {
                        firstLaunchMs = ms;
                    } else {
                        warmStartups.push_back(ms);
                    }
                    maxWs = std::max(maxWs, ws);
                    ++completedRuns;
                }
            }
        }

        const double warmMed = medianOf(warmStartups);
        const double maxWsMb = static_cast<double>(maxWs) / 1e6;
        const bool firstOk = (completedRuns == 4 && firstLaunchMs > 0.0 && firstLaunchMs <= 600.0);
        const bool warmOk = (warmStartups.size() == 3 && warmMed > 0.0 && warmMed <= 250.0);
        const bool wsOk = (maxWs > 0 && maxWsMb <= 80.0);

        std::printf("[P01] %s startup: %.1f ms (<= 600 ms) | Warm (3-run median): %.1f ms (<= 250 ms) | Blank WS (max): %.1f MB (<= 80 MB)\n",
                    coldStartupAttested ? "First-run (cold: operator_attested)" : "First-run",
                    firstLaunchMs, warmMed, maxWsMb);
        recordGate(QStringLiteral("P01.FirstStartup"), firstOk, QString::asprintf("%.1f ms <= 600 ms", firstLaunchMs));
        recordGate(QStringLiteral("P01.WarmStartup"), warmOk, QString::asprintf("%.1f ms <= 250 ms", warmMed));
        recordGate(QStringLiteral("P01.BlankWS"), wsOk, QString::asprintf("%.1f MB <= 80 MB", maxWsMb));
    } else {
        std::printf("[P01] FAIL (LiteText.exe not found beside benchmark at %s)\n", qPrintable(appExe));
        recordGate(QStringLiteral("P01.Executable"), false, QStringLiteral("LiteText.exe missing"));
    }
}

void measureIdle(const QString& appExe, int idleSeconds, const RecordGate& recordGate) {
    if (QFileInfo::exists(appExe) && idleSeconds > 0) {
        QProcess proc;
        proc.start(appExe, {QStringLiteral("--portable-dir"), AppPaths::portableBaseDir(), QStringLiteral("--bench-idle"), QString::number(idleSeconds)});
        const int timeoutMs = (idleSeconds + 30) * 1000;
        bool parsed = false;
        double deltaCpuMs = -1.0;
        double cpuPct = 999.0;
        double wsMb = 0.0;
        int handles = 0;
        int64_t deltaWriteOps = -1;
        int64_t deltaWriteBytes = -1;
        int activeTcp = -1;

        if (proc.waitForFinished(timeoutMs) && proc.exitCode() == 0) {
            const QByteArray out = proc.readAllStandardOutput().trimmed();
            const QJsonObject obj = QJsonDocument::fromJson(out).object();
            if (obj.contains(QStringLiteral("cpuPctOneCore"))) {
                parsed = true;
                deltaCpuMs = obj.value(QStringLiteral("deltaCpuMs")).toDouble();
                cpuPct = obj.value(QStringLiteral("cpuPctOneCore")).toDouble();
                wsMb = obj.value(QStringLiteral("workingSetBytes")).toDouble() / 1e6;
                handles = obj.value(QStringLiteral("handleCount")).toInt();
                deltaWriteOps = obj.value(QStringLiteral("deltaIoWriteOps")).toInteger();
                deltaWriteBytes = obj.value(QStringLiteral("deltaIoWriteBytes")).toInteger();
                activeTcp = obj.value(QStringLiteral("activeTcpConnections")).toInt();
            }
        }

        std::printf("[P06] Idle (%d s): deltaCPU=%.1f ms (%.2f%% <= 1%%) | DiskWriteOps=%lld (==0) | DiskWriteBytes=%lld (==0) | ActiveTCP=%d (==0) | WS=%.1f MB | Handles=%d\n",
                    idleSeconds, deltaCpuMs, cpuPct,
                    static_cast<long long>(deltaWriteOps),
                    static_cast<long long>(deltaWriteBytes),
                    activeTcp, wsMb, handles);

        recordGate(QStringLiteral("P06.IdleCpu"), parsed && cpuPct <= 1.0,
                   QString::asprintf("%.2f%% <= 1.0%%", cpuPct));
        recordGate(QStringLiteral("P06.ZeroDiskAndNet"),
                   parsed && deltaWriteOps == 0 && deltaWriteBytes == 0 && activeTcp == 0,
                   QStringLiteral("writeOps=%1, writeBytes=%2, tcp=%3")
                       .arg(deltaWriteOps).arg(deltaWriteBytes).arg(activeTcp));
    } else {
        recordGate(QStringLiteral("P06.Idle"), false, QStringLiteral("Skipped or LiteText.exe missing"));
    }
}

bool measureResourceReuse(const QString& path100, int leakCycles, int cycleWaitMs, const RecordGate& recordGate) {
    if (leakCycles < 1 || cycleWaitMs < 0) {
        recordGate("P07.Cycles", false, "Invalid cycle count or delay");
        return false;
    }
    MainWindow win(false);
    win.createNewTab(QStringLiteral("保留空白"));
    QCoreApplication::processEvents();
    const auto baseSnap = ProcessMetrics::captureCurrentProcess();

    int64_t midWs = baseSnap.workingSetBytes;
    uint32_t midHandles = baseSnap.handleCount;
    for (int c = 1; c <= leakCycles; ++c) {
        IEditorView* ed = openThroughWindow(win, path100);
        if (!ed) return false;
        if (ed) {
            ed->insertUtf8AtCaret("edit");
            const int idx = win.tabCount() - 1;
            win.closeTab(idx, false);
        }
        QTest::qWait(cycleWaitMs);
        if (c == std::max(1, leakCycles / 2)) {
            const auto s = ProcessMetrics::captureCurrentProcess();
            midWs = s.workingSetBytes;
            midHandles = s.handleCount;
        }
    }
    const auto endSnap = ProcessMetrics::captureCurrentProcess();
    const double deltaEndMb = static_cast<double>(endSnap.workingSetBytes - baseSnap.workingSetBytes) / 1e6;
    const double deltaMidToEndMb = static_cast<double>(endSnap.workingSetBytes - midWs) / 1e6;
    const bool memStable = (deltaMidToEndMb <= 20.0 && deltaEndMb <= 20.0);
    const bool handleStable = (endSnap.handleCount <= baseSnap.handleCount + 20);

    std::printf("[P07] %d cycles (wait %d ms/cycle) 100 MB: BaseWS=%.1f MB, MidWS=%.1f MB, EndWS=%.1f MB (delta=%.1f MB, mid->end=%.1f MB) | Handles base=%u mid=%u end=%u\n",
                leakCycles, cycleWaitMs,
                static_cast<double>(baseSnap.workingSetBytes) / 1e6,
                static_cast<double>(midWs) / 1e6,
                static_cast<double>(endSnap.workingSetBytes) / 1e6,
                deltaEndMb, deltaMidToEndMb,
                baseSnap.handleCount, midHandles, endSnap.handleCount);

    recordGate(QStringLiteral("P07.MemoryReclaim"), memStable,
               QString::asprintf("delta=%.1f MB (<=20), mid->end=%.1f MB (<=20)", deltaEndMb, deltaMidToEndMb));
    recordGate(QStringLiteral("P07.HandleStability"), handleStable,
               QStringLiteral("base=%1 end=%2 (<=base+20)").arg(baseSnap.handleCount).arg(endSnap.handleCount));
    return true;
}

} // namespace litetext::bench
