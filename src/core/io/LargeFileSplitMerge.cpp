#include "AtomicFileWriter.h"
#include "LargeFileStream.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <algorithm>
#include <cstring>
#include <vector>

namespace litetext {

using largefile::GuardedOutput;

namespace {

constexpr int kMaxSplitParts = 10'000;

} // namespace

ExternalOpResult LargeFileOps::splitFile(const PagedFile& file,
                                         const SplitOptions& options,
                                         const std::atomic<bool>& stop,
                                         const Progress& onProgress) {
    ExternalOpResult res;
    if (!file.unchanged()) {
        res.error = QStringLiteral("源文件已变化，请重新加载。");
        return res;
    }
    if (options.value <= 0 || options.outputDir.isEmpty()) {
        res.error = QStringLiteral("请指定有效的拆分参数和输出目录。");
        return res;
    }
    if (options.mode == SplitMode::ByParts && options.value > kMaxSplitParts) {
        res.error = QStringLiteral("拆分份数不能超过 %1 份。").arg(kMaxSplitParts);
        return res;
    }
    if (!QDir().mkpath(options.outputDir)) {
        res.error = QStringLiteral("无法创建输出目录。");
        return res;
    }
    if (const QString err = checkDiskSpace(options.outputDir, file.size + 4 * 1024 * 1024); !err.isEmpty()) {
        res.error = err;
        return res;
    }

    const QString stem = options.baseName.isEmpty() ? QFileInfo(file.path).completeBaseName() : options.baseName;
    const QString ext = options.extension.isEmpty()
                            ? (QFileInfo(file.path).suffix().isEmpty() ? QString() : QLatin1Char('.') + QFileInfo(file.path).suffix())
                            : options.extension;

    const qint64 partByteLimit = options.mode == SplitMode::ByParts
                                     ? std::max<qint64>(1, (file.size + options.value - 1) / options.value)
                                     : options.value;
    const QByteArray bom = options.preserveBom && file.bom ? QByteArray::fromHex("efbbbf") : QByteArray{};
    const qint64 bomBytes = bom.size();
    const bool byteLimited = options.mode != SplitMode::ByLines;
    if (byteLimited && bomBytes > 0 && partByteLimit < bomBytes) {
        res.error = QStringLiteral("分片大小上限（%1 字节）不足以容纳 BOM（%2 字节），请增大上限。")
                        .arg(partByteLimit).arg(bomBytes);
        return res;
    }
    if (byteLimited && bomBytes > 0 && file.size > 0 && partByteLimit <= bomBytes) {
        res.error = QStringLiteral("分片大小上限（%1 字节）不足以同时容纳 BOM 和正文，请增大上限。")
                        .arg(partByteLimit);
        return res;
    }

    if (stem.contains('/') || stem.contains('\\') || ext.contains('/') || ext.contains('\\') ||
        stem.contains(':') || ext.contains(':')) {
        res.error = QStringLiteral("分片名称不能包含路径。");
        return res;
    }
    // 同卷暂存，全部校验通过后才发布，不使用会覆盖已有文件的提交方式。
    QDir dest(options.outputDir);
    QTemporaryDir stage(dest.filePath(".litetext-split-XXXXXX"));
    if (!stage.isValid()) {
        res.error = QStringLiteral("无法创建拆分暂存目录。");
        return res;
    }
    QStringList targets;
    QFile part;
    qint64 partBytes = 0, partLines = 0;
    auto finishPart = [&] {
        if (!part.isOpen()) return true;
        const bool ok = AtomicFileWriter::syncToDisk(part);
        part.close();
        if (!ok) res.error = QStringLiteral("分片写入失败：%1").arg(part.errorString());
        return ok;
    };
    auto nextPart = [&] {
        if (!finishPart()) return false;
        if (targets.size() >= kMaxSplitParts) {
            res.error = QStringLiteral("分片数量超过 %1 份。").arg(kMaxSplitParts);
            return false;
        }
        const auto number = QString::number(targets.size() + 1).rightJustified(3, '0');
        const auto target = dest.filePath(stem + "_" + number + ext);
        if (QFileInfo::exists(target) || QFileInfo(target).isSymLink()) {
            res.error = QStringLiteral("分片已存在，未覆盖：%1").arg(target);
            return false;
        }
        part.setFileName(stage.filePath(QString::number(targets.size())));
        if (!part.open(QIODevice::WriteOnly | QIODevice::NewOnly) || part.write(bom) != bom.size()) {
            res.error = QStringLiteral("无法写入暂存分片：%1").arg(part.errorString());
            return false;
        }
        targets.append(target);
        partBytes = bom.size();
        partLines = 0;
        return true;
    };

    // 只保留块尾未结束的 UTF-8 字符或 CR，避免为了拆分一条长行而缓存整行。
    Utf8StreamValidator validator;
    QByteArray pending;
    qint64 processed = 0;
    bool continuing = false;
    const auto byBytes = options.mode == SplitMode::ByBytes;
    auto writeSegment = [&](QByteArrayView bytes, bool endsLine) {
        const bool rotate = !continuing && partBytes > bomBytes &&
            ((options.mode == SplitMode::ByLines && partLines >= options.value) ||
             (partBytes + bytes.size() > partByteLimit &&
              (byBytes || (options.mode == SplitMode::ByParts && targets.size() < options.value))));
        if ((!part.isOpen() || rotate) && !nextPart()) return false;
        while (!bytes.isEmpty()) {
            if (stop) return false;
            qint64 take = bytes.size();
            if (byBytes && take > partByteLimit - partBytes) {
                take = partByteLimit - partBytes;
                while (take && (static_cast<unsigned char>(bytes[take]) & 0xc0) == 0x80) --take;
                if (take && bytes[take-1] == '\r' && bytes[take] == '\n') --take;
                if (!take) {
                    if (partBytes <= bomBytes) {
                        res.error = QStringLiteral("分片大小不足以容纳一个 UTF-8 字符或 CRLF，请增大上限。");
                        return false;
                    }
                    if (!nextPart()) return false;
                    continue;
                }
            }
            if (part.write(bytes.data(), take) != take) {
                res.error = QStringLiteral("分片写入失败：%1").arg(part.errorString());
                return false;
            }
            partBytes += take;
            bytes = bytes.sliced(take);
        }
        continuing = !endsLine;
        if (endsLine) {
            ++partLines;
            ++res.inputLines;
        }
        return true;
    };
    const bool ok = file.stream(0, file.size, [&](const char* data, int n) {
        if (stop) return false;
        if (std::memchr(data, 0, n) || !validator.feed(reinterpret_cast<const uint8_t*>(data), n, processed)) {
            res.error = QStringLiteral("拆分源文件含无效 UTF-8 或空字节。");
            return false;
        }
        processed += n;
        pending.append(data, n);
        qsizetype end = pending.size();
        if (processed < file.size && end > 0) {
            qsizetype lead = end - 1;
            while (lead && (static_cast<unsigned char>(pending.at(lead)) & 0xc0) == 0x80) --lead;
            const auto c = static_cast<unsigned char>(pending.at(lead));
            const int width = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            if (end - lead < width || c == '\r') end = lead;
        }
        const auto chunk = QByteArrayView(pending).first(end);
        qsizetype begin = 0;
        for (qsizetype i = 0; i < end; ++i) {
            if (chunk[i] != '\r' && chunk[i] != '\n') continue;
            if (chunk[i] == '\r' && i + 1 < end && chunk[i+1] == '\n') ++i;
            if (!writeSegment(chunk.sliced(begin, i + 1 - begin), true)) return false;
            begin = i + 1;
        }
        if (begin < end && !writeSegment(chunk.sliced(begin), false)) return false;
        pending.remove(0, end);
        if (onProgress) onProgress(processed, file.size);
        return !stop;
    });
    // 空文件和仅含 BOM 的文件也应产生一个可合并的分片。
    if (ok && !stop && file.size == 0 && !nextPart()) return res;
    if (!ok || stop || !validator.finish(processed) || !finishPart() || !file.unchanged()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : QStringLiteral("源文件变化、编码错误或读取失败。");
        return res;
    }
    if (continuing) ++res.inputLines;
    res.outputLines = res.inputLines;

    // 发布期间若发生同名竞争，仅回收本次创建且尚未被外部修改的分片。
    QVector<FileDiskMeta> published;
    for (qsizetype i = 0; i < targets.size(); ++i) {
        const auto staged = stage.filePath(QString::number(i));
        if (stop || !file.unchanged() || !QFile::rename(staged, targets[i])) {
            res.error = stop ? QStringLiteral("已取消") :
                QStringLiteral("源文件变化或分片提交失败，未覆盖同名文件：%1").arg(targets[i]);
            for (qsizetype j = 0; j < published.size(); ++j) {
                if (FileIO::queryDiskMeta(targets[j]) != published[j] || !QFile::remove(targets[j]))
                    res.outputFiles.append(targets[j]);
            }
            if (!res.outputFiles.isEmpty()) res.error += QStringLiteral(" 部分分片已变化或无法回收，请核对输出目录。");
            return res;
        }
        published.append(FileIO::queryDiskMeta(targets[i]));
    }
    res.outputFiles = std::move(targets);
    res.ok = true;
    return res;
}

ExternalOpResult LargeFileOps::mergeFiles(const MergeOptions& options,
                                          const std::atomic<bool>& stop,
                                          const Progress& onProgress) {
    ExternalOpResult res;
    if (options.inputPaths.isEmpty() || options.outputPath.isEmpty()) {
        res.error = QStringLiteral("请选择要合并的源文件和输出路径。");
        return res;
    }
    if (options.separatorEol.size() > INT_MAX || options.separatorEol.contains('\0') ||
        !options.separatorEol.isValidUtf8()) {
        res.error = QStringLiteral("合并分隔符必须为不含空字节的有效 UTF-8 文本。");
        return res;
    }
    const GuardedOutput output(options.outputPath, stop);
    QVector<FileDiskMeta> versions;
    qint64 totalBytes = 0;
    bool firstHasBom = false;
    for (int i = 0; i < options.inputPaths.size(); ++i) {
        if (stop) { res.error = QStringLiteral("已取消"); return res; }
        const QString& p = options.inputPaths[i];
        versions.append(FileIO::queryDiskMeta(p));
        if (FileIO::isSameFile(p, options.outputPath)) {
            res.error = QStringLiteral("合并目标不能与任一源文件相同。");
            return res;
        }
        QFile f(p);
        if (!versions[i].exists || !f.open(QIODevice::ReadOnly) || f.size() != versions[i].fileSize) {
            res.error = QStringLiteral("无法打开源文件：%1").arg(p);
            return res;
        }
        const bool hasBom = f.peek(3) == QByteArray::fromHex("efbbbf");
        if (f.error() != QFileDevice::NoError || FileIO::queryDiskMeta(p) != versions[i]) {
            res.error = QStringLiteral("合并预检时文件已变化或读取失败：%1").arg(p);
            return res;
        }
        if (i == 0) firstHasBom = hasBom;
        totalBytes += versions[i].fileSize - (hasBom ? 3 : 0);
    }
    if (const QString err = checkDiskSpace(QFileInfo(options.outputPath).absolutePath(), totalBytes + 4 * 1024 * 1024);
        !err.isEmpty()) {
        res.error = err;
        return res;
    }

    qint64 doneBytes = 0;
    const auto saved = output.save(firstHasBom, [&](const auto& writeChunk) {
        std::vector<char> buf(static_cast<size_t>(FileIO::kStreamChunkSize));
        bool wroteAny = false;
        char lastByte = '\n';
        for (qsizetype i = 0; i < options.inputPaths.size(); ++i) {
            const auto& p = options.inputPaths[i];
            if (FileIO::queryDiskMeta(p) != versions[i]) {
                res.error = QStringLiteral("合并源文件已变化：%1").arg(p);
                return false;
            }
            if (stop) { res.error = QStringLiteral("已取消"); return false; }
            QFile f(p);
            if (!f.open(QIODevice::ReadOnly) || f.size() != versions[i].fileSize) {
                res.error = QStringLiteral("无法打开源文件：%1").arg(p);
                return false;
            }
            const bool hasBom = f.peek(3) == QByteArray::fromHex("efbbbf");
            if (hasBom && !f.seek(3)) {
                res.error = QStringLiteral("读取源文件失败：%1").arg(p);
                return false;
            }
            Utf8StreamValidator validator;
            qint64 offset = 0;
            bool fileHasData = false;
            while (!f.atEnd()) {
                if (stop) { res.error = QStringLiteral("已取消"); return false; }
                const qint64 n = f.read(buf.data(), qint64(buf.size()));
                if (n < 0) {
                    res.error = QStringLiteral("读取源文件失败：%1").arg(p);
                    return false;
                }
                if (n == 0) break;
                if (std::memchr(buf.data(), 0, size_t(n)) ||
                    !validator.feed(reinterpret_cast<const uint8_t*>(buf.data()), int(n), offset)) {
                    res.error = QStringLiteral("源文件不是有效的 UTF-8 文本：%1").arg(p);
                    return false;
                }
                offset += n;
                if (!fileHasData) {
                    fileHasData = true;
                    if (wroteAny && options.ensureNewlineBetween) {
                        if (lastByte == '\r' && buf[0] == '\n') {
                            if (!writeChunk("\r", 1)) return false;
                        } else if (lastByte != '\n' && lastByte != '\r' && !options.separatorEol.isEmpty()) {
                            if (!writeChunk(options.separatorEol.constData(), int(options.separatorEol.size())))
                                return false;
                        }
                    }
                }
                if (!writeChunk(buf.data(), int(n))) return false;
                lastByte = buf[size_t(n - 1)];
                wroteAny = true;
                doneBytes += n;
                if (onProgress) onProgress(doneBytes, totalBytes);
            }
            if (!validator.finish(offset)) {
                res.error = QStringLiteral("源文件末尾的 UTF-8 字符不完整：%1").arg(p);
                return false;
            }
            if (f.error() != QFileDevice::NoError || f.pos() != versions[i].fileSize) {
                res.error = QStringLiteral("合并时未完整读取源文件：%1").arg(p);
                return false;
            }
            ++res.inputLines;
        }
        return true;
    }, [&] {
        for (qsizetype i = 0; i < versions.size(); ++i) {
            if (stop || FileIO::queryDiskMeta(options.inputPaths[i]) != versions[i]) return false;
        }
        return true;
    });
    if (saved.error != SaveError::None || !res.error.isEmpty()) {
        if (res.error.isEmpty()) res.error = stop ? QStringLiteral("已取消") : saved.errorMessage;
        return res;
    }
    res.ok = true;
    res.outputLines = options.inputPaths.size();
    return res;
}

} // namespace litetext
