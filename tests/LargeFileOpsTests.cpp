#include "PhaseFourTests.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/io/PagedFile.h"
#include <QDir>
#include <QSet>
#include <atomic>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseFourTests::splitNeverOverwritesAndValidatesBoundaries() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto src = dir.filePath("s.txt");
    const auto first = dir.filePath("s_001.txt");
    const auto second = dir.filePath("s_002.txt");
    QVERIFY(writeBytes(src, "one\ntwo\nthree\n"));
    QVERIFY(writeBytes(second, "PREVIOUS"));
    SplitOptions opts;
    opts.mode = SplitMode::ByLines;
    opts.outputDir = dir.path();
    opts.value = 1;
    std::atomic<bool> stop{false};
    auto run = [&] { return LargeFileOps::splitFile(PagedFile::open(src), opts, stop); };
    QVERIFY(!run().ok);
    QCOMPARE(readAll(second), QByteArray("PREVIOUS"));
    QVERIFY(!QFileInfo::exists(first));

    opts.baseName = "race";
    const auto concurrent = dir.filePath("race_002.txt");
    const auto conflict = LargeFileOps::splitFile(PagedFile::open(src), opts, stop,
        [&](qint64, qint64) { QVERIFY(writeBytes(concurrent, "OTHER")); });
    QVERIFY(!conflict.ok);
    QVERIFY(!QFileInfo::exists(dir.filePath("race_001.txt")));
    QCOMPARE(readAll(concurrent), QByteArray("OTHER"));

    opts.baseName = "tiny";
    opts.mode = SplitMode::ByBytes;
    opts.value = 2;
    QVERIFY(writeBytes(src, "汉字"));
    QVERIFY(!run().ok);
    QVERIFY(!QFileInfo::exists(dir.filePath("tiny_001.txt")));
    opts.value = 4;
    QVERIFY(writeBytes(src, "汉𠀀字\r\n"));
    const auto valid = run();
    QVERIFY2(valid.ok, qPrintable(valid.error));
    QByteArray all;
    for (const auto& path : valid.outputFiles) {
        const auto bytes = readAll(path);
        QVERIFY(bytes.isValidUtf8() && bytes.size() <= 4);
        QVERIFY(!bytes.endsWith('\r'));
        all += bytes;
    }
    QCOMPARE(all, readAll(src));
}

void PhaseFourTests::splitLongLineWithoutBufferingIt() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile input(dir.filePath("long.txt"));
    QVERIFY(input.open(QIODevice::WriteOnly));
    const auto chunk = QByteArray(FileIO::kStreamChunkSize - 1, 'z') + QByteArray("汉");
    for (int i = 0; i < 33; ++i) QCOMPARE(input.write(chunk), chunk.size());
    input.close();
    SplitOptions spec;
    spec.value = 16 * 1024 * 1024;
    spec.outputDir = dir.path();
    std::atomic<bool> stop{false};
    const auto parts = LargeFileOps::splitFile(PagedFile::open(input.fileName()), spec, stop);
    QVERIFY2(parts.ok, qPrintable(parts.error));
    QCOMPARE(parts.inputLines, 1);
    QCOMPARE(parts.outputFiles.size(), 5);
    QVERIFY(input.open(QIODevice::ReadOnly));
    for (const auto& path : parts.outputFiles) {
        const auto data = readAll(path);
        QVERIFY(data.isValidUtf8() && data.size() <= spec.value);
        QCOMPARE(data, input.read(data.size()));
    }
    QVERIFY(input.atEnd());
}

