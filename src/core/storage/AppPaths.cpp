#include "AppPaths.h"

#include <QDir>
#include <mutex>
#include <QStandardPaths>

namespace litetext {

namespace {
std::mutex g_pathMutex;
QString g_portableBaseDir;
} // namespace

void AppPaths::setPortableBaseDir(const QString& dir) {
    const std::lock_guard lock(g_pathMutex);
    g_portableBaseDir = dir.trimmed().isEmpty() ? QString() : QDir::cleanPath(dir.trimmed());
}

QString AppPaths::portableBaseDir() {
    const std::lock_guard lock(g_pathMutex);
    return g_portableBaseDir;
}

QString AppPaths::configDir() {
    if (const auto base = portableBaseDir(); !base.isEmpty()) {
        return QDir(base).filePath(QStringLiteral("config"));
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    return dir.isEmpty() ? QDir::homePath() : dir;
}

QString AppPaths::localDataDir() {
    if (const auto base = portableBaseDir(); !base.isEmpty()) {
        return QDir(base).filePath(QStringLiteral("data"));
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (!dir.isEmpty()) return dir;
    return QDir(QDir::tempPath()).filePath(QStringLiteral("LiteText"));
}

QString AppPaths::defaultDraftDir() {
    return QDir(localDataDir()).filePath(QStringLiteral("temp_drafts"));
}

QString AppPaths::defaultDocumentsDir() {
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return docs.isEmpty() ? QDir::homePath() : docs;
}

QString AppPaths::appSettingsFile() {
    return QDir(configDir()).filePath(QStringLiteral("app_settings.json"));
}

QString AppPaths::aiSettingsFile() {
    return QDir(configDir()).filePath(QStringLiteral("ai_settings.json"));
}

QString AppPaths::aiTemplatesFile() {
    return QDir(configDir()).filePath(QStringLiteral("ai_templates.json"));
}

} // namespace litetext
