#include "ProcessMetrics.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <vector>
#endif

namespace litetext {

#ifdef _WIN32
namespace {
uint64_t fileTimeToUint64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint32_t countActiveTcpConnectionsForPid(DWORD pid) {
    uint32_t count = 0;
    // IPv4 TCP table
    DWORD size4 = 0;
    if (GetExtendedTcpTable(nullptr, &size4, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER &&
        size4 > 0) {
        std::vector<BYTE> buf(size4);
        if (GetExtendedTcpTable(buf.data(), &size4, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
            const auto* table = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                if (table->table[i].dwOwningPid == pid) {
                    ++count;
                }
            }
        }
    }
    // IPv6 TCP table
    DWORD size6 = 0;
    if (GetExtendedTcpTable(nullptr, &size6, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER &&
        size6 > 0) {
        std::vector<BYTE> buf(size6);
        if (GetExtendedTcpTable(buf.data(), &size6, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
            const auto* table = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                if (table->table[i].dwOwningPid == pid) {
                    ++count;
                }
            }
        }
    }
    return count;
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
