#include "Query.h"
#include "core/io/TextCodec.h"
#include "core/io/FileIO.h"
#include <QDirIterator>
#include "core/io/Utf8Validator.h"
#include <QFile>
#include <QStringDecoder>
#include <algorithm>
#include <numeric>
#include <future>

namespace litetext::data {
Source loadText(const QString& path, const std::atomic<bool>& stop) {
    // 小文件一次读完并严格校验。其他编码和可疑输入交给完整的编码检测流程。
    const auto meta = FileIO::queryDiskMeta(path);
    if (!stop && meta.exists && meta.fileSize <= 2 * 1024 * 1024) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            auto bytes = file.read(meta.fileSize + 1);
            if (bytes.size() == meta.fileSize && file.error() == QFile::NoError && !bytes.contains('\0') &&
                bytes.isValidUtf8()) {
                Source src;
                src.disk = meta;
                src.encoding.hasBom = bytes.startsWith("\xef\xbb\xbf");
                auto payload = QByteArrayView(bytes).sliced(src.encoding.hasBom ? 3 : 0);
                auto sample = payload.left(std::min<qsizetype>(payload.size(), 65536));
                auto controls =
                    std::count_if(sample.begin(), sample.end(), Utf8StreamValidator::isSuspiciousControlByte);
                if (controls > 4 && controls * 200 > sample.size())
                    src.error = "疑似二进制数据";
                else if (meta != FileIO::queryDiskMeta(path))
                    src.error = "读取时文件发生变化";
                else
                    src.text = QString::fromUtf8(payload);
                return src;
            }
        }
    }
    FileLimits limits;
    limits.maxFileBytes = FileLimits::regularBytes;
    auto pre = TextCodec::inspect(path, limits, &stop);
    Source src;
    src.disk = pre.diskMeta;
    src.encoding = pre.encoding;
    if (pre.error != OpenError::None || pre.paged) {
        src.error = pre.errorMessage.isEmpty() ? "无法作为普通文本读取" : pre.errorMessage;
        return src;
    }
    auto bytes = std::move(pre.initialUtf8);
    if (!pre.prepared && !FileIO::streamReadPayload(
                             path, src.encoding.hasBom,
                             [&](const char* b, int n) {
                                 bytes.append(b, n);
                                 return !stop;
                             },
                             &src.error, &stop)) {
        if (src.error.isEmpty())
            src.error = "读取失败";
        return src;
    }
    if (src.disk != FileIO::queryDiskMeta(path) || bytes.contains('\0'))
        src.error = "源文件变化或包含二进制数据";
    else
        src.text = QString::fromUtf8(bytes);
    return src;
}

Source loadMatchingLines(const QString& path, const QString& literal, qsizetype maxBytes, const std::atomic<bool>& stop) {
    Source result;
    const auto needle = literal.toUtf8();
    if (needle.isEmpty() || needle.size() > maxBytes) {
        result.error = QStringLiteral("检索词为空或超过发送上限");
        return result;
    }
    QByteArray output, pending;
    bool oversized = false;
    const auto consume = [&](QByteArrayView chunk) {
        pending.append(chunk.data(), chunk.size());
        qsizetype start = 0;
        for (qsizetype i = 0; i < pending.size(); ++i) {
            if (!(i & 65535) && stop) return false;
            if (pending.at(i) != '\r' && pending.at(i) != '\n') continue;
            if (pending.at(i) == '\r' && i + 1 == pending.size()) break;
            const auto body = QByteArrayView(pending).sliced(start, i - start);
            if (pending.at(i) == '\r' && pending.at(i + 1) == '\n') ++i;
            if (body.contains(needle)) {
                if (oversized || output.size() + i + 1 - start > maxBytes) return false;
                output.append(pending.constData() + start, i + 1 - start);
            }
            oversized = false;
            start = i + 1;
        }
        pending.remove(0, start);
        if (pending.size() > maxBytes) {
            if (pending.contains(needle)) return false;
            // 超长未命中行只留跨块匹配需要的后缀。
            oversized = true;
            pending = pending.right(std::max<qsizetype>(1, needle.size() - 1));
        }
        return true;
    };
    QString error;
    const bool ok = TextCodec::streamDecoded(path, stop, [&](QByteArrayView chunk) {
        if (consume(chunk)) return true;
        error = stop ? QStringLiteral("已取消") : QStringLiteral("匹配内容超过发送上限，请缩小检索范围");
        return false;
    }, error);
    if (!ok) result.error = error.isEmpty() ? QStringLiteral("读取失败") : error;
    else if (pending.contains(needle) && (oversized || output.size() + pending.size() > maxBytes))
        result.error = QStringLiteral("匹配内容超过发送上限，请缩小检索范围");
    else {
        if (pending.contains(needle)) output += pending;
        if (output.isEmpty()) result.error = QStringLiteral("没有匹配的文件内容");
        else {
            QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
            result.text = decode(output);
        }
    }
    return result;
}

