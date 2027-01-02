#include "FileIO.h"
#include "AtomicFileWriter.h"
#include "WindowsFileTarget.h"
#include "Utf8Validator.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <sys/stat.h>
#endif

#include <algorithm>
#include <vector>

namespace litetext {

namespace {

struct EolLineScanner {
    int64_t currentLineBytes = 0;
    int64_t maxLineBytes = 0;
    int64_t crlfCount = 0;
    int64_t lfCount = 0;
    int64_t crCount = 0;
    bool prevWasCR = false;

    bool feed(const uint8_t* data, int len, int64_t maxSingleLineBytes) {
        for (int i = 0; i < len; ++i) {
            const uint8_t b = data[i];
            if (prevWasCR) {
                if (b == '\n') {
                    ++crlfCount;
                    prevWasCR = false;
                    maxLineBytes = std::max(maxLineBytes, currentLineBytes);
                    currentLineBytes = 0;
                    continue;
                }
                ++crCount;
                prevWasCR = false;
                maxLineBytes = std::max(maxLineBytes, currentLineBytes);
                currentLineBytes = 0;
            }

            if (b == '\r') {
                prevWasCR = true;
            } else if (b == '\n') {
                ++lfCount;
                maxLineBytes = std::max(maxLineBytes, currentLineBytes);
                currentLineBytes = 0;
            } else {
                ++currentLineBytes;
                if (maxSingleLineBytes > 0 && currentLineBytes > maxSingleLineBytes) {
                    maxLineBytes = currentLineBytes;
                    return false;
                }
            }
        }
        return true;
    }

    void finish() {
        if (prevWasCR) {
            ++crCount;
            prevWasCR = false;
            maxLineBytes = std::max(maxLineBytes, currentLineBytes);
            currentLineBytes = 0;
        } else {
            maxLineBytes = std::max(maxLineBytes, currentLineBytes);
        }
    }

    int64_t totalEols() const { return crlfCount + lfCount + crCount; }

    EolStyle detectedStyle() const {
        if (totalEols() == 0) return EolStyle::None;
        if (crlfCount > 0 && lfCount == 0 && crCount == 0) return EolStyle::CRLF;
        if (lfCount > 0 && crlfCount == 0 && crCount == 0) return EolStyle::LF;
        if (crCount > 0 && crlfCount == 0 && lfCount == 0) return EolStyle::CR;
        return EolStyle::Mixed;
    }
};

bool hasUtf8Bom(const char* buf, qint64 len) {
    return len >= 3 &&
           static_cast<uint8_t>(buf[0]) == 0xEF &&
           static_cast<uint8_t>(buf[1]) == 0xBB &&
           static_cast<uint8_t>(buf[2]) == 0xBF;
}

} // namespace

FileDiskMeta FileIO::queryDiskMeta(const QString& path) {
    FileDiskMeta meta;
    if (path.isEmpty()) return meta;
#ifdef _WIN32
    const std::wstring pathW = windowsFilePath(path);
    constexpr uint64_t kEpochDiff100ns = 116444736000000000ULL;
    auto fillMeta = [&](DWORD attrs, DWORD sizeHi, DWORD sizeLo, const FILETIME& ft,
                        uint32_t volumeSerial, uint64_t fileIndex) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return;
        meta.exists = true;
        meta.fileSize = (static_cast<int64_t>(sizeHi) << 32) | static_cast<int64_t>(sizeLo);
        meta.mtime100ns = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) |
                          static_cast<uint64_t>(ft.dwLowDateTime);
        meta.mtimeMsUtc = (meta.mtime100ns >= kEpochDiff100ns)
            ? static_cast<qint64>((meta.mtime100ns - kEpochDiff100ns) / 10000ULL)
            : 0;
        meta.volumeSerial = volumeSerial;
        meta.fileIndex = fileIndex;
    };
    HANDLE handle = CreateFileW(pathW.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        const auto close = qScopeGuard([handle] { CloseHandle(handle); });
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileInformationByHandle(handle, &info)) {
            const uint64_t index = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) |
                                   static_cast<uint64_t>(info.nFileIndexLow);
            fillMeta(info.dwFileAttributes, info.nFileSizeHigh, info.nFileSizeLow,
                     info.ftLastWriteTime, info.dwVolumeSerialNumber, index);
            return meta;
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(pathW.c_str(), GetFileExInfoStandard, &fad)) {
        return meta;
    }
    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !readWindowsTarget(pathW, fad))
        return meta;
    fillMeta(fad.dwFileAttributes, fad.nFileSizeHigh, fad.nFileSizeLow, fad.ftLastWriteTime, 0, 0);
    return meta;
