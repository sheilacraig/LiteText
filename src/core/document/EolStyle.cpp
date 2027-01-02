#include "EolStyle.h"

#include <QCoreApplication>

namespace litetext {

QString eolToKey(EolStyle eol) {
    switch (eol) {
    case EolStyle::CRLF:  return QStringLiteral("CRLF");
    case EolStyle::LF:    return QStringLiteral("LF");
    case EolStyle::CR:    return QStringLiteral("CR");
    case EolStyle::Mixed: return QStringLiteral("Mixed");
    case EolStyle::None:  return QStringLiteral("None");
    }
    return QStringLiteral("CRLF");
}

EolStyle eolFromKey(const QString& key, EolStyle fallback) {
    if (key == QStringLiteral("CRLF"))  return EolStyle::CRLF;
    if (key == QStringLiteral("LF"))    return EolStyle::LF;
    if (key == QStringLiteral("CR"))    return EolStyle::CR;
    if (key == QStringLiteral("Mixed")) return EolStyle::Mixed;
    if (key == QStringLiteral("None"))  return EolStyle::None;
    return fallback;
}

QString eolDisplayLabel(EolStyle eol) {
    switch (eol) {
    case EolStyle::CRLF:  return QStringLiteral("CRLF");
    case EolStyle::LF:    return QStringLiteral("LF");
    case EolStyle::CR:    return QStringLiteral("CR");
    case EolStyle::Mixed: return QCoreApplication::translate("LiteText", "混合换行");
    case EolStyle::None:  return QCoreApplication::translate("LiteText", "无换行");
    }
    return QStringLiteral("CRLF");
}

QString encodingDisplayLabel(const EncodingInfo& info) {
    if (info.hasBom) {
        return info.name + QStringLiteral(" BOM");
    }
    return info.name;
}

QString EncodingInfo::encodingLabel() const {
    return encodingDisplayLabel(*this);
}

QString EncodingInfo::eolLabel() const {
    return eolDisplayLabel(eol);
}

QByteArray normalizeEolUtf8(const QString& text, EolStyle eol) {
    if (eol == EolStyle::Mixed || eol == EolStyle::None) return text.toUtf8();
    QString out = text;
    out.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    out.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (eol == EolStyle::CRLF) out.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    else if (eol == EolStyle::CR) out.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    return out.toUtf8();
}

} // namespace litetext
