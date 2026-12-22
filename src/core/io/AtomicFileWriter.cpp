#include "AtomicFileWriter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

#ifdef _WIN32
#include <windows.h>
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

    const QFileInfo targetInfo(targetPath);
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
    const std::wstring targetW = QDir::toNativeSeparators(targetPath).toStdWString();
    const DWORD attrs = GetFileAttributesW(targetW.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        res.error = SaveError::ReadOnlyTarget;
        res.errorMessage = QStringLiteral(
            "目标文件为只读状态，无法直接覆盖。原文件和当前未保存内容均已保留，可选择「另存为」。");
        return res;
    }
#endif

    const quint32 randVal = QRandomGenerator::global()->generate();
    const QString tmpName = QStringLiteral(".%1.litetext_tmp_%2_%3")
        .arg(targetInfo.fileName())
        .arg(QCoreApplication::applicationPid())
        .arg(randVal, 8, 16, QLatin1Char('0'));
    const QString tmpPath = parentDir.filePath(tmpName);

#ifdef _WIN32
    const std::wstring tmpW = QDir::toNativeSeparators(tmpPath).toStdWString();
    HANDLE hFile = CreateFileW(
        tmpW.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        res.error = SaveError::TempFileFailed;
        res.errorMessage = QStringLiteral("无法在同目录创建临时文件：%1").arg(formatWin32Error(err));
        return res;
    }

    auto writeAll = [&](const char* data, int len) -> bool {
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
    if (currentAttrs != INVALID_FILE_ATTRIBUTES && (currentAttrs & FILE_ATTRIBUTE_READONLY)) {
        DeleteFileW(tmpW.c_str());
        res.error = SaveError::ReadOnlyTarget;
        res.errorMessage = QStringLiteral(
            "目标文件在写入期间变为只读状态，已中止覆盖并保留原文件。");
        return res;
    }

    bool replaced = false;
    if (currentAttrs != INVALID_FILE_ATTRIBUTES) {
        replaced = ReplaceFileW(targetW.c_str(), tmpW.c_str(), nullptr,
                                REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr) != 0;
        if (!replaced) {
            replaced = MoveFileExW(tmpW.c_str(), targetW.c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        }
    } else {
        replaced = MoveFileExW(tmpW.c_str(), targetW.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    }

    if (!replaced) {
        const DWORD err = GetLastError();
        DeleteFileW(tmpW.c_str());
        res.error = (err == ERROR_ACCESS_DENIED) ? SaveError::ReadOnlyTarget : SaveError::ReplaceFailed;
        res.errorMessage = QStringLiteral("替换目标文件失败（原文件与未保存内容均已保留）：%1")
            .arg(formatWin32Error(err));
        return res;
    }
#else
    QFile tmpFile(tmpPath);
    if (!tmpFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.error = SaveError::TempFileFailed;
        res.errorMessage = tmpFile.errorString();
        return res;
    }
    auto writeAll = [&](const char* data, int len) -> bool {
        if (len > 0 && tmpFile.write(data, len) != len) {
            res.error = SaveError::WriteFailed;
            res.errorMessage = tmpFile.errorString();
            return false;
        }
        return true;
    };
    bool ok = provideChunks(writeAll);
    if (ok) ok = tmpFile.flush();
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
    QFile::remove(targetPath);
    if (!QFile::rename(tmpPath, targetPath)) {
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
        if (data.isEmpty()) return true;
        return writeChunk(data.constData(), static_cast<int>(data.size()));
    });
}

} // namespace litetext
