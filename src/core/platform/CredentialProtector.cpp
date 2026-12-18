#include "CredentialProtector.h"

#include <QByteArray>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#endif

namespace litetext {

bool CredentialProtector::isSupported() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

QString CredentialProtector::protectToBase64(const QString& plainText, const QString& description) {
    if (plainText.isEmpty()) return {};
#ifdef _WIN32
    const QByteArray utf8 = plainText.toUtf8();
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(utf8.data()));
    inBlob.cbData = static_cast<DWORD>(utf8.size());
    DATA_BLOB outBlob{};
    const std::wstring descW = description.toStdWString();
    if (!CryptProtectData(&inBlob, descW.c_str(), nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return {};
    }
    const QByteArray enc(reinterpret_cast<const char*>(outBlob.pbData), static_cast<int>(outBlob.cbData));
    LocalFree(outBlob.pbData);
    return QString::fromLatin1(enc.toBase64());
#else
    Q_UNUSED(description);
    return {};
#endif
}

QString CredentialProtector::unprotectFromBase64(const QString& cipherBase64) {
    if (cipherBase64.isEmpty()) return {};
#ifdef _WIN32
    const QByteArray raw = QByteArray::fromBase64(cipherBase64.toLatin1());
    if (raw.isEmpty()) return {};
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()));
    inBlob.cbData = static_cast<DWORD>(raw.size());
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return {};
    }
    const QByteArray dec(reinterpret_cast<const char*>(outBlob.pbData), static_cast<int>(outBlob.cbData));
    LocalFree(outBlob.pbData);
    return QString::fromUtf8(dec);
#else
    return {};
#endif
}

} // namespace litetext
