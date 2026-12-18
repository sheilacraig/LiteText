#pragma once

#include <QString>

namespace litetext {

// Centralized application directory & file path resolver.
// Eliminates scattered QStandardPaths calls and provides a single hook for Phase 5 Portable Mode.
class AppPaths {
public:
    // Optional override for portable mode or isolated tests (empty => standard OS user directories).
    static void setPortableBaseDir(const QString& dir);
    static QString portableBaseDir();

    static QString configDir();
    static QString localDataDir();
    static QString defaultDraftDir();
    static QString defaultDocumentsDir();

    static QString appSettingsFile();
    static QString aiSettingsFile();
    static QString aiTemplatesFile();
};

} // namespace litetext
