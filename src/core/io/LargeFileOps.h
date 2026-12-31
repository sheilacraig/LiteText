#pragma once

#include "PagedFile.h"
#include "core/data/Query.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <functional>

namespace litetext {

struct LargeHit {
    qint64 byteStart = 0;
    qint64 byteEnd = 0;
    qint64 line = 1; // 1-based
    QString before;
    QString after;
};

struct LargeQueryResult {
    QString error;
    QVector<LargeHit> hits;
    qint64 count = 0;
    bool changed = false;
    bool truncated = false;
    QByteArray extracted;
};

struct LargeReplaceResult {
    QString error;
    qint64 replacedCount = 0;
    bool appliedInMemory = false;
    bool exceededInMemoryLimit = false;
    PagedFile patched;
};

struct ExternalSortOptions {
    bool descending = false;
    bool caseSensitive = true;
    bool numeric = false;
    bool unique = false;
    qint64 runBudgetBytes = 32 * 1024 * 1024;
    QString tempDir;
};

struct ExternalDedupeOptions {
    bool caseSensitive = true;
    qint64 memoryBudgetBytes = 32 * 1024 * 1024;
    QString tempDir;
};

struct ExternalOpResult {
    bool ok = false;
    QString error;
    qint64 inputLines = 0;
    qint64 outputLines = 0;
    qint64 tempPeakBytes = 0;
    int subBucketSplits = 0;
    bool usedExternalBucketFallback = false;
    QStringList outputFiles;
};

enum class SplitMode { ByBytes, ByLines, ByParts };

struct SplitOptions {
    SplitMode mode = SplitMode::ByBytes;
    qint64 value = 50 * 1024 * 1024;
    QString outputDir;
    QString baseName;
    QString extension;
    bool preserveBom = true;
};

struct MergeOptions {
    QStringList inputPaths;
    QString outputPath;
    bool ensureNewlineBetween = true;
    QByteArray separatorEol = "\n";
};

class LargeFileOps {
public:
    using Progress = std::function<void(qint64 done, qint64 total)>;
    using FirstHit = std::function<void(const LargeHit&)>;

    // 逐行流式查询分页大文件（仅支持 Regex / Filter / Extract / Frequency；
    // 正则匹配按单行执行，不支持跨行模式。高频结果默认受普通文档容量限制，截断时保留完整词条数。
    // 高频统计需要溢写时优先使用 tempDir，留空时使用源文件目录或系统临时目录。
    static LargeQueryResult queryPaged(const PagedFile& file,
                                       const data::Query& query,
                                       const std::atomic<bool>& stop,
                                       int hitLimit = 5000,
                                       qint64 extractByteLimit = 0,
                                       const FirstHit& onFirst = {},
                                       const Progress& onProgress = {},
                                       const QString& tempDir = {});

    static ExternalOpResult filterToFile(const PagedFile& file,
                                         const data::Query& query,
                                         const QString& outputPath,
                                         const std::atomic<bool>& stop,
                                         const Progress& onProgress = {});

    static LargeReplaceResult replaceAll(const PagedFile& file,
                                         const QString& pattern,
                                         const QString& replacement,
                                         bool regex,
                                         bool matchCase,
                                         const QString& outputPath,
                                         const std::atomic<bool>& stop,
                                         const Progress& onProgress = {});

    static QString checkDiskSpace(const QString& dirPath, qint64 requiredBytes);

    static ExternalOpResult sortExternal(const PagedFile& file,
                                         const QString& outputPath,
                                         const ExternalSortOptions& options,
                                         const std::atomic<bool>& stop,
                                         const Progress& onProgress = {});

    static ExternalOpResult dedupeExternal(const PagedFile& file,
                                           const QString& outputPath,
                                           const ExternalDedupeOptions& options,
                                           const std::atomic<bool>& stop,
                                           const Progress& onProgress = {});

    static ExternalOpResult splitFile(const PagedFile& file,
                                      const SplitOptions& options,
                                      const std::atomic<bool>& stop,
                                      const Progress& onProgress = {});

    static ExternalOpResult mergeFiles(const MergeOptions& options,
                                       const std::atomic<bool>& stop,
                                       const Progress& onProgress = {});
};

} // namespace litetext