#else
    QFileInfo fi(path);
    fi.refresh();
    if (!fi.exists() || !fi.isFile()) return meta;
    meta.exists = true;
    meta.fileSize = fi.size();
    meta.mtimeMsUtc = fi.lastModified().toUTC().toMSecsSinceEpoch();
    meta.mtime100ns = static_cast<uint64_t>(meta.mtimeMsUtc) * 10000ULL;
    return meta;
#endif
}

QString FileIO::canonicalPathKey(const QString& path) {
    if (path.isEmpty()) return {};
    QString normalized = QDir::fromNativeSeparators(path);
#ifdef _WIN32
    if (normalized.startsWith(QLatin1String("//?/UNC/"), Qt::CaseInsensitive)) {
        normalized = QLatin1String("//") + normalized.mid(8);
    } else if (normalized.startsWith(QLatin1String("//?/")) && normalized.size() >= 7 &&
               normalized.at(4).isLetter() && normalized.mid(5, 2) == QLatin1String(":/")) {
        normalized.remove(0, 4);
    }
#endif
    const QFileInfo fi(normalized);
    QString canonical = fi.canonicalFilePath();
    if (canonical.isEmpty()) {
        // 叶文件不存在时逐级向上查找最近的已存在目录并规范化（解析联接、符号链接与 8.3 短路径）。
        const QString abs = QDir::cleanPath(fi.absoluteFilePath());
        QString probe = abs;
        QStringList tail;
        while (!probe.isEmpty()) {
            const QFileInfo dirInfo(probe);
            const QString canonDir = dirInfo.canonicalFilePath();
            if (!canonDir.isEmpty()) {
                canonical = canonDir;
                for (auto it = tail.crbegin(); it != tail.crend(); ++it) {
                    if (!canonical.endsWith(QLatin1Char('/'))) canonical += QLatin1Char('/');
                    canonical += *it;
                }
                canonical = QDir::cleanPath(canonical);
                break;
            }
            const qsizetype slash = probe.lastIndexOf(QLatin1Char('/'));
            if (slash < 0) break;
            const QString leaf = probe.mid(slash + 1);
            if (!leaf.isEmpty()) tail.append(leaf);
            const QString parent = slash == 0 ? probe.left(1) : probe.left(slash);
            if (parent == probe) break;
            probe = parent;
        }
        if (canonical.isEmpty()) canonical = abs;
    }
#ifdef _WIN32
    return canonical.toLower();
#else
    return canonical;
#endif
}

