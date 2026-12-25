#pragma once

#include <QString>
#include <QTemporaryDir>
#include <functional>

namespace litetext::bench {

using RecordGate = std::function<void(const QString& name, bool ok, const QString& detail)>;

void measureStartup(const QString& appExe, bool coldStartupCertified, const RecordGate& recordGate);
void measureAiStreaming(const RecordGate& recordGate);
void measureFileOpen(const QString& path10, const QString& path100, const RecordGate& recordGate);
bool measureInteraction(const QString& path2, const QString& path10, const QString& path100, const RecordGate& recordGate);
bool measureSearchReplace(const QTemporaryDir& tempDir, const RecordGate& recordGate);
void measureIdle(const QString& appExe, int idleSeconds, const RecordGate& recordGate);
bool measureResourceReuse(const QString& path100, int leakCycles, int cycleWaitMs, const RecordGate& recordGate);
bool measureMatchCount(const QTemporaryDir& tempDir, const RecordGate& recordGate);
void measureSave(const QTemporaryDir& tempDir, const QString& path100, const RecordGate& recordGate);

} // namespace litetext::bench
