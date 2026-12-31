#pragma once

#ifdef _WIN32
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QThread>
#include <algorithm>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "core/io/WindowsFileTarget.h"

namespace litetext {

class DraftFileLock {
public:
    DraftFileLock(const QString& lockPath, int maxWaitMs = 3000, bool deleteOnClose = false) {
        const QFileInfo fi(lockPath);
        if (!QDir().mkpath(fi.absolutePath())) {
            return;
        }
        const auto wPath = windowsFilePath(lockPath);
        QElapsedTimer elapsed;
        elapsed.start();
        for (int attempt = 0; ; ++attempt) {
            HANDLE h = CreateFileW(
                wPath.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0, // Exclusive across both processes AND handles in the same process
                nullptr,
                OPEN_ALWAYS,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | (deleteOnClose ? FILE_FLAG_DELETE_ON_CLOSE : 0),
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                m_handle = h;
                return;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION &&
                !(err == ERROR_ACCESS_DENIED && attempt < 8)) {
                return;
            }
            if (elapsed.elapsed() >= maxWaitMs) return;
            QThread::msleep(2);
        }
    }

    ~DraftFileLock() {
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
        }
    }

    DraftFileLock(const DraftFileLock&) = delete;
    DraftFileLock& operator=(const DraftFileLock&) = delete;

    bool isLocked() const { return m_handle != INVALID_HANDLE_VALUE; }

private:
    HANDLE m_handle = INVALID_HANDLE_VALUE;
};

} // namespace litetext
#endif
