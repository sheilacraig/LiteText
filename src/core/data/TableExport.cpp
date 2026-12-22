#include "Table.h"
#include <QSet>
#include <numeric>

namespace litetext::data {
bool Table::write(const Export& spec, const PagedFile::Sink& sink, const Stop& stop, const Table* right) const {
    if (stop || inconsistent || !unchanged() || (right && (right->inconsistent || !right->unchanged())))
        return false;
    QByteArray buffer;
    if (bom)
        buffer.append("\xef\xbb\xbf");
    auto flush = [&] {
        if (stop || (!buffer.isEmpty() && !sink(buffer.constData(), int(buffer.size()))))
            return false;
        buffer.clear();
        return true;
    };
    bool first = true;
    auto put = [&](const Row& fields) {
        if (stop)
            return false;
        if (!first)
            buffer += eol;
        first = false;
        buffer += encode(fields, spec.separator);
        return buffer.size() < 256 * 1024 || flush();
    };
    const int a = spec.key, b = spec.other, v = spec.value;
    const auto op = spec.transform;
    auto valid = [&](int i) { return i >= 0 && i < header.size(); };
    if (!valid(a))
        return false;
    for (int c : spec.columns)
        if (!valid(c))
            return false;
    if (op == Transform::Transpose) {
        for (int c = 0; c < header.size(); ++c) {
            Row line{header[c]};
            for (int id : order) {
                if (stop)
                    return false;
                line << cell(id, c);
            }
            if (!put(line))
                return false;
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
            if (!groups.contains(key))
                keys << key;
            if (!seen.contains(attr)) {
                cols << attr;
                seen.insert(attr);
            }
            groups[key][attr] << r.value(v);
        }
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
        if (!right || b < 0 || b >= right->header.size())
            return false;
        QHash<QString, QVector<int>> lookup;
        for (int id : right->order) {
            if (stop)
                return false;
            lookup[right->cell(id, b)].append(id);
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
                width = std::max(width, 1 + int(cell(id, a).count(spec.argument)));
            }
        }
        if (op == Transform::Merge && (!valid(b) || b == a))
            return false;
        auto convert = [&](Row r, bool heading) {
            if (op == Transform::Merge) {
                r[a] += spec.argument + r[b];
                r.removeAt(b);
            } else if (op == Transform::Split) {
                auto parts = r.takeAt(a).split(spec.argument);
                for (int i = 0; i < width; ++i)
                    r.insert(a + i, heading ? header[a] + QString::number(i + 1) : parts.value(i));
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