bool streamReplacement(const QString& value, const QRegularExpressionMatch& match, QString& error,
                       const std::function<bool(QStringView)>& write) {
    for (int i = 0; i < value.size(); ++i) {
        QChar c = value[i];
        if ((c != '$' && c != '\\') || i + 1 == value.size()) {
            const auto start = i;
            while (i + 1 < value.size() && value[i + 1] != '$' && value[i + 1] != '\\') ++i;
            if (!write(QStringView(value).sliced(start, i + 1 - start))) return false;
            continue;
        }
        auto next = value[i + 1];
        if (next == c) {
            if (!write(QStringView(&c, 1))) return false;
            ++i;
            continue;
        }
        auto isAsciiDigit = [](QChar ch) { return ch >= QLatin1Char('0') && ch <= QLatin1Char('9'); };
        if (isAsciiDigit(next) || (c == '$' && next == '{')) {
            int index = -1;
            if (next == '{') {
                int end = value.indexOf('}', i + 2);
                if (end < 0) {
                    error = "捕获组缺少右花括号";
                    return {};
                }
                const auto name = value.mid(i + 2, end - i - 2);
                if (name.isEmpty()) {
                    error = "替换表达式引用了不存在的捕获组";
                    return {};
                }
                bool numeric = std::all_of(name.cbegin(), name.cend(), isAsciiDigit);
                if (numeric) {
                    index = name.toInt(&numeric);
                    if (!numeric)
                        index = -1;
                } else {
                    const auto groups = match.regularExpression().namedCaptureGroups();
                    index = groups.indexOf(name);
                    // 同名组可分布在互斥分支，只取实际参与匹配的组。
                    for (auto group = index; group >= 0; group = groups.indexOf(name, group + 1)) {
                        if (match.capturedStart(group) >= 0) {
                            index = int(group);
                            break;
                        }
                    }
                }
                i = end;
            } else {
                int start = i + 1;
                while (i + 1 < value.size() && isAsciiDigit(value[i + 1]))
                    ++i;
                bool ok = false;
                index = value.mid(start, i - start + 1).toInt(&ok);
                if (!ok)
                    index = -1;
            }
            if (index < 0 || index > match.regularExpression().captureCount()) {
                error = "替换表达式引用了不存在的捕获组";
                return {};
            }
            if (!write(match.capturedView(index))) return false;
        } else if (c == '\\' && QString("nrt").contains(next)) {
            c = next == 'n' ? '\n' : next == 'r' ? '\r' : '\t';
            if (!write(QStringView(&c, 1))) return false;
            ++i;
        } else if (!write(QStringView(&c, 1))) return false;
    }
    return true;
}

QString expandReplacement(const QString& value, const QRegularExpressionMatch& match, QString& error) {
    QString out;
    if (!streamReplacement(value, match, error, [&](QStringView part) {
        if (part.size() > FileLimits::regularBytes - out.size()) {
            error = QStringLiteral("单处替换内容过大");
            return false;
        }
        out += part;
        return true;
    })) return {};
    return out;
}

static QString normalizedLines(QString value) {
    return value.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace('\r', '\n');
}