void PhaseFourTests::pagedRegexPreservesEmbeddedBomAndRejectsErrors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto src = dir.filePath("regex.txt");
    const auto out = dir.filePath("out.txt");
    const auto bom = QByteArray::fromHex("efbbbf");
    QVERIFY(writeBytes(src, bom + "one\n" + bom + "abc\n"));
    auto file = PagedFile::open(src);
    std::atomic<bool> stop{false};
    data::Query q;
    q.pattern = "abc";
    q.replacement = "X";
    const auto found = LargeFileOps::queryPaged(file, q, stop);
    QCOMPARE(found.hits.size(), 1);
    QCOMPARE(found.hits.first().byteStart, 7);
    QCOMPARE(found.hits.first().byteEnd, 10);
    const auto expected = "one\n" + bom + "X\n";
    auto replace = [&](const QString& path) {
        return LargeFileOps::replaceAll(file, q.pattern, q.replacement, true, true, path, stop);
    };
    const auto inMemory = replace({});
    QVERIFY(inMemory.appliedInMemory);
    QCOMPARE(inMemory.patched.read(0, inMemory.patched.size), expected);
    QVERIFY(replace(out).error.isEmpty());
    QCOMPARE(readAll(out), bom + expected);

    QVERIFY(writeBytes(src, "dog\naaaaaaaaaaaaaaaaaaaaaaaabb\n"));
    file = PagedFile::open(src);
    q.pattern = "(*LIMIT_MATCH=10)(dog|(a+)+$)";
    q.replacement = "Y";
    QVERIFY(!LargeFileOps::queryPaged(file, q, stop).error.isEmpty());
    QVERIFY(!replace(out).error.isEmpty());
    QVERIFY(!replace({}).appliedInMemory);
    q.mode = data::Mode::Filter;
    q.exclude = true;
    QVERIFY(!LargeFileOps::queryPaged(file, q, stop).error.isEmpty());
    QVERIFY(!LargeFileOps::filterToFile(file, q, out, stop).ok);
    QVERIFY(!data::analyze(QString::fromUtf8(readAll(src)), q, stop).error.isEmpty());
    QCOMPARE(readAll(out), bom + expected);
}

void PhaseFourTests::foldedKeysPreserveLeadingFeff() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto src = dir.filePath("keys.txt");
    const auto sorted = dir.filePath("sorted.txt");
    const auto deduped = dir.filePath("deduped.txt");
    const auto feff = QByteArray::fromHex("efbbbf");
    const auto body = "Z\n" + feff + "abc\nABC\n" + feff + "ABC\nabc\n";
    QVERIFY(writeBytes(src, body));
    const auto file = PagedFile::open(src);
    std::atomic<bool> stop{false};
    ExternalSortOptions sort;
    sort.caseSensitive = false;
    sort.unique = true;
    QVERIFY(LargeFileOps::sortExternal(file, sorted, sort, stop).ok);
    QCOMPARE(readAll(sorted), "ABC\nZ\n" + feff + "abc\n");
    ExternalDedupeOptions dedupe;
    dedupe.caseSensitive = false;
    QVERIFY(LargeFileOps::dedupeExternal(file, deduped, dedupe, stop).ok);
    QCOMPARE(readAll(deduped), "Z\n" + feff + "abc\nABC\n");
}

void PhaseFourTests::exportConflictsAndLateCancellation() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto src = dir.filePath("input.txt");
    const auto next = dir.filePath("next.txt");
    const auto out = dir.filePath("out.txt");
    QVERIFY(writeBytes(src, "one\ntwo\n"));
    QVERIFY(writeBytes(next, "third\n"));
    QVERIFY(writeBytes(out, "OLD"));
    std::atomic<bool> stop{false};
    const auto file = PagedFile::open(src);
    const auto result = LargeFileOps::replaceAll(file, "one", "123", false, true, out, stop,
        [&](qint64, qint64) { QVERIFY(writeBytes(out, "external edit")); });
    QVERIFY(!result.error.isEmpty());
    QCOMPARE(readAll(out), QByteArray("external edit"));
    MergeOptions options;
    options.outputPath = out;
    options.inputPaths = {src, next};
    const auto changed = LargeFileOps::mergeFiles(options, stop, [&](qint64 done, qint64) {
        if (done == 8) QVERIFY(writeBytes(next, "different\n"));
    });
    QVERIFY(!changed.ok);
    QCOMPARE(readAll(out), QByteArray("external edit"));
    const auto cancelled = LargeFileOps::mergeFiles(options, stop, [&](qint64 done, qint64 total) {
        if (done == total) stop = true;
    });
    QVERIFY(stop.load());
    QVERIFY(!cancelled.ok);
    QCOMPARE(readAll(out), QByteArray("external edit"));
}

