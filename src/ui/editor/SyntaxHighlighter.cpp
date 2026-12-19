#include "SyntaxHighlighter.h"

#include "ScintillaEditBase.h"
#include "ILexer.h"
#include "SciLexer.h"
#include "LexerModule.h"
#include <initializer_list>

// 直接引用选中的静态词法模块，避免为未支持的语言链接完整目录。
extern const Lexilla::LexerModule lmCPP;
extern const Lexilla::LexerModule lmJSON;
extern const Lexilla::LexerModule lmYAML;
extern const Lexilla::LexerModule lmXML;
extern const Lexilla::LexerModule lmHTML;
extern const Lexilla::LexerModule lmPython;
extern const Lexilla::LexerModule lmSQL;
extern const Lexilla::LexerModule lmCss;
extern const Lexilla::LexerModule lmMarkdown;

namespace litetext {
namespace {

const Lexilla::LexerModule* moduleFor(TextLanguage language) {
    switch (language) {
    case TextLanguage::Json: return &lmJSON;
    case TextLanguage::Yaml: return &lmYAML;
    case TextLanguage::Xml: return &lmXML;
    case TextLanguage::Html: return &lmHTML;
    case TextLanguage::Java:
    case TextLanguage::Cpp:
    case TextLanguage::JavaScript:
    case TextLanguage::TypeScript: return &lmCPP;
    case TextLanguage::Python: return &lmPython;
    case TextLanguage::Sql: return &lmSQL;
    case TextLanguage::Css: return &lmCss;
    case TextLanguage::Markdown: return &lmMarkdown;
    default: return nullptr;
    }
}

const char* keywordsFor(TextLanguage language) {
    switch (language) {
    case TextLanguage::Java:
        return "abstract assert boolean break byte case catch char class const continue default do double else enum exports extends final finally float for if implements import instanceof int interface long module native new non-sealed null open opens package permits private protected provides public record requires return sealed short static strictfp super switch synchronized this throw throws to transient transitive true false try uses var void volatile when while with yield";
    case TextLanguage::Cpp:
        return "alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class compl concept const consteval constexpr constinit const_cast continue co_await co_return co_yield decltype default delete do double dynamic_cast else enum explicit export extern false float for friend goto if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected public register reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch template this thread_local throw true try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor xor_eq";
    case TextLanguage::JavaScript:
    case TextLanguage::TypeScript:
        return "abstract any as assert asserts async await bigint boolean break case catch class const constructor continue debugger declare default delete do else enum export extends false finally for from function get global if implements import in infer instanceof interface is keyof let module namespace never new null number object of override package private protected public readonly require return satisfies set static string super switch symbol this throw true try type typeof undefined unique unknown var void while with yield";
    case TextLanguage::Python:
        return "False None True and as assert async await break case class continue def del elif else except finally for from global if import in is lambda match nonlocal not or pass raise return try type while with yield";
    case TextLanguage::Sql:
        return "add all alter and any as asc begin between bigint binary bit boolean both by call cascade case cast char check column commit constraint create cross current_date current_time current_timestamp database date decimal default delete desc distinct double drop else end escape except exists false fetch float for foreign from full function grant group having if in index inner insert int integer intersect into is join key left like limit merge natural not null numeric offset on only or order outer over partition primary procedure references returning right rollback row rows schema select set smallint table text then time timestamp top transaction trigger true truncate union unique update using values varchar view when where window with";
    case TextLanguage::Yaml: return "false true null yes no on off";
    case TextLanguage::Json: return "false true null";
    case TextLanguage::Html:
        return "a abbr article aside audio b base blockquote body br button canvas caption code col data datalist dd del details dialog div dl dt em embed fieldset figcaption figure footer form h1 h2 h3 h4 h5 h6 head header hr html i iframe img input label legend li link main menu meta nav noscript ol optgroup option p picture pre progress script section select small source span strong style summary table tbody td template textarea th thead time title tr ul video";
    default: return "";
    }
}

int colorValue(const QColor& color) {
    return color.red() | (color.green() << 8) | (color.blue() << 16);
}

} // namespace

void SyntaxHighlighter::applyLexer(ScintillaEditBase& view, TextLanguage language) {
    const auto* module = moduleFor(language);
    const auto previousLexer = view.send(SCI_GETLEXER);
    const auto property = [&](const char* name, const char* value) {
        view.send(SCI_SETPROPERTY, reinterpret_cast<uptr_t>(name), reinterpret_cast<sptr_t>(value));
    };
    // SCI_SETILEXER 接管对象所有权；旧词法对象由 Scintilla 自动释放。
    view.send(SCI_SETILEXER, 0, reinterpret_cast<sptr_t>(module ? module->Create() : nullptr));
    view.sends(SCI_SETKEYWORDS, 0, keywordsFor(language));
    if (language == TextLanguage::Java) view.sends(SCI_SETKEYWORDS, 1, "String Object System Integer Long Double Float Boolean Character Byte Short Math Exception RuntimeException List Map Set Optional");
    if (language == TextLanguage::Python) view.sends(SCI_SETKEYWORDS, 1, "abs all any bool bytes dict enumerate filter float frozenset int isinstance len list map max min object open print range repr reversed round set sorted str sum super tuple type zip");
    if (language == TextLanguage::Json) {
        property("lexer.json.allow.comments", "1");
        property("lexer.json.escape.sequence", "1");
    }
    if (language == TextLanguage::Java) {
        property("lexer.cpp.triplequoted.strings", "1");
        property("lexer.cpp.allow.dollars", "1");
    }
    if (language == TextLanguage::JavaScript || language == TextLanguage::TypeScript) {
        property("lexer.cpp.backquoted.strings", "2");
        property("lexer.cpp.allow.dollars", "1");
    }
    if (language == TextLanguage::Markdown) property("lexer.markdown.header.eolfill", "1");
    property("fold", "0");
    view.send(SCI_SETIDLESTYLING, module ? SC_IDLESTYLING_ALL : SC_IDLESTYLING_NONE);
    // 新的纯文本缓冲区不必重置全文；有旧高亮时再清除样式和折叠信息。
    if (previousLexer != 0) view.send(SCI_CLEARDOCUMENTSTYLE);
    // 清除样式会把处理位置推进到文末，必须显式退回起点才能触发增量词法分析。
    if (module) view.send(SCI_STARTSTYLING, 0);
}

void SyntaxHighlighter::applyColors(ScintillaEditBase& view, TextLanguage language, const ThemePalette& palette) {
    const auto paint = [&](std::initializer_list<int> styles, const QColor& color) {
        for (const int style : styles) view.send(SCI_STYLESETFORE, style, colorValue(color));
    };
    switch (language) {
    case TextLanguage::Java:
    case TextLanguage::Cpp:
    case TextLanguage::JavaScript:
    case TextLanguage::TypeScript:
        paint({SCE_C_WORD, SCE_C_PREPROCESSOR}, palette.syntaxKeyword);
        paint({SCE_C_WORD2, SCE_C_GLOBALCLASS}, palette.syntaxType);
        paint({SCE_C_COMMENT, SCE_C_COMMENTLINE, SCE_C_COMMENTDOC, SCE_C_COMMENTLINEDOC, SCE_C_COMMENTDOCKEYWORD}, palette.syntaxComment);
        paint({SCE_C_STRING, SCE_C_CHARACTER, SCE_C_STRINGEOL, SCE_C_VERBATIM, SCE_C_STRINGRAW, SCE_C_TRIPLEVERBATIM, SCE_C_HASHQUOTEDSTRING, SCE_C_REGEX, SCE_C_ESCAPESEQUENCE}, palette.syntaxString);
        paint({SCE_C_NUMBER}, palette.syntaxNumber);
        paint({SCE_C_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Json:
        paint({SCE_JSON_PROPERTYNAME}, palette.syntaxProperty);
        paint({SCE_JSON_STRING, SCE_JSON_STRINGEOL, SCE_JSON_ESCAPESEQUENCE, SCE_JSON_URI, SCE_JSON_COMPACTIRI}, palette.syntaxString);
        paint({SCE_JSON_KEYWORD, SCE_JSON_LDKEYWORD}, palette.syntaxKeyword);
        paint({SCE_JSON_LINECOMMENT, SCE_JSON_BLOCKCOMMENT}, palette.syntaxComment);
        paint({SCE_JSON_NUMBER}, palette.syntaxNumber);
        paint({SCE_JSON_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Yaml:
        paint({SCE_YAML_IDENTIFIER}, palette.syntaxProperty);
        paint({SCE_YAML_KEYWORD, SCE_YAML_DOCUMENT}, palette.syntaxKeyword);
        paint({SCE_YAML_NUMBER}, palette.syntaxNumber);
        paint({SCE_YAML_TEXT}, palette.syntaxString);
        paint({SCE_YAML_COMMENT}, palette.syntaxComment);
        paint({SCE_YAML_REFERENCE}, palette.syntaxType);
        paint({SCE_YAML_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Xml:
    case TextLanguage::Html:
        paint({SCE_H_TAG, SCE_H_TAGUNKNOWN, SCE_H_TAGEND, SCE_H_XMLSTART, SCE_H_XMLEND, SCE_H_SGML_COMMAND}, palette.syntaxKeyword);
        paint({SCE_H_ATTRIBUTE, SCE_H_ATTRIBUTEUNKNOWN}, palette.syntaxProperty);
        paint({SCE_H_DOUBLESTRING, SCE_H_SINGLESTRING, SCE_H_VALUE, SCE_H_CDATA, SCE_H_ENTITY}, palette.syntaxString);
        paint({SCE_H_COMMENT, SCE_H_SGML_COMMENT}, palette.syntaxComment);
        paint({SCE_H_NUMBER, SCE_HJ_NUMBER}, palette.syntaxNumber);
        paint({SCE_HJ_KEYWORD}, palette.syntaxKeyword);
        paint({SCE_HJ_COMMENT, SCE_HJ_COMMENTLINE, SCE_HJ_COMMENTDOC}, palette.syntaxComment);
        paint({SCE_HJ_DOUBLESTRING, SCE_HJ_SINGLESTRING, SCE_HJ_REGEX, SCE_HJ_TEMPLATELITERAL}, palette.syntaxString);
        break;
    case TextLanguage::Python:
        paint({SCE_P_WORD, SCE_P_WORD2}, palette.syntaxKeyword);
        paint({SCE_P_CLASSNAME, SCE_P_DEFNAME, SCE_P_DECORATOR}, palette.syntaxType);
        paint({SCE_P_COMMENTLINE, SCE_P_COMMENTBLOCK}, palette.syntaxComment);
        paint({SCE_P_NUMBER}, palette.syntaxNumber);
        paint({SCE_P_STRING, SCE_P_CHARACTER, SCE_P_TRIPLE, SCE_P_TRIPLEDOUBLE, SCE_P_STRINGEOL, SCE_P_FSTRING, SCE_P_FCHARACTER, SCE_P_FTRIPLE, SCE_P_FTRIPLEDOUBLE}, palette.syntaxString);
        paint({SCE_P_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Sql:
        paint({SCE_SQL_WORD, SCE_SQL_WORD2}, palette.syntaxKeyword);
        paint({SCE_SQL_COMMENT, SCE_SQL_COMMENTLINE, SCE_SQL_COMMENTDOC, SCE_SQL_COMMENTLINEDOC}, palette.syntaxComment);
        paint({SCE_SQL_NUMBER}, palette.syntaxNumber);
        paint({SCE_SQL_STRING, SCE_SQL_CHARACTER, SCE_SQL_QOPERATOR}, palette.syntaxString);
        paint({SCE_SQL_QUOTEDIDENTIFIER}, palette.syntaxProperty);
        paint({SCE_SQL_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Css:
        paint({SCE_CSS_TAG, SCE_CSS_CLASS, SCE_CSS_ID, SCE_CSS_PSEUDOCLASS, SCE_CSS_PSEUDOELEMENT}, palette.syntaxKeyword);
        paint({SCE_CSS_IDENTIFIER, SCE_CSS_IDENTIFIER2, SCE_CSS_IDENTIFIER3, SCE_CSS_UNKNOWN_IDENTIFIER, SCE_CSS_ATTRIBUTE}, palette.syntaxProperty);
        paint({SCE_CSS_VALUE, SCE_CSS_DOUBLESTRING, SCE_CSS_SINGLESTRING}, palette.syntaxString);
        paint({SCE_CSS_COMMENT}, palette.syntaxComment);
        paint({SCE_CSS_OPERATOR}, palette.syntaxOperator);
        break;
    case TextLanguage::Markdown:
        paint({SCE_MARKDOWN_HEADER1, SCE_MARKDOWN_HEADER2, SCE_MARKDOWN_HEADER3, SCE_MARKDOWN_HEADER4, SCE_MARKDOWN_HEADER5, SCE_MARKDOWN_HEADER6}, palette.syntaxKeyword);
        paint({SCE_MARKDOWN_STRONG1, SCE_MARKDOWN_STRONG2, SCE_MARKDOWN_EM1, SCE_MARKDOWN_EM2}, palette.syntaxType);
        paint({SCE_MARKDOWN_CODE, SCE_MARKDOWN_CODE2, SCE_MARKDOWN_CODEBK}, palette.syntaxString);
        paint({SCE_MARKDOWN_LINK}, palette.syntaxProperty);
        paint({SCE_MARKDOWN_BLOCKQUOTE}, palette.syntaxComment);
        break;
    default: break;
    }
}

} // namespace litetext
