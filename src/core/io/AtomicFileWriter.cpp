#include "AtomicFileWriter.h"
#include "WindowsFileTarget.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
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
                                         const PreReplaceValidator& preReplaceCheck) {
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
#endif
    const QFileInfo targetInfo(destination);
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
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        res.error = SaveError::ReadOnlyTarget;
        res.errorMessage = QStringLiteral(
            "目标文件为只读状态，无法直接覆盖。原文件和当前未保存内容均已保留，可选择「另存为」。");
        return res;
    }
#endif

    const quint32 randVal = QRandomGenerator::global()->generate();
    const QString tmpName = QStringLiteral(".litetext_tmp_%1_%2")
        .arg(QCoreApplication::applicationPid())
        .arg(randVal, 8, 16, QLatin1Char('0'));
    const QString tmpPath = parentDir.filePath(tmpName);

#ifdef _WIN32
    const std::wstring tmpW = windowsFilePath(tmpPath);
    HANDLE hFile = CreateFileW(
        tmpW.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        res.error = SaveError::TempFileFailed;
        res.errorMessage = QStringLiteral("无法在同目录创建临时文件：%1").arg(formatWin32Error(err));
        return res;
    }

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

    if (!ok) {
        DeleteFileW(tmpW.c_str());
        if (res.error == SaveError::None) {
            res.error = SaveError::Aborted;
            if (res.errorMessage.isEmpty()) res.errorMessage = QStringLiteral("写入已中止。");
        }
        return res;
    }

    // Re-validate external state right before atomic replace to close the streaming write window
    if (preReplaceCheck && !preReplaceCheck(res)) {
        DeleteFileW(tmpW.c_str());
        return res;
    }

    const DWORD currentAttrs = GetFileAttributesW(targetW.c_str());
    QString currentTarget;
    if ((linked && (!readWindowsTarget(original, targetData, &currentTarget) || currentTarget != destination)) ||
        redirectsWindowsPath(targetW, currentAttrs)) {
        DeleteFileW(tmpW.c_str());
        res.error = SaveError::ExternallyModified;
        res.errorMessage = QStringLiteral("链接目标已变化或无法确认，已中止保存。");
        return res;
    }
    if (currentAttrs != INVALID_FILE_ATTRIBUTES && (currentAttrs & FILE_ATTRIBUTE_READONLY)) {
        DeleteFileW(tmpW.c_str());
        res.error = SaveError::ReadOnlyTarget;
        res.errorMessage = QStringLiteral(
            "目标文件在写入期间变为只读状态，已中止覆盖并保留原文件。");
        return res;
    }

    bool replaced = false;
    DWORD replaceError = ERROR_SUCCESS;
    if (currentAttrs != INVALID_FILE_ATTRIBUTES) {
        replaced = ReplaceFileW(targetW.c_str(), tmpW.c_str(), nullptr,
                                0, nullptr, nullptr) != 0;
        if (!replaced) replaceError = GetLastError();
        if (replaceError == ERROR_INVALID_FUNCTION || replaceError == ERROR_NOT_SUPPORTED ||
            replaceError == ERROR_CALL_NOT_IMPLEMENTED) {
            replaced = MoveFileExW(tmpW.c_str(), targetW.c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (!replaced) replaceError = GetLastError();
        }
    } else {
        // 目标不存在时仅允许新建，避免覆盖校验后才出现的文件或链接。
        replaced = MoveFileExW(tmpW.c_str(), targetW.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
    }

    if (!replaced) {
        const DWORD err = replaceError == ERROR_SUCCESS ? GetLastError() : replaceError;
        DeleteFileW(tmpW.c_str());
        res.error = (err == ERROR_ACCESS_DENIED) ? SaveError::ReadOnlyTarget : SaveError::ReplaceFailed;
        res.errorMessage = QStringLiteral("替换目标文件失败（原文件与未保存内容均已保留）：%1")
            .arg(formatWin32Error(err));
        return res;
    }
#else
    QFile tmpFile(tmpPath);
    if (!tmpFile.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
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
    bool ok = provideChunks(writeAll);
    if (ok) ok = syncToDisk(tmpFile);
    tmpFile.close();
    if (!ok) {
        QFile::remove(tmpPath);
        if (res.error == SaveError::None) {
            res.error = SaveError::Aborted;
            if (res.errorMessage.isEmpty()) res.errorMessage = QStringLiteral("写入已中止。");
        }
        return res;
    }
    if (preReplaceCheck && !preReplaceCheck(res)) {
        QFile::remove(tmpPath);
        return res;
    }
    if (::rename(QFile::encodeName(tmpPath).constData(), QFile::encodeName(destination).constData()) != 0) {
        QFile::remove(tmpPath);
        res.error = SaveError::ReplaceFailed;
        res.errorMessage = QStringLiteral("重命名临时文件失败。");
        return res;
    }
#endif

    res.error = SaveError::None;
    return res;
}

SaveResult AtomicFileWriter::writeBytes(const QString& targetPath,
                                        const QByteArray& data,
                                        bool createParentDirs) {
    return writeStream(targetPath, createParentDirs, [&data](const ChunkWriter& writeChunk) -> bool {
        for (qsizetype pos = 0; pos < data.size();) {
            const int n = int(qMin<qsizetype>(data.size() - pos, 4 * 1024 * 1024));
            if (!writeChunk(data.constData() + pos, n)) return false;
            pos += n;
        }
        return true;
    });
}

} // namespace litetext