void PhaseFourTests::frequencySpillCombinesCountsBeforeRanking() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QFile file(dir.filePath("terms.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto suffix = QByteArray(1024 * 1024, 'q');
    for (int i = 0; i < 22; ++i) {
        const auto line = QByteArray::number(i).rightJustified(2, '0') + suffix + "\n";
        QCOMPARE(file.write(line), line.size());
        if (i % 5 == 0) QCOMPARE(file.write("TOP\n"), 4);
    }
    QCOMPARE(file.write("top\n"), 4);
    file.close();
    data::Query q;
    q.mode = data::Mode::Frequency;
    q.pattern = "^.+$";
    q.sensitive = false;
    std::atomic<bool> stop{false};
    const auto source = PagedFile::open(file.fileName());
    const auto temp = dir.filePath("scratch");
    const auto r = LargeFileOps::queryPaged(source, q, stop, 0, 2 * 1024 * 1024, {}, {}, temp);
    QVERIFY(QDir(temp).exists());
    QVERIFY(QDir(temp).isEmpty());
    // 首选目录指向普通文件时，回退到系统临时目录也应得到相同的排名。
    const auto fallback = LargeFileOps::queryPaged(source, q, stop, 0, 2 * 1024 * 1024, {}, {}, file.fileName());
    QVERIFY2(fallback.error.isEmpty(), qPrintable(fallback.error));
    QCOMPARE(fallback.count, r.count);
    QCOMPARE(fallback.truncated, r.truncated);
    QCOMPARE(fallback.extracted, r.extracted);
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QCOMPARE(r.count, 23);
    QVERIFY(r.truncated);
    QCOMPARE(r.extracted, QByteArray("6\ttop\n1\t00") + suffix + "\n");
}

// 4. 流式正则 / 多级筛选 / 提取 / 高频统计与流式导出文件
void PhaseFourTests::streamingQueryAndFilterToFile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QByteArray data;
    for (int i = 1; i <= 500; ++i) {
        data += QStringLiteral("ROW_%1 level=%2 msg=hello_%3\n")
                    .arg(i, 4, 10, QLatin1Char('0'))
                    .arg(i % 2 == 0 ? QStringLiteral("ERR") : QStringLiteral("INFO"))
                    .arg(i % 5)
                    .toUtf8();
    }
    const QString path = dir.filePath(QStringLiteral("log.txt"));
    QVERIFY(writeBytes(path, data));
    const auto pf = PagedFile::open(path);
    std::atomic<bool> stop{false};

    // Regex 预览与首条命中回调
    data::Query rq;
    rq.mode = data::Mode::Regex;
    rq.pattern = QStringLiteral(R"(ROW_(\d{4}))");
    rq.replacement = QStringLiteral("ID-$1");
    rq.sensitive = true;
    bool gotFirst = false;
    const auto rr = LargeFileOps::queryPaged(pf, rq, stop, 100, 0, [&](const LargeHit& h) {
        gotFirst = true;
        QCOMPARE(h.line, qint64(1));
        QCOMPARE(h.after, QStringLiteral("ID-0001"));
    });
    QVERIFY(rr.error.isEmpty());
    QVERIFY(gotFirst);
    QCOMPARE(rr.count, qint64(500));
    QCOMPARE(rr.hits.size(), 100);
    QVERIFY(rr.changed);

    // 多级 Filter（ERR AND msg=hello_0）+ 截断检测
    data::Query fq;
    fq.mode = data::Mode::Filter;
    fq.pattern = QStringLiteral("level=ERR\nmsg=hello_0");
    fq.sensitive = true;
    const auto fr = LargeFileOps::queryPaged(pf, fq, stop, 5000, 128);
    QVERIFY(fr.error.isEmpty());
    QCOMPARE(fr.count, qint64(50)); // 500 中同时为偶数且被 5 整除 -> 10 的倍数，共 50 行
    QVERIFY(fr.truncated);

    // filterToFile 完整无截断流式导出，且拒绝覆盖源文件
    const auto badSame = LargeFileOps::filterToFile(pf, fq, path, stop);
    QVERIFY(!badSame.ok);
    const QString filteredPath = dir.filePath(QStringLiteral("filtered.txt"));
    const auto fout = LargeFileOps::filterToFile(pf, fq, filteredPath, stop);
    QVERIFY(fout.ok);
    QCOMPARE(fout.inputLines, qint64(500));
    QCOMPARE(fout.outputLines, qint64(50));
    QCOMPARE(readAll(filteredPath).count('\n'), 50);

    // Frequency 统计
    data::Query freqQ;
    freqQ.mode = data::Mode::Frequency;
    freqQ.pattern = QStringLiteral("hello_[0-9]");
    freqQ.sensitive = true;
    const auto freqR = LargeFileOps::queryPaged(pf, freqQ, stop, 50, 64 * 1024);
    QVERIFY(freqR.error.isEmpty());
    QCOMPARE(freqR.count, qint64(5));
    QVERIFY(freqR.extracted.contains("100\thello_0\n"));
}

