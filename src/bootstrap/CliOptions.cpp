#include "CliOptions.h"
#include <QFileInfo>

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
        } else if (arg == "--screenshot" || arg == "--portable-dir") {
            if (i + 1 >= args.size() || args[i + 1].trimmed().isEmpty() || args[i + 1].startsWith("--")) {
                opts.error = QStringLiteral("%1 需要路径参数").arg(arg);
                return opts;
            }
            (arg == "--screenshot" ? opts.screenshotPath : opts.portableDir) = args[++i];
        } else if (arg.startsWith("--")) {
            opts.error = QStringLiteral("未知选项 %1").arg(arg);
            return opts;
        } else {
            opts.filesToOpen << arg;
        }
    }
    if (!opts.portableDir.isEmpty()) {
        const QString trimmed = opts.portableDir.trimmed();
        const QFileInfo dir(trimmed);
        if (dir.exists() && !dir.isDir()) {
            opts.error = QStringLiteral("--portable-dir 不能指向普通文件");
            opts.portableDir.clear();
            return opts;
        }
        opts.portableDir = dir.absoluteFilePath();
    }
    return opts;
}

} // namespace litetext
