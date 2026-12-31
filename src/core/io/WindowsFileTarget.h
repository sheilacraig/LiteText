#pragma once

#ifdef _WIN32
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <windows.h>

namespace litetext {

// Win32 扩展路径必须是绝对路径，网络共享还需单独的 UNC 前缀。
inline std::wstring windowsFilePath(const QString& path) {
    auto native = QDir::toNativeSeparators(path);
    if (native.startsWith("\\\\?\\") || native.startsWith("\\\\.\\"))
        return native.toStdWString();
    native = QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    if (native.size() >= MAX_PATH) {
        if (native.startsWith("\\\\")) native = "\\\\?\\UNC\\" + native.mid(2);
        else native.prepend("\\\\?\\");
    }
    return native.toStdWString();
}

// 同步盘的占位文件也可能带重解析标记，只有重定向名称的链接需要改写保存路径。
inline bool redirectsWindowsPath(const std::wstring& path, DWORD attributes) {
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    WIN32_FIND_DATAW entry{};
    HANDLE search = FindFirstFileW(path.c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) return true;
    FindClose(search);
    return IsReparseTagNameSurrogate(entry.dwReserved0) != 0;
}

// 以普通打开方式跟随重解析点，读取最终文件的属性及路径。悬空链接不能当作新文件覆盖。
inline bool readWindowsTarget(const std::wstring& path, WIN32_FILE_ATTRIBUTE_DATA& data,
                              QString* resolved = nullptr) {
    HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const auto close = qScopeGuard([handle] { CloseHandle(handle); });
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    data.dwFileAttributes = info.dwFileAttributes;
    data.nFileSizeHigh = info.nFileSizeHigh;
    data.nFileSizeLow = info.nFileSizeLow;
    data.ftLastWriteTime = info.ftLastWriteTime;
    if (!resolved) return true;

    DWORD flags = FILE_NAME_NORMALIZED;
    auto capacity = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
    if (!capacity && GetLastError() == ERROR_PATH_NOT_FOUND) {
        flags |= VOLUME_NAME_GUID;
        capacity = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
    }
    if (!capacity) return false;
    std::wstring name(capacity, L'\0');
    const auto size = GetFinalPathNameByHandleW(handle, name.data(), capacity, flags);
    if (!size || size >= capacity) return false;
    auto result = QDir::fromNativeSeparators(QString::fromWCharArray(name.data(), size));
    if (result.startsWith("//?/UNC/", Qt::CaseInsensitive)) result = "//" + result.mid(8);
    else if (result.startsWith("//?/") && result.size() >= 7 && result.at(4).isLetter()
             && result.mid(5, 2) == ":/") result.remove(0, 4);
    if (!QDir::isAbsolutePath(result)) return false;
    *resolved = result;
    return true;
}

} // namespace litetext
#endif