bool compileFilter(const Query& query, CompiledFilter& out, QString& error) {
    out.clear();
    QRegularExpression::PatternOptions options =
        QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
    if (!query.sensitive)
        options |= QRegularExpression::CaseInsensitiveOption;
    static const QString special = QStringLiteral("\\^$.|?*+()[]{}");
    for (const auto& group : normalizedLines(query.pattern).split(QStringLiteral("\n\n"), Qt::SkipEmptyParts)) {
        QVector<FilterCondition> tests;
        for (const auto& condition : group.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            QRegularExpression re(condition, options);
            if (!re.isValid()) {
                error = QStringLiteral("正则位置 %1 · %2").arg(re.patternErrorOffset()).arg(re.errorString());
                return false;
            }
            const bool literal = query.sensitive && std::none_of(condition.cbegin(), condition.cend(),
                                                                 [](QChar c) { return special.contains(c); });
            tests.append(FilterCondition{std::move(re), literal ? condition : QString{}});
        }
        if (!tests.isEmpty())
            out.append(std::move(tests));
    }
    if (out.isEmpty()) {
        error = QStringLiteral("筛选条件为空");
        return false;
    }
    return true;
}

bool matchFilter(QStringView line, const CompiledFilter& levels, bool any, QString& error) {
    for (const auto& tests : levels) {
        auto matches = [&](const FilterCondition& condition) {
            if (!condition.literal.isEmpty())
                return line.contains(condition.literal);
            const auto match = condition.expression.matchView(line);
            if (!match.isValid()) error = QStringLiteral("正则匹配中止，请简化筛选表达式");
            return match.hasMatch();
        };
        if (!(any ? std::any_of(tests.cbegin(), tests.cend(), matches)
                  : std::all_of(tests.cbegin(), tests.cend(), matches)))
            return false;
    }
    return true;
}

// 第一列置零，计算关键词与行中任意子串的最小编辑距离。
using CodePoints = decltype(QString().toUcs4());
static bool nearMatch(QStringView line, const CodePoints& needle, int distance, const std::atomic<bool>& stop) {
    QVector<int> cost(needle.size() + 1);
    std::iota(cost.begin(), cost.end(), 0);
    if (cost.last() <= distance)
        return true;
    for (qsizetype i = 0; i < line.size(); ++i) {
        if (stop)
            return false;
        char32_t c = line[i].unicode();
        if (line[i].isHighSurrogate() && i + 1 < line.size() && line[i + 1].isLowSurrogate()) {
            c = QChar::surrogateToUcs4(line[i], line[i + 1]);
            ++i;
        }
        int diag = 0;
        for (int j = 1; j < cost.size(); ++j) {
            int old = cost[j];
            cost[j] = std::min({old + 1, cost[j - 1] + 1, diag + (needle[j - 1] != c)});
            diag = old;
        }
        if (cost.last() <= distance)
            return true;
    }
    return false;
}

static QString previewText(QStringView value) {
    auto n = std::min<qsizetype>(value.size(), 256);
    if (n && value[n - 1].isHighSurrogate()) --n;
    return value.left(n).toString();
}

static qint64 utf8Size(QStringView text) {
    qint64 bytes = 0;
    for (auto c : text)
        bytes += c.unicode() < 0x80 ? 1 : c.unicode() < 0x800 || c.isSurrogate() ? 2 : 3;
    return bytes;
}

void indexHitOffsets(const QString& text, QVector<Hit>& hits, const std::atomic<bool>& stop) {
    qsizetype pos = 0;
    qint64 bytes = 0;
    auto advance = [&](qsizetype to) {
        while (pos < to && !stop) {
            auto n = std::min<qsizetype>(to - pos, 64 * 1024);
            if (pos + n < to && text[pos + n - 1].isHighSurrogate()) --n;
            bytes += utf8Size(QStringView(text).sliced(pos, n));
            pos += n;
        }
        return bytes;
    };
    for (auto& hit : hits) {
        if (stop || hit.pos < pos || hit.pos > text.size() - hit.len) return;
        hit.byteStart = advance(hit.pos);
        hit.byteEnd = advance(hit.pos + hit.len);
    }
}

