#include "CliOptions.h"

namespace litetext {

CliOptions CliOptions::parse(const QStringList& args) {
    CliOptions opts;
    for (int i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg == QStringLiteral("--")) {
            opts.filesToOpen += args.mid(i + 1);
            break;
        }
        if (arg == QStringLiteral("--bench-startup")) {
            opts.benchStartup = true;
        } else if (arg == QStringLiteral("--bench-idle")) {
            bool ok = false;
            const int seconds = i + 1 < args.size() ? args[++i].toInt(&ok) : 0;
            if (!ok || seconds < 1 || seconds > maxIdleSeconds) {
                opts.error = QStringLiteral("--bench-idle 需要 1 到 %1 之间的整数秒数").arg(maxIdleSeconds);
                return opts;
            }
            opts.benchIdleSeconds = seconds;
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
