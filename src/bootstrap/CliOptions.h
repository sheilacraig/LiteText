#pragma once

#include <QString>
#include <QStringList>

namespace litetext {

struct CliOptions {
    bool benchStartup = false;
    int benchIdleSeconds = 0;
    QString screenshotPath;
    QString portableDir;
    QStringList filesToOpen;

    bool shouldLoadPersistedSettings() const {
        return !benchStartup && benchIdleSeconds <= 0 && screenshotPath.isEmpty();
    }

    static CliOptions parse(const QStringList& args);
};

} // namespace litetext