Result analyze(const QString& text, const Query& query, const std::atomic<bool>& stop, int limit,
               const QSet<int>& skipped, RegexPreview* preview) {
    Result result;
    // 只有整轮成功才发布稀疏编辑，取消及错误路径不能暴露旧结果或半份计划。
    if (preview) preview->edits.clear();
    QVector<Edit> edits;
    auto& error = result.error;
    if (query.mode == Mode::Convert) {
        result.output = text;
        result.count = 1;
        return result;
    }
    if (query.pattern.isEmpty()) {
        error = "请输入检索条件";
        return result;
    }
    auto options = QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
    if (!query.sensitive)
        options |= QRegularExpression::CaseInsensitiveOption;
    auto compile = [&](QString p) {
        QRegularExpression re(p, options);
        if (!re.isValid())
            error = QString("正则位置 %1 · %2").arg(re.patternErrorOffset()).arg(re.errorString());
        return re;
    };
    if (query.mode == Mode::Rules) {
        if (!skipped.isEmpty()) {
            error = "多轮规则依次执行，不能跳过单处命中，请按整份文件选择";
            return result;
        }
        const auto rules = normalizedLines(query.pattern).split('\n', Qt::SkipEmptyParts);
        if (rules.isEmpty()) {
            error = "请输入至少一条替换规则";
            return result;
        }
        result.output = text;
        for (const auto& rule : rules) {
            if (stop) { error = "已取消"; return result; }
            auto at = rule.indexOf("=>");
            if (at <= 0) {
                error = "每行一条规则，格式为 正则=>替换";
                return result;
            }
            Query sub = query;
            sub.mode = Mode::Regex;
            sub.pattern = rule.left(at);
            sub.replacement = rule.mid(at + 2);
            auto step = analyze(result.output, sub, stop, limit - result.hits.size());
            if (!step.error.isEmpty()) return step;
            result.hits += step.hits;
            result.count += step.count;
            result.output = std::move(step.output);
        }
        result.changed = result.output != text;
        return result;
    }
    if (query.mode == Mode::Filter || query.mode == Mode::Fuzzy) {
        CompiledFilter levels;
        if (query.mode == Mode::Filter && !compileFilter(query, levels, error))
            return result;
        CodePoints needle;
        if (query.mode == Mode::Fuzzy) {
            constexpr int maxNeedle = 256;
            if (query.pattern.size() <= 2 * maxNeedle)
                needle = (query.sensitive ? query.pattern : query.pattern.toCaseFolded()).toUcs4();
            if (needle.isEmpty() || needle.size() > maxNeedle) {
                error = QStringLiteral("模糊检索关键词不能超过 %1 个字符").arg(maxNeedle);
                return result;
            }
        }
        qsizetype line = 0;
        for (qsizetype pos = 0; pos < text.size();) {
            if (stop) {
                error = "已取消";
                return result;
            }
            auto end = pos;
            while (end < text.size() && text[end] != '\r' && text[end] != '\n')
                ++end;
            auto content = QStringView(text).sliced(pos, end - pos);
            ++line;
            auto next = end;
            if (next < text.size() && text[next++] == '\r' && next < text.size() && text[next] == '\n')
                ++next;
            bool accepted = true;
            if (query.mode == Mode::Fuzzy) {
                const auto folded = query.sensitive ? QString() : content.toString().toCaseFolded();
                accepted = nearMatch(query.sensitive ? content : QStringView(folded), needle, query.distance, stop);
            } else {
                accepted = matchFilter(content, levels, query.any, error);
            }
            if (!error.isEmpty())
                return result;
            if (stop) {
                error = "已取消";
                return result;
            }
            if (accepted != query.exclude) {
                if (result.count++ < limit)
                    result.hits.append({pos, end - pos, line, previewText(content), {}});
                result.output += QStringView(text).sliced(pos, next - pos);
            }
            pos = next;
        }
        return result;
    }
    auto re = compile(query.pattern);
    if (!error.isEmpty())
        return result;
    QHash<QString, int> counts;
    const bool sparse = preview && query.mode == Mode::Regex;
    qint64 byteOffset = 0, outputBytes = 0;
    auto fits = [&](qint64 extra) {
        outputBytes += extra;
        if (outputBytes <= FileLimits::regularBytes) return true;
        error = "结果过大，请缩小范围";
        return false;
    };
    // 编辑区的 UTF-8 快照已经严格解码，避免再次逐字符验证整个文档。
    auto it = re.globalMatch(text, 0, QRegularExpression::NormalMatch,
                             sparse ? QRegularExpression::DontCheckSubjectStringMatchOption
                                    : QRegularExpression::NoMatchOption);
    qsizetype last = 0, line = 1;
    while (it.hasNext()) {
        if (stop) {
            error = "已取消";
            return result;
        }
        auto m = it.next();
        const auto begin = m.capturedStart(), end = m.capturedEnd();
        if (query.mode == Mode::Frequency) {
            auto key = m.captured();
            if (!key.isEmpty())
                ++counts[query.sensitive ? key : key.toCaseFolded()];
            continue;
        }
        if (result.count < limit) {
            for (auto i = last; i < begin; ++i)
                if (text[i] == '\n' || (text[i] == '\r' && (i + 1 >= text.size() || text[i + 1] != '\n')))
                    ++line;
        }
        auto replacement = query.mode == Mode::Extract || skipped.contains(int(result.count))
                               ? m.captured()
                               : expandReplacement(query.replacement, m, error);
        if (!error.isEmpty())
            return result;
        if (result.count < limit) {
            result.hits.append(
                {begin, end - begin, line, previewText(m.capturedView()), previewText(replacement)});
            if (!result.count && sparse && preview->first)
                preview->first(result.hits.first());
            for (auto i = begin; i < end; ++i)
                if (text[i] == '\n' || (text[i] == '\r' && (i + 1 >= text.size() || text[i + 1] != '\n')))
                    ++line;
        }
        ++result.count;
        const auto gap = QStringView(text).sliced(last, begin - last);
        const auto gapBytes = query.mode == Mode::Extract ? 1 : utf8Size(gap);
        if (!fits(gapBytes + utf8Size(replacement))) return result;
        if (sparse) {
            // 零宽插入不能使用分块撤销接口。密集命中也改用整段写入，限制编辑记录的空间。
            if (begin == end || result.count > 20000) {
                return analyze(text, query, stop, limit, skipped);
            }
            byteOffset += gapBytes;
            auto finish = byteOffset + utf8Size(m.capturedView());
            auto bytes = replacement.toUtf8();
            edits.append({byteOffset, finish, std::move(bytes)});
            byteOffset = finish;
            result.changed |= m.capturedView() != replacement;
        } else if (query.mode == Mode::Extract)
            result.output += replacement + "\n";
        else {
            result.output += gap;
            result.output += replacement;
        }
        last = end;
    }
    if (!it.isValid()) {
        // Qt 6.8 匹配超限时 hasNext() 为假，迭代器失效，不能留下之前命中的编辑。
        return {QStringLiteral("正则匹配中止，请简化表达式"), {}, {}, 0, false};
    }
    if (query.mode == Mode::Frequency) {
        auto keys = counts.keys();
        std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
            return counts.value(a) == counts.value(b) ? a < b : counts.value(a) > counts.value(b);
        });
        for (const auto& key : keys) {
            const auto count = QString::number(counts.value(key));
            if (!fits(count.size() + 2 + utf8Size(key))) return result;
            result.output += count + "\t" + key + "\n";
        }
        result.count = keys.size();
        return result;
    }
    if (query.mode == Mode::Extract || !fits(utf8Size(QStringView(text).mid(last)))) return result;
    if (sparse) {
        if (stop) error = "已取消";
        else preview->edits = std::move(edits);
        return result;
    }
    result.output += QStringView(text).mid(last);
    result.changed = result.output != text;
    return result;
}

