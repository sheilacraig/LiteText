#pragma once

#include "core/document/EolStyle.h"

#include <QString>

namespace litetext {

struct AppSettings {
    // Files & Saving
    QString defaultSaveDir;                    // Empty => system Documents directory
    EolStyle defaultNewFileEol = EolStyle::CRLF;
    bool draftAutoSaveEnabled = true;          // Auto-persist unnamed/untitled drafts to temp dir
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
    QString themeId = QStringLiteral("light"); // Ready for Phase 5 Light/Dark/Ultra-Dark themes

    // Resolved paths (falls back to sensible defaults when left empty)
    QString effectiveDefaultSaveDir() const;
    QString effectiveDraftDir() const;
};

class AppSettingsStore {
public:
    static QString configFilePath();
    static AppSettings load(const QString& overridePath = {});
    static bool save(const AppSettings& settings, const QString& overridePath = {});
};

} // namespace litetext
