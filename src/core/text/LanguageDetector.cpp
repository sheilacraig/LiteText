#include "LanguageDetector.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>

namespace litetext {
namespace {

TextLanguage fromExtension(const QString& suffix) {
    if (suffix == "json" || suffix == "jsonc" || suffix == "geojson" || suffix == "ipynb") return TextLanguage::Json;
    if (suffix == "yaml" || suffix == "yml") return TextLanguage::Yaml;
    if (suffix == "xml" || suffix == "svg" || suffix == "xsd" || suffix == "xsl" || suffix == "pom") return TextLanguage::Xml;
    if (suffix == "java") return TextLanguage::Java;
    if (suffix == "c" || suffix == "h" || suffix == "cpp" || suffix == "hpp" || suffix == "cc" || suffix == "cxx" || suffix == "hxx") return TextLanguage::Cpp;
    if (suffix == "js" || suffix == "jsx" || suffix == "mjs" || suffix == "cjs") return TextLanguage::JavaScript;
    if (suffix == "ts" || suffix == "tsx" || suffix == "mts" || suffix == "cts") return TextLanguage::TypeScript;
    if (suffix == "py" || suffix == "pyw" || suffix == "pyi") return TextLanguage::Python;
    if (suffix == "sql") return TextLanguage::Sql;
    if (suffix == "html" || suffix == "htm" || suffix == "xhtml") return TextLanguage::Html;
    if (suffix == "css") return TextLanguage::Css;
    if (suffix == "md" || suffix == "markdown" || suffix == "mdown") return TextLanguage::Markdown;
    return TextLanguage::PlainText;
}

struct Rule { TextLanguage language; int confidence; QRegularExpression expression; };
const auto multiline = QRegularExpression::MultilineOption;

const QList<Rule>& contentRules() {
    static const QList<Rule> rules{
        {TextLanguage::Html, 95, QRegularExpression(QStringLiteral(R"(^\s*(?:<!DOCTYPE\s+html\b|<html\b|<(?:head|body|div|span|p|script|style)\b))"), QRegularExpression::CaseInsensitiveOption)},
        {TextLanguage::Xml, 95, QRegularExpression(QStringLiteral(R"(^\s*<\?xml\b)"))},
        {TextLanguage::Python, 95, QRegularExpression(QStringLiteral(R"(^#![^\n]*\bpython[\d.]*\b)"))},
        {TextLanguage::Java, 90, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:package\s+[\w.]+\s*;|import\s+(?:static\s+)?javax?\.[\w.*]+\s*;|public\s+(?:(?:final|abstract|sealed)\s+)?(?:class|interface|enum|record)\s+\w+))"), multiline)},
        {TextLanguage::Cpp, 90, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:#\s*include\s*[<"]|using\s+namespace\s+\w+\s*;|(?:int|auto)\s+main\s*\())"), multiline)},
        {TextLanguage::TypeScript, 85, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:export\s+)?(?:interface\s+\w+\s*(?:extends[^\n{]+)?\{|type\s+\w+\s*=|(?:const|let)\s+\w+\s*:\s*(?:string|number|boolean|\w+\[\])\b))"), multiline)},
        {TextLanguage::JavaScript, 85, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:(?:export\s+)?(?:async\s+)?function\s+\w+\s*\(|(?:const|let|var)\s+\w+\s*=|import\s+[^\n]+\s+from\s+['"]|export\s+default\b))"), multiline)},
        {TextLanguage::Python, 85, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:(?:async\s+)?def\s+\w+\s*\([^\n]*\)\s*(?:->[^\n:]+)?\s*:|class\s+\w+(?:\([^\n]*\))?\s*:|from\s+[\w.]+\s+import\s+\w+))"), multiline)},
        {TextLanguage::Sql, 85, QRegularExpression(QStringLiteral(R"(^[ \t]*(?:SELECT[ \t]++[^;\r\n]{1,1024}?[ \t]++FROM[ \t]+|CREATE[ \t]+TABLE[ \t]+|INSERT[ \t]+INTO[ \t]+|DELETE[ \t]+FROM[ \t]+|UPDATE[ \t]+\w+[ \t]+SET[ \t]+))"), multiline | QRegularExpression::CaseInsensitiveOption)},
        {TextLanguage::Css, 85, QRegularExpression(QStringLiteral(R"((?:^|\n)[ \t]*[.#@a-zA-Z][\w \t.#:>+*,()=-]{0,512}\{[ \t]*(?:[\w-]+[ \t]*:[ \t]*[^{};\r\n]{1,1024};))"))},
    };
    return rules;
}

} // namespace

LanguageDetection LanguageDetector::detect(const QString& fileName, QByteArrayView sample, bool complete) {
    const auto extensionLanguage = fromExtension(QFileInfo(fileName).suffix().toLower());
    if (extensionLanguage != TextLanguage::PlainText) return {extensionLanguage, 100};
    const bool entireSample = complete && sample.size() <= kSampleBytes;
    sample = sample.first(qMin(sample.size(), kSampleBytes));
    QString text = QString::fromUtf8(sample.data(), sample.size());
    if (text.startsWith(QChar(0xFEFF))) text.remove(0, 1);
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace('\r', '\n');
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty()) return {};

    if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
        if (entireSample && !QJsonDocument::fromJson(trimmed.toUtf8()).isNull()) return {TextLanguage::Json, 95};
        static const QRegularExpression objectKey(QStringLiteral(R"(^\{\s*"(?:[^"\\]|\\.)*"\s*:)"));
        static const QRegularExpression arrayStart(QStringLiteral(R"(^\[\s*(?:[\[{"]|-?\d+(?:\.\d+)?(?:[Ee][+-]?\d+)?(?=\s*(?:,|\]|$))|true\b|false\b|null\b))"));
        if (objectKey.match(trimmed).hasMatch() || arrayStart.match(trimmed).hasMatch()) return {TextLanguage::Json, 85};
    }
    for (const auto& rule : contentRules()) if (rule.expression.match(text).hasMatch()) return {rule.language, rule.confidence};

    static const QRegularExpression xmlRoot(QStringLiteral(R"(^<([A-Za-z_][\w:.-]*)(?:\s[^<>]*?)?\s*/?>)"));
    const auto root = xmlRoot.match(trimmed);
    if (root.hasMatch() && (trimmed.contains(QStringLiteral("</") + root.captured(1)) || root.captured(0).endsWith("/>"))) return {TextLanguage::Xml, 85};

    static const QRegularExpression yamlKey(QStringLiteral(R"(^([ \t]*)([\p{L}\p{N}_.-]+)\s*:\s*(.*)$)"));
    static const QRegularExpression yamlValue(QStringLiteral(R"(^(?:true|false|null|~|[>|][+-]?|[-+]?\d+(?:\.\d+)?)$)"), QRegularExpression::CaseInsensitiveOption);
    int keys = 0;
    const bool yamlHeader = trimmed.startsWith("---\n") || trimmed.startsWith("%YAML ");
    bool structured = yamlHeader;
    bool markdown = false;
    int markdownSignals = 0;
    for (const auto& line : text.split('\n')) {
        const auto key = yamlKey.match(line);
        if (key.hasMatch()) {
            ++keys;
            structured |= !key.captured(1).isEmpty() || yamlValue.match(key.captured(3).trimmed()).hasMatch();
        }
        if (line.startsWith("  - ") || line.startsWith("\t- ")) structured = true;
        if (line.startsWith("```") || line.startsWith("~~~")) { markdown = true; ++markdownSignals; }
        if (line.startsWith("# ") || line.startsWith("## ") || line.startsWith("### ")) { markdown = true; ++markdownSignals; }
        if (line.startsWith("- ") || line.startsWith("* ") || line.contains("](")) ++markdownSignals;
    }
    if (keys >= 1 && structured && (yamlHeader || keys >= 2 || text.contains("\n  ") || text.contains("\n\t"))) return {TextLanguage::Yaml, 80};
    if (markdown && markdownSignals >= 2) return {TextLanguage::Markdown, 80};
    return {};
}

} // namespace litetext
