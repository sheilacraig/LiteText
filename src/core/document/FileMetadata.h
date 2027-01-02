#pragma once

#include "EolStyle.h"

#include <QString>
#include <QByteArray>
#include <cstdint>

namespace litetext {

struct FileDiskMeta {
    bool exists = false;
    int64_t fileSize = 0;
    qint64 mtimeMsUtc = 0;
    uint64_t mtime100ns = 0; // High-resolution Windows FILETIME (100 ns) to catch rapid external edits
    uint32_t volumeSerial = 0;
    uint64_t fileIndex = 0;

    bool operator==(const FileDiskMeta& other) const = default;
};

struct FileLimits {
    static constexpr int64_t regularBytes = 100'000'000;
    int64_t maxFileBytes = 0; // 调用方可指定硬上限，默认超过常规阈值时切换为分段模式。
    int64_t maxSingleLineBytes = 0; // 默认不限制单行长度；调用方仍可显式设置上限。
    QString requestedEncoding;
    bool forcePaged = false;   // 强制以快速浏览（分段）模式打开 UTF-8 文件。
    int64_t sliceStart = 0;    // 字节切片起始偏移（相对去 BOM 后的正文）。
    int64_t sliceLength = -1;  // >0 时仅按 UTF-8 边界载入该字节区间。
};

enum class OpenError {
    None,
    Cancelled,
    CannotOpen,
    ExceedsFileSizeLimit,
    ExceedsLineLengthLimit,
    InvalidUtf8,
    SuspectedBinary
};

struct PreflightResult {
    OpenError error = OpenError::None;
    QString errorMessage;
    EncodingInfo encoding;
    FileDiskMeta diskMeta;
    int64_t payloadBytes = 0;     // File size minus UTF-8 BOM if present
    int64_t maxLineBytes = 0;
    int64_t lineCount = 0;
    bool paged = false;
    bool prepared = false;
    bool isSlice = false;
    int64_t sliceStart = 0;
    QByteArray initialUtf8;
    int64_t firstInvalidOffset = -1;
};

enum class SaveError {
    None,
    Aborted,
    ExternallyModified,
    ReadOnlyTarget,
    TempFileFailed,
    WriteFailed,
    ReplaceFailed,
    HardLinkConflict
};

struct SaveResult {
    SaveError error = SaveError::None;
    QString errorMessage;
    FileDiskMeta newDiskMeta;
};

} // namespace litetext
