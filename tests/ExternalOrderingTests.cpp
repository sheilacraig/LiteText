#include "PhaseFourTests.h"
#include "core/io/LargeFileOps.h"
#include <QDir>
#include <QSet>
#include <algorithm>
#include <atomic>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {

void PhaseFourTests::sortMixedEndingsAndSplitEmptyInput() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("mixed.txt");
    const auto out = dir.filePath("sorted.txt");
    std::atomic<bool> stop{false};
    ExternalSortOptions options;
    options.runBudgetBytes = 65536;
    for (int length : {0, 65536}) {
        const QByteArray pad(length, 'x');
        for (bool trailing : {false, true}) {
            const QByteArray tail = trailing ? "\n" : "";
            const auto original = "b" + pad + "\r\nc\ra" + tail;
            QVERIFY(writeBytes(path, original));
            const auto sorted = LargeFileOps::sortExternal(PagedFile::open(path), out, options, stop);
            QVERIFY2(sorted.ok, qPrintable(sorted.error));
            QCOMPARE(readAll(out), (trailing ? "a\nb" : "a\rb") + pad + "\r\nc" + (trailing ? "\r" : ""));
            QCOMPARE(readAll(path), original);
        }
    }
    options.descending = true;
    for (bool unique : {false, true}) {
        options.unique = unique;
        QVERIFY(writeBytes(path, "\na\rb"));
        const auto sorted = LargeFileOps::sortExternal(PagedFile::open(path), out, options, stop);
        QVERIFY2(sorted.ok, qPrintable(sorted.error));
        QCOMPARE(readAll(out), QByteArray("b\na\r"));
    }
    SplitOptions parts;
    parts.outputDir = dir.path();
    for (const auto& bytes : {QByteArray{}, QByteArray::fromHex("efbbbf")}) {
        QVERIFY(writeBytes(path, bytes));
        parts.baseName = bytes.isEmpty() ? "empty" : "bom";
        const auto result = LargeFileOps::splitFile(PagedFile::open(path), parts, stop);
        QVERIFY2(result.ok, qPrintable(result.error));
        QCOMPARE(result.outputFiles.size(), 1);
        QVERIFY(QFile::exists(result.outputFiles.first()));
        QCOMPARE(readAll(result.outputFiles.first()), bytes);
    }
}

void PhaseFourTests::externalSortRejectsTruncatedChunk() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto source = dir.filePath("source.txt");
    const auto output = dir.filePath("output.txt");
    const QByteArray sample = QByteArray("row\n").repeated(3000);
    QVERIFY(writeBytes(source, sample));
    ExternalSortOptions options;
    options.runBudgetBytes = 65536;
    options.tempDir = dir.path();
    std::atomic<bool> stop{false};
    for (bool unique : {false, true}) {
        options.unique = unique;
        QVERIFY(writeBytes(output, "original"));
        bool truncated = false;
        const auto res = LargeFileOps::sortExternal(PagedFile::open(source), output, options, stop,
            [&](qint64, qint64) {
                if (truncated) return;
                const auto runs = QDir(dir.path()).entryList({"litetext_sort_*"}, QDir::Dirs | QDir::NoSymLinks);
                if (runs.size() != 1) return;
                const auto path = dir.filePath(runs.first() + "/run_0.bin");
                // 在写完首个分块、开始归并前模拟整条记录丢失。
                if (QFileInfo(path).size() > 0) truncated = QFile::resize(path, 0);
            });
        QVERIFY(truncated);
        QVERIFY(!res.ok);
        QVERIFY(!res.error.isEmpty());
        QCOMPARE(readAll(output), QByteArray("original"));
        QCOMPARE(readAll(source), sample);
    }
}

