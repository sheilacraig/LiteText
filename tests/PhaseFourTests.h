#pragma once

#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "core/storage/AppPaths.h"
#include "core/text/DiffEngine.h"
#include "ui/MainWindow.h"
#include "ui/data/DataTools.h"
#include "ui/editor/ScintillaDocument.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QtTest/QtTest>
#include <atomic>
#include <future>
#include <thread>

namespace litetext {

class PhaseFourTests : public QObject {
    Q_OBJECT

private:
    static bool writeBytes(const QString& path, const QByteArray& bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }

    static QByteArray readAll(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    }

private slots:
    void splitNeverOverwritesAndValidatesBoundaries() {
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

    void splitLongLineWithoutBufferingIt() {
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

    void pagedRegexPreservesEmbeddedBomAndRejectsErrors() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto src = dir.filePath("regex.txt");
        const auto out = dir.filePath("out.txt");
        const auto bom = QByteArray::fromHex("efbbbf");
        QVERIFY(writeBytes(src, bom + "abc\n" + bom + "cat\n"));
        auto file = PagedFile::open(src);
        std::atomic<bool> stop{false};
        data::Query q;
        q.pattern = "cat";
        q.replacement = "dog";
        const auto found = LargeFileOps::queryPaged(file, q, stop);
        QCOMPARE(found.hits.size(), 1);
        QCOMPARE(found.hits.first().byteStart, 7);
        const auto expected = "abc\n" + bom + "dog\n";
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

    void exportConflictsAndLateCancellation() {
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

    void frequencySpillCombinesCountsBeforeRanking() {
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
        const auto r = LargeFileOps::queryPaged(PagedFile::open(file.fileName()), q, stop, 0, 2 * 1024 * 1024);
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(r.count, 23);
        QVERIFY(r.truncated);
        QCOMPARE(r.extracted, QByteArray("6\ttop\n1\t00") + suffix + "\n");
    }

    void firstPageMatchesPagedNavigation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("page.txt");
        FileLimits limits;
        limits.forcePaged = true;
        for (const auto& tail : {QByteArray("汉字"), QByteArray("\r\nlast"), QByteArray("𠀀")}) {
            const auto bytes = QByteArray(PagedFile::windowSize - 1, 'x') + tail;
            QVERIFY(writeBytes(path, QByteArray::fromHex("efbbbf") + bytes));
            const auto pre = TextCodec::inspect(path, limits, nullptr);
            QVERIFY(pre.paged && pre.encoding.hasBom && pre.error == OpenError::None);
            QCOMPARE(pre.initialUtf8, PagedFile::open(path).page(0).bytes);
            QVERIFY(pre.initialUtf8.isValidUtf8());
        }
    }

    // 1. >=16 MiB 并行 SIMD 索引与跨 4 MiB 边界 CRLF/CR/UTF-8 精确性 + .ltidx 缓存命中与失效
    void parallelIndexAndCache() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString prevBase = AppPaths::portableBaseDir();
        AppPaths::setPortableBaseDir(dir.path());
        struct RestoreBase {
            QString prev;
            ~RestoreBase() { AppPaths::setPortableBaseDir(prev); }
        } guard{prevBase};

        // 构造 18 MiB 文件，并在精确的 4 MiB / 8 MiB / 12 MiB 块边界放跨块 \r\n、孤立 \r 和多字节中文。
        constexpr qint64 kBlock = 4 * 1024 * 1024;
        QByteArray content;
        content.reserve(18 * 1024 * 1024 + 1024);
        // 第 1 块结束于 4 MiB - 1 的 '\r'，下一块 0 字节为 '\n'（跨块 CRLF）
        QByteArray unit = QByteArrayLiteral("alpha 中文行 0123456789\n");
        while (content.size() + unit.size() < kBlock - 1) content.append(unit);
        while (content.size() < kBlock - 1) content.append('x');
        content.append('\r'); // byte kBlock - 1
        content.append('\n'); // byte kBlock (CRLF across 4 MiB boundary!)
        // 第 2 块结束于孤立 '\r' 后跟 'Z'
        while (content.size() + unit.size() < 2 * kBlock - 1) content.append(unit);
        while (content.size() < 2 * kBlock - 1) content.append('y');
        content.append('\r'); // lone CR at 8 MiB - 1
        content.append('Z');  // byte 8 MiB
        // 第 3 块使用 CRLF 行并填充到 18 MiB
        QByteArray crlfLine = QByteArrayLiteral("beta_line_with_crlf_0123456789\r\n");
        while (content.size() < 18 * 1024 * 1024) content.append(crlfLine);
        content.append("TAIL_LAST_LINE");

        // 独立单线程真值扫描行偏移
        QVector<qint64> expectedLineStarts;
        expectedLineStarts.append(0);
        for (qint64 i = 0; i < content.size(); ++i) {
            const char c = content.at(i);
            if (c == '\n') expectedLineStarts.append(i + 1);
            else if (c == '\r' && (i + 1 >= content.size() || content.at(i + 1) != '\n'))
                expectedLineStarts.append(i + 1);
        }

        const QString path = dir.filePath(QStringLiteral("index_18mb.txt"));
        QVERIFY(writeBytes(path, content));

        const auto pf = PagedFile::open(path);
        QVERIFY(pf.valid());
        QVERIFY(pf.isUnmodifiedDisk());
        std::atomic<bool> stop{false};
        const auto idx = pf.index(stop);
        QVERIFY(idx.complete);
        QCOMPARE(idx.lines, qint64(expectedLineStarts.size()));

        // 验证首行、跨 4 MiB / 8 MiB 边界附近以及尾行的双向定位完全一致
        const QVector<qint64> sampleLines = {
            1, 2, 1000,
            qint64(expectedLineStarts.size() / 4),
            qint64(expectedLineStarts.size() / 2),
            qint64(expectedLineStarts.size()) - 1,
            qint64(expectedLineStarts.size())
        };
        for (qint64 lineNo : sampleLines) {
            const qint64 gotPos = pf.positionOfLine(idx, lineNo, stop);
            QCOMPARE(gotPos, expectedLineStarts[lineNo - 1]);
            QCOMPARE(pf.lineOffsetAt(idx, gotPos, stop), lineNo - 1);
        }

        // 持久化 .ltidx 缓存保存、加载与外部修改失效
        QVERIFY(pf.saveIndexCache(idx));
        QVERIFY(QFileInfo::exists(pf.indexCachePath()));
        PagedFile::Index cached;
        QVERIFY(pf.loadIndexCache(cached));
        QVERIFY(cached.complete);
        QCOMPARE(cached.lines, idx.lines);
        QCOMPARE(cached.stride, idx.stride);
        QCOMPARE(cached.checkpoints, idx.checkpoints);

        // 1) 位翻转损坏 .ltidx -> 校验失败拒绝
        const QString cacheFile = pf.indexCachePath();
        {
            QByteArray rawCache = readAll(cacheFile);
            QVERIFY(rawCache.size() > 64);
            QByteArray flipped = rawCache;
            flipped[flipped.size() - 1] = char(flipped[flipped.size() - 1] ^ 0xFF);
            QVERIFY(writeBytes(cacheFile, flipped));
            PagedFile::Index corrupt;
            QVERIFY(!pf.loadIndexCache(corrupt));
            // 2) 截断 .ltidx -> 校验失败拒绝
            QVERIFY(writeBytes(cacheFile, rawCache.left(rawCache.size() / 2)));
            QVERIFY(!pf.loadIndexCache(corrupt));
            // 恢复有效缓存后测试 3) 同尺寸 mtime 变化 -> 旧缓存失效
            QVERIFY(writeBytes(cacheFile, rawCache));
            QVERIFY(pf.loadIndexCache(corrupt));
            QFile touch(path);
            QVERIFY(touch.open(QIODevice::ReadWrite));
            const auto oldTime = QFileInfo(path).lastModified();
            QVERIFY(touch.setFileTime(oldTime.addSecs(5), QFileDevice::FileModificationTime));
            touch.close();
            const auto pfTouched = PagedFile::open(path);
            PagedFile::Index staleTime;
            QVERIFY(!pfTouched.loadIndexCache(staleTime));
            QVERIFY(pfTouched.saveIndexCache(idx));

            // 4) 同尺寸重写源文件（文件大小不变但内容与 mtime 改变）-> 旧缓存必须失效
            QFile rewrite(path);
            QVERIFY(rewrite.open(QIODevice::ReadWrite));
            QVERIFY(rewrite.seek(0));
            QCOMPARE(rewrite.write("Z"), qint64(1));
            QVERIFY(rewrite.flush());
            QVERIFY(rewrite.setFileTime(oldTime.addSecs(10), QFileDevice::FileModificationTime));
            rewrite.close();
            const auto pfSameSize = PagedFile::open(path);
            QCOMPARE(pfSameSize.size, pfTouched.size);
            PagedFile::Index staleSameSize;
            QVERIFY(!pfSameSize.loadIndexCache(staleSameSize));
        }

        // 5) 修改磁盘文件 1 字节 -> 旧缓存必须失效
        QFile mutate(path);
        QVERIFY(mutate.open(QIODevice::Append));
        QCOMPARE(mutate.write("!"), qint64(1));
        mutate.close();
        const auto pf2 = PagedFile::open(path);
        PagedFile::Index stale;
        QVERIFY(!pf2.loadIndexCache(stale));
    }

    // 2. >=16 MiB 并行查找（前向/后向/跨块/重叠计数/大小写不敏感/取消）
    void parallelSearchAndCancel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        constexpr qint64 kBlock = 4 * 1024 * 1024;
        QByteArray content(18 * 1024 * 1024, 'b');
        // 在文件头、精确跨 4 MiB 边界、中段、跨 12 MiB 边界以及尾部写入不同标记
        const QByteArray token = QByteArrayLiteral("NEEDLE_XYZ");
        const qint64 posHead = 128;
        const qint64 posCross4M = kBlock - 4; // 跨 4 MiB 块边界！
        const qint64 posMid = 9 * 1024 * 1024 + 77;
        const qint64 posTail = content.size() - token.size() - 16;
        auto stamp = [&](qint64 at, const QByteArray& s) {
            for (qsizetype i = 0; i < s.size(); ++i) content[at + i] = s[i];
        };
        stamp(posHead, token);
        stamp(posCross4M, token);
        stamp(posMid, QByteArrayLiteral("needle_xyz")); // lowercase
        stamp(posTail, token);
        // 跨 8 MiB 边界放 4 个连续 'a'，测试非重叠计数 "aa"（4 个 'a' 应计为 2 次，不能跨块误算为 1 或 3）
        stamp(2 * kBlock - 2, QByteArrayLiteral("aaaa"));
        // 跨 12 MiB 边界放 3 个连续 'a'，应计为 1 次
        stamp(3 * kBlock - 1, QByteArrayLiteral("aaa"));

        const QString path = dir.filePath(QStringLiteral("search_18mb.txt"));
        QVERIFY(writeBytes(path, content));
        const auto pf = PagedFile::open(path);
        QVERIFY(pf.valid());

        std::atomic<bool> stop{false};
        // 前向按精确顺序查找（区分大小写）
        auto m1 = pf.search(token, 0, true, true, false, stop);
        QCOMPARE(m1.start, posHead);
        QCOMPARE(m1.end, posHead + token.size());

        auto m2 = pf.search(token, m1.end, true, true, false, stop);
        QCOMPARE(m2.start, posCross4M);

        auto m3 = pf.search(token, m2.end, true, true, false, stop);
        QCOMPARE(m3.start, posTail);

        // 后向查找跨块
        auto b1 = pf.search(token, posTail, false, true, false, stop);
        QCOMPARE(b1.start, posCross4M);
        auto b2 = pf.search(token, posCross4M, false, true, false, stop);
        QCOMPARE(b2.start, posHead);

        // 大小写不敏感前向查找能命中 posMid
        auto ci = pf.search(token, posCross4M + token.size(), true, false, false, stop);
        QCOMPARE(ci.start, posMid);

        // 并行 countOnly 精确计数（含跨块重叠模式 "aa"）
        QCOMPARE(pf.search(token, 0, true, true, true, stop).count, qint64(3));
        QCOMPARE(pf.search(token, 0, true, false, true, stop).count, qint64(4));
        QCOMPARE(pf.search(QByteArrayLiteral("aa"), 0, true, true, true, stop).count, qint64(3));
        QCOMPARE(pf.search(QByteArrayLiteral("aa"), 0, true, false, true, stop).count, qint64(3));
        QCOMPARE(pf.search(QByteArrayLiteral("NO_SUCH_TOKEN"), 0, true, true, false, stop).start, qint64(-1));

        // 预置取消令牌立即中止 + 真实运行中途异步取消
        std::atomic<bool> cancelled{true};
        QElapsedTimer t;
        t.start();
        auto mc = pf.search(QByteArrayLiteral("NO_SUCH_TOKEN"), 0, true, true, true, cancelled);
        QVERIFY(t.elapsed() < 200);
        QCOMPARE(mc.count, qint64(-1));

        // 构造足够大的 48 MiB 大小写不敏感扫描确保中途取消必然命中（严格断言返回 -1）
        const QString bigCancelPath = dir.filePath(QStringLiteral("cancel_48mb.txt"));
        {
            QFile cf(bigCancelPath);
            QVERIFY(cf.open(QIODevice::WriteOnly));
            const QByteArray block(4 * 1024 * 1024, 'q');
            for (int i = 0; i < 12; ++i) QCOMPARE(cf.write(block), block.size());
        }
        const auto pfBig = PagedFile::open(bigCancelPath);
        std::atomic<bool> liveStop{false};
        auto fut = std::async(std::launch::async, [&] {
            return pfBig.search(QByteArrayLiteral("NO_SUCH_TOKEN"), 0, true, false, true, liveStop);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        t.restart();
        liveStop = true;
        const auto liveRes = fut.get();
        QVERIFY(t.elapsed() < 500);
        QCOMPARE(liveRes.count, qint64(-1));
    }

    // 3. 按字节区间切片读取（UTF-8/CRLF 边界对齐）与强制快速浏览模式
    void sliceAndForcePagedOpen() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bom = QByteArray::fromHex("efbbbf");
        const QByteArray body = QByteArrayLiteral("你好世界\r\n第二行测试ABC\r\n第三行结尾");
        const QString path = dir.filePath(QStringLiteral("slice_utf8.txt"));
        QVERIFY(writeBytes(path, bom + body));

        // 刻意从中文 3 字节字符内部（offset = 1）和 \r\n 正中间（last = 13，即 '\n' 处）切片
        // "你好世界" 占 0..11，'\r' 在 12，'\n' 在 13 -> boundary(13) 必须回退到 12，避免劈开 CRLF！
        const auto s1 = PagedFile::readSlice(path, 1, 12);
        QVERIFY(s1.error.isEmpty());
        QVERIFY(s1.bytes.isValidUtf8());
        QCOMPARE(s1.start, qint64(0)); // 向前对齐到 "你" 的首字节
        QCOMPARE(s1.bytes, QByteArrayLiteral("你好世界"));
        QVERIFY(!s1.startsMidLine);
        QVERIFY(!s1.bytes.endsWith('\r'));

        // 从行中切入验证 startsMidLine == true
        const auto sMid = PagedFile::readSlice(path, 4, 8);
        QVERIFY(sMid.error.isEmpty());
        QCOMPARE(sMid.start, qint64(3)); // 对齐到 "好"
        QVERIFY(sMid.startsMidLine);

        // TextCodec::inspect: forcePaged
        FileLimits forceLimits;
        forceLimits.forcePaged = true;
        const auto prePaged = TextCodec::inspect(path, forceLimits, nullptr);
        QCOMPARE(prePaged.error, OpenError::None);
        QVERIFY(prePaged.paged);
        QVERIFY(prePaged.encoding.hasBom);

        // TextCodec::inspect: sliceLength（即便同时设了很小的 maxFileBytes 也不应误杀 slice，且标记 isSlice）
        FileLimits sliceLimits;
        sliceLimits.maxFileBytes = 8;
        sliceLimits.sliceStart = 1;
        sliceLimits.sliceLength = 12;
        const auto preSlice = TextCodec::inspect(path, sliceLimits, nullptr);
        QCOMPARE(preSlice.error, OpenError::None);
        QVERIFY(!preSlice.paged);
        QVERIFY(preSlice.isSlice);
        QCOMPARE(preSlice.sliceStart, qint64(0));
        QCOMPARE(preSlice.initialUtf8, s1.bytes);

        // #41: 通过 loadFromFile 以切片模式加载时不得绑定原文件路径，防止误按 Ctrl+S 截断原文件
        ScintillaEditorView sliceView;
        const auto loadedSlice = sliceView.loadFromFile(path, sliceLimits);
        QCOMPARE(loadedSlice.error, OpenError::None);
        QVERIFY(sliceView.document()->isUntitled());
        QVERIFY(sliceView.document()->filePath().isEmpty());
        QCOMPARE(sliceView.document()->allBytes(), s1.bytes);
    }

    // 4. 流式正则 / 多级筛选 / 提取 / 高频统计与流式导出文件
    void streamingQueryAndFilterToFile() {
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
    void fullFileReplaceAllAndDiffRoundTrip() {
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
    }

    // 6. 外部归并排序（强制多路归并 + 数值/降序/去重 + 空间预检 + 零临时目录残留）
    void externalSortAndDiskCheck() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // 磁盘空间预检拒绝明显超限需求
        const QString diskErr = LargeFileOps::checkDiskSpace(dir.path(), qint64(1) << 60);
        QVERIFY(!diskErr.isEmpty());

        QByteArray raw;
        QStringList expectedAsc;
        constexpr int kLines = 5000;
        for (int i = 0; i < kLines; ++i) {
            const int val = (i * 7919) % 1000;
            const QString line = QStringLiteral("%1_中文_%2").arg(val, 4, 10, QLatin1Char('0')).arg(i % 7);
            raw += line.toUtf8() + '\n';
            expectedAsc.append(line);
        }
        std::sort(expectedAsc.begin(), expectedAsc.end());

        const QString srcPath = dir.filePath(QStringLiteral("unsorted.txt"));
        QVERIFY(writeBytes(srcPath, raw));
        const auto pf = PagedFile::open(srcPath);
        const QString tmpParent = dir.filePath(QStringLiteral("sort_tmp"));
        QVERIFY(QDir().mkpath(tmpParent));
        std::atomic<bool> stop{false};

        // 刻意把 runBudgetBytes 设为 32 KiB 强制触发多路外部归并排序
        ExternalSortOptions ascOpts;
        ascOpts.runBudgetBytes = 32 * 1024;
        ascOpts.tempDir = tmpParent;
        const QString ascOut = dir.filePath(QStringLiteral("sorted_asc.txt"));
        const auto ascRes = LargeFileOps::sortExternal(pf, ascOut, ascOpts, stop);
        QVERIFY2(ascRes.ok, qPrintable(ascRes.error));
        QCOMPARE(ascRes.inputLines, qint64(kLines));
        QCOMPARE(ascRes.outputLines, qint64(kLines));
        QVERIFY(ascRes.tempPeakBytes > 0);
        QCOMPARE(QString::fromUtf8(readAll(ascOut)).split('\n', Qt::SkipEmptyParts), expectedAsc);
        // 临时目录必须自动清理干净
        QVERIFY(QDir(tmpParent).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());

        // 数值降序 + 排序去重
        const QString numSrc = dir.filePath(QStringLiteral("nums.txt"));
        QVERIFY(writeBytes(numSrc, QByteArrayLiteral("10\n2\n100\n2\n-5\n")));
        const auto numPf = PagedFile::open(numSrc);
        ExternalSortOptions numOpts;
        numOpts.numeric = true;
        numOpts.descending = true;
        numOpts.unique = true;
        const QString numOut = dir.filePath(QStringLiteral("nums_sorted.txt"));
        const auto numRes = LargeFileOps::sortExternal(numPf, numOut, numOpts, stop);
        QVERIFY2(numRes.ok, qPrintable(numRes.error));
        QCOMPARE(readAll(numOut), QByteArrayLiteral("100\n10\n2\n-5\n"));
    }

    // 7. 外部保序去重（内存快速路径 + 强制哈希分桶两趟外存路径，严格保持首次出现顺序）
    void externalOrderPreservingDedupe() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray raw;
        QStringList expected;
        QSet<QString> seen;
        constexpr int kLines = 6000;
        for (int i = 0; i < kLines; ++i) {
            const int keyId = (i * 3571 + 17) % 1200;
            const QString line = QStringLiteral("记录_%1_payload_%2").arg(keyId).arg(keyId % 13);
            raw += line.toUtf8() + '\n';
            if (!seen.contains(line)) {
                seen.insert(line);
                expected.append(line);
            }
        }
        const QString srcPath = dir.filePath(QStringLiteral("dupes.txt"));
        QVERIFY(writeBytes(srcPath, raw));
        const auto pf = PagedFile::open(srcPath);
        const QString tmpParent = dir.filePath(QStringLiteral("dedupe_tmp"));
        QVERIFY(QDir().mkpath(tmpParent));
        std::atomic<bool> stop{false};

        // 路径 A：内存快速路径
        ExternalDedupeOptions fastOpts;
        fastOpts.memoryBudgetBytes = 32 * 1024 * 1024;
        const QString fastOut = dir.filePath(QStringLiteral("deduped_fast.txt"));
        const auto fastRes = LargeFileOps::dedupeExternal(pf, fastOut, fastOpts, stop);
        QVERIFY2(fastRes.ok, qPrintable(fastRes.error));
        QCOMPARE(fastRes.outputLines, qint64(expected.size()));
        QCOMPARE(QString::fromUtf8(readAll(fastOut)).split('\n', Qt::SkipEmptyParts), expected);

        // 路径 B：强制 32 KiB 预算触发 2 趟哈希分桶外部保序去重
        ExternalDedupeOptions extOpts;
        extOpts.memoryBudgetBytes = 32 * 1024;
        extOpts.tempDir = tmpParent;
        const QString extOut = dir.filePath(QStringLiteral("deduped_ext.txt"));
        const auto extRes = LargeFileOps::dedupeExternal(pf, extOut, extOpts, stop);
        QVERIFY2(extRes.ok, qPrintable(extRes.error));
        QCOMPARE(extRes.inputLines, qint64(kLines));
        QCOMPARE(extRes.outputLines, qint64(expected.size()));
        QVERIFY(extRes.tempPeakBytes > 0);
        // 严格顺序完全一致（不是排序后的顺序！）
        QCOMPARE(QString::fromUtf8(readAll(extOut)).split('\n', Qt::SkipEmptyParts), expected);
        QVERIFY(QDir(tmpParent).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
    }

    // 8. 拆分（按字节/按行数/按份数）与合并无损往返（含 UTF-8 BOM 与超长中文行边界安全）
    void splitAndMergeLossless() {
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

    // 9. UI 集成：状态栏快速浏览模式按钮、FindReplaceBar 大文件全文替换 + 一步撤销、SearchPanel 大文件正则替换
    void uiPagedReplaceUndoModeToggleAndSearchPanel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString prevBase = AppPaths::portableBaseDir();
        AppPaths::setPortableBaseDir(dir.path());
        struct RestoreBase {
            QString prev;
            ~RestoreBase() { AppPaths::setPortableBaseDir(prev); }
        } guard{prevBase};

        QByteArray content;
        for (int i = 0; i < 200; ++i)
            content += QStringLiteral("item_%1 alpha_token value=%2\n").arg(i, 3, 10, QLatin1Char('0')).arg(i).toUtf8();
        const QString path = dir.filePath(QStringLiteral("ui_paged.txt"));
        QVERIFY(writeBytes(path, content));

        MainWindow win(false);
        // 回归守卫：绝不引入名为 pagedControls 的控件
        QVERIFY(!win.findChild<QWidget*>(QStringLiteral("pagedControls")));
        auto* largeMenu = win.menuBar()->findChild<QMenu*>(QStringLiteral("largeFileMenu"));
        QVERIFY(largeMenu != nullptr);

        FileLimits limits;
        limits.forcePaged = true;
        auto* view = win.openFile(path, false, limits);
        QVERIFY(view != nullptr);
        auto doc = win.currentScintillaView()->scintillaDocument();
        QVERIFY(doc->isPaged());

        // 状态栏应显示「快速浏览」模式切换按钮
        auto* modeBtn = win.findChild<QToolButton*>(QStringLiteral("documentModeButton"));
        QVERIFY(modeBtn != nullptr);
        QCOMPARE(modeBtn->text(), QStringLiteral("快速浏览"));

        // FindReplaceBar 全文替换 + Ctrl+Z 一步撤销
        auto* bar = win.findReplaceBar();
        bar->openReplace();
        bar->setQueryText(QStringLiteral("alpha_token"));
        bar->setReplaceText(QStringLiteral("OMEGA_TOKEN"));
        bar->setMatchCase(true);
        bar->replaceAllAction();
        QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing() && bar->lastReplacementCount() == 200, 10000);

        const auto afterReplace = doc->pagedSnapshot();
        QVERIFY(afterReplace != nullptr);
        const QByteArray expectedReplaced = QByteArray(content).replace("alpha_token", "OMEGA_TOKEN");
        QCOMPARE(afterReplace->read(0, afterReplace->size), expectedReplaced);

        // 一步撤销恢复原文
        QVERIFY(doc->canUndo());
        doc->undo();
        const auto afterUndo = doc->pagedSnapshot();
        QCOMPARE(afterUndo->read(0, afterUndo->size), content);
        QVERIFY(!doc->isModified());

        // SearchPanel 支持大文件全文正则预览与全文替换
        for (auto* act : largeMenu->actions()) {
            if (act->objectName() == QStringLiteral("largeFile.search")) act->trigger();
        }
        auto* panel = win.findChild<QDockWidget*>(QStringLiteral("dataSearch"));
        QVERIFY(panel != nullptr);
        auto* patternEdit = panel->findChild<QPlainTextEdit*>();
        QVERIFY(patternEdit != nullptr);
        patternEdit->setPlainText(QStringLiteral(R"(value=(\d+))"));
        for (auto* e : panel->findChildren<QLineEdit*>()) {
            if (e->placeholderText().startsWith(QStringLiteral("替换为"))) e->setText(QStringLiteral("V[$1]"));
        }
        QPushButton *searchBtn = nullptr, *applyBtn = nullptr;
        for (auto* b : panel->findChildren<QPushButton*>()) {
            if (b->text() == QStringLiteral("查找并预览")) searchBtn = b;
            if (b->text() == QStringLiteral("应用勾选")) applyBtn = b;
        }
        QVERIFY(searchBtn && applyBtn);
        searchBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(searchBtn->isEnabled() && applyBtn->isEnabled(), 10000);
        auto* tree = panel->findChild<QTreeWidget*>();
        QVERIFY(tree != nullptr);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("200"));

        applyBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(searchBtn->isEnabled() && doc->isModified(), 10000);
        const auto afterRegex = doc->pagedSnapshot();
        QVERIFY(afterRegex->read(0, 128).contains("V[0]"));
        QVERIFY(!afterRegex->read(0, 128).contains("value=0"));

        // 同样支持一步撤销
        doc->undo();
        QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size), content);
    }

    // 10. 评审缺陷专项回归：#27/#44 分页单点替换、#36/#63/#73 取消不报成功且无残余文件、#37 数字+去重不丢行、
    //     #38 递归哈希子桶、#39/#40 频次默认输出与非法模式拒绝、#52 替换撤销保留脏标记、#56 拒绝非 UTF-8、#1/#2 Diff 取消
    void reviewRegressionFixes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString prevBase = AppPaths::portableBaseDir();
        AppPaths::setPortableBaseDir(dir.path());
        struct RestoreBase {
            QString prev;
            ~RestoreBase() { AppPaths::setPortableBaseDir(prev); }
        } guard{prevBase};

        // 1) #27 & #44 & #52: 分页单点替换只替换当前选中命中 + 只读守卫 + 替换前有未保存修改撤销后仍为 modified
        {
            const QByteArray orig = QByteArrayLiteral("alpha alpha alpha\n");
            const QString p = dir.filePath(QStringLiteral("replace_one.txt"));
            QVERIFY(writeBytes(p, orig));
            MainWindow win(false);
            FileLimits lim;
            lim.forcePaged = true;
            QVERIFY(win.openFile(p, false, lim) != nullptr);
            auto doc = win.currentScintillaView()->scintillaDocument();
            QVERIFY(doc->isPaged());
            auto* bar = win.findReplaceBar();
            bar->openReplace();
            bar->setQueryText(QStringLiteral("alpha"));
            bar->setReplaceText(QStringLiteral("BETA"));
            bar->setMatchCase(true);
            doc->setByteSelection(0, 5);
            bar->replaceOneAction();
            // 只能替换第 1 处，绝不能替换整篇文档！
            QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                     QByteArrayLiteral("BETA alpha alpha\n"));

            // 只读模式下单次替换无效
            doc->setReadOnlyMode(true);
            doc->setByteSelection(5, 10);
            bar->replaceOneAction();
            QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                     QByteArrayLiteral("BETA alpha alpha\n"));
            doc->setReadOnlyMode(false);

            // #52: 当前页有未保存改动（undo 栈此时为空），再执行全文件替换并 Ctrl+Z 撤销 -> 必须保持 isModified()==true！
            QVERIFY(doc->isModified());
            bar->replaceAllAction();
            QTRY_VERIFY_WITH_TIMEOUT(!bar->isReplacing() && bar->lastReplacementCount() == 2, 10000);
            QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                     QByteArrayLiteral("BETA BETA BETA\n"));
            doc->undo();
            QCOMPARE(doc->pagedSnapshot()->read(0, doc->pagedSnapshot()->size),
                     QByteArrayLiteral("BETA alpha alpha\n"));
            QVERIFY(doc->isModified());
            QVERIFY(doc->canUndo());
            doc->undo();
            QCOMPARE(doc->allBytes(), QByteArrayLiteral("alpha alpha alpha\n"));
            QVERIFY(!doc->isModified());
            doc->redo();
            QCOMPARE(doc->allBytes(), QByteArrayLiteral("BETA alpha alpha\n"));
            doc->redo();
            QCOMPARE(doc->allBytes(), QByteArrayLiteral("BETA BETA BETA\n"));
        }

        // 2) #36 & #63 & #73: 运行中途取消必须返回 ok=false，且不残留输出文件或已提交分片
        {
            QByteArray raw;
            for (int i = 0; i < 4000; ++i) raw += QStringLiteral("line_%1_payload_abcdef\n").arg(i).toUtf8();
            const QString src = dir.filePath(QStringLiteral("cancel_src.txt"));
            QVERIFY(writeBytes(src, raw));
            const auto pf = PagedFile::open(src);

            // 取消 sortExternal
            std::atomic<bool> stopSort{false};
            const QString sortOut = dir.filePath(QStringLiteral("cancel_sort.txt"));
            ExternalSortOptions sOpts;
            sOpts.runBudgetBytes = 32 * 1024;
            const auto sr = LargeFileOps::sortExternal(pf, sortOut, sOpts, stopSort,
                [&](qint64, qint64) { stopSort = true; });
            QVERIFY(!sr.ok);
            QVERIFY(!sr.error.isEmpty());
            QVERIFY(!QFileInfo::exists(sortOut));

            // 取消 dedupeExternal
            std::atomic<bool> stopDedupe{false};
            const QString dedupeOut = dir.filePath(QStringLiteral("cancel_dedupe.txt"));
            const auto dr = LargeFileOps::dedupeExternal(pf, dedupeOut, {}, stopDedupe,
                [&](qint64, qint64) { stopDedupe = true; });
            QVERIFY(!dr.ok);
            QVERIFY(!dr.error.isEmpty());
            QVERIFY(!QFileInfo::exists(dedupeOut));

            // 取消 filterToFile
            std::atomic<bool> stopFilt{false};
            const QString filtOut = dir.filePath(QStringLiteral("cancel_filter.txt"));
            data::Query fq;
            fq.mode = data::Mode::Filter;
            fq.pattern = QStringLiteral("line_");
            const auto fr = LargeFileOps::filterToFile(pf, fq, filtOut, stopFilt,
                [&](qint64, qint64) { stopFilt = true; });
            QVERIFY(!fr.ok);
            QVERIFY(!fr.error.isEmpty());
            QVERIFY(!QFileInfo::exists(filtOut));

            // 取消 splitFile（先产生至少 1 个已提交分片再取消，确认回滚清理全部残余分片）
            std::atomic<bool> stopSplit{false};
            const QString splitDir = dir.filePath(QStringLiteral("cancel_split"));
            SplitOptions spOpts;
            spOpts.mode = SplitMode::ByLines;
            spOpts.value = 10;
            spOpts.outputDir = splitDir;
            const auto spr = LargeFileOps::splitFile(pf, spOpts, stopSplit,
                [&](qint64, qint64) { stopSplit = true; });
            QVERIFY(!spr.ok);
            QVERIFY(spr.outputFiles.isEmpty());
            QVERIFY(QDir(splitDir).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        }

        // 3) #37: 数值排序 + 去重绝不能把不同非数字行或 "1"/"1.0"/" 1 " 静默合并
        {
            const QString p = dir.filePath(QStringLiteral("num_unique.txt"));
            QVERIFY(writeBytes(p, QByteArrayLiteral("foo\nbar\nfoo\n1\n1.0\n 1 \n1\n2\n")));
            const auto pf = PagedFile::open(p);
            ExternalSortOptions opts;
            opts.numeric = true;
            opts.unique = true;
            std::atomic<bool> stop{false};
            const QString out = dir.filePath(QStringLiteral("num_unique_out.txt"));
            const auto r = LargeFileOps::sortExternal(pf, out, opts, stop);
            QVERIFY2(r.ok, qPrintable(r.error));
            const auto lines = QString::fromUtf8(readAll(out)).split('\n', Qt::SkipEmptyParts);
            // 仅去除完全重复的 "foo" 和 "1"，保留 "bar", "foo", " 1 ", "1", "1.0", "2" 共 6 行
            QCOMPARE(lines.size(), 6);
            QVERIFY(lines.contains(QStringLiteral("foo")));
            QVERIFY(lines.contains(QStringLiteral("bar")));
            QVERIFY(lines.contains(QStringLiteral("1")));
            QVERIFY(lines.contains(QStringLiteral("1.0")));
            QVERIFY(lines.contains(QStringLiteral(" 1 ")));
            QVERIFY(lines.contains(QStringLiteral("2")));
        }

        // 4) #38 & 7.B: 高基数 + 4 KiB 预算确保真实触发递归子桶拆分（严格断言 subBucketSplits > 0），保序无残留
        {
            QByteArray raw;
            QStringList expected;
            QSet<QString> seen;
            for (int i = 0; i < 10000; ++i) {
                const int id = (i * 997 + 3) % 9000;
                const QString line = QStringLiteral("uniq_key_%1_payload_0123456789abcdef_0123456789abcdef_extra")
                                         .arg(id, 5, 10, QLatin1Char('0'));
                raw += line.toUtf8() + '\n';
                if (!seen.contains(line)) {
                    seen.insert(line);
                    expected.append(line);
                }
            }
            const QString p = dir.filePath(QStringLiteral("subbucket_src.txt"));
            QVERIFY(writeBytes(p, raw));
            const QString tmpParent = dir.filePath(QStringLiteral("subbucket_tmp"));
            QVERIFY(QDir().mkpath(tmpParent));
            ExternalDedupeOptions opts;
            opts.memoryBudgetBytes = 4 * 1024; // 128 桶每桶 ~70 唯一键 × ~112 B ≈ 7.8 KiB > 4 KiB -> 必触发递归子桶
            opts.tempDir = tmpParent;
            std::atomic<bool> stop{false};
            const QString out = dir.filePath(QStringLiteral("subbucket_out.txt"));
            const auto r = LargeFileOps::dedupeExternal(PagedFile::open(p), out, opts, stop);
            QVERIFY2(r.ok, qPrintable(r.error));
            QVERIFY2(r.subBucketSplits > 0, "Expected recursive sub-bucket split to be triggered");
            QCOMPARE(r.outputLines, qint64(expected.size()));
            QCOMPARE(QString::fromUtf8(readAll(out)).split('\n', Qt::SkipEmptyParts), expected);
            QVERIFY(QDir(tmpParent).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        }

        // 5) #39 & #40: queryPaged 频次统计默认 extractByteLimit==0 正常输出 + 拒绝不支持模式
        {
            const QString p = dir.filePath(QStringLiteral("freq_default.txt"));
            QVERIFY(writeBytes(p, QByteArrayLiteral("cat dog cat\n")));
            const auto pf = PagedFile::open(p);
            std::atomic<bool> stop{false};
            data::Query q;
            q.mode = data::Mode::Frequency;
            q.pattern = QStringLiteral("[a-z]+");
            const auto fr = LargeFileOps::queryPaged(pf, q, stop); // default extractByteLimit = 0
            QVERIFY(fr.error.isEmpty());
            QVERIFY(fr.extracted.contains("2\tcat\n"));
            QVERIFY(fr.extracted.contains("1\tdog\n"));

            q.mode = data::Mode::Rules;
            QVERIFY(!LargeFileOps::queryPaged(pf, q, stop).error.isEmpty());
            q.mode = data::Mode::Fuzzy;
            QVERIFY(!LargeFileOps::queryPaged(pf, q, stop).error.isEmpty());
        }

        // 6) #56 & 7.A: 非 UTF-8（首段即非法，或前 300 KiB 合法 ASCII 后部混入 GBK 坏字节）均须严格拒绝，绝不静默损字
        {
            const QString u16 = dir.filePath(QStringLiteral("utf16.txt"));
            QVERIFY(writeBytes(u16, QByteArray::fromHex("fffe41004200")));
            const QString gb = dir.filePath(QStringLiteral("gb18030.txt"));
            QVERIFY(writeBytes(gb, QByteArray::fromHex("d6d0cec40a"))); // "中文\n" in GBK
            FileLimits lim;
            lim.forcePaged = true;
            QVERIFY(TextCodec::inspect(u16, lim, nullptr).error != OpenError::None);
            QVERIFY(TextCodec::inspect(gb, lim, nullptr).error != OpenError::None);

            // 首 300 KiB 合法 ASCII，尾部混入 GBK 字节 -> streamLines 流式处理全程拦截并禁止写出残缺输出
            QByteArray lateBad = QByteArray("valid_ascii_line_0123456789\n").repeated(12000);
            lateBad += QByteArray::fromHex("d6d0cec40a");
            const QString latePath = dir.filePath(QStringLiteral("late_gbk.txt"));
            QVERIFY(writeBytes(latePath, lateBad));
            std::atomic<bool> stop{false};
            const QString badSortOut = dir.filePath(QStringLiteral("late_gbk_sorted.txt"));
            const auto badSort = LargeFileOps::sortExternal(PagedFile::open(latePath), badSortOut, {}, stop);
            QVERIFY(!badSort.ok);
            QVERIFY(badSort.error.contains(QStringLiteral("UTF-8")));
            QVERIFY(!QFileInfo::exists(badSortOut));
            const QString badDedupeOut = dir.filePath(QStringLiteral("late_gbk_deduped.txt"));
            const auto badDedupe = LargeFileOps::dedupeExternal(PagedFile::open(latePath), badDedupeOut, {}, stop);
            QVERIFY(!badDedupe.ok);
            QVERIFY(badDedupe.error.contains(QStringLiteral("UTF-8")));
            QVERIFY(!QFileInfo::exists(badDedupeOut));
        }

        // 7) #1/#2: DiffEngine 取消契约
        {
            std::atomic<bool> stop{true};
            QVERIFY(DiffEngine::compute(QStringLiteral("abc"), QStringLiteral("xyz"), &stop).isEmpty());
        }
    }
};

} // namespace litetext
