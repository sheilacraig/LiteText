#include "ProcessMetrics.h"
#include <QDebug>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <algorithm>
#include <cstddef>
#include <vector>
#endif

namespace litetext {

#ifdef _WIN32
namespace {
uint64_t fileTimeToUint64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

template <typename Table>
uint32_t countTcpRows(DWORD pid, ULONG family) {
    std::vector<BYTE> buffer;
    DWORD size = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        const auto status = GetExtendedTcpTable(buffer.empty() ? nullptr : buffer.data(), &size,
                                                FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        if (status == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            // 查询期间连接数可能增加，扩容后重新读取。
            buffer.resize(size);
            continue;
        }
        if (status == ERROR_NOT_SUPPORTED) return 0;
        if (status != NO_ERROR || buffer.size() < sizeof(DWORD)) {
            if (status != NO_ERROR) qWarning() << "读取 TCP 连接表失败" << family << status;
            return 0;
        }
        const auto* table = reinterpret_cast<const Table*>(buffer.data());
        const size_t maxEntries = (buffer.size() - offsetof(Table, table)) / sizeof(table->table[0]);
        const DWORD entries = std::min<DWORD>(table->dwNumEntries, static_cast<DWORD>(maxEntries));
        uint32_t count = 0;
        for (DWORD i = 0; i < entries; ++i)
            if (table->table[i].dwOwningPid == pid) ++count;
        return count;
    }
    qWarning() << "TCP 连接表连续变化，无法统计" << family;
    return 0;
}

uint32_t countActiveTcpConnectionsForPid(DWORD pid) {
    return countTcpRows<MIB_TCPTABLE_OWNER_PID>(pid, AF_INET) +
           countTcpRows<MIB_TCP6TABLE_OWNER_PID>(pid, AF_INET6);
}
} // namespace
#endif

ProcessSnapshot ProcessMetrics::captureCurrentProcess() {
    ProcessSnapshot snap;
#ifdef _WIN32
    HANDLE proc = GetCurrentProcess();
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        snap.workingSetBytes = static_cast<int64_t>(pmc.WorkingSetSize);
        snap.peakWorkingSetBytes = static_cast<int64_t>(pmc.PeakWorkingSetSize);
        snap.privateCommitBytes = static_cast<int64_t>(pmc.PrivateUsage);
    }

    DWORD handles = 0;
    if (GetProcessHandleCount(proc, &handles)) {
        snap.handleCount = static_cast<uint32_t>(handles);
    }

    FILETIME createFt{}, exitFt{}, kernelFt{}, userFt{};
    if (GetProcessTimes(proc, &createFt, &exitFt, &kernelFt, &userFt)) {
        const uint64_t total100ns = fileTimeToUint64(kernelFt) + fileTimeToUint64(userFt);
        snap.cpuTimeMs = static_cast<double>(total100ns) / 10000.0;
    }

    IO_COUNTERS io{};
    if (GetProcessIoCounters(proc, &io)) {
        snap.ioReadOps = static_cast<uint64_t>(io.ReadOperationCount);
        snap.ioWriteOps = static_cast<uint64_t>(io.WriteOperationCount);
        snap.ioWriteBytes = static_cast<uint64_t>(io.WriteTransferCount);
        snap.ioOtherBytes = static_cast<uint64_t>(io.OtherTransferCount);
    }

    snap.activeTcpConnections = countActiveTcpConnectionsForPid(GetCurrentProcessId());
#endif
    return snap;
}

double ProcessMetrics::processAgeMs() {
#ifdef _WIN32
    FILETIME createFt{}, exitFt{}, kernelFt{}, userFt{}, nowFt{};
    if (GetProcessTimes(GetCurrentProcess(), &createFt, &exitFt, &kernelFt, &userFt)) {
        GetSystemTimeAsFileTime(&nowFt);
        const uint64_t start100ns = fileTimeToUint64(createFt);
        const uint64_t now100ns = fileTimeToUint64(nowFt);
        if (now100ns >= start100ns) {
            return static_cast<double>(now100ns - start100ns) / 10000.0;
        }
    }
#endif
    return 0.0;
}

} // namespace litetext
