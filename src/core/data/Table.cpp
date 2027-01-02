#include "Table.h"
#include "core/text/DecimalKey.h"
#include <QTextBoundaryFinder>
#include "core/io/Utf8Validator.h"
#include "core/text/GraphemeUtils.h"
#include <QDateTime>
#include <QRandomGenerator>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <stdexcept>

namespace litetext::data {
bool Table::open(const QString& path, char sep, const Stop& stop, std::function<void(Table)> preview) {
    *this = Table{};
    disk = PagedFile::open(path);
    if (!disk.source.exists) {
        error = "无法打开表格";
        return false;
    }
    separator = sep;
    bom = disk.bom;
    length = disk.size;
    try {
        return scan(stop, 256 * 1024, preview);
    } catch (const std::runtime_error& e) {
        error = QString::fromUtf8(e.what());
        return false;
    }
}
bool Table::parse(QByteArray bytes, char sep, const Stop& stop, int chunkSize) {
    *this = Table{};
    if (bytes.startsWith("\xef\xbb\xbf")) {
        bom = true;
        bytes.remove(0, 3);
    }
    memory = std::move(bytes);
    separator = sep;
    length = memory.size();
    return scan(stop, std::max(1, chunkSize), {});
}
bool Table::scan(const Stop& stop, int chunkSize, const std::function<void(Table)>& preview) {
    // 只有引号外的行结束符会关闭记录。跨块保留转义、CRLF 和 UTF-8 解码状态。
    enum State { Start, Text, Quoted, AfterQuote };
    State state = Start;
    qint64 pos = 0, begin = 0;
    int fields = 1, width = 0;
    bool cr = false, seenEol = false;
    Utf8StreamValidator validator;
    auto endRow = [&](qint64 end, quint8 ending) {
        // 记录按行解码，先检查原始长度和字段数，避免单行耗尽内存。
        if (end - begin > maxRecordBytes) {
            error = "单条表格记录超过 64 MiB，请缩小记录再打开";
            return false;
        }
        if (offsets.size() >= INT_MAX) {
            error = "记录超出可寻址范围";
            return false;
        }
        if (offsets.size() % 256 == 0)
            bases.append(begin);
        if (begin - bases.last() > UINT32_MAX) {
            error = "记录块超过 4 GiB";
            return false;
        }
        offsets.append(quint32(begin - bases.last()));
        rowEndings.append(ending);
        if (!width)
            width = fields;
        if (fields != width)
            ++inconsistent;
        state = Start;
        fields = 1;
        begin = end;
        if (preview && rows() == 129) {
            Table page = *this;
            page.length = end;
            page.header = page.row(0);
            page.resetRows();
            preview(std::move(page));
        }
        return true;
    };
    auto feed = [&](const char* bytes, int n) {
        if (stop)
            return false;
        if (!validator.feed(reinterpret_cast<const uint8_t*>(bytes), n, pos)) {
            error = "表格需要有效的 UTF-8 编码";
            return false;
        }
        for (int i = 0; i < n; ++i, ++pos) {
            const char c = bytes[i];
            if (!c) {
                error = "表格中包含空字节";
                return false;
            }
            if (cr) {
                cr = false;
                if (c == '\n') {
                    if (rows() == 1)
                        eol = "\r\n";
                    if (!rowEndings.isEmpty() && rowEndings.last() == EndingCr)
                        rowEndings.last() = EndingCrLf;
                    ++begin;
                    continue;
                }
            }
            if (state == Quoted) {
                if (c == '"')
                    state = AfterQuote;
                continue;
            }
            if (c == '"') {
                if (state == Text) {
                    error = "非引号字段内出现双引号";
                    return false;
                }
                state = Quoted;
            } else if (c == separator) {
                state = Start;
                if (++fields > maxFields) {
                    error = "单条表格记录超过 65536 列";
                    return false;
                }
            } else if (c == '\r' || c == '\n') {
                if (!seenEol) {
                    eol = QByteArray(1, c);
                    seenEol = true;
                }
                cr = c == '\r';
                if (!endRow(pos + 1, cr ? EndingCr : EndingLf))
                    return false;
            } else if (state == AfterQuote) {
                error = "结束引号后有非法字符";
                return false;
            } else
                state = Text;
        }
        return true;
    };
    bool ok = true;
    if (!disk.path.isEmpty())
        ok = disk.stream(0, length, feed);
    else
        while (pos < length && ok)
            ok = feed(memory.constData() + pos, int(std::min<qint64>(chunkSize, length - pos)));
    if (stop) {
        error = "已取消";
        return false;
    }
    if (!ok || !validator.finish(pos) || state == Quoted) {
        if (error.isEmpty())
            error = state == Quoted ? "引号未闭合" : "文件已更改、读取失败或编码无效";
        error += QString("（记录 %1，字节 %2）").arg(rows() + 1).arg(pos);
        return false;
    }
    trailing = begin == length;
    if (!trailing && !endRow(length, EndingNone))
        return false;
    if (!rows()) {
        error = "空文件没有表头";
        return false;
    }
    header = row(0);
    resetRows();
    return true;
}
void Table::resetRows() {
    order.resize(std::max(0, rows() - 1));
    std::iota(order.begin(), order.end(), 1);
}
QByteArrayView Table::record(int id) const {
    const auto start = position(id), end = id + 1 < rows() ? position(id + 1) : length;
    QByteArrayView raw;
    if (disk.path.isEmpty())
        raw = QByteArrayView(memory).sliced(start, end - start);
    else {
        if (cacheStart < 0 || start < cacheStart || end > cacheStart + cache.size()) {
            // 对齐到半个缓存窗口，向前和向后滚动都能复用读入的内容。
            constexpr qint64 page = 256 * 1024;
            const auto base = start - start % page;
            auto data = disk.read(base, std::min(length - base, std::max<qint64>(end - base, 2 * page)));
            if (data.size() < end - base)
                throw std::runtime_error("表格源文件已变化或无法读取");
            cache = std::move(data);
            cacheStart = base;
        }
        raw = QByteArrayView(cache).sliced(start - cacheStart, end - start);
    }
    if (raw.endsWith('\n'))
        raw.chop(1);
    if (raw.endsWith('\r'))
        raw.chop(1);
    return raw;
}
QByteArray Table::rowEnding(int id) const {
    if (id < 0 || id >= rowEndings.size()) return {};
    switch (rowEndings.at(id)) {
    case EndingLf: return QByteArray("\n");
    case EndingCr: return QByteArray("\r");
    case EndingCrLf: return QByteArray("\r\n");
    default: return {};
    }
}
QByteArray Table::field(QByteArrayView raw, char sep, int target, Row* all) {
    qsizetype start = 0;
    int col = 0;
    for (qsizetype i = 0; i <= raw.size(); ++i) {
        if (i < raw.size() && raw[i] == '"') {
            while (++i < raw.size() && raw[i] != '"') {
            }
            continue;
        }
        if (i == raw.size() || raw[i] == sep) {
            if (all || col == target) {
                auto value = raw.sliced(start, i - start);
                const bool quoted = value.startsWith('"');
                if (quoted)
                    value = value.sliced(1, value.size() - 2);
                QByteArray b = value.toByteArray();
                if (quoted)
                    b.replace("\"\"", "\"");
                if (!all)
                    return b;
                all->append(QString::fromUtf8(b));
            }
            ++col;
            start = i + 1;
        }
    }
    return {};
}
Row Table::row(int id) const {
    Row out;
    field(record(id), separator, -1, &out);
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        auto value = it.value().constFind(id);
        if (value != it.value().cend()) {
            while (out.size() <= it.key())
                out.append(QString());
            out[it.key()] = value.value();
        }
    }
    return out;
}
QString Table::cell(int id, int col) const {
    auto edited = changes.constFind(col);
    if (edited != changes.cend() && edited->contains(id))
        return edited->value(id);
    return QString::fromUtf8(field(record(id), separator, col, nullptr));
}
bool Table::edit(int id, int col, const QString& text) {
    if (id <= 0 || id >= rows() || col < 0 || col >= header.size()) return false;
    changes[col].insert(id, text);
    return true;
}
bool Table::filter(int col, const QRegularExpression& re, bool exclude, const Stop& stop) {
    if (!re.isValid()) {
        error = re.errorString();
        return false;
    }
    QVector<bool> selected(rows());
    for (auto id : order)
        selected[id] = true;
    for (int id = 1; id < rows(); ++id) {
        if (stop)
            return false;
        if (selected[id]) {
            const auto match = re.match(cell(id, col));
            if (!match.isValid()) {
                error = QStringLiteral("正则匹配中止，请简化筛选表达式");
                return false;
            }
            selected[id] = match.hasMatch() != exclude;
        }
    }
    order.removeIf([&](int id) { return !selected[id]; });
    return true;
}
static double ipKey(const QString& text) {
    const auto parts = text.split('.');
    if (parts.size() != 4)
        return -1;
    double n = 0;
    for (auto p : parts) {
        bool ok;
        if (p.isEmpty() || p.size() > 3 || std::any_of(p.cbegin(), p.cend(), [](QChar c) {
                return c < '0' || c > '9';
            })) return -1;
        auto x = p.toUInt(&ok);
        if (!ok || x > 255)
            return -1;
        n = n * 256 + x;
    }
    return n;
}
bool Table::sort(int col, Sort mode, bool desc, const QString& format, const Stop& stop) {
    QVector<double> key(rows());
    QHash<int, DecimalKey> numericKeys;
    QVector<bool> numericKeyValid(rows());
    QVector<QString> labels;
    QHash<QString, int> frequency;
    if (mode == Sort::Frequency || mode == Sort::Text)
        labels.resize(rows());
    // 顺序生成排序键，避免在比较函数里随机读盘。
    QVector<bool> used(rows());
    for (int id : order)
        used[id] = true;
    int validDates = 0;
    lastSortInvalid = 0;
    for (int id = 1; id < rows(); ++id) {
        if (stop)
            return false;
        if (!used[id])
            continue;
        if (mode == Sort::Random) {
            key[id] = QRandomGenerator::global()->generate();
            continue;
        }
        if (mode == Sort::Length) {
            key[id] = row(id).join(separator).size();
            continue;
        }
        auto value = cell(id, col);
        if (mode == Sort::Numeric) {
            bool ok;
            auto n = value.toDouble(&ok);
            if (ok && std::isfinite(n)) {
                DecimalKey exact = parseDecimalKey(value);
                if (!exact.valid) exact = parseDecimalKey(QString::number(n, 'g', 17));
                if (exact.valid) {
                    key[id] = n;
                    numericKeys.insert(id, exact);
                    numericKeyValid[id] = true;
                    continue;
                }
            }
            ++lastSortInvalid;
            key[id] = -INFINITY;
        } else if (mode == Sort::IP) {
            key[id] = ipKey(value);
            if (key[id] < 0) ++lastSortInvalid;
        } else if (mode == Sort::Date) {
            const auto dt = QDateTime::fromString(value, format);
            if (dt.isValid()) {
                ++validDates;
                key[id] = double(dt.toMSecsSinceEpoch());
            } else {
                ++lastSortInvalid;
                key[id] = -INFINITY;
            }
        } else {
            labels[id] = value;
            if (mode == Sort::Frequency)
                ++frequency[value];
        }
    }
    if (mode == Sort::Date && !order.isEmpty() && validDates == 0) {
        error = QStringLiteral("日期格式「%1」未能解析任何行，未进行排序。").arg(format);
        return false;
    }
    if (mode == Sort::Frequency)
        for (int id : order)
            key[id] = frequency.value(labels[id]);
    auto sorted = order;
    struct Cancelled {};
    try {
        std::stable_sort(sorted.begin(), sorted.end(), [&](int i, int j) {
            if (stop.load(std::memory_order_relaxed))
                throw Cancelled{};
            if (desc)
                std::swap(i, j);
            if (mode == Sort::Numeric) {
                const bool vi = numericKeyValid.at(i), vj = numericKeyValid.at(j);
                if (vi != vj) return !vi;
                if (!vi) return false;
                const int cmp = numericKeys.value(i).compare(numericKeys.value(j));
                if (cmp != 0) return cmp < 0;
                return key[i] < key[j];
            }
            return mode == Sort::Text ? labels[i] < labels[j] : key[i] < key[j];
        });
    } catch (Cancelled&) {
        return false;
    }
    order.swap(sorted);
    return true;
}
QString Table::infer(const QString& source, const QString& sample) {
    if (source.isEmpty())
        return {};
    if (sample == source.toUpper() && sample != source)
        return "{upper}";
    if (sample == source.toLower() && sample != source)
        return "{lower}";
    int p = sample.indexOf(source);
    if (p >= 0)
        return sample.left(p) + "{value}" + sample.mid(p + source.size());
    if (!sample.isEmpty() && source.startsWith(sample))
        return "{left:" + QString::number(GraphemeUtils::countGraphemes(sample)) + "}";
    if (!sample.isEmpty() && source.endsWith(sample))
        return "{right:" + QString::number(GraphemeUtils::countGraphemes(sample)) + "}";
    return {};
}
bool Table::fill(int col, int first, int count, const QString& pattern, qint64 start, qint64 step, const Stop& stop) {
    if (first < 0 || count < 0 || first > order.size() - count || col < 0 || col >= header.size())
        return false;
    auto edited = changes.value(col);
    static const QRegularExpression token(R"(\{(value|upper|lower|n|left:\d+|right:\d+|\d+)\})");
    for (int i = 0; i < count; ++i) {
        if (stop)
            return false;
        int id = order[first + i];
        QString out;
        qsizetype last = 0;
        auto matches = token.globalMatch(pattern);
        while (matches.hasNext()) {
            auto m = matches.next();
            auto key = m.captured(1);
            out += pattern.mid(last, m.capturedStart() - last);
            last = m.capturedEnd();
            if (key == "n")
                out += QString::number(start);
            else if (key[0].isDigit()) {
                bool ok = false;
                const int c = key.toInt(&ok);
                if (!ok || c < 1 || c > header.size()) {
                    error = "引用列越界";
                    return false;
                }
                out += cell(id, c - 1);
            } else {
                auto v = cell(id, col);
                if (key == "upper")
                    v = v.toUpper();
                if (key == "lower")
                    v = v.toLower();
                if (key.startsWith("left:") || key.startsWith("right:")) {
                    const bool left = key.startsWith("left:");
                    bool ok = false;
                    const int length = key.mid(left ? 5 : 6).toInt(&ok);
                    if (!ok) { error = "截取长度超出范围"; return false; }
                    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, v);
                    if (!left) finder.toEnd();
                    qsizetype pos = finder.position();
                    for (int n = 0; n < length; ++n) {
                        if (stop) return false;
                        const auto next = left ? finder.toNextBoundary() : finder.toPreviousBoundary();
                        if (next < 0) break;
                        pos = next;
                    }
                    v = left ? v.left(pos) : v.mid(pos);
                }
                out += v;
            }
        }
        out += pattern.mid(last);
        if (!out.isValidUtf16()) {
            error = "填充会截断字符";
            return false;
        }
        edited.insert(id, out);
        if (i + 1 < count && ((step > 0 && start > LLONG_MAX - step) || (step < 0 && start < LLONG_MIN - step))) {
            error = "编号溢出";
            return false;
        }
        if (i + 1 < count)
            start += step;
    }
    changes.insert(col, edited);
    return true;
}
QByteArray Table::encodeField(const QString& value, char sep, bool escapeFormulas) {
    auto b = value.toUtf8();
    if (escapeFormulas && !value.isEmpty()) {
        const auto trimmed = QStringView(value).trimmed();
        if (QStringView(u"\t\r\n").contains(value.front()) ||
            (!trimmed.isEmpty() && QStringView(u"=+-@＝＋－＠").contains(trimmed.front())))
            b.prepend('\'');
    }
    if (b.contains(sep) || b.contains('"') || b.contains('\n') || b.contains('\r'))
        return '"' + b.replace("\"", "\"\"") + '"';
    return b;
}
QByteArray Table::encode(const Row& row, char sep, bool escapeFormulas) {
    if (row.size() == 1 && row.first().isEmpty())
        return "\"\"";
    QByteArray bytes;
    bool first = true;
    for (const auto& value : row) {
        if (!first)
            bytes += sep;
        first = false;
        bytes += encodeField(value, sep, escapeFormulas);
    }
    return bytes;
}
} // namespace litetext::data