void scanDirectory(const QString& dir, const QStringList& masks, const QStringList& exclude, const Query& query,
                   const std::atomic<bool>& stop, const std::function<void(FilePreview)>& publish) {
    QDirIterator files(dir, masks, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    int budget = 20000;
    auto inspect = [&](const QString& path, int limit) {
        FilePreview file;
        file.path = path;
        auto src = loadText(file.path, stop);
        file.disk = src.disk;
        file.encoding = src.encoding.name;
        file.error = src.error;
        if (file.error.isEmpty()) {
            auto result = analyze(src.text, query, stop, limit);
            file.error = result.error;
            file.hits = std::move(result.hits);
            if (query.mode != Mode::Rules) indexHitOffsets(src.text, file.hits, stop);
            file.count = result.count;
            file.changed =
                result.changed ||
                (query.mode == Mode::Convert &&
                 (file.encoding != query.encoding || src.encoding.hasBom != query.encoding.startsWith("UTF-16")));
        }
        return file;
    };
    auto deliver = [&](FilePreview file) {
        if (file.hits.size() > budget)
            file.hits.resize(budget);
        budget -= int(file.hits.size());
        if (!stop && (file.count || !file.error.isEmpty()))
            publish(std::move(file));
    };
    // 先交付首个文件。其余小文件分批并发读取，按目录枚举顺序发布，较大文件独占一批。
    constexpr int workers = 4;
    bool first = true;
    QStringList paths;
    auto drain = [&] {
        if (paths.isEmpty() || stop)
            return;
        QVector<FilePreview> results(paths.size());
        auto* dest = results.data();
        std::atomic<int> next{0};
        auto work = [&, limit = std::min(500, budget)] {
            while (!stop) {
                auto i = next.fetch_add(1);
                if (i >= paths.size())
                    break;
                dest[i] = inspect(paths.at(i), limit);
            }
        };
        std::vector<std::future<void>> pending;
        for (int i = 1; i < workers && i < paths.size(); ++i)
            pending.push_back(std::async(std::launch::async, work));
        work();
        for (auto& worker : pending)
            worker.get();
        for (auto& file : results)
            if (!stop)
                deliver(std::move(file));
        paths.clear();
    };
    while (!stop && files.hasNext()) {
        const auto path = files.next();
        if (!exclude.isEmpty() && QDir::match(exclude, files.fileName()))
            continue;
        if (first || files.fileInfo().size() > 2 * 1024 * 1024) {
            drain();
            if (!stop)
                deliver(inspect(path, std::min(500, budget)));
            first = false;
        } else {
            paths.append(path);
            if (paths.size() == 64)
                drain();
        }
    }
    drain();
}
QString applyFile(const FilePreview& file, const Query& query, const QSet<int>& skipped,
                  const std::atomic<bool>& stop, const std::atomic<bool>* opened) {
    if (!file.changed || !file.error.isEmpty())
        return "没有可写入的变更";
    auto src = loadText(file.path, stop);
    if (!src.error.isEmpty())
        return src.error;
    if (src.disk != file.disk)
        return "预览后文件已修改，请重新扫描";
    auto result = analyze(src.text, query, stop, 0, skipped);
    if (!result.error.isEmpty())
        return result.error;
    if (stop)
        return "已取消";
    if (result.count != file.count)
        return "命中数已变化";
    bool convert = query.mode == Mode::Convert;
    if (!convert && !result.changed)
        return "无变更，跳过";
    auto saved = TextCodec::save(file.path, convert ? query.encoding : src.encoding.name,
                                 convert ? query.encoding.startsWith("UTF-16") : src.encoding.hasBom, &file.disk,
                                 {result.output.toUtf8()}, [&](SaveResult& error) {
                                     if (!stop && !(opened && *opened)) return true;
                                     error.error = SaveError::WriteFailed;
                                     error.errorMessage = stop ? QStringLiteral("已取消") : QStringLiteral("已打开，跳过");
                                     return false;
                                 });
    return saved.error == SaveError::None ? QString()
           : saved.errorMessage.isEmpty() ? QString("写入失败")
                                          : saved.errorMessage;
}
} // namespace litetext::data
