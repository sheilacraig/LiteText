#pragma once

#include "core/document/FileMetadata.h"

#include <QByteArray>
#include <QFileDevice>
#include <QString>
#include <functional>

namespace litetext {

// Unified crash-safe atomic file writer (same-directory temp file + FlushFileBuffers + ReplaceFileW/MoveFileExW).
// Shared across FileIO, DraftStore, and JsonConfigStore so no user file or config can be corrupted mid-write.
class AtomicFileWriter {
public:
    static bool syncToDisk(QFileDevice& file);
    using ChunkWriter = std::function<bool(const char* data, int len)>;
    using ChunkProvider = std::function<bool(const ChunkWriter& writeChunk)>;
    // Invoked immediately after temp file is flushed & closed, right before atomic replace.
    // Return false (and populate outErr) to abort replace and delete temp file safely.
    using PreReplaceValidator = std::function<bool(SaveResult& outErr)>;

    // Stream chunks atomically into targetPath. Optionally ensures parent directory exists.
    static SaveResult writeStream(const QString& targetPath,
                                  bool createParentDirs,
                                  const ChunkProvider& provideChunks,
                                  const PreReplaceValidator& preReplaceCheck = {},
                                  bool allowHardLinkBreak = false);

    // Convenience overload for small/medium buffers (configs, session manifests, drafts).
    static SaveResult writeBytes(const QString& targetPath,
                                 const QByteArray& data,
                                 bool createParentDirs = true,
                                 bool allowHardLinkBreak = false);
};

} // namespace litetext