int FileIO::hardLinkCount(const QString& path) {
    if (path.isEmpty()) return 0;
#ifdef _WIN32
    const std::wstring pathW = windowsFilePath(path);
    HANDLE handle = CreateFileW(pathW.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(handle, &info) != 0;
    CloseHandle(handle);
    return ok ? int(info.nNumberOfLinks) : 0;
#else
    struct stat st{};
    return ::stat(QFile::encodeName(path).constData(), &st) == 0 ? int(st.st_nlink) : 0;
#endif
}

bool FileIO::isSameFile(const QString& first, const QString& second) {
    if (first.isEmpty() || second.isEmpty()) return false;
    const FileDiskMeta firstMeta = queryDiskMeta(first);
    const FileDiskMeta secondMeta = queryDiskMeta(second);
    if (firstMeta.exists && secondMeta.exists &&
        (firstMeta.volumeSerial != 0 || firstMeta.fileIndex != 0) &&
        firstMeta.volumeSerial == secondMeta.volumeSerial &&
        firstMeta.fileIndex == secondMeta.fileIndex)
        return true;
    return canonicalPathKey(first) == canonicalPathKey(second);
}

PreflightResult FileIO::preflightCheck(const QString& path,
                                       const FileLimits& limits,
                                       const std::atomic<bool>* cancelFlag) {
    PreflightResult res;
    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
        res.error = OpenError::Cancelled;
        res.errorMessage = QStringLiteral("操作已取消。");
        return res;
    }
    res.diskMeta = queryDiskMeta(path);

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        res.error = OpenError::CannotOpen;
        res.errorMessage = QStringLiteral("无法打开文件：%1（%2）").arg(path, file.errorString());
        return res;
    }

    const int64_t totalSize = file.size();
    if (!res.diskMeta.exists || res.diskMeta.fileSize != totalSize) {
        res.error = OpenError::CannotOpen;
        res.errorMessage = QStringLiteral("打开时文件已变化。");
        return res;
    }

    if (limits.maxFileBytes > 0 && totalSize > limits.maxFileBytes) {
        res.error = OpenError::ExceedsFileSizeLimit;
        res.errorMessage = QStringLiteral(
            "文件体积（%1 MB）超过当前常规编辑上限（%2 MB）。为避免整文件载入卡死或内存溢出，已阻止直接打开。")
            .arg(static_cast<double>(totalSize) / 1e6, 0, 'f', 2)
            .arg(static_cast<double>(limits.maxFileBytes) / 1e6, 0, 'f', 0);
        return res;
    }

    std::vector<char> buffer(static_cast<size_t>(
        std::min<int64_t>(std::max<int64_t>(totalSize, 4096), kStreamChunkSize)));

    int64_t offset = 0;
    bool bomChecked = false;
    uint8_t lastByte = 0;
    bool hasAnyPayloadByte = false;

    int64_t controlCount = 0;
    int64_t scannedForBinary = 0;
    Utf8StreamValidator utf8;
    EolLineScanner eolScanner;

    while (!file.atEnd()) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            res.error = OpenError::Cancelled;
            res.errorMessage = QStringLiteral("读取文件已取消。");
            return res;
        }
        const qint64 n = file.read(buffer.data(), static_cast<qint64>(buffer.size()));
        if (n < 0) {
            res.error = OpenError::CannotOpen;
            res.errorMessage = QStringLiteral("读取文件失败：%1").arg(file.errorString());
            return res;
        }
        if (n == 0) break;
        if (offset + n > totalSize) {
            res.error = OpenError::CannotOpen;
            res.errorMessage = QStringLiteral("预检期间文件发生变化或读取不完整。");
            return res;
        }

        int startIdx = 0;
        if (!bomChecked) {
            bomChecked = true;
            if (hasUtf8Bom(buffer.data(), n)) {
                res.encoding.hasBom = true;
                startIdx = 3;
            }
        }

        const auto* udata = reinterpret_cast<const uint8_t*>(buffer.data() + startIdx);
        const int ulen = static_cast<int>(n) - startIdx;
        const int64_t chunkBase = offset + startIdx;

        if (ulen > 0) {
            hasAnyPayloadByte = true;
            lastByte = udata[ulen - 1];

            for (int i = 0; i < ulen; ++i) {
                const uint8_t b = udata[i];
                if (b == 0x00) {
                    res.error = OpenError::SuspectedBinary;
                    res.firstInvalidOffset = chunkBase + i;
                    res.errorMessage = QStringLiteral(
                        "检测到空字节（0x00），疑似二进制文件（偏移 %1）。为防止静默破坏原件，已禁止以 UTF-8 文本打开。")
                        .arg(res.firstInvalidOffset);
                    return res;
                }
                if (scannedForBinary < 65536) {
                    ++scannedForBinary;
                    if (Utf8StreamValidator::isSuspiciousControlByte(b)) {
                        ++controlCount;
                    }
                }
            }

            if (controlCount > 4 && controlCount * 200 > std::min<int64_t>(65536, totalSize - startIdx)) {
                res.error = OpenError::SuspectedBinary;
                res.errorMessage = QStringLiteral("文件包含较多不可见控制字节，疑似二进制数据。");
                return res;
            }
            if (!utf8.feed(udata, ulen, chunkBase)) {
                res.error = OpenError::InvalidUtf8;
                res.firstInvalidOffset = utf8.errorOffset();
                res.errorMessage = QStringLiteral(
                    "文件包含无法按 UTF-8 解码的字节（偏移 %1）。当前版本不以替换字符静默覆盖原件，已阻止打开。")
                    .arg(res.firstInvalidOffset);
                return res;
            }

            if (!eolScanner.feed(udata, ulen, limits.maxSingleLineBytes)) {
                res.error = OpenError::ExceedsLineLengthLimit;
                res.maxLineBytes = eolScanner.maxLineBytes;
                res.errorMessage = QStringLiteral(
                    "检测到单行长度超过 %1 MB，超出当前常规编辑上限。为避免控件重排卡死，已阻止直接打开。")
                    .arg(static_cast<double>(limits.maxSingleLineBytes) / 1e6, 0, 'f', 1);
                return res;
            }
        }

        offset += n;
    }

    if (!utf8.finish(offset)) {
        res.error = OpenError::InvalidUtf8;
        res.firstInvalidOffset = utf8.errorOffset();
        res.errorMessage = QStringLiteral(
            "文件末尾存在不完整的 UTF-8 字节序列（偏移 %1）。已阻止打开，避免静默损字。")
            .arg(res.firstInvalidOffset);
        return res;
    }

    if (offset != totalSize || file.error() != QFileDevice::NoError || queryDiskMeta(path) != res.diskMeta) {
        res.error = OpenError::CannotOpen;
        res.errorMessage = QStringLiteral("预检期间文件发生变化或读取不完整。");
        return res;
    }

    eolScanner.finish();

    res.payloadBytes = totalSize - (res.encoding.hasBom ? 3 : 0);
    res.maxLineBytes = eolScanner.maxLineBytes;
    const int64_t eolTotal = eolScanner.totalEols();
    res.lineCount = hasAnyPayloadByte ? (eolTotal + (lastByte == '\n' || lastByte == '\r' ? 0 : 1)) : 1;
    res.encoding.trailingNewline = hasAnyPayloadByte && (lastByte == '\n' || lastByte == '\r');
    res.encoding.eol = eolScanner.detectedStyle();
    return res;
}

