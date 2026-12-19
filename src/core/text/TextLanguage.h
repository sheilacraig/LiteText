#pragma once

#include <QMetaType>
#include <QString>
#include <array>

namespace litetext {

enum class TextLanguage {
    Automatic = -1, PlainText, Json, Yaml, Xml, Java, Cpp, JavaScript,
    TypeScript, Python, Sql, Html, Css, Markdown
};

inline constexpr std::array kTextLanguages{
    TextLanguage::PlainText, TextLanguage::Json, TextLanguage::Yaml, TextLanguage::Xml,
    TextLanguage::Java, TextLanguage::Cpp, TextLanguage::JavaScript, TextLanguage::TypeScript,
    TextLanguage::Python, TextLanguage::Sql, TextLanguage::Html, TextLanguage::Css, TextLanguage::Markdown
};

QString languageKey(TextLanguage language);
TextLanguage languageFromKey(const QString& key);
QString languageDisplayName(TextLanguage language);

} // namespace litetext

Q_DECLARE_METATYPE(litetext::TextLanguage)
