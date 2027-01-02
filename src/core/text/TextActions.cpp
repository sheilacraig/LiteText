#include "TextActions.h"
#include "GraphemeUtils.h"
#include "core/document/FileMetadata.h"
#include <QHash>
#include <QSet>
#include <QUrl>
#include <QRegularExpression>
#ifdef Q_OS_WIN
#include <windows.h>
#include <QScopeGuard>
#else
#include <QLibrary>
#endif
#include <QFileInfo>
#include <QDir>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <bit>
#include <vector>
#include <memory>

namespace litetext {
namespace {
using A = TextAction;
struct Cancelled {};

TextResult cancelledResult() {
    return {{}, QStringLiteral("已取消"), {}, 0};
}

TextResult clean(const QByteArray& input, A action, const QString& parameter, const std::atomic<bool>& stop) {
    TextResult r;
    const QByteArrayView bytes(input);
    const auto query = parameter.toUtf8();
    // 普通过滤直接输出。排序只存正文视图，行尾仍按原始位置读取。
    constexpr size_t maxSortLines = 64 * 1024 * 1024 / sizeof(QByteArrayView);
    constexpr qsizetype maxDistinctLines = 1024 * 1024;
    std::vector<QByteArrayView> lines;
    QHash<QByteArrayView, int> counts;
    const bool sort = action == A::Asc || action == A::Desc;
    const bool frequency = action == A::Unique || action == A::Duplicate || action == A::Dedupe;
    auto readLine = [&](qsizetype& i, QByteArrayView& ending) {
        const auto start = i;
        while (i < bytes.size() && bytes[i] != '\r' && bytes[i] != '\n') {
            if ((i & 65535) == 0 && stop) break;
            ++i;
        }
        const auto text = bytes.sliced(start,i-start);
        const auto end = i;
        if (i < bytes.size() && bytes[i] == '\r') ++i;
        if (i < bytes.size() && bytes[i] == '\n') ++i;
        ending = bytes.sliced(end,i-end);
        return text;
    };
    QByteArrayView ending;
    if (sort || frequency) {
        for (qsizetype i = 0; i < bytes.size();) {
            if (stop) return cancelledResult();
            const auto text = readLine(i, ending);
            if (stop) return cancelledResult();
            if (sort) {
                if (lines.size() >= maxSortLines)
                    return {{}, QStringLiteral("排序行数过多，请缩小选区或使用大文件排序。"), {}, 0};
                lines.push_back(text);
            } else {
                if (counts.size() >= maxDistinctLines && !counts.contains(text))
                    return {{}, QStringLiteral("不同文本行过多，请缩小选区或使用大文件去重。"), {}, 0};
                ++counts[text];
            }
        }
    }
    if (sort) {
        try {
            std::sort(lines.begin(), lines.end(), [&](auto a, auto b) {
                if (stop.load(std::memory_order_relaxed)) throw Cancelled{};
                return action == A::Asc ? a < b : b < a;
            });
        } catch (const Cancelled&) { return cancelledResult(); }
    }
    const auto crlf = QByteArrayView("\r\n"), lf = QByteArrayView("\n"), cr = QByteArrayView("\r");
    const bool eol = action == A::CrLf || action == A::Lf || action == A::Cr;
    auto converted = action == A::CrLf ? crlf : action == A::Cr ? cr : lf;
    QByteArrayView separator;
    QByteArrayView lastKeptEnding;
    r.bytes.reserve(input.size());
    bool kept = false;
    size_t sortedIndex = 0;
    for (qsizetype i = 0; i < bytes.size();) {
        if (stop) return cancelledResult();
        auto line = readLine(i, ending);
        if (stop) return cancelledResult();
        if (sort) line = lines[sortedIndex++];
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
        auto keptEnding = ending;
        if (kept) {
            if (separator == cr && line.isEmpty() && !eol && keptEnding == lf) {
                keptEnding = crlf;
            }
            r.bytes.append(separator);
        }
        kept = true;
        if (action == A::TrimStart || action == A::TrimEnd || action == A::Trim) {
            const auto value = QString::fromUtf8(line);
            qsizetype a = 0, b = value.size();
            if (action != A::TrimEnd) while (a < b && value[a].isSpace()) ++a;
            if (action != A::TrimStart) while (b > a && value[b-1].isSpace()) --b;
            r.bytes += value.mid(a,b-a).toUtf8();
            if (a || b != value.size()) ++r.affected;
        } else r.bytes.append(line);
        lastKeptEnding = keptEnding;
        separator = eol ? converted : keptEnding;
        if (eol && !ending.isEmpty() && ending != converted) ++r.affected;
    }
    if (kept && !lastKeptEnding.isEmpty()) r.bytes.append(eol ? converted : lastKeptEnding);
    return r;
}

TextResult spelling(const QString& text, const QString& directory, const std::atomic<bool>& stop) {
    TextResult r;
    QDir dir(directory);
    const auto dll = dir.absoluteFilePath("libhunspell.dll");
    const auto aff = dir.absoluteFilePath("Dictionaries/en_US.aff");
    const auto dic = dir.absoluteFilePath("Dictionaries/en_US.dic");
    const auto available = [](const QString& path) {
        const QFileInfo info(path);
        return info.isFile() && info.isReadable();
    };
    const auto missing = QStringLiteral("找不到 Hunspell 或 en_US 词典，请指定含 libhunspell.dll 和 Dictionaries 的可信目录。");
    if (directory.trimmed().isEmpty() || !available(aff) || !available(dic) || !available(dll)) {
        r.error = missing;
        return r;
    }
#ifdef Q_OS_WIN
    const auto library = LoadLibraryExW(QDir::toNativeSeparators(dll).toStdWString().c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) { r.error = missing; return r; }
    const auto unload = qScopeGuard([library] { FreeLibrary(library); });
    auto resolve = [library](const char* name) { return GetProcAddress(library, name); };
    auto dictionaryPath = [](const QString& path) {
        // Hunspell 用扩展路径前缀识别 UTF-8，普通路径按系统代码页打开。
        auto native = QDir::toNativeSeparators(path);
        if (native.startsWith("\\\\?\\")) return native.toUtf8();
        const auto local = native.toLocal8Bit();
        if (local.size() < MAX_PATH && QString::fromLocal8Bit(local) == native) return local;
        if (native.startsWith("\\\\")) native = "\\\\?\\UNC\\" + native.mid(2);
        else native.prepend("\\\\?\\");
        return native.toUtf8();
    };
#else
    QLibrary library(dll);
    auto resolve = [&library](const char* name) { return library.resolve(name); };
    auto dictionaryPath = [](const QString& path) { return path.toUtf8(); };
#endif
    using Create = void* (*)(const char*,const char*);
    using Destroy = void (*)(void*);
    using Spell = int (*)(void*,const char*);
    const auto create = std::bit_cast<Create>(resolve("Hunspell_create"));
    const auto destroy = std::bit_cast<Destroy>(resolve("Hunspell_destroy"));
    const auto spell = std::bit_cast<Spell>(resolve("Hunspell_spell"));
    if (!create || !destroy || !spell) { r.error = missing; return r; }
    std::unique_ptr<void,Destroy> engine(create(dictionaryPath(aff).constData(), dictionaryPath(dic).constData()), destroy);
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
    if (stop) return cancelledResult();
    r.report = bad.isEmpty() ? QStringLiteral("未发现可疑英文拼写。") :
        QStringLiteral("可疑拼写（最多列出 200 个）\n") + bad.join("  ");
    return r;
}

QString decodeEscapes(const QString& input, bool html, bool& ok, const std::atomic<bool>& stop) {
    static const QRegularExpression entity(R"(&(amp|lt|gt|quot|apos|#x[0-9a-fA-F]+|#[0-9]+);)");
    static const QRegularExpression unicode(R"(\\(\\|u[0-9a-fA-F]{4}|U[0-9a-fA-F]{8}|u|U))");
    static const QHash<QString,QString> predefined{{"amp","&"},{"lt","<"},{"gt",">"},{"quot","\""},{"apos","'"},{"\\","\\"}};
    QString out;
    qsizetype pos = 0;
    auto it = (html ? entity : unicode).globalMatch(input);
    while (it.hasNext()) {
        if (stop) return {};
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
    if (stop) return cancelledResult();
    if (!input.isValidUtf8() || input.contains('\0')) {
        r.error = QStringLiteral("包含无效 UTF-8 或空字符，已停止。");
        return r;
    }
    if (action <= A::Cr) return clean(input,action,parameter,stop);
    if (action == A::Base64 || action == A::Url) {
        // Base64 的分块必须按完整三字节组对齐，百分号编码可直接逐字节处理。
        constexpr qsizetype chunkSize = 3 * 64 * 1024;
        for (qsizetype pos = 0; pos < input.size(); pos += chunkSize) {
            if (stop) return cancelledResult();
            const auto part = input.mid(pos, chunkSize);
            const auto encoded = action == A::Base64 ? part.toBase64() : part.toPercentEncoding();
            if (r.bytes.size() + encoded.size() > FileLimits::regularBytes)
                return {{}, QStringLiteral("编码结果超出常规文档容量，请缩小选区。"), {}, 0};
            r.bytes += encoded;
        }
        return stop ? cancelledResult() : r;
    }
    auto text = QString::fromUtf8(input);
    if (stop) return cancelledResult();
    bool valid = true;
    switch (action) {
    case A::NFC: text = text.normalized(QString::NormalizationForm_C); break;
    case A::NFD: text = text.normalized(QString::NormalizationForm_D); break;
    case A::NFKC: text = text.normalized(QString::NormalizationForm_KC); break;
    case A::NFKD: text = text.normalized(QString::NormalizationForm_KD); break;
    case A::Wide:
    case A::Narrow:
        for (auto& ch : text) {
            if (stop.load(std::memory_order_relaxed)) return cancelledResult();
            const int u = ch.unicode();
            if (action == A::Wide && u >= 32 && u <= 126) ch = QChar(u == 32 ? 0x3000 : u+0xfee0);
            if (action == A::Narrow && (u == 0x3000 || (u >= 0xff01 && u <= 0xff5e)))
                ch = QChar(u == 0x3000 ? 32 : u-0xfee0);
        }
        break;
    case A::Upper: text = text.toUpper(); break;
    case A::Lower: text = text.toLower(); break;
    case A::Entities:
        for (qsizetype pos = 0; pos < text.size();) {
            if (stop) return cancelledResult();
            auto n = std::min<qsizetype>(text.size() - pos, 64 * 1024);
            if (pos + n < text.size() && text.at(pos + n - 1).isHighSurrogate()) --n;
            r.bytes += text.mid(pos, n).toHtmlEscaped().replace('\'', "&apos;").toUtf8();
            if (r.bytes.size() > FileLimits::regularBytes)
                return {{}, QStringLiteral("转义结果超出常规文档容量，请缩小选区。"), {}, 0};
            pos += n;
        }
        return r;
    case A::Unentities: case A::Unescape: text = decodeEscapes(text,action==A::Unentities,valid,stop); break;
    case A::Escape:
        for (auto ch : text) {
            if (stop) return cancelledResult();
            if (ch == '\\') r.bytes += "\\\\";
            else if (ch.unicode() < 128) r.bytes += char(ch.unicode());
            else r.bytes += "\\u" + QByteArray::number(ch.unicode(),16).rightJustified(4,'0');
            if (r.bytes.size() > FileLimits::regularBytes)
                return {{}, QStringLiteral("转义结果超出常规文档容量，请缩小选区。"), {}, 0};
        }
        return r;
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
        if (stop) return cancelledResult();
        if (!valid || r.bytes.contains('\0') || !r.bytes.isValidUtf8())
            r.error = QStringLiteral("编码无效或解码结果不是 UTF-8 文本，原文未修改。");
        return r;
    }
    case A::Validate: {
        qsizetype suspicious = 0;
        for (auto ch : text) {
            if (stop.load(std::memory_order_relaxed)) return cancelledResult();
            if (ch == QChar::ReplacementCharacter || (ch.category() == QChar::Other_Control && !ch.isSpace())) ++suspicious;
        }
        r.report = QStringLiteral("UTF-8 有效，可疑控制字符或替换字符共 %1 个。").arg(suspicious);
        return r;
    }
    case A::Statistics: {
        qint64 words = 0;
        {
            QTextBoundaryFinder finder(QTextBoundaryFinder::Word, text);
            do {
                if (finder.boundaryReasons() & QTextBoundaryFinder::StartOfItem) ++words;
            } while (!stop && finder.toNextBoundary() >= 0);
        }
        const auto characters = GraphemeUtils::countGraphemes(text, stop);
        if (characters < 0) return cancelledResult();
        r.report = QStringLiteral("字词数  %1\n字符数（字素簇）  %2\n字节数（UTF-8）  %3\n行数  %4")
            .arg(words).arg(characters).arg(input.size())
            .arg(input.count('\n') + input.count('\r') - input.count("\r\n") + 1);
        return r;
    }
    case A::Spell: return spelling(text,parameter,stop);
    default: r.error = QStringLiteral("未识别的文本操作。"); return r;
    }
    if (stop) return cancelledResult();
    if (!valid) r.error = QStringLiteral("转义序列或 Unicode 码位无效，已取消。");
    else r.bytes = text.toUtf8();
    return stop ? cancelledResult() : r;
}
} // namespace litetext
