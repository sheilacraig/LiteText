#include "PhaseThreeTests.h"
#include "core/data/Query.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext::data {

void PhaseThreeTests::crossBlockRoundTrip() {
    const QByteArray input =
        QByteArray::fromHex("efbbbf") +
        QStringLiteral("编号,姓名,备注\r\n001,\"吴,𠀀\",\"前\"\"后\r\n第二行\"\r\n002,张,\r\n").toUtf8();
    for (int chunk = 1; chunk <= input.size(); ++chunk) {
        Table t;
        QVERIFY2(t.parse(input, ',', stop, chunk), qPrintable(t.error));
        QCOMPARE(t.rows(), 3);
        QCOMPARE(t.inconsistent, 0);
        QCOMPARE(t.cell(1, 0), "001");
        QCOMPARE(t.cell(1, 1), QStringLiteral("吴,𠀀"));
        QCOMPARE(t.row(1)[2], QStringLiteral("前\"后\r\n第二行"));
        QCOMPARE(output(t), input);
    }
}

void PhaseThreeTests::validation() {
    Table t;
    QVERIFY(!t.parse("a,b\n\"x,y", ',', stop));
    QVERIFY(!t.parse("a,b\nx,\"a\"b", ',', stop));
    QVERIFY(!t.parse(QByteArray("a\n\xef"), ',', stop));
    QVERIFY(t.parse("a,b\nx", ',', stop));
    QCOMPARE(t.inconsistent, 1);
    Stop cancel{true};
    QVERIFY(!t.parse("a,b", ',', cancel));
}

void PhaseThreeTests::pageIndexAndConflicts() {
    QTemporaryDir dir;
    auto path = dir.filePath("data.csv");
    QByteArray big = "a,b\r\n";
    big += QByteArray("001,\"hello,world\"\r\n").repeated(145000);
    QVERIFY(writeFile(path, big));
    Table t;
    int samples = 0;
    QVERIFY(t.open(path, ',', stop, [&](Table first) {
        ++samples;
        QCOMPARE(first.rows(), 129);
        QCOMPARE(first.cell(128, 0), "001");
    }));
    QCOMPARE(samples, 1);
    QCOMPARE(t.rows(), 145001);
    QCOMPARE(t.cell(145000, 1), "hello,world");
    QCOMPARE(t.cell(257, 0), "001");
    QVERIFY(writeFile(path, "other"));
    QVERIFY(output(t).isEmpty());
}

void PhaseThreeTests::editSortFilterFill() {
    Table t;
    QVERIFY(t.parse("a,b\n10,one\n2,two\n5,three", ',', stop));
    t.edit(2, 1, "two,2");
    QVERIFY(t.sort(0, Sort::Numeric, false, "", stop));
    QCOMPARE(t.order.first(), 2);
    QCOMPARE(t.row(2)[1], "two,2");
    QVERIFY(t.filter(0, QRegularExpression("10"), true, stop));
    QVERIFY(t.fill(1, 0, 2, "{n}-{1}", 9, -1, stop));
    Export spec;
    spec.separator = '\t';
    spec.columns = {1, 0};
    QCOMPARE(output(t, spec), QByteArray("b\ta\n9-2\t2\n8-5\t5"));
    QCOMPARE(Table::infer("one", "prefix-one"), "prefix-{value}");
    for (const auto& sample : {QStringLiteral("😀"), QStringLiteral("e\u0301"), QStringLiteral("👩‍💻")}) {
        for (const auto& src : {sample + "abc", "abc" + sample}) {
            Table unicode;
            QVERIFY(unicode.parse("value\n" + src.toUtf8(), ',', stop));
            const auto pattern = Table::infer(src, sample);
            QVERIFY(unicode.fill(0, 0, 1, pattern, 0, 1, stop));
            QCOMPARE(unicode.cell(1, 0), sample);
        }
    }
    t.resetRows();
    QCOMPARE(t.cell(1, 1), "one");
    QVERIFY(t.parse("id\n9007199254740993\n9007199254740992\n-9007199254740992\n-9007199254740993", ',', stop));
    QVERIFY(t.sort(0, Sort::Numeric, false, "", stop));
    QCOMPARE(t.order, (QVector<int>{4, 3, 2, 1}));
    QVERIFY(t.parse("value\naaa\n" + QByteArray(100, 'a') + "!", ',', stop));
    const auto before = t.order;
    QVERIFY(!t.filter(0, QRegularExpression("(*LIMIT_MATCH=100)^(a+)+$"), false, stop));
    QVERIFY(!t.error.isEmpty());
    QCOMPARE(t.order, before);
}

