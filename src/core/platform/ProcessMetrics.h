#pragma once

#include <cstdint>

namespace litetext {

struct ProcessSnapshot {
    int64_t workingSetBytes = 0;     // Current resident working set (includes resident mapped pages)
    int64_t peakWorkingSetBytes = 0; // Process peak working set
    int64_t privateCommitBytes = 0;  // Private commit charge
    uint32_t handleCount = 0;        // Open OS handles
    double cpuTimeMs = 0.0;          // Cumulative user + kernel CPU time in ms
    uint64_t ioReadOps = 0;          // Process I/O read operations (Win32 GetProcessIoCounters)
    uint64_t ioWriteOps = 0;         // Process I/O write operations
    uint64_t ioWriteBytes = 0;       // Process I/O bytes written
    uint64_t ioOtherBytes = 0;       // Non-file I/O bytes (sockets/pipes/IPC)
    uint32_t activeTcpConnections = 0; // Active IPv4+IPv6 TCP sockets owned by this PID
};

class ProcessMetrics {
public:
    static ProcessSnapshot captureCurrentProcess();
    static double processAgeMs(); // Elapsed time since OS process creation
};

} // namespace litetext
