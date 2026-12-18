#pragma once

#include "CliOptions.h"

class QApplication;

namespace litetext {

class MainWindow;

// Attaches optional CLI benchmark telemetry (--bench-startup, --bench-idle) and screenshot capture
// cleanly outside src/main.cpp.
class BenchHooks {
public:
    static void installIfRequested(QApplication& app, MainWindow& window, const CliOptions& opts);
};

} // namespace litetext