void PhaseThreeTests::transformations() {
    Table t, right;
    QVERIFY(t.parse("id,k,v\n01,x,1\n01,y,2\n02,x,3", ',', stop));
    QVERIFY(right.parse("id,n\n01,A\n01,B", ',', stop));
    Export s;
    s.other = 0;
    s.transform = Transform::Join;
    QCOMPARE(output(t, s, &right),
             QByteArray("id,k,v,id,n\n01,x,1,01,A\n01,x,1,01,B\n01,y,2,01,A\n01,y,2,01,B\n02,x,3,,"));
    s.other = 1;
    s.transform = Transform::Pivot;
    QCOMPARE(output(t, s), QByteArray("id,x,y\n01,1,2\n02,3,"));
    s.transform = Transform::Unpivot;
    QVERIFY(output(t, s).contains("01,k,x\n01,v,1"));
    s.transform = Transform::Combine;
    s.argument = "|";
    QVERIFY(output(t, s).contains("01,x|y,1|2"));
    s.transform = Transform::Transpose;
    QVERIFY(output(t, s).startsWith("id,01,01,02\n"));
    s.transform = Transform::Merge;
    QVERIFY(output(t, s).contains("01|x,1"));
    QVERIFY(t.parse("k,b\n01|x,2", ',', stop));
    s.transform = Transform::Split;
    QCOMPARE(output(t, s), QByteArray("k1,k2,b\n01,x,2"));
    QVERIFY(t.parse("k,b\naaa,2", ',', stop));
    s.argument = "aa";
    QCOMPARE(output(t, s), QByteArray("k1,k2,b\n,a,2"));
    s.transform = Transform::Transpose;
    QVERIFY(t.parse("k,b\n,2", ',', stop));
    QCOMPARE(output(t, s), QByteArray("k,\nb,2"));
    t.order.fill(1, Table::maxFields);
    QVERIFY(output(t, s).isEmpty());
    s.transform = Transform::Split;
    s.argument = "x";
    QVERIFY(t.parse("k,b\n" + QByteArray(Table::maxFields - 1, 'x') + ",2", ',', stop));
    QVERIFY(output(t, s).isEmpty());
}

void PhaseThreeTests::matchingLinesStream() {
    QTemporaryDir dir;
    const auto path = dir.filePath("filter.txt");
    constexpr int chunk = FileIO::kStreamChunkSize;
    constexpr int limit = 4 * 1024 * 1024;
    const auto needle = QStringLiteral("[中].");
    const auto hit = needle.toUtf8();
    // 让 CRLF 和中文字符分别跨过读取边界，再跳过一条超过发送上限的未命中行。
    QByteArray input = QByteArray(chunk - hit.size() - 2, 'a') + '\n' + hit + "\r\n";
    input += QByteArray(chunk - 4, 'b') + '\n' + hit + '\r';
    input += QByteArray(limit + chunk, 'c') + "\n中!\n" + hit;
    QVERIFY(writeFile(path, input));
    auto result = loadMatchingLines(path, needle, limit, stop);
    QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
    QCOMPARE(result.text, needle + "\r\n" + needle + '\r' + needle);
    QVERIFY(!loadMatchingLines(path, "aaa", 12, stop).error.isEmpty());
    QVERIFY(!loadMatchingLines(path, needle, 2 * hit.size(), stop).error.isEmpty());
    QVERIFY(!loadMatchingLines(path, "absent", limit, stop).error.isEmpty());
    Stop cancelled{true};
    QVERIFY(!loadMatchingLines(path, needle, limit, cancelled).error.isEmpty());
    for (const auto& name : {"UTF-16LE", "GB18030"}) {
        bool valid = false;
        auto encoded = TextCodec::encode("skip\r\n" + needle + "\r结束", name, &valid);
        QVERIFY(valid);
        if (QString(name) == "UTF-16LE") encoded.prepend(QByteArray::fromHex("fffe"));
        QVERIFY(writeFile(path, encoded));
        result = loadMatchingLines(path, needle, limit, stop);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.text, needle + '\r');
    }
}

