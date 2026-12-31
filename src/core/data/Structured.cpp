#include "Query.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QXmlStreamReader>
#include <algorithm>

namespace litetext::data {
constexpr qsizetype kFormatLimit = 32 * 1024 * 1024;
constexpr int kIndentDepth = 64;

static bool fits(qsizetype size, QString& error) {
    if (size <= kFormatLimit) return true;
    error = "格式化文本过大，请缩小选区后重试";
    return false;
}

static QString json(const QString& input, QString& error, const std::atomic<bool>* stop, const QString& eol) {
    if (stop && stop->load(std::memory_order_relaxed)) {
        error = "已取消";
        return {};
    }
    auto bytes = input.toUtf8();
    if (stop && stop->load(std::memory_order_relaxed)) {
        error = "已取消";
        return {};
    }
    QJsonParseError parse;
    auto check = QJsonDocument::fromJson("[" + bytes + "]", &parse);
    if (stop && stop->load(std::memory_order_relaxed)) {
        error = "已取消";
        return {};
    }
    if (parse.error != QJsonParseError::NoError || check.array().size() != 1) {
        error = QString("JSON 字节 %1 · %2")
                    .arg(std::max(0, parse.offset - 1))
                    .arg(parse.error == QJsonParseError::NoError ? "需要一个根值" : parse.errorString());
        return {};
    }
    // 仅排版，不对数字、转义形式、重复键或键顺序做反序列化再输出。
    QString out;
    out.reserve(input.size() + input.size() / 4);
    int depth = 0;
    bool quoted = false, escape = false;
    auto newline = [&] {
        const int width = 2 * std::min(depth, kIndentDepth);
        if (!fits(out.size() + eol.size() + width, error)) return false;
        out += eol;
        out += QString(width, ' ');
        return true;
    };
    QChar last;
    qsizetype step = 0;
    for (auto c : input) {
        if ((++step & 4095) == 0 && stop && stop->load(std::memory_order_relaxed)) {
            error = "已取消";
            return {};
        }
        if (!fits(out.size()+1, error)) return {};
        if (quoted) {
            out += c;
            if (escape)
                escape = false;
            else if (c == '\\')
                escape = true;
            else if (c == '"')
                quoted = false;
            continue;
        }
        if (c.isSpace())
            continue;
        bool close = c == '}' || c == ']', open = last == '{' || last == '[';
        if (close)
            --depth;
        if (((open && !close) || (!open && close) || last == ',') && !newline()) return {};
        if (!fits(out.size() + (c == ':' ? 2 : 1), error)) return {};
        if (c == '{' || c == '[')
            ++depth;
        if (c == '"')
            quoted = true;
        out += c;
        if (c == ':')
            out += ' ';
        last = c;
    }
    return out;
}
QString formatText(const QString& input, bool xml, QString& error, const std::atomic<bool>* stop, const QString& eol) {
    error.clear();
    if (!fits(input.size(), error)) return {};
    if (!xml)
        return json(input, error, stop, eol);
    QXmlStreamReader reader(input);
    // 混合内容和显式保留空白的文档只校验，不改变文本节点。
    bool mixed = false;
    QVector<int> kinds;
    while (!reader.atEnd()) {
        if (stop && stop->load(std::memory_order_relaxed)) {
            error = "已取消";
            return {};
        }
        reader.readNext();
        if (reader.isDTD()) {
            error = "不处理含 DTD 的 XML";
            return {};
        }
        if (reader.isStartElement()) {
            if (reader.attributes().value("xml:space") == "preserve")
                mixed = true;
            if (!kinds.isEmpty())
                kinds.last() |= 2;
            kinds.append(0);
        } else if (reader.isCharacters() && !reader.isWhitespace() && !kinds.isEmpty())
            kinds.last() |= 1;
        else if (reader.isEndElement() && !kinds.isEmpty() && kinds.takeLast() == 3)
            mixed = true;
        if (!kinds.isEmpty() && reader.isComment()) kinds.last() |= 2;
        if (reader.isCDATA() || (!kinds.isEmpty() && reader.isProcessingInstruction())) mixed = true;
    }
    if (reader.hasError()) {
        error = QString("XML 第 %1 行，第 %2 列 · %3")
                    .arg(reader.lineNumber())
                    .arg(reader.columnNumber())
                    .arg(reader.errorString());
        return {};
    }
    if (mixed)
        return input;
    QString out;
    out.reserve(input.size() + input.size() / 4);
    int depth = 0;
    bool previousEnd = false;
    for (qsizetype i = 0; i < input.size();) {
        if (stop && stop->load(std::memory_order_relaxed)) {
            error = "已取消";
            return {};
        }
        if (input[i] != '<') {
            auto next = input.indexOf('<', i);
            if (next < 0)
                next = input.size();
            auto part = QStringView(input).sliced(i, next - i);
            if (!fits(out.size()+part.size(), error)) return {};
            if (!part.trimmed().isEmpty()) {
                if (next < input.size() && input.mid(next, 2) != "</")
                    return input;
                out += part;
            } else if (!previousEnd && out.endsWith('>') && input.mid(next, 2) == "</")
                out += part;
            i = next;
            continue;
        }
        qsizetype end = i + 1;
        QChar quote;
        if (input.mid(i, 4) == "<!--")
            end = input.indexOf("-->", i + 4) + 2;
        else if (input.mid(i, 2) == "<?")
            end = input.indexOf("?>", i + 2) + 1;
        else
            for (; end < input.size(); ++end) {
                auto c = input[end];
                if (!quote.isNull()) {
                    if (c == quote)
                        quote = {};
                } else if (c == '"' || c == '\'')
                    quote = c;
                else if (c == '>')
                    break;
            }
        if (end < i || end >= input.size())
            return input;
        auto tag = input.mid(i, end - i + 1);
        const bool closing = tag.startsWith("</");
        if (closing)
            --depth;
        if (!out.isEmpty() && (!closing || (out.endsWith('>') && previousEnd))) {
            const int width = 2 * std::min(depth, kIndentDepth);
            if (!fits(out.size()+eol.size()+width, error)) return {};
            out += eol;
            out += QString(width, ' ');
        }
        if (!fits(out.size()+tag.size(), error)) return {};
        out += tag;
        previousEnd = closing || tag.endsWith("/>") || tag.startsWith("<!") || tag.startsWith("<?");
        if (!closing && !tag.startsWith("<?") && !tag.startsWith("<!") && !tag.endsWith("/>"))
            ++depth;
        i = end + 1;
    }
    return out;
}
} // namespace litetext::data
