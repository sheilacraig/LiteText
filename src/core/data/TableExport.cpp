#include "Table.h"
#include <QSet>
#include <cstring>
#include <numeric>

namespace litetext::data {
namespace {
using FieldSpan = QPair<qsizetype, qsizetype>;

QVector<FieldSpan> fieldSpans(QByteArrayView raw, char separator) {
    QVector<FieldSpan> spans;
    qsizetype start = 0;
    for (qsizetype i = 0; i <= raw.size(); ++i) {
        if (i < raw.size() && raw.at(i) == '"') {
            while (++i < raw.size() && raw.at(i) != '"') {
            }
            continue;
        }
        if (i == raw.size() || raw.at(i) == separator) {
            spans.append({start, i - start});
            start = i + 1;
        }
    }
    return spans;
}
} // namespace

bool Table::write(const Export& spec, const PagedFile::Sink& sink, const Stop& stop, const Table* right) const {
    if (stop || inconsistent || !unchanged() || (right && (right->inconsistent || !right->unchanged())))
        return false;
    QByteArray buffer;
    if (bom)
        buffer.append("\xef\xbb\xbf");
    auto flush = [&] {
        constexpr qsizetype chunk = 256 * 1024;
        for (qsizetype pos = 0; pos < buffer.size(); pos += chunk) {
            const auto length = std::min(chunk, buffer.size() - pos);
            if (stop || !sink(buffer.constData() + pos, int(length))) return false;
        }
        if (stop) return false;
        buffer.clear();
        return true;
    };
    // 限制分组及索引的常驻数据，同时计入空单元格和哈希节点的开销。
    constexpr qsizetype maxRowChars = maxRecordBytes / sizeof(QChar);
    qint64 budget = 128 * 1024 * 1024;
    auto account = [&](const QString& value, qsizetype extra = 0) {
        budget -= 128 + (value.size() + extra) * 2;
        return budget >= 0;
    };
    bool first = true;
    auto put = [&](const Row& fields) {
        if (stop || fields.isEmpty() || fields.size() > maxFields)
            return false;
        if (!first)
            buffer += eol;
        first = false;
        qsizetype remaining = maxRowChars;
        for (const auto& field : fields)
            if ((remaining -= field.size() + 1) < 0) return false;
        const auto encoded = encode(fields, spec.separator, spec.escapeFormulas);
        if (encoded.size() + eol.size() > maxRecordBytes || encoded.contains('\0')) return false;
        buffer += encoded;
        return buffer.size() < 256 * 1024 || flush();
    };
    const int a = spec.key, b = spec.other, v = spec.value;
    const auto op = spec.transform;
    auto valid = [&](int i) { return i >= 0 && i < header.size(); };
    if (!valid(a) || spec.columns.size() > maxFields)
        return false;
    for (int c : spec.columns)
        if (!valid(c))
            return false;
    if (op == Transform::Plain) {
        QVector<int> cols = spec.columns;
        if (cols.isEmpty()) {
            cols.reserve(header.size());
            for (int c = 0; c < header.size(); ++c) cols.append(c);
        }
        const bool preserveRaw = spec.separator == separator && !spec.escapeFormulas;
        bool identity = cols.size() == header.size();
        for (int i = 0; identity && i < cols.size(); ++i)
            identity = cols.at(i) == i;

        const int totalRows = 1 + order.size();
        int outputRow = 0;
        auto appendRow = [&](QByteArrayView bytes, int id) -> bool {
            QByteArray ending = rowEnding(id);
            if (bytes.size() + ending.size() > maxRecordBytes ||
                (!bytes.isEmpty() && std::memchr(bytes.data(), '\0', size_t(bytes.size()))))
                return false;
            if (outputRow == totalRows - 1) {
                if (!trailing) ending.clear();
                else if (ending.isEmpty()) ending = eol;
            } else if (ending.isEmpty()) {
                ending = eol;
            }
            ++outputRow;
            if (!bytes.isEmpty()) buffer.append(bytes.data(), bytes.size());
            buffer += ending;
            return buffer.size() < 256 * 1024 || flush();
        };
        auto emitRow = [&](int id, bool headerRow) -> bool {
            const QByteArrayView raw = record(id);
            bool editedRow = false;
            if (!headerRow) {
                for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
                    if (it.value().contains(id)) {
                        editedRow = true;
                        break;
                    }
                }
            }
            if (preserveRaw && identity && !editedRow) return appendRow(raw, id);
            if (preserveRaw) {
                const auto spans = fieldSpans(raw, separator);
                QByteArray out;
                out.reserve(raw.size());
                bool first = true;
                for (int c : cols) {
                    if (!first) out.append(spec.separator);
                    first = false;
                    const QString* edited = nullptr;
                    if (!headerRow) {
                        const auto column = changes.constFind(c);
                        if (column != changes.cend()) {
                            const auto value = column->constFind(id);
                            if (value != column->cend()) edited = &value.value();
                        }
                    }
                    if (edited) {
                        out += encodeField(*edited, spec.separator, spec.escapeFormulas);
                    } else if (c >= 0 && c < spans.size()) {
                        const auto span = spans.at(c);
                        if (span.second > 0)
                            out.append(raw.data() + span.first, span.second);
                    }
                }
                return appendRow(QByteArrayView(out), id);
            }
            auto values = row(id);
            Row picked;
            picked.reserve(cols.size());
            for (int c : cols) picked.append(c >= 0 && c < values.size() ? values.at(c) : QString());
            const QByteArray encoded = encode(picked, spec.separator, spec.escapeFormulas);
            return appendRow(QByteArrayView(encoded), id);
        };
        if (!emitRow(0, true)) return false;
        for (int id : order) {
            if (stop) return false;
            if (!emitRow(id, false)) return false;
        }
        return flush() && unchanged() && (!right || right->unchanged());
    }
    if (op == Transform::Transpose) {
        if (order.size() >= maxFields) return false;
        for (int c = 0; c < header.size(); ++c) {
            Row fields{header[c]};
            qsizetype remaining = maxRowChars - header[c].size() - 1;
            for (int id : order) {
                if (stop) return false;
                const auto value = cell(id, c);
                if ((remaining -= value.size() + 1) < 0) return false;
                fields.append(value);
            }
            if (!put(fields)) return false;
        }
    } else if (op == Transform::Unpivot) {
        if (!put({header[a], "字段", "值"}))
            return false;
        for (int id : order) {
            auto r = row(id);
            for (int c = 0; c < header.size(); ++c)
                if (c != a && !put({r.value(a), header[c], r.value(c)}))
                    return false;
        }
    } else if (op == Transform::Pivot) {
        if (!valid(b) || !valid(v))
            return false;
        QHash<QString, QHash<QString, QStringList>> groups;
        QStringList keys, cols;
        QSet<QString> seen;
        for (int id : order) {
            if (stop)
                return false;
            auto r = row(id);
            const auto key = r.value(a), attr = r.value(b);
            if (!account(key) || !account(attr) || !account(r.value(v), spec.argument.size())) return false;
            if (!groups.contains(key))
                keys << key;
            if (!seen.contains(attr)) {
                cols << attr;
                seen.insert(attr);
            }
            groups[key][attr] << r.value(v);
        }
        if (cols.size() >= maxFields || keys.size() > 50'000'000 / std::max<qsizetype>(1, cols.size())) return false;
        if (!put(Row{header[a]} + cols))
            return false;
        for (auto& key : keys) {
            Row r{key};
            const auto& group = groups[key];
            for (auto& col : cols)
                r << group.value(col).join(spec.argument);
            if (!put(r))
                return false;
        }
    } else if (op == Transform::Combine) {
        QHash<QString, Row> groups;
        QStringList keys;
        for (int id : order) {
            if (stop)
                return false;
            auto r = row(id);
            for (const auto& field : std::as_const(r))
                if (!account(field, spec.argument.size())) return false;
            auto key = r.value(a);
            if (!groups.contains(key)) {
                keys << key;
                groups.insert(key, r);
                continue;
            }
            auto& dest = groups[key];
            const int oldDestSize = int(dest.size());
            if (dest.size() < r.size())
                dest.resize(r.size());
            for (int i = 0; i < r.size(); ++i)
                if (i != a) {
                    if (i < oldDestSize)
                        dest[i] += spec.argument + r[i];
                    else
                        dest[i] = r[i];
                }
        }
        if (!put(header))
            return false;
        for (const auto& key : keys)
            if (!put(groups[key]))
                return false;
    } else if (op == Transform::Join) {
        if (!right || b < 0 || b >= right->header.size() || header.size() + right->header.size() > maxFields)
            return false;
        QHash<QString, QVector<int>> lookup;
        for (int id : right->order) {
            if (stop)
                return false;
            const auto key = right->cell(id, b);
            if (!account(key)) return false;
            lookup[key].append(id);
        }
        if (!put(header + right->header))
            return false;
        for (int id : order) {
            auto left = row(id);
            auto ids = lookup.value(left.value(a));
            if (ids.isEmpty() && !put(left + Row(right->header.size())))
                return false;
            for (int rid : ids)
                if (!put(left + right->row(rid)))
                    return false;
        }
    } else {
        int width = 1;
        if (op == Transform::Split) {
            if (spec.argument.isEmpty())
                return false;
            for (int id : order) {
                if (stop)
                    return false;
                const auto value = cell(id, a);
                int parts = 1;
                for (qsizetype pos = 0; (pos = value.indexOf(spec.argument, pos)) >= 0; pos += spec.argument.size()) {
                    ++parts;
                    if (stop || parts > maxFields - header.size() + 1 ||
                        parts > maxRowChars / (header[a].size() + 6)) return false;
                }
                width = std::max(width, parts);
            }
        }
        if (op == Transform::Merge && (!valid(b) || b == a))
            return false;
        auto convert = [&](Row r, bool heading) {
            if (op == Transform::Merge) {
                r[a] += spec.argument + r[b];
                r.removeAt(b);
            } else if (op == Transform::Split) {
                auto parts = heading ? QStringList{} : r[a].split(spec.argument);
                Row split;
                split.reserve(r.size() - 1 + width);
                for (int i = 0; i < a; ++i) split.append(r.at(i));
                for (int i = 0; i < width; ++i)
                    split.append(heading ? header[a] + QString::number(i + 1) : parts.value(i));
                for (int i = a + 1; i < r.size(); ++i) split.append(r.at(i));
                r = std::move(split);
            } else if (!spec.columns.isEmpty()) {
                Row picked;
                for (int c : spec.columns)
                    picked << r.value(c);
                r = std::move(picked);
            }
            return put(r);
        };
        if (!convert(header, true))
            return false;
        for (int id : order)
            if (!convert(row(id), false))
                return false;
    }
    if (trailing)
        buffer += eol;
    return flush() && unchanged() && (!right || right->unchanged());
}
} // namespace litetext::data
