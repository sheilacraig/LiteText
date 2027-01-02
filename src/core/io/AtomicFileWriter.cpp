#include "AtomicFileWriter.h"
#include "FileIO.h"
#include "WindowsFileTarget.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QTemporaryFile>
#include <QThread>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>
#endif

namespace litetext {

namespace {

#ifdef _WIN32
QString formatWin32Error(DWORD code) {
    wchar_t* msgBuf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&msgBuf), 0, nullptr);
    QString result;
    if (len > 0 && msgBuf) {
        result = QString::fromWCharArray(msgBuf, static_cast<int>(len)).trimmed();
        LocalFree(msgBuf);
    } else {
        result = QStringLiteral("Windows 错误码 %1").arg(code);
    }
    return result;
}
#endif

} // namespace

bool AtomicFileWriter::syncToDisk(QFileDevice& file) {
    if (!file.flush() || file.handle() < 0) return false;
#ifdef _WIN32
    const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()));
    return handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle);
#else
    return ::fsync(file.handle()) == 0;
#endif
}

SaveResult AtomicFileWriter::writeStream(const QString& targetPath,
                                         bool createParentDirs,
                                         const ChunkProvider& provideChunks,
                                         const PreReplaceValidator& preReplaceCheck,
                                         bool allowHardLinkBreak) {
    SaveResult res;
    if (targetPath.isEmpty()) {
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("保存路径为空。");
        return res;
    }

    QString destination = targetPath;
#ifdef _WIN32
    const auto original = windowsFilePath(targetPath);
    const auto initialAttrs = GetFileAttributesW(original.c_str());
    const bool linked = redirectsWindowsPath(original, initialAttrs);
    WIN32_FILE_ATTRIBUTE_DATA targetData{};
    if (linked && !readWindowsTarget(original, targetData, &destination)) {
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("无法解析链接目标，已保留原链接。");
        return res;
    }
#else
    const QFileInfo original(targetPath);
    const bool linked = original.isSymLink();
    if (linked) {
        destination = original.canonicalFilePath();
        if (destination.isEmpty()) {
            res.error = SaveError::WriteFailed;
            res.errorMessage = QStringLiteral("无法解析链接目标，已保留原链接。");
            return res;
        }
    }
#endif
    const QFileInfo targetInfo(destination);
    if (targetInfo.isDir()) {
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("保存目标为目录，请指定文件名。");
        return res;
    }
    const QDir parentDir = targetInfo.dir();
    if (!parentDir.exists()) {
        if (createParentDirs) {
            if (!QDir().mkpath(parentDir.absolutePath())) {
                res.error = SaveError::TempFileFailed;
                res.errorMessage = QStringLiteral("无法创建目标目录：%1").arg(parentDir.absolutePath());
                return res;
            }
        } else {
            res.error = SaveError::TempFileFailed;
            res.errorMessage = QStringLiteral("目标目录不存在：%1").arg(parentDir.absolutePath());
            return res;
        }
    }

#ifdef _WIN32
    const std::wstring targetW = windowsFilePath(destination);
    const DWORD attrs = linked ? targetData.dwFileAttributes : initialAttrs;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("保存目标为目录，请指定文件名。");
        return res;
    }
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        res.error = SaveError::ReadOnlyTarget;
        res.errorMessage = QStringLiteral(
            "目标文件为只读状态，无法直接覆盖。原文件和当前未保存内容均已保留，可选择「另存为」。");
        return res;
    }
    if (!allowHardLinkBreak && attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY) &&
        FileIO::hardLinkCount(destination) > 1) {
        res.error = SaveError::HardLinkConflict;
        res.errorMessage = QStringLiteral(
            "目标文件存在其他硬链接。原子保存会替换当前路径并断开硬链接，其他链接路径仍保留旧内容。"
            "已取消保存；请另存为新文件，或确认后重试。");
        return res;
    }
    QString tmpPath;
    std::wstring tmpW;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    DWORD createError = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 8; ++attempt) {
        tmpPath = parentDir.absoluteFilePath(QStringLiteral(".litetext_tmp_%1_%2")
            .arg(QCoreApplication::applicationPid())
            .arg(QRandomGenerator::system()->generate64(), 16, 16, QLatin1Char('0')));
        tmpW = windowsFilePath(tmpPath);
        hFile = CreateFileW(tmpW.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) break;
        createError = GetLastError();
        if (createError != ERROR_FILE_EXISTS && createError != ERROR_ALREADY_EXISTS) break;
    }
    if (hFile == INVALID_HANDLE_VALUE) {
        res.error = SaveError::TempFileFailed;
        res.errorMessage = QStringLiteral("无法在同目录创建临时文件：%1").arg(formatWin32Error(createError));
        return res;
    }
    auto cleanup = qScopeGuard([&] {
        if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
        DeleteFileW(tmpW.c_str());
    });

    auto writeAll = [&](const char* data, int len) -> bool {
        if (len < 0) return false;
        int remaining = len;
        const char* ptr = data;
        while (remaining > 0) {
            DWORD written = 0;
            if (!WriteFile(hFile, ptr, static_cast<DWORD>(remaining), &written, nullptr)) {
                const DWORD err = GetLastError();
                res.error = SaveError::WriteFailed;
                res.errorMessage = QStringLiteral("写入临时文件失败：%1").arg(formatWin32Error(err));
                return false;
            }
            if (!written) {
                res.error = SaveError::WriteFailed;
                res.errorMessage = QStringLiteral("写入未取得进展，已中止保存。");
                return false;
            }
            ptr += written;
            remaining -= static_cast<int>(written);
        }
        return true;
    };

    bool ok = provideChunks(writeAll);
    if (ok && !FlushFileBuffers(hFile)) {
        const DWORD err = GetLastError();
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("刷新磁盘缓冲失败：%1").arg(formatWin32Error(err));
        ok = false;
    }

    CloseHandle(hFile);
    hFile = INVALID_HANDLE_VALUE;

    if (!ok) {
        if (res.error == SaveError::None) {
            res.error = SaveError::Aborted;
            if (res.errorMessage.isEmpty()) res.errorMessage = QStringLiteral("写入已中止。");
        }
        return res;
    }

    for (unsigned attempt = 0; ; ++attempt) {
        if (preReplaceCheck && !preReplaceCheck(res)) return res;
        const DWORD currentAttrs = GetFileAttributesW(targetW.c_str());
        QString currentTarget;
        if ((linked && (!readWindowsTarget(original, targetData, &currentTarget) || currentTarget != destination)) ||
            redirectsWindowsPath(targetW, currentAttrs) ||
            (currentAttrs != INVALID_FILE_ATTRIBUTES && (currentAttrs & FILE_ATTRIBUTE_DIRECTORY))) {
            res.error = SaveError::ExternallyModified;
            res.errorMessage = QStringLiteral("目标已变为目录或链接目标已变化，已中止保存。");
            return res;
        }
        if (currentAttrs != INVALID_FILE_ATTRIBUTES && (currentAttrs & FILE_ATTRIBUTE_READONLY)) {
            res.error = SaveError::ReadOnlyTarget;
            res.errorMessage = QStringLiteral("目标文件在写入期间变为只读状态，已中止覆盖。");
            return res;
        }
        if (!allowHardLinkBreak && currentAttrs != INVALID_FILE_ATTRIBUTES &&
            !(currentAttrs & FILE_ATTRIBUTE_DIRECTORY) && FileIO::hardLinkCount(destination) > 1) {
            res.error = SaveError::HardLinkConflict;
            res.errorMessage = QStringLiteral(
                "目标文件在保存期间出现其他硬链接，原子替换会断开链接，已中止覆盖。");
            return res;
        }
        // ReplaceFileW 不支持写透标志，已在上方刷盘。不能忽略 ACL 合并错误。
        if (currentAttrs == INVALID_FILE_ATTRIBUTES) {
            if (MoveFileExW(tmpW.c_str(), targetW.c_str(), MOVEFILE_WRITE_THROUGH)) break;
        } else if (ReplaceFileW(targetW.c_str(), tmpW.c_str(), nullptr, 0, nullptr, nullptr)) {
            break;
        }
        DWORD err = GetLastError();
        if (currentAttrs != INVALID_FILE_ATTRIBUTES &&
            (err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED || err == ERROR_CALL_NOT_IMPLEMENTED)) {
            const DWORD preserved = currentAttrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
            if (preserved) SetFileAttributesW(tmpW.c_str(), preserved);
            if (MoveFileExW(tmpW.c_str(), targetW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) break;
            err = GetLastError();
        }
        if ((err == ERROR_SHARING_VIOLATION || err == ERROR_UNABLE_TO_REMOVE_REPLACED) && attempt < 3) {
            QThread::msleep(10u << attempt);
            continue;
        }
        res.error = SaveError::ReplaceFailed;
        if (err == ERROR_UNABLE_TO_MOVE_REPLACEMENT || err == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2) {
            // 无备份模式下，原件可能已被删除或改名。不得覆盖后来出现的文件。
            cleanup.dismiss();
            if (MoveFileExW(tmpW.c_str(), targetW.c_str(), MOVEFILE_WRITE_THROUGH)) break;
            res.errorMessage = QStringLiteral("替换文件失败，原路径可能已失效。请从以下临时文件恢复新内容：%1")
                .arg(tmpPath);
        } else {
            res.errorMessage = QStringLiteral("替换目标文件失败：%1").arg(formatWin32Error(err));
        }
        return res;
    }
    cleanup.dismiss();
#else
    if (!allowHardLinkBreak && FileIO::hardLinkCount(destination) > 1) {
        res.error = SaveError::HardLinkConflict;
        res.errorMessage = QStringLiteral(
            "目标文件存在其他硬链接。原子保存会替换当前路径并断开硬链接，其他链接路径仍保留旧内容。"
            "已取消保存；请另存为新文件，或确认后重试。");
        return res;
    }
    QTemporaryFile tmpFile(parentDir.filePath(QStringLiteral(".litetext_tmp_XXXXXX")));
    if (!tmpFile.open()) {
        res.error = SaveError::TempFileFailed;
        res.errorMessage = tmpFile.errorString();
        return res;
    }
    auto writeAll = [&](const char* data, int len) -> bool {
        if (len < 0 || (len > 0 && tmpFile.write(data, len) != len)) {
            res.error = SaveError::WriteFailed;
            res.errorMessage = tmpFile.errorString();
            return false;
        }
        return true;
    };
    const QString tmpPath = tmpFile.fileName();
    bool ok = provideChunks(writeAll);
    if (ok) ok = syncToDisk(tmpFile);
    tmpFile.close();
    if (!ok) {
        if (res.error == SaveError::None) {
            res.error = SaveError::Aborted;
            if (res.errorMessage.isEmpty()) res.errorMessage = QStringLiteral("写入已中止。");
        }
        return res;
    }
    if (preReplaceCheck && !preReplaceCheck(res)) return res;
    if ((linked && QFileInfo(targetPath).canonicalFilePath() != destination) || QFileInfo(destination).isSymLink()) {
        res.error = SaveError::ExternallyModified;
        res.errorMessage = QStringLiteral("链接目标已变化，已中止保存。");
        return res;
    }
    const QFileInfo destInfo(destination);
    if (destInfo.exists()) {
        if (!destInfo.isWritable()) {
            res.error = SaveError::ReadOnlyTarget;
            res.errorMessage = QStringLiteral("目标文件为只读状态，已中止覆盖。");
            return res;
        }
        QFile::setPermissions(tmpPath, destInfo.permissions());
    }
    const int dirFd = ::open(QFile::encodeName(parentDir.absolutePath()).constData(), O_RDONLY | O_DIRECTORY);
    if (dirFd < 0) {
        res.error = SaveError::ReplaceFailed;
        res.errorMessage = QStringLiteral("无法打开目标目录进行同步。");
        return res;
    }
    const auto closeDir = qScopeGuard([dirFd] { ::close(dirFd); });
    if (::rename(QFile::encodeName(tmpPath).constData(), QFile::encodeName(destination).constData()) != 0) {
        res.error = SaveError::ReplaceFailed;
        res.errorMessage = QStringLiteral("重命名临时文件失败。");
        return res;
    }
    tmpFile.setAutoRemove(false);
    if (::fsync(dirFd) != 0) {
        res.error = SaveError::WriteFailed;
        res.errorMessage = QStringLiteral("已替换文件，但同步目录失败，请检查磁盘。");
        return res;
    }
#endif

    res.error = SaveError::None;
    return res;
}

SaveResult AtomicFileWriter::writeBytes(const QString& targetPath,
                                        const QByteArray& data,
                                        bool createParentDirs,
                                        bool allowHardLinkBreak) {
    return writeStream(targetPath, createParentDirs, [&data](const ChunkWriter& writeChunk) -> bool {
        for (qsizetype pos = 0; pos < data.size();) {
            const int n = int(qMin<qsizetype>(data.size() - pos, 4 * 1024 * 1024));
            if (!writeChunk(data.constData() + pos, n)) return false;
            pos += n;
        }
        return true;
    }, {}, allowHardLinkBreak);
}

} // namespace litetext