bool FileIO::openSharedRead(QFile& file) {
#ifdef _WIN32
    // 分页读取期间允许原子替换。调用方负责比较读前、读后的磁盘版本。
    const HANDLE handle = CreateFileW(windowsFilePath(file.fileName()).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        return false;
    }
    if (file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) return true;
    _close(fd);
    return false;
#else
    return file.open(QIODevice::ReadOnly);
#endif
}

bool FileIO::streamReadPayload(const QString& path,
                               bool skipBom,
                               const std::function<bool(const char* data, int len)>& onChunk,
                               QString* errorOut,
                               const std::atomic<bool>* cancelFlag) {
    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
        if (errorOut) *errorOut = QStringLiteral("操作已取消");
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = file.errorString();
        return false;
    }
    const qint64 expectedSize = file.size();
    if (skipBom && (file.peek(3) != QByteArray::fromHex("efbbbf") || !file.seek(3))) {
        if (errorOut) *errorOut = QStringLiteral("文件的 UTF-8 BOM 与预检结果不一致。");
        return false;
    }

    qint64 readTotal = skipBom ? 3 : 0;
    std::vector<char> buffer(static_cast<size_t>(
        std::min<int64_t>(std::max<int64_t>(expectedSize, 4096), kStreamChunkSize)));
    while (!file.atEnd()) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            if (errorOut) *errorOut = QStringLiteral("操作已取消");
            return false;
        }
        const qint64 n = file.read(buffer.data(), static_cast<qint64>(buffer.size()));
        if (n < 0) {
            if (errorOut) *errorOut = file.errorString();
            return false;
        }
        if (n == 0) break;
        readTotal += n;
        if (readTotal > expectedSize) {
            if (errorOut) *errorOut = QStringLiteral("文件在读取期间发生变化或读取不完整。");
            return false;
        }
        if (!onChunk(buffer.data(), static_cast<int>(n))) {
            return false;
        }
    }
    if (file.error() != QFileDevice::NoError || file.pos() != expectedSize || file.size() != expectedSize) {
        if (errorOut) *errorOut = QStringLiteral("文件在读取期间发生变化或读取不完整。");
        return false;
    }
    return true;
}

SaveResult FileIO::atomicSave(
    const QString& targetPath,
    bool writeBom,
    const FileDiskMeta* expectedDiskMeta,
    const std::function<bool(const std::function<bool(const char*, int)>& writeChunk)>& provideChunks,
    const std::function<bool(SaveResult&)>& validateInputs,
    bool allowHardLinkBreak) {

    auto verifyDiskUnchanged = [&](SaveResult& outErr) -> bool {
        if (validateInputs && !validateInputs(outErr)) return false;
        if (expectedDiskMeta == nullptr) {
            return true;
        }
        const FileDiskMeta currentDisk = queryDiskMeta(targetPath);
        if (currentDisk != *expectedDiskMeta) {
            outErr.error = SaveError::ExternallyModified;
            outErr.errorMessage = QStringLiteral("目标文件在保存前或保存期间被外部程序创建、修改或删除，已中止静默覆盖。");
            return false;
        }
        return true;
    };

    // Check #1 (fast fail before streaming temp file)
    {
        SaveResult preCheck;
        if (!verifyDiskUnchanged(preCheck)) {
            return preCheck;
        }
    }

    // Check #2 (re-verified right before ReplaceFileW/MoveFileExW to close the streaming write window)
    SaveResult res = AtomicFileWriter::writeStream(
        targetPath,
        /*createParentDirs=*/false,
        [writeBom, &provideChunks](const AtomicFileWriter::ChunkWriter& writeChunk) -> bool {
            if (writeBom) {
                static constexpr char kBom[3] = { '\xEF', '\xBB', '\xBF' };
                if (!writeChunk(kBom, 3)) return false;
            }
            return provideChunks(writeChunk);
        },
        verifyDiskUnchanged,
        allowHardLinkBreak);

    if (res.error == SaveError::None) {
        res.newDiskMeta = queryDiskMeta(targetPath);
    }
    return res;
}

} // namespace litetext
