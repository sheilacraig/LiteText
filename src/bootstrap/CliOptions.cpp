#include "CliOptions.h"
#include <QDir>
#include <QFileInfo>
#include <QTemporaryFile>

namespace litetext {

QString CliOptions::usageText() {
    return QStringLiteral(
        "用法：LiteText [--portable-dir DIR] [--screenshot FILE] [--bench-startup] "
        "[--bench-idle SECONDS] [--help] [--] [FILES...]\n"
        "\n"
        "  --portable-dir DIR      将配置、草稿与样式保存到指定目录\n"
        "  --help                  显示此用法说明并退出\n"
        "  --                     其后所有参数均按文件路径处理\n");
}

bool CliOptions::ensurePortableDirWritable(const QString& path, QString* error) {
    const auto fail = [&](const QString& message) {
        if (error) *error = message;
        return false;
    };
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return fail(QStringLiteral("便携目录路径为空。"));
    const QFileInfo info(trimmed);
    if (info.exists() && !info.isDir()) {
        return fail(QStringLiteral("路径不是目录：%1").arg(QDir::toNativeSeparators(trimmed)));
    }
    if (!QDir().mkpath(trimmed)) {
        return fail(QStringLiteral("无法创建目录：%1").arg(QDir::toNativeSeparators(trimmed)));
    }
    if (!QDir(trimmed).exists()) {
        return fail(QStringLiteral("目录不可用：%1").arg(QDir::toNativeSeparators(trimmed)));
    }
    QTemporaryFile probe(QDir(trimmed).filePath(QStringLiteral(".litetext-portable-XXXXXX")));
    if (!probe.open()) {
        return fail(QStringLiteral("目录不可写：%1（%2）")
                        .arg(QDir::toNativeSeparators(trimmed), probe.errorString()));
    }
    return true;
}

QString CliOptions::fileArgumentError(const QString& path) {
    const QFileInfo info(path);
    if (!info.exists()) return QStringLiteral("文件不存在");
    if (info.isDir()) return QStringLiteral("是目录，不是文件");
    if (!info.isFile()) return QStringLiteral("不是普通文件");
    return {};
}

CliOptions CliOptions::parse(const QStringList& args) {
    CliOptions opts;
    for (int i = 1; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg == QStringLiteral("--")) {
            opts.filesToOpen += args.mid(i + 1);
            break;
        }
        if (arg == QStringLiteral("--help") || arg == QStringLiteral("-h")) {
            opts.showHelp = true;
            return opts;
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
            opts.error = QStringLiteral("--portable-dir 不可用：不能指向普通文件 %1")
                             .arg(QDir::toNativeSeparators(trimmed));
            opts.portableDir.clear();
            return opts;
        }
        opts.portableDir = QDir::cleanPath(dir.absoluteFilePath());
        QString reason;
        if (!ensurePortableDirWritable(opts.portableDir, &reason)) {
            opts.error = QStringLiteral("--portable-dir 不可用：%1").arg(reason);
            opts.portableDir.clear();
            return opts;
        }
    }
    return opts;
}

} // namespace litetext
