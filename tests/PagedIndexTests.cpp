#include "PhaseFourTests.h"
#include "ui/editor/ScintillaEditorView.h"
#include "core/io/FileIO.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "core/storage/AppPaths.h"
#include <QElapsedTimer>
#include <atomic>
#include <future>
#include <thread>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseFourTests::firstPageMatchesPagedNavigation() {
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
void PhaseFourTests::parallelIndexAndCache() {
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
void PhaseFourTests::parallelSearchAndCancel() {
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

    // 构造 48 MiB 非 ASCII 文本做大小写不敏感扫描，确保在 Windows 15.6ms 定时器粒度下中途取消也能稳定命中 -1
    const QString bigCancelPath = dir.filePath(QStringLiteral("cancel_48mb.txt"));
    {
        QFile cf(bigCancelPath);
        QVERIFY(cf.open(QIODevice::WriteOnly));
        QByteArray block;
        block.reserve(4 * 1024 * 1024);
        const QByteArray unit = QByteArrayLiteral("\xC3\xA9"); // UTF-8 'é'，走完整 Unicode 折叠路径
        while (block.size() < 4 * 1024 * 1024) block.append(unit);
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
void PhaseFourTests::sliceAndForcePagedOpen() {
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

} // namespace litetext