// 5. 大文件全文 Replace All（跨 4 MiB 块边界字面量 + 正则捕获组）与 .ltdiff 无损往返
void PhaseFourTests::fullFileReplaceAllAndDiffRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    constexpr qint64 kBlock = 4 * 1024 * 1024;
    QByteArray content(9 * 1024 * 1024, 'z');
    const QByteArray oldTok = QByteArrayLiteral("OLD_KEY");
    const QByteArray newTok = QByteArrayLiteral("NEW_VALUE_99");
    const QVector<qint64> offsets = {10, kBlock - 3, kBlock + 100, 2 * kBlock - 5, content.size() - 20};
    for (qint64 off : offsets) {
        for (qsizetype i = 0; i < oldTok.size(); ++i) content[off + i] = oldTok[i];
    }
    const QByteArray expected = QByteArray(content).replace(oldTok, newTok);

    const QString srcPath = dir.filePath(QStringLiteral("replace_9mb.txt"));
    QVERIFY(writeBytes(srcPath, content));
    const auto pf = PagedFile::open(srcPath);
    std::atomic<bool> stop{false};

    // 方式 A：流式导出到文件
    const QString outPath = dir.filePath(QStringLiteral("replace_9mb_out.txt"));
    const auto fileRes = LargeFileOps::replaceAll(
        pf, QString::fromUtf8(oldTok), QString::fromUtf8(newTok), false, true, outPath, stop);
    QVERIFY2(fileRes.error.isEmpty(), qPrintable(fileRes.error));
    QCOMPARE(fileRes.replacedCount, qint64(offsets.size()));
    QCOMPARE(readAll(outPath), expected);

    // 方式 B：内存 Piece Table 差量构建 + .ltdiff 持久化往返
    const auto memRes = LargeFileOps::replaceAll(
        pf, QString::fromUtf8(oldTok), QString::fromUtf8(newTok), false, true, {}, stop);
    QVERIFY2(memRes.error.isEmpty(), qPrintable(memRes.error));
    QVERIFY(memRes.appliedInMemory);
    QCOMPARE(memRes.replacedCount, qint64(offsets.size()));
    QCOMPARE(memRes.patched.size, qint64(expected.size()));
    QCOMPARE(memRes.patched.read(0, memRes.patched.size), expected);

    const QString diffPath = dir.filePath(QStringLiteral("replace.ltdiff"));
    QVERIFY(memRes.patched.writeDiff(diffPath));
    auto reloaded = PagedFile::open(srcPath);
    QVERIFY(reloaded.readDiff(diffPath));
    QCOMPARE(reloaded.read(0, reloaded.size), expected);

    // 方式 C：正则带捕获组全文件替换
    const QString rxSrc = dir.filePath(QStringLiteral("rx_src.txt"));
    const QByteArray rxText = QByteArrayLiteral("user=alice id=10\r\nuser=bob id=20\r\n");
    QVERIFY(writeBytes(rxSrc, rxText));
    const auto rxPf = PagedFile::open(rxSrc);
    const auto rxMem = LargeFileOps::replaceAll(
        rxPf, QStringLiteral(R"(user=(?<u\w+) id=(\d+))"), QStringLiteral("[$2:${u}]"), true, true, {}, stop);
    // 注意：命名分组语法为 (?<u\w+) 是无效的，这里用正确语法 (?<u>\w+)
    QVERIFY(!rxMem.error.isEmpty());
    const auto rxOk = LargeFileOps::replaceAll(
        rxPf, QStringLiteral(R"(user=(?<u>\w+) id=(\d+))"), QStringLiteral("[$2:${u}]"), true, true, {}, stop);
    QVERIFY2(rxOk.error.isEmpty(), qPrintable(rxOk.error));
    QCOMPARE(rxOk.replacedCount, qint64(2));
    QCOMPARE(rxOk.patched.read(0, rxOk.patched.size), QByteArrayLiteral("[10:alice]\r\n[20:bob]\r\n"));

    // 捕获组的代理对恰好跨越分块边界，按片段导出也应完整保留。
    const QByteArray capture = QByteArray(65535, 'a') + "😀";
    QVERIFY(writeBytes(rxSrc, capture + "\r\n"));
    const auto expanded = LargeFileOps::replaceAll(PagedFile::open(rxSrc), "^(.+)$", "$1$1$1$1",
                                                   true, true, outPath, stop);
    QVERIFY2(expanded.error.isEmpty(), qPrintable(expanded.error));
    QCOMPARE(readAll(outPath), capture.repeated(4) + "\r\n");

    // 内存替换超出编辑条数上限时必须保持原文完整，两种匹配方式都可以继续流式导出。
    const QString densePath = dir.filePath("dense.txt");
    constexpr int hits = 200'001;
    const QByteArray dense(hits, 'x');
    QVERIFY(writeBytes(densePath, dense));
    const auto denseFile = PagedFile::open(densePath);
    for (bool regex : {false, true}) {
        const auto limited = LargeFileOps::replaceAll(denseFile, "x", "yy", regex, true, {}, stop);
        QVERIFY(limited.exceededInMemoryLimit);
        QVERIFY(!limited.appliedInMemory);
        QVERIFY(!limited.error.isEmpty());
        const QString dest = dir.filePath(regex ? "regex.txt" : "literal.txt");
        const auto streamed = LargeFileOps::replaceAll(denseFile, "x", "yy", regex, true, dest, stop);
        QVERIFY2(streamed.error.isEmpty(), qPrintable(streamed.error));
        QCOMPARE(streamed.replacedCount, qint64(hits));
        QCOMPARE(readAll(dest), QByteArray(hits * 2, 'y'));
        QCOMPARE(readAll(densePath), dense);
    }
}

