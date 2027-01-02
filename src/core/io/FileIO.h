#pragma once

#include "core/document/FileMetadata.h"

#include <QString>
#include <atomic>
#include <functional>

class QFile;

namespace litetext {

class FileIO {
public:
    static constexpr int kStreamChunkSize = 2 * 1024 * 1024; // 2 MiB reusable buffer

    static FileDiskMeta queryDiskMeta(const QString& path);
    static QString canonicalPathKey(const QString& path);
    // True when both paths exist and resolve to the same underlying file (including hard links).
    static bool isSameFile(const QString& first, const QString& second);
    // Number of directory entries referencing the file (1 for a normal file, 0 if unavailable).
    static int hardLinkCount(const QString& path);
    static bool openSharedRead(QFile& file);

    // Single-pass streaming preflight: size, single-line length, BOM, EOL, strict UTF-8 & binary check.
    // Supports optional cooperative cancellation token (checked per chunk for <= 200 ms cancel response).
    static PreflightResult preflightCheck(const QString& path,
                                          const FileLimits& limits = FileLimits{},
                                          const std::atomic<bool>* cancelFlag = nullptr);

    // Stream file payload (excluding UTF-8 BOM if skipBom) in fixed chunks directly into caller
    static bool streamReadPayload(const QString& path,
                                  bool skipBom,
                                  const std::function<bool(const char* data, int len)>& onChunk,
                                  QString* errorOut = nullptr,
                                  const std::atomic<bool>* cancelFlag = nullptr);

    // Atomic save via AtomicFileWriter with optional external-modification guard and UTF-8 BOM prefix
    static SaveResult atomicSave(
        const QString& targetPath,
        bool writeBom,
        const FileDiskMeta* expectedDiskMeta,
        const std::function<bool(const std::function<bool(const char*, int)>& writeChunk)>& provideChunks,
        const std::function<bool(SaveResult&)>& validateInputs = {},
        bool allowHardLinkBreak = false);
};

} // namespace litetext
