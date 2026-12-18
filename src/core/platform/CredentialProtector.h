#pragma once

#include <QString>

namespace litetext {

// Platform-backed local secret protection (Windows DPAPI Current-User scope).
// Never writes plaintext credentials to disk; isolated here so CMake owns crypt32 linkage cleanly.
class CredentialProtector {
public:
    static bool isSupported();
    static QString protectToBase64(const QString& plainText, const QString& description = QStringLiteral("LiteTextSecret"));
    static QString unprotectFromBase64(const QString& cipherBase64);
};

} // namespace litetext
