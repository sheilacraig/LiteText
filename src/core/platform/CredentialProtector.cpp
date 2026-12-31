#include "CredentialProtector.h"

#include <QByteArray>
#include <QScopeGuard>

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

QString CredentialProtector::protectToBase64(const QString& plainText, const QString& endpoint) {
    if (endpoint.isEmpty() || plainText.isEmpty()) return {};
#ifdef _WIN32
    QByteArray utf8 = plainText.toUtf8();
    const auto wipe = qScopeGuard([&] { SecureZeroMemory(utf8.data(), size_t(utf8.size())); });
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(utf8.data());
    inBlob.cbData = static_cast<DWORD>(utf8.size());
    auto binding = QByteArray("LiteText.AI.v2:") + endpoint.toUtf8();
    DATA_BLOB entropy{DWORD(binding.size()), reinterpret_cast<BYTE*>(binding.data())};
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, L"LiteTextAiKey", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return {};
    }
    const auto release = qScopeGuard([&] { LocalFree(outBlob.pbData); });
    const QByteArray enc = QByteArray::fromRawData(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    return QString::fromLatin1(enc.toBase64());
#else
    return {};
#endif
}

QString CredentialProtector::unprotectFromBase64(const QString& cipherBase64, const QString& endpoint) {
    if (endpoint.isEmpty() || cipherBase64.isEmpty()) return {};
#ifdef _WIN32
    const auto encoded = cipherBase64.toLatin1();
    const QByteArray raw = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if (raw.isEmpty() || raw.toBase64() != encoded) return {};
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()));
    inBlob.cbData = static_cast<DWORD>(raw.size());
    auto binding = QByteArray("LiteText.AI.v2:") + endpoint.toUtf8();
    DATA_BLOB entropy{DWORD(binding.size()), reinterpret_cast<BYTE*>(binding.data())};
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        return {};
    }
    const auto release = qScopeGuard([&] {
        SecureZeroMemory(outBlob.pbData, outBlob.cbData);
        LocalFree(outBlob.pbData);
    });
    return QString::fromUtf8(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
#else
    return {};
#endif
}

} // namespace litetext
