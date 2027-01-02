#pragma once

#include "core/document/EolStyle.h"

#include <QString>

namespace litetext {

struct AppSettings {
    // Files & Saving
    QString defaultSaveDir;                    // Empty => system Documents directory
    EolStyle defaultNewFileEol = EolStyle::CRLF;
    bool draftAutoSaveEnabled = true;          // Auto-persist unnamed/untitled drafts to temp dir
    bool restoreWorkspace = true;
    QString customDraftDir;                    // Empty => AppPaths::defaultDraftDir()

    // Editor & Display
    QString fontFamily = QStringLiteral("Cascadia Mono");
    int fontSizePt = 11;
    int tabWidth = 4;
    bool useSpacesForTab = true;
    bool defaultWordWrap = false;
    bool showLineNumbers = true;
    bool highlightCurrentLine = true;
    bool showToolbarLabels = false;
    QString themeId = QStringLiteral("system"); // 跟随系统，也可固定为 light 或 dark。
    static QString normalizeThemeId(const QString& themeId);

    // Resolved paths (falls back to sensible defaults when left empty)
    QString effectiveDefaultSaveDir() const;
    QString effectiveDraftDir() const;
};

struct AppSettingsLoadStatus {
    bool corrupt = false;
    bool backupCreated = false;
    bool backupFailed = false;
    QString backupPath;
};

class AppSettingsStore {
public:
    static QString configFilePath();
    static AppSettings load(const QString& overridePath = {}, AppSettingsLoadStatus* status = nullptr);
    static bool save(const AppSettings& settings, const QString& overridePath = {});
};

} // namespace litetext
