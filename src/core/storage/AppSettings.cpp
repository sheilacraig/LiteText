#include "AppSettings.h"
#include "AppPaths.h"
#include "JsonConfigStore.h"

#include <QDir>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>

namespace litetext {

QString AppSettings::normalizeThemeId(const QString& themeId) {
    return themeId == QStringLiteral("light") || themeId == QStringLiteral("dark")
        ? themeId : QStringLiteral("system");
}

QString AppSettings::effectiveDefaultSaveDir() const {
    const QString trimmed = defaultSaveDir.trimmed();
    if (!trimmed.isEmpty()) {
        return QDir::cleanPath(trimmed);
    }
    return AppPaths::defaultDocumentsDir();
}

QString AppSettings::effectiveDraftDir() const {
    const QString trimmed = customDraftDir.trimmed();
    if (!trimmed.isEmpty()) {
        return QDir::cleanPath(trimmed);
    }
    return AppPaths::defaultDraftDir();
}

QString AppSettingsStore::configFilePath() {
    return AppPaths::appSettingsFile();
}

AppSettings AppSettingsStore::load(const QString& overridePath, AppSettingsLoadStatus* status) {
    if (status) *status = {};
    AppSettings s;
    const QString path = overridePath.isEmpty() ? configFilePath() : overridePath;
    const auto maybeObj = JsonConfigStore::readObject(path);
    if (!maybeObj) {
        const QFileInfo info(path);
        if (info.exists() && !info.isDir()) {
            if (status) status->corrupt = true;
            const QString backup = path + QStringLiteral(".corrupt-") +
                                   QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".bak");
            bool backedUp = false;
            if (info.isSymLink()) {
                // 保留链接本身，只备份其指向的损坏内容。
                backedUp = QFile::copy(path, backup);
            } else {
                backedUp = QFile::rename(path, backup);
                if (!backedUp) {
                    backedUp = QFile::copy(path, backup);
                    if (backedUp) QFile::remove(path);
                }
            }
            if (backedUp) {
                if (status) {
                    status->backupCreated = true;
                    status->backupPath = backup;
                }
                qWarning() << "应用设置文件损坏或无法解析，已恢复默认设置并备份原文件" << backup;
            } else {
                if (status) status->backupFailed = true;
                qWarning() << "应用设置文件损坏或无法解析，已恢复默认设置，但备份原文件失败" << path;
            }
        }
        return s;
    }

    const QJsonObject& obj = *maybeObj;
    s.defaultSaveDir = obj.value(QStringLiteral("defaultSaveDir")).toString();
    s.defaultNewFileEol = eolFromKey(
        obj.value(QStringLiteral("defaultNewFileEol")).toString(QStringLiteral("CRLF")),
        EolStyle::CRLF);
    if (s.defaultNewFileEol != EolStyle::LF && s.defaultNewFileEol != EolStyle::CR) {
        s.defaultNewFileEol = EolStyle::CRLF;
    }
    s.draftAutoSaveEnabled = obj.value(QStringLiteral("draftAutoSaveEnabled")).toBool(true);
    s.restoreWorkspace = obj.value("restoreWorkspace").toBool(true);
    s.customDraftDir = obj.value(QStringLiteral("customDraftDir")).toString();

    const QString fontFam = obj.value(QStringLiteral("fontFamily")).toString();
    if (!fontFam.isEmpty()) s.fontFamily = fontFam;
    s.fontSizePt = std::clamp(obj.value(QStringLiteral("fontSizePt")).toInt(11), 7, 48);
    s.tabWidth = std::clamp(obj.value(QStringLiteral("tabWidth")).toInt(4), 1, 16);
    s.useSpacesForTab = obj.value(QStringLiteral("useSpacesForTab")).toBool(true);
    s.defaultWordWrap = obj.value(QStringLiteral("defaultWordWrap")).toBool(false);
    s.showLineNumbers = obj.value(QStringLiteral("showLineNumbers")).toBool(true);
    s.highlightCurrentLine = obj.value(QStringLiteral("highlightCurrentLine")).toBool(true);
    s.showToolbarLabels = obj.value(QStringLiteral("showToolbarLabels")).toBool(false);

    s.themeId = AppSettings::normalizeThemeId(obj.value(QStringLiteral("themeId")).toString());
    return s;
}

bool AppSettingsStore::save(const AppSettings& s, const QString& overridePath) {
    const QString path = overridePath.isEmpty() ? configFilePath() : overridePath;

    QJsonObject obj;
    obj.insert(QStringLiteral("defaultSaveDir"), s.defaultSaveDir.trimmed());
    obj.insert(QStringLiteral("defaultNewFileEol"), eolToKey(s.defaultNewFileEol));
    obj.insert(QStringLiteral("draftAutoSaveEnabled"), s.draftAutoSaveEnabled);
    obj.insert("restoreWorkspace", s.restoreWorkspace);
    obj.insert(QStringLiteral("customDraftDir"), s.customDraftDir.trimmed());

    obj.insert(QStringLiteral("fontFamily"), s.fontFamily);
    obj.insert(QStringLiteral("fontSizePt"), s.fontSizePt);
    obj.insert(QStringLiteral("tabWidth"), s.tabWidth);
    obj.insert(QStringLiteral("useSpacesForTab"), s.useSpacesForTab);
    obj.insert(QStringLiteral("defaultWordWrap"), s.defaultWordWrap);
    obj.insert(QStringLiteral("showLineNumbers"), s.showLineNumbers);
    obj.insert(QStringLiteral("highlightCurrentLine"), s.highlightCurrentLine);
    obj.insert(QStringLiteral("showToolbarLabels"), s.showToolbarLabels);
    obj.insert(QStringLiteral("themeId"), AppSettings::normalizeThemeId(s.themeId));

    return JsonConfigStore::writeObject(path, obj);
}

} // namespace litetext