void PhaseThreeTests::queries() {
    Query q;
    q.pattern = R"((?<key>词)(\d+))";
    q.replacement = R"($2-${key})";
    auto r = analyze("𠀀词12\r\n词34", q, stop, 100, {1});
    RegexPreview plan;
    auto sparse = analyze("𠀀词12\r\n词34", q, stop, 100, {}, &plan);
    QVERIFY(sparse.changed);
    QCOMPARE(plan.edits.size(), 2);
    QCOMPARE(plan.edits.first().start, 4);
    QCOMPARE(plan.edits.last().start, 11);
    QCOMPARE(plan.edits.last().bytes, QByteArray("34-词"));
    std::atomic<bool> cancel{false};
    plan.first = [&](Hit) { cancel = true; };
    QVERIFY(!analyze("词12词34", q, cancel, 100, {}, &plan).error.isEmpty());
    QVERIFY(plan.edits.isEmpty());
    QCOMPARE(r.count, 2);
    QCOMPARE(r.hits[1].line, 2);
    QCOMPARE(r.output, QStringLiteral("𠀀12-词\r\n词34"));
    q.pattern = "(?=a)";
    q.replacement = "_";
    QCOMPARE(analyze("aa", q, stop).output, "_a_a");
    q.pattern = "(*LIMIT_MATCH=100)^(a+)+$";
    const auto hard = "aaa\n" + QString(100, 'a') + "!";
    RegexPreview partial;
    for (const auto& failed : {analyze(hard, q, stop), analyze(hard, q, stop, 100, {}, &partial)}) {
        QVERIFY(!failed.error.isEmpty());
        QVERIFY(!failed.changed && failed.output.isEmpty() && failed.hits.isEmpty());
        QCOMPARE(failed.count, 0);
    }
    QVERIFY(partial.edits.isEmpty());
    q.pattern = "(";
    QVERIFY(!analyze("abc", q, stop).error.isEmpty());
    q.mode = Mode::Rules;
    q.pattern = "a=>b\r\nb=>c";
    QCOMPARE(analyze("a", q, stop).output, "c");
    QVERIFY(!analyze("a", q, stop, 10, {0}).error.isEmpty());
    q.pattern = "\r\n\r\n";
    QVERIFY(!analyze("a", q, stop).error.isEmpty());
    q.mode = Mode::Filter;
    q.pattern = "a\r\nb\r\n\r\n1";
    q.any = true;
    QCOMPARE(analyze("a1\nb2\nb1", q, stop).output, "a1\nb1");
    q.exclude = true;
    QCOMPARE(analyze("a1\nb2\nb1", q, stop).output, "b2\n");
    q.exclude = false;
    q.mode = Mode::Fuzzy;
    q.pattern = "world";
    QCOMPARE(analyze("hello worle\nother\n", q, stop).output, "hello worle\n");
    q.pattern = "abc😀";
    QCOMPARE(analyze("abc\nother\n", q, stop).output, "abc\n");
    q.pattern = QString(257, 'a');
    QVERIFY(!analyze("a", q, stop).error.isEmpty());
    q.mode = Mode::Frequency;
    q.pattern = "\\w+";
    QCOMPARE(analyze("x y x", q, stop).output, "2\tx\n1\ty\n");
    q.mode = Mode::Extract;
    QCOMPARE(analyze("x y x", q, stop).output, "x\ny\nx\n");
}

void PhaseThreeTests::batchFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString path = dir.filePath("x.txt");
    QVERIFY(writeFile(path, "id1\nid2"));
    QVERIFY(writeFile(dir.filePath("ignore.txt"), "id3"));
    Query q;
    q.pattern = "id(\\d)";
    q.replacement = "new$1";
    QVector<FilePreview> files;
    auto scan = [&] {
        files.clear();
        scanDirectory(dir.path(), {"*.txt"}, {"ignore*"}, q, stop, [&](FilePreview f) { files << f; });
    };
    scan();
    QCOMPARE(files.size(), 1);
    QCOMPARE(files.first().count, 2);
    QCOMPARE(applyFile(files.first(), q, {0, 1}, stop), "无变更，跳过");
    QVERIFY(applyFile(files.first(), q, {0}, stop).isEmpty());
    QCOMPARE(loadText(path, stop).text, "id1\nnew2");
    scan();
    QVERIFY(writeFile(path, "external"));
    QVERIFY(!applyFile(files.first(), q, {}, stop).isEmpty());
    QCOMPARE(loadText(path, stop).text, "external");
    q.mode = Mode::Convert;
    q.encoding = "UTF-16BE";
    scan();
    QVERIFY(applyFile(files.first(), q, {}, stop).isEmpty());
    auto src = loadText(path, stop);
    QCOMPARE(src.encoding.name, "UTF-16BE");
    QCOMPARE(src.text, "external");
}

void PhaseThreeTests::structured() {
    QString error;
    auto pretty = formatText("{\"a\":900719925474099301,\"a\":\"x:\\\"\"}", false, error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(pretty.contains("900719925474099301"));
    QCOMPARE(pretty.count("\"a\""), 2);
    formatText("{", false, error);
    QVERIFY(!error.isEmpty());
    QCOMPARE(formatText("<a><b>2</b></a>", true, error), "<a>\n  <b>2</b>\n</a>");
    formatText("<a></b>", true, error);
    QVERIFY(!error.isEmpty());
    QCOMPARE(formatText("<a><b/>tail</a>", true, error), "<a><b/>tail</a>");
    QCOMPARE(formatText("<a><!--说明--><b/></a>", true, error), "<a>\n  <!--说明-->\n  <b/>\n</a>");
    QCOMPARE(formatText("<a><!--说明-->text</a>", true, error), "<a><!--说明-->text</a>");
    QCOMPARE(Table::encode({""}, ','), QByteArray("\"\""));
}

} // namespace litetext::data