void PhaseFourTests::externalDedupeRejectsFlushFailure() {
#ifdef _WIN32
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto source = dir.filePath("source.txt");
    const auto output = dir.filePath("output.txt");
    QByteArray lines;
    for (int i = 0; i < 300; ++i) lines += QByteArray::number(i) + '\n';
    QVERIFY(writeBytes(source, lines + lines));
    QVERIFY(writeBytes(output, "original"));
    ExternalDedupeOptions options;
    options.tempDir = dir.path();
    options.memoryBudgetBytes = 4096;
    std::atomic<bool> stop{false};
    QVector<HANDLE> locks;
    const auto res = LargeFileOps::dedupeExternal(PagedFile::open(source), output, options, stop,
        [&](qint64, qint64) {
            if (!locks.isEmpty()) return;
            const auto dirs = QDir(dir.path()).entryList({"litetext_dedupe_*"}, QDir::Dirs | QDir::NoSymLinks);
            if (dirs.size() != 1) return;
            const QDir folder(dir.filePath(dirs.first()));
            // 连续写入已由 QFile 缓存，关闭前加共享锁使最后的刷新失败。
            for (const auto& name : folder.entryList({"bucket_*.bin"}, QDir::Files | QDir::NoSymLinks)) {
                const auto path = folder.filePath(name).toStdWString();
                HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (file == INVALID_HANDLE_VALUE) continue;
                OVERLAPPED pos{};
                if (LockFileEx(file, LOCKFILE_FAIL_IMMEDIATELY, 0, 65536, 0, &pos)) locks.append(file);
                else CloseHandle(file);
            }
        });
    for (HANDLE file : locks) CloseHandle(file);
    QVERIFY(!locks.isEmpty());
    QVERIFY(!res.ok);
    QVERIFY(!res.error.isEmpty());
    QCOMPARE(readAll(output), QByteArray("original"));
    QCOMPARE(readAll(source), lines + lines);
#else
    QSKIP("该故障注入依赖 Windows 文件锁");
#endif
}

// 6. 外部归并排序（强制多路归并 + 数值/降序/去重 + 空间预检 + 零临时目录残留）
void PhaseFourTests::externalSortAndDiskCheck() {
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

    // 每行单独占满 64 KiB 分块，跨越 64 路归并上限。等价键保留首次出现的大小写。
    const QByteArray suffix(64 * 1024, 'x');
    const QByteArray first = "A" + suffix;
    const QByteArray second = "b" + suffix;
    QByteArray manyRuns;
    for (int i = 0; i < 32; ++i)
        manyRuns += second + "\r\n" + first + "\r\n";
    manyRuns += "a" + suffix;
    const QString multiSrc = dir.filePath("multi.txt");
    const QString multiOut = dir.filePath("multi_sorted.txt");
    QVERIFY(writeBytes(multiSrc, manyRuns));
    ExternalSortOptions multiOpts;
    multiOpts.runBudgetBytes = 64 * 1024;
    multiOpts.caseSensitive = false;
    multiOpts.unique = true;
    multiOpts.tempDir = tmpParent;
    const auto multi = LargeFileOps::sortExternal(PagedFile::open(multiSrc), multiOut, multiOpts, stop);
    QVERIFY2(multi.ok, qPrintable(multi.error));
    QCOMPARE(multi.inputLines, qint64(65));
    QCOMPARE(multi.outputLines, qint64(2));
    QCOMPARE(readAll(multiOut), first + "\r\n" + second);
    QVERIFY(QDir(tmpParent).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
}

// 7. 外部保序去重（内存快速路径 + 强制哈希分桶两趟外存路径，严格保持首次出现顺序）
void PhaseFourTests::externalOrderPreservingDedupe() {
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

    // 单条记录就超预算时，再分桶不会缩小它。直接外排并保留首次出现的文本。
    const auto oversized = QByteArray(64 * 1024, 'x') + '\n';
    QVERIFY(writeBytes(srcPath, oversized + oversized));
    const auto fallback = LargeFileOps::dedupeExternal(PagedFile::open(srcPath), extOut, extOpts, stop);
    QVERIFY2(fallback.ok, qPrintable(fallback.error));
    QVERIFY(fallback.usedExternalBucketFallback);
    QCOMPARE(fallback.subBucketSplits, 0);
    QCOMPARE(readAll(extOut), oversized);
    QVERIFY(QDir(tmpParent).isEmpty());
}

} // namespace litetext
