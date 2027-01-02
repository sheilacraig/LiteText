#pragma once

#include <QString>
#include <QStringList>
#include <limits>

namespace litetext {

struct CliOptions {
    static constexpr int maxIdleSeconds = std::numeric_limits<int>::max() / 1000;
    bool benchStartup = false;
    int benchIdleSeconds = 0;
    bool showHelp = false;
    QString error;
    QString screenshotPath;
    QString portableDir;
    QStringList filesToOpen;

    bool shouldLoadPersistedSettings() const {
        return !benchStartup && benchIdleSeconds <= 0 && screenshotPath.isEmpty();
    }

    static QString usageText();
    static bool ensurePortableDirWritable(const QString& path, QString* error = nullptr);
    static QString fileArgumentError(const QString& path);
    static CliOptions parse(const QStringList& args);
};

} // namespace litetext
