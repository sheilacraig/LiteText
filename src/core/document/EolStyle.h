#pragma once

#include <QString>

namespace litetext {

enum class EolStyle {
    CRLF,
    LF,
    CR,
    Mixed,
    None
};

struct EncodingInfo {
    QString name = QStringLiteral("UTF-8");
    bool hasBom = false;
    EolStyle eol = EolStyle::CRLF;
    bool trailingNewline = false;

    QString encodingLabel() const;
    QString eolLabel() const;
};

// Canonical serialization helpers (single source of truth across AppSettings, DraftStore, etc.)
QString eolToKey(EolStyle eol);
EolStyle eolFromKey(const QString& key, EolStyle fallback = EolStyle::CRLF);

// User-facing display labels (i18n-ready via QCoreApplication::translate)
QString eolDisplayLabel(EolStyle eol);
QString encodingDisplayLabel(const EncodingInfo& info);
QByteArray normalizeEolUtf8(const QString& text, EolStyle eol);

} // namespace litetext
