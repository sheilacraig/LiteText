#include "TextActions.h"
#include "GraphemeUtils.h"
#include <QHash>
#include <QSet>
#include <QUrl>
#include <QRegularExpression>
#include <QLibrary>
#include <QFileInfo>
#include <QDir>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <vector>
#include <memory>

namespace litetext {
namespace {
using A = TextAction;
struct Cancelled {};

TextResult clean(const QByteArray& input, A action, const QString& parameter, const std::atomic<bool>& stop) {
    TextResult r;
    const QByteArrayView bytes(input);
    const auto query = parameter.toUtf8();
    std::vector<QByteArrayView> lines, endings;
    QHash<QByteArrayView, int> counts;
    const bool frequency = action == A::Unique || action == A::Duplicate || action == A::Dedupe;
    for (qsizetype i = 0; i < bytes.size();) {
        if (stop) return {};
        const auto start = i;
        while (i < bytes.size() && bytes[i] != '\r' && bytes[i] != '\n') ++i;
        const auto text = bytes.sliced(start,i-start);
        lines.push_back(text);
        if (frequency) ++counts[text];
        const auto end = i;
        if (i < bytes.size() && bytes[i] == '\r') ++i;
        if (i < bytes.size() && bytes[i] == '\n') ++i;
        endings.push_back(bytes.sliced(end,i-end));
    }
    if (lines.empty()) return r;
    if (action == A::Asc || action == A::Desc) {
        try {
            std::sort(lines.begin(), lines.end(), [&](auto a, auto b) {
                if (stop.load(std::memory_order_relaxed)) throw Cancelled{};
                return action == A::Asc ? a < b : b < a;
            });
        } catch (const Cancelled&) { return {}; }
    }
    const auto crlf = QByteArrayView("\r\n"), lf = QByteArrayView("\n"), cr = QByteArrayView("\r");
    const bool eol = action == A::CrLf || action == A::Lf || action == A::Cr;
    auto converted = action == A::CrLf ? crlf : action == A::Cr ? cr : lf;
    QByteArrayView separator;
    r.bytes.reserve(input.size());
    bool kept = false;
    for (size_t i=0; i<lines.size(); ++i) {
        if (stop) return {};
        auto line = lines[i];
        bool keep = true;
        switch (action) {
        case A::Unique: keep = counts.value(line) == 1; break;
        case A::Duplicate: keep = counts.value(line) > 1; break;
        case A::Dedupe: keep = counts.remove(line) != 0; break;
        case A::Empty: keep = !line.trimmed().isEmpty() && !QString::fromUtf8(line).trimmed().isEmpty(); break;
        case A::Exclude: keep = !line.contains(query); break;
        case A::Filter: keep = line.contains(query); break;
        default: break;
        }
        if (!keep) { ++r.affected; continue; }
        if (kept) r.bytes.append(separator);
        kept = true;
        if (action == A::TrimStart || action == A::TrimEnd || action == A::Trim) {
            const auto value = QString::fromUtf8(line);
            qsizetype a = 0, b = value.size();
            if (action != A::TrimEnd) while (a < b && value[a].isSpace()) ++a;
            if (action != A::TrimStart) while (b > a && value[b-1].isSpace()) --b;
            r.bytes += value.mid(a,b-a).toUtf8();
            if (a || b != value.size()) ++r.affected;
        } else r.bytes.append(line);
        separator = eol ? converted : endings[i];
        if (eol && !endings[i].isEmpty() && endings[i] != converted) ++r.affected;
    }
    if (kept && !endings.back().isEmpty()) r.bytes.append(separator);
    return r;
}

TextResult spelling(const QString& text, const QString& directory, const std::atomic<bool>& stop) {
    TextResult r;
    QDir dir(directory);
    QLibrary library(dir.absoluteFilePath("libhunspell.dll"));
    using Create = void* (*)(const char*,const char*);
    using Destroy = void (*)(void*);
    using Spell = int (*)(void*,const char*);
    const auto create = reinterpret_cast<Create>(library.resolve("Hunspell_create"));
    const auto destroy = reinterpret_cast<Destroy>(library.resolve("Hunspell_destroy"));
    const auto spell = reinterpret_cast<Spell>(library.resolve("Hunspell_spell"));
    const auto base = dir.absoluteFilePath("Dictionaries/en_US").toLocal8Bit();
    if (!create || !destroy || !spell || !QFileInfo::exists(dir.filePath("Dictionaries/en_US.aff")) ||
        !QFileInfo::exists(dir.filePath("Dictionaries/en_US.dic"))) {
        r.error = QStringLiteral("找不到 Hunspell 或 en_US 词典，请指定含 libhunspell.dll 和 Dictionaries 的可信目录。");
        return r;
    }
    std::unique_ptr<void,Destroy> engine(create((base+".aff").constData(), (base+".dic").constData()), destroy);
    if (!engine) { r.error = QStringLiteral("无法加载拼写词典。"); return r; }
    static const QRegularExpression word("[A-Za-z]+(?:'[A-Za-z]+)*");
    QSet<QString> checked;
    QStringList bad;
    auto matches = word.globalMatch(text);
    while (matches.hasNext() && !stop) {
        const auto token = matches.next().captured();
        if (checked.contains(token) || token.size()>128) continue;
        checked.insert(token);
        if (!spell(engine.get(),token.toLatin1().constData())) bad.append(token);
        if (bad.size() == 200) break;
    }
    r.report = bad.isEmpty() ? QStringLiteral("未发现可疑英文拼写。") :
        QStringLiteral("可疑拼写（最多列出 200 个）\n") + bad.join("  ");
    return r;
}

QString decodeEscapes(const QString& input, bool html, bool& ok) {
    static const QRegularExpression entity(R"(&(amp|lt|gt|quot|apos|#x[0-9a-fA-F]+|#[0-9]+);)");
    static const QRegularExpression unicode(R"(\\(\\|u[0-9a-fA-F]{4}|U[0-9a-fA-F]{8}|u|U))");
    static const QHash<QString,QString> predefined{{"amp","&"},{"lt","<"},{"gt",">"},{"quot","\""},{"apos","'"},{"\\","\\"}};
    QString out;
    qsizetype pos = 0;
    auto it = (html ? entity : unicode).globalMatch(input);
    while (it.hasNext()) {
        auto m = it.next();
        out += QStringView(input).mid(pos,m.capturedStart()-pos);
        auto code = m.captured(1);
        if (predefined.contains(code)) out += predefined.value(code);
        else {
            bool hex = !html || code.startsWith("#x");
            char32_t u = code.mid(html && hex ? 2 : 1).toUInt(&ok,hex ? 16 : 10);
            if (!ok || !u || u > 0x10ffff || ((html || code.startsWith('U')) && QChar::isSurrogate(u))) {
                ok = false;
                return {};
            }
            if (u < 65536) out += QChar(ushort(u));
            else out += QString::fromUcs4(&u,1);
        }
        pos = m.capturedEnd();
    }
    out += QStringView(input).mid(pos);
    ok = out.isValidUtf16();
    return out;
}
} // namespace

TextResult transformText(const QByteArray& input, A action, const QString& parameter, const std::atomic<bool>& stop) {
    TextResult r;
    if (stop) return r;
    if (!input.isValidUtf8() || input.contains('\0')) {
        r.error = QStringLiteral("包含无效 UTF-8 或空字符，已停止。");
        return r;
    }
    if (action <= A::Cr) return clean(input,action,parameter,stop);
    auto text = QString::fromUtf8(input);
    bool valid = true;
    switch (action) {
    case A::NFC: text = text.normalized(QString::NormalizationForm_C); break;
    case A::NFD: text = text.normalized(QString::NormalizationForm_D); break;
    case A::NFKC: text = text.normalized(QString::NormalizationForm_KC); break;
    case A::NFKD: text = text.normalized(QString::NormalizationForm_KD); break;
    case A::Wide:
    case A::Narrow:
        for (auto& ch : text) {
            const int u = ch.unicode();
            if (action == A::Wide && u >= 32 && u <= 126) ch = QChar(u == 32 ? 0x3000 : u+0xfee0);
            if (action == A::Narrow && (u == 0x3000 || (u >= 0xff01 && u <= 0xff5e)))
                ch = QChar(u == 0x3000 ? 32 : u-0xfee0);
        }
        break;
    case A::Upper: text = text.toUpper(); break;
    case A::Lower: text = text.toLower(); break;
    case A::Entities: text = text.toHtmlEscaped().replace('\'',"&apos;"); break;
    case A::Unentities: case A::Unescape: text = decodeEscapes(text,action==A::Unentities,valid); break;
    case A::Escape:
        for (auto ch : text) {
            if (stop) return {};
            if (ch == '\\') r.bytes += "\\\\";
            else if (ch.unicode() < 128) r.bytes += char(ch.unicode());
            else r.bytes += "\\u" + QByteArray::number(ch.unicode(),16).rightJustified(4,'0');
        }
        return r;
    case A::Base64: r.bytes = input.toBase64(); return r;
    case A::Url: r.bytes = input.toPercentEncoding(); return r;
    case A::Unurl:
    case A::Unbase64: {
        if (action == A::Unurl) {
            valid = !text.contains(QRegularExpression("%(?![0-9a-fA-F]{2})"));
            r.bytes = QByteArray::fromPercentEncoding(input);
        } else {
            const auto decoded = QByteArray::fromBase64Encoding(input,QByteArray::AbortOnBase64DecodingErrors);
            valid = bool(decoded);
            r.bytes = decoded.decoded;
        }
        if (!valid || r.bytes.contains('\0') || !r.bytes.isValidUtf8())
            r.error = QStringLiteral("编码无效或解码结果不是 UTF-8 文本，原文未修改。");
        return r;
    }
    case A::Validate: {
        qsizetype suspicious = 0;
        for (auto ch : text)
            if (ch == QChar::ReplacementCharacter || (ch.category() == QChar::Other_Control && !ch.isSpace())) ++suspicious;
        r.report = QStringLiteral("UTF-8 有效，可疑控制字符或替换字符共 %1 个。").arg(suspicious);
        return r;
    }
    case A::Statistics: {
        QTextBoundaryFinder finder(QTextBoundaryFinder::Word, text);
        qint64 words = 0;
        do {
            if (finder.boundaryReasons() & QTextBoundaryFinder::StartOfItem) ++words;
        } while (!stop && finder.toNextBoundary() >= 0);
        r.report = QStringLiteral("字词数  %1\n字符数（字素簇）  %2\n字节数（UTF-8）  %3\n行数  %4")
            .arg(words).arg(GraphemeUtils::countGraphemes(input,stop)).arg(input.size())
            .arg(input.count('\n') + input.count('\r') - input.count("\r\n") + 1);
        return r;
    }
    case A::Spell: return spelling(text,parameter,stop);
    default: r.error = QStringLiteral("未识别的文本操作。"); return r;
    }
    if (!valid) r.error = QStringLiteral("转义序列或 Unicode 码位无效，已取消。");
    else r.bytes = text.toUtf8();
    return r;
}
} // namespace litetext
