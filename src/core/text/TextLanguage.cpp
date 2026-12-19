#include "TextLanguage.h"

namespace litetext {
namespace {
struct LanguageName { TextLanguage language; const char* key; const char* name; };
constexpr LanguageName names[]{
    {TextLanguage::Automatic, "auto", "自动识别"},
    {TextLanguage::PlainText, "text", "纯文本"},
    {TextLanguage::Json, "json", "JSON"}, {TextLanguage::Yaml, "yaml", "YAML"},
    {TextLanguage::Xml, "xml", "XML"}, {TextLanguage::Java, "java", "Java"},
    {TextLanguage::Cpp, "cpp", "C / C++"}, {TextLanguage::JavaScript, "javascript", "JavaScript"},
    {TextLanguage::TypeScript, "typescript", "TypeScript"}, {TextLanguage::Python, "python", "Python"},
    {TextLanguage::Sql, "sql", "SQL"}, {TextLanguage::Html, "html", "HTML"},
    {TextLanguage::Css, "css", "CSS"}, {TextLanguage::Markdown, "markdown", "Markdown"}
};
}

QString languageKey(TextLanguage language) {
    for (const auto& item : names) if (item.language == language) return QString::fromLatin1(item.key);
    return QStringLiteral("auto");
}

TextLanguage languageFromKey(const QString& key) {
    for (const auto& item : names) if (key == QLatin1String(item.key)) return item.language;
    return TextLanguage::Automatic;
}

QString languageDisplayName(TextLanguage language) {
    for (const auto& item : names) if (item.language == language) return QString::fromUtf8(item.name);
    return QStringLiteral("自动识别");
}

} // namespace litetext