// 8. 拆分（按字节/按行数/按份数）与合并无损往返（含 UTF-8 BOM 与超长中文行边界安全）
void PhaseFourTests::splitAndMergeLossless() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray bom = QByteArray::fromHex("efbbbf");
    QByteArray body;
    for (int i = 0; i < 120; ++i)
        body += QStringLiteral("第%1行：测试 UTF-8 拆分与合并 ABCDEF\r\n").arg(i).toUtf8();
    body += QByteArray("超长中文单行").repeated(200) + "\r\n";
    const QString srcPath = dir.filePath(QStringLiteral("split_src.txt"));
    QVERIFY(writeBytes(srcPath, bom + body));
    const auto pf = PagedFile::open(srcPath);
    QVERIFY(pf.bom);
    std::atomic<bool> stop{false};

    // 按字节拆分（包含超长行切分，确保每个分片都是合法 UTF-8 且合并后完全无损）
    const QString byteDir = dir.filePath(QStringLiteral("by_bytes"));
    SplitOptions bOpts;
    bOpts.mode = SplitMode::ByBytes;
    bOpts.value = 1024;
    bOpts.outputDir = byteDir;
    bOpts.preserveBom = true;
    const auto bRes = LargeFileOps::splitFile(pf, bOpts, stop);
    QVERIFY2(bRes.ok, qPrintable(bRes.error));
    QVERIFY(bRes.outputFiles.size() >= 4);
    for (const auto& part : bRes.outputFiles) {
        const auto partBytes = readAll(part);
        QVERIFY(partBytes.startsWith(bom));
        QVERIFY(partBytes.isValidUtf8());
    }

    // 合并分片（关闭自动补换行，应精确还原原始字节，并剥离中间分片的 BOM）
    MergeOptions mOpts;
    mOpts.inputPaths = bRes.outputFiles;
    mOpts.outputPath = dir.filePath(QStringLiteral("merged_exact.txt"));
    mOpts.ensureNewlineBetween = false;
    const auto mRes = LargeFileOps::mergeFiles(mOpts, stop);
    QVERIFY2(mRes.ok, qPrintable(mRes.error));
    QCOMPARE(readAll(mOpts.outputPath), bom + body);

    // 按行数拆分（每份 50 行 -> 121 行拆为 3 份）并合并回比
    const QString lineDir = dir.filePath(QStringLiteral("by_lines"));
    SplitOptions lOpts;
    lOpts.mode = SplitMode::ByLines;
    lOpts.value = 50;
    lOpts.outputDir = lineDir;
    lOpts.preserveBom = false;
    const auto lRes = LargeFileOps::splitFile(pf, lOpts, stop);
    QVERIFY2(lRes.ok, qPrintable(lRes.error));
    QCOMPARE(lRes.outputFiles.size(), 3);
    MergeOptions mlOpts;
    mlOpts.inputPaths = lRes.outputFiles;
    mlOpts.outputPath = dir.filePath(QStringLiteral("merged_lines.txt"));
    mlOpts.ensureNewlineBetween = false;
    QVERIFY(LargeFileOps::mergeFiles(mlOpts, stop).ok);
    QCOMPARE(readAll(mlOpts.outputPath), body);

    // 按份数拆分：均匀行文件精确拆为 4 份并无损合并回比
    QByteArray uniformBody;
    for (int i = 0; i < 120; ++i)
        uniformBody += QStringLiteral("uniform_row_%1_0123456789abcdef\n").arg(i, 4, 10, QLatin1Char('0')).toUtf8();
    const QString uniformSrc = dir.filePath(QStringLiteral("uniform_parts.txt"));
    QVERIFY(writeBytes(uniformSrc, uniformBody));
    const QString partDir = dir.filePath(QStringLiteral("by_parts"));
    SplitOptions pOpts;
    pOpts.mode = SplitMode::ByParts;
    pOpts.value = 4;
    pOpts.outputDir = partDir;
    pOpts.preserveBom = false;
    const auto pRes = LargeFileOps::splitFile(PagedFile::open(uniformSrc), pOpts, stop);
    QVERIFY2(pRes.ok, qPrintable(pRes.error));
    QCOMPARE(pRes.outputFiles.size(), 4);
    MergeOptions mpOpts;
    mpOpts.inputPaths = pRes.outputFiles;
    mpOpts.outputPath = dir.filePath(QStringLiteral("merged_parts.txt"));
    mpOpts.ensureNewlineBetween = false;
    QVERIFY(LargeFileOps::mergeFiles(mpOpts, stop).ok);
    QCOMPARE(readAll(mpOpts.outputPath), uniformBody);

    // 合并缺少结尾换行的两个文件（自动补换行）
    const QString f1 = dir.filePath(QStringLiteral("a.txt"));
    const QString f2 = dir.filePath(QStringLiteral("b.txt"));
    QVERIFY(writeBytes(f1, QByteArrayLiteral("hello")));
    QVERIFY(writeBytes(f2, bom + QByteArrayLiteral("world")));
    MergeOptions nlOpts;
    nlOpts.inputPaths = {f1, f2};
    nlOpts.outputPath = dir.filePath(QStringLiteral("ab.txt"));
    nlOpts.ensureNewlineBetween = true;
    nlOpts.separatorEol = "\n";
    const auto nlRes = LargeFileOps::mergeFiles(nlOpts, stop);
    QVERIFY2(nlRes.ok, qPrintable(nlRes.error));
    QCOMPARE(readAll(nlOpts.outputPath), QByteArrayLiteral("hello\nworld"));
}

} // namespace litetext
