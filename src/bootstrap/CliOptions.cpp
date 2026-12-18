#include "CliOptions.h"

namespace litetext {

CliOptions CliOptions::parse(const QStringList& args) {
    CliOptions opts;
    for (int i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg == QStringLiteral("--bench-startup")) {
            opts.benchStartup = true;
        } else if (arg == QStringLiteral("--bench-idle") && i + 1 < args.size()) {
            opts.benchIdleSeconds = args[++i].toInt();
        } else if (arg == QStringLiteral("--screenshot") && i + 1 < args.size()) {
            opts.screenshotPath = args[++i];
        } else if (arg == QStringLiteral("--portable-dir") && i + 1 < args.size()) {
            opts.portableDir = args[++i];
        } else if (!arg.startsWith(QStringLiteral("--"))) {
            opts.filesToOpen << arg;
        }
    }
    return opts;
}

} // namespace litetext
