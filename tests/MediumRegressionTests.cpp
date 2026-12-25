#include "PhaseFourTests.h"
#include "app/DraftSessionController.h"
#include "ui/MainWindow.h"
#include "ai/AiSettings.h"
#include "ai/AiRequestBuilder.h"
#include "ai/provider/OpenAiCompatibleProvider.h"
#include "core/io/FileIO.h"
#include "core/io/AtomicFileWriter.h"
#include "core/storage/JsonConfigStore.h"
#include "ui/widgets/FindReplaceBar.h"
#include "core/io/TextCodec.h"
#include "core/io/LargeFileOps.h"
#include "core/storage/DraftStore.h"
#include "core/text/DiffEngine.h"
#include "core/text/LiteralMatcher.h"
#include "core/text/GraphemeUtils.h"
#include "core/text/ReplaceOrchestrator.h"
#include "core/data/Table.h"
#include "core/data/Query.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

void PhaseFourTests::verifyEncodedInputAndBom() {
    QTemporaryDir dir;
    const auto path = dir.filePath("encoding.txt");
    const auto longName = dir.filePath(QString(230, 'x') + ".txt");
    const QByteArray payload(5 * 1024 * 1024, 'x');
    const auto saved = AtomicFileWriter::writeBytes(longName, payload, false);
    QVERIFY2(saved.error == SaveError::None, qPrintable(saved.errorMessage));
    QCOMPARE(FileIO::queryDiskMeta(longName).fileSize, payload.size());
    QCOMPARE(AtomicFileWriter::writeBytes(longName, payload, false).error, SaveError::None);
    QCOMPARE(readAll(longName), payload);
    const auto failed = AtomicFileWriter::writeStream(longName, false, [](const auto& writer) {
        writer("aborted", 7);
        return false;
    });
    QVERIFY(failed.error != SaveError::None);
    QCOMPARE(readAll(longName), payload);
    QVERIFY(writeBytes(path, QByteArray(16 * 1024 * 1024, ' ') + "{}"));
    QVERIFY(!JsonConfigStore::readObject(path).has_value());
    QVERIFY(writeBytes(path, QByteArray(500, '\x01') + QByteArray::fromHex("d6d0")));
    QCOMPARE(TextCodec::inspect(path, {}, nullptr).error, OpenError::SuspectedBinary);
    QVERIFY(!FileIO::streamReadPayload(path, true, [](const char*, int) { return true; }));
    for (const QString name : {"GB18030", "UTF-16LE", "UTF-16BE"}) {
        const int width = name == "GB18030" ? 1 : 2;
        const auto original = QString(FileIO::kStreamChunkSize / width - 1, 'A') + QStringLiteral("𠀀中文\r\n");
        bool valid = false;
        const auto bytes = TextCodec::encode(original, name, &valid);
        QVERIFY(valid);
        QVERIFY(writeBytes(path, bytes));
        FileLimits limits;
        limits.requestedEncoding = name;
        const auto pre = TextCodec::inspect(path, limits, nullptr);
        QVERIFY2(pre.error == OpenError::None, qPrintable(pre.errorMessage));
        QCOMPARE(pre.initialUtf8, original.toUtf8());
        limits.maxSingleLineBytes = 4;
        QCOMPARE(TextCodec::inspect(path, limits, nullptr).error, OpenError::ExceedsLineLengthLimit);
        std::atomic<bool> stop{true};
        QCOMPARE(TextCodec::inspect(path, limits, &stop).error, OpenError::Cancelled);
    }
}

void PhaseFourTests::guardPagedDataAndDraftPaths() {
    QTemporaryDir dir;
    const auto path = dir.filePath("page.txt");
    const auto out = dir.filePath("existing.txt");
    const auto emoji = QStringLiteral("😀").toUtf8();
    QVERIFY(writeBytes(path, emoji + "\r\nline"));
    for (int pos = 0; pos < 4; ++pos)
        QCOMPARE(PagedFile::readSlice(path, pos, 1).bytes, emoji);
    auto file = PagedFile::open(path);
    std::atomic<bool> stop{true};
    QVERIFY(file.lineBounds(2, stop).first < 0);
    PagedFile::Index invalid{{0}, 1, 2, true}, loaded;
    QVERIFY(file.saveIndexCache(invalid));
    QVERIFY(!file.loadIndexCache(loaded));
    stop = false;
    QVERIFY(writeBytes(out, "original"));
    for (const char invalidByte : {'\0', char(0xff)}) {
        QVERIFY(writeBytes(path, QByteArray("a\n").repeated(160000) + invalidByte));
        file = PagedFile::open(path);
        const auto result = LargeFileOps::replaceAll(file, "a", "b", false, true, out, stop);
        QVERIFY(!result.error.isEmpty());
        QCOMPARE(readAll(out), QByteArray("original"));
    }
    DraftStore drafts(dir.filePath("drafts"));
    QByteArray content;
    QVERIFY(!drafts.saveDraftContent("../invalid", "text"));
    QVERIFY(!drafts.loadDraftContent("../invalid", content));
    DraftSession unsafe;
    unsafe.drafts.push_back({"../invalid", "invalid"});
    QVERIFY(!drafts.saveSession(unsafe));
    const auto id = drafts.generateDraftId();
    QVERIFY(drafts.saveDraftContent(id, "text"));
    QVERIFY(drafts.loadDraftContent(id, content));
    QCOMPARE(content, QByteArray("text"));
}

void PhaseFourTests::retryDraftFlushAndClearStaleMarks() {
    QTemporaryDir dir;
    MainWindow window(false);
    auto* drafts = window.draftController();
    drafts->enable(dir.filePath("drafts"));
    drafts->setAutomaticFlushEnabled(false);
    auto* view = window.currentScintillaView();
    auto doc = view->scintillaDocument();
    view->setInitialContent("abc", false);
    QVERIFY(doc->beginReplacement(doc->contentVersion()));
    QSignalSpy done(drafts, &DraftSessionController::flushFinished);
    const auto ticket = drafts->requestFlush(2000);
    QTimer::singleShot(80, &window, [doc] { doc->finishReplacement(false, {}); });
    auto completed = [&] {
        for (const auto& item : done)
            if (item.first().toULongLong() == ticket && item.last().toBool()) return true;
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(completed(), 1500);
    QVERIFY(!view->draftId().isEmpty());
    const auto target = dir.filePath("existing.txt");
    {
        ScintillaEditorView old;
        old.setInitialContent("old", false);
        auto original = old.scintillaDocument();
        QCOMPARE(original->saveToFile(target, false).error, SaveError::None);
        original->setByteSelection(0, 2);
        original->applyMark(TextMarks::Bold);
    }
    const auto marks = TextMarks::storagePath("file:" + FileIO::canonicalPathKey(target));
    QVERIFY(QFileInfo::exists(marks));
    QCOMPARE(doc->saveToFile(target, false).error, SaveError::None);
    QVERIFY(!QFileInfo::exists(marks));
}

void PhaseFourTests::preserveGraphemesAndCompareLongText() {
    std::atomic<bool> stop{false};
    QCOMPARE(GraphemeUtils::countGraphemes(QByteArray("a\r\nb"), stop), 3);
    QCOMPARE(GraphemeUtils::utf8OffsetToGraphemeColumn(QStringLiteral("a😀b").toUtf8(), 3), 1);
    stop = true;
    QCOMPARE(GraphemeUtils::countGraphemes(QByteArray("a\r\nb"), stop), -1);
    int hits = 0;
    QVERIFY(scanLiteralMatches(QByteArray::fromHex("c0c1"), QStringLiteral("à").toUtf8(), false,
                               [&](int64_t, int64_t) { ++hits; return true; }));
    QCOMPARE(hits, 0);
    for (const auto& middle : {QString(2200, 'x'), QString("line\r").repeated(700)}) {
        const auto diff = DiffEngine::compute("a\r" + middle + "a", "b\r" + middle + "b");
        QVERIFY(std::any_of(diff.cbegin(), diff.cend(), [&](const auto& part) {
            return part.kind == DiffSegment::Kind::Equal && part.text.contains(middle);
        }));
    }
}

void PhaseFourTests::boundTableOperationsAndProtectCsv() {
    data::Table table;
    std::atomic<bool> stop{false};
    data::Table wide;
    QVERIFY(!wide.parse(QByteArray(data::Table::maxFields, ','), ',', stop));
    QVERIFY(!wide.error.isEmpty());
    QVERIFY(table.parse(QStringLiteral("ip,name\n+1.2.3.4,😀é\n 1.2.3.4,样本\n1.2.3.4,正常").toUtf8(), ',', stop));
    QVERIFY(table.sort(0, data::Sort::IP, false, {}, stop));
    QCOMPARE(table.lastSortInvalid, 2);
    table.resetRows();
    QVERIFY(!table.fill(1, 0, 1, "{999999999999999}", 0, 0, stop));
    QVERIFY(!table.fill(1, 0, 1, "{left:99999999999}", 0, 0, stop));
    QVERIFY(table.fill(1, 0, 1, "{left:1}|{right:1}", 0, 0, stop));
    QCOMPARE(table.cell(1, 1), QStringLiteral("😀|é"));
    QCOMPARE(data::Table::encode({"=1", " @2", "ok"}, ',', true), QByteArray("'=1,' @2,ok"));
    QCOMPARE(data::Table::encode({"=1"}, ','), QByteArray("=1"));
    data::Export spec;
    spec.transform = data::Transform::Transpose;
    QByteArray result;
    QVERIFY(table.write(spec, [&](const char* bytes, int n) { result.append(bytes, n); return true; }, stop));
    QVERIFY(result.startsWith("ip,+1.2.3.4, 1.2.3.4,1.2.3.4"));
}

void PhaseFourTests::validateAiEndpointAndCredentials() {
    QTemporaryDir dir;
    const auto path = dir.filePath("settings.json");
    const QString a = "https://a.example", b = "https://b.example";
    QCOMPARE(AiSettings::normalizeEndpointKey("https://A.example:443/"), a);
    QCOMPARE(AiSettings::normalizeEndpointKey("http://a.example:80/"), QString("http://a.example"));
    QVERIFY(AiSettings::normalizeEndpointKey("https://user@a.example").isEmpty());
    QVERIFY(AiSettings::normalizeEndpointKey("https:///path").isEmpty());
    AiSettings s;
    s.endpointUrl = a;
    s.apiKey = "test-only";
    s.persistApiKeyEncrypted = true;
#ifdef Q_OS_WIN
    QVERIFY(AiSettingsStore::save(s, path));
    QCOMPARE(AiSettingsStore::load(path).apiKey, s.apiKey);
    auto obj = QJsonDocument::fromJson(readAll(path)).object();
    const auto map = obj["endpointApiKeysProtected"].toObject();
    QVERIFY(!map.value(a).toString().isEmpty());
    obj["endpointUrl"] = b;
    obj["endpointApiKeysProtected"] = QJsonObject{{b, map.value(a)}};
    QVERIFY(writeBytes(path, QJsonDocument(obj).toJson()));
    const auto tampered = AiSettingsStore::load(path);
    QVERIFY(tampered.apiKey.isEmpty());
    QVERIFY(tampered.unavailableKeyEndpoints.contains(b));
#endif
    QVERIFY(writeBytes(path, R"({"timeoutMs":-1,"inlineDelayMs":999999,"inlineConfidence":20})"));
    const auto settings = AiSettingsStore::load(path);
    QCOMPARE(settings.timeoutMs, 1000);
    QCOMPARE(settings.inlineDelayMs, 10000);
    QCOMPARE(settings.inlineConfidence, 1.);
}

void PhaseFourTests::validateAiPayloadAndSelection() {
    OpenAiCompatibleProvider provider;
    AiStreamChunk chunk;
    QVERIFY(provider.parseSseDataPayload(R"({"choices":[],"prompt_filter_results":[]})", chunk));
    QString text;
    QVERIFY(!provider.parseNonStreamBody(R"({"choices":[{"message":{"content":"incomplete"}}]})", text));
    QVERIFY(!provider.parseNonStreamBody(R"({"choices":[{"message":{},"finish_reason":"stop"}]})", text));
    AiRequestSnapshot snap;
    snap.attachmentName = "sample.txt";
    snap.attachmentUtf8 = "data";
    snap.confidenceThreshold = 0.5;
    snap.webSearch = true;
    const auto preview = snap.buildHumanPreview();
    QVERIFY(preview.contains("sample.txt") && preview.contains("logprobs") && preview.contains("联网搜索已开启"));
    ScintillaEditorView view;
    auto doc = view.scintillaDocument();
    const QByteArray big(AiRequestSnapshot::maxSelectionBytes + 1, 'a');
    QVERIFY(doc->replaceRange(0, 0, big, doc->contentVersion()));
    doc->setByteSelection(0, big.size());
    auto invalid = AiRequestBuilder::buildChatSnapshot({}, {}, "hi", doc.get(), true);
    QVERIFY(!invalid.validationError.isEmpty());
    QVERIFY(invalid.originalSelectionText.isEmpty());
    QVERIFY(!AiRequestBuilder::isSnapshotValidForSend(invalid, {}, doc.get()));
}

void PhaseFourTests::preservePagedUndoAndSharedNotifications() {
    ScintillaEditorView view;
    auto doc = view.scintillaDocument();
    {
        ScintillaEditorView other(doc);
        const auto version = doc->contentVersion();
        other.send(SCI_ADDTEXT, 1, reinterpret_cast<sptr_t>("x"));
        QCOMPARE(doc->contentVersion(), version + 1);
    }
    QTemporaryDir dir;
    const auto path = dir.filePath("paged.txt");
    QVERIFY(writeBytes(path, QByteArray("line\r\n").repeated(90000)));
    FileLimits limits;
    limits.forcePaged = true;
    QCOMPARE(doc->loadFromFile(path, limits).error, OpenError::None);
    doc->setByteSelection(0, 3);
    doc->applyMark(TextMarks::Bold);
    QVERIFY(!doc->marks().isEmpty());
    doc->navigate(ScintillaDocument::PageAction::Previous, doc->totalBytes());
    QTRY_VERIFY(!doc->pageMoving());
    QVERIFY(doc->canUndo());
    doc->undo();
    QVERIFY(doc->marks().isEmpty());
    QVERIFY(doc->replaceRange(0, 0, "X", doc->contentVersion()));
    doc->setByteSelection(0, 0);
    QKeyEvent endKey(QEvent::KeyPress, Qt::Key_End, Qt::ControlModifier);
    QApplication::sendEvent(&view, &endKey);
    QVERIFY(endKey.isAccepted());
    QCOMPARE(doc->selectionGeometry().caretByte, doc->byteLength());
    QVERIFY(!doc->pageMoving());
    QVERIFY(doc->canUndo());
    doc->undo();
    QVERIFY(doc->readRange(0, 1) != "X");
    doc->navigate(ScintillaDocument::PageAction::Previous, doc->pageStart());
    QTRY_VERIFY(!doc->pageMoving());
    QVERIFY(doc->selectionGeometry().caretByte < doc->byteLength());
    QVERIFY(doc->marks().isEmpty());
}

void PhaseFourTests::verifyPreparedReplacementAndOffsets() {
    std::atomic<bool> stop{false};
    QVector<data::Hit> hits{{1, 2, 1, {}, {}}, {4, 1, 1, {}, {}}};
    data::indexHitOffsets(QStringLiteral("中😀ab"), hits, stop);
    QCOMPARE(hits[0].byteStart, 3);
    QCOMPARE(hits[0].byteEnd, 7);
    QCOMPARE(hits[1].byteStart, 8);
    ScintillaEditorView view;
    auto doc = view.scintillaDocument();
    QVERIFY(doc->replaceRange(0, 0, "abcde", doc->contentVersion()));
    MatchCountRequest request;
    request.docId = doc->docId();
    request.docVersion = doc->contentVersion();
    request.replacement = QByteArray{};
    MatchCountResult plan;
    plan.blocks = {{1, 2, "123"}, {4, 5, "!"}};
    plan.totalMatches = 2;
    plan.growth = 2;
    ReplaceOrchestrator orchestrator;
    orchestrator.start(doc.get(), doc.get(), request, 5, false, &plan);
    QTRY_VERIFY(!orchestrator.isReplacing());
    QCOMPARE(doc->allBytes(), QByteArray("a123cd!"));
    doc->undo();
    QCOMPARE(doc->allBytes(), QByteArray("abcde"));

    view.setInitialContent("abcde", true);
    doc->setDefaultEolStyle(EolStyle::CRLF);
    doc->setByteSelection(5, 5);
    view.setGhostSuggestion("  a\nb\rc\r\nd", doc->viewVersion(), 5);
    QKeyEvent tabKey(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    QApplication::sendEvent(&view, &tabKey);
    QCOMPARE(doc->allBytes(), QByteArray("abcde  a\r\nb\r\nc\r\nd"));

    const QByteArray original(70000, 'a');
    view.setInitialContent(original, true);
    FindReplaceBar bar;
    bar.setTargetView(&view);
    bar.setQueryText("a");
    bar.setReplaceText("b");
    QVERIFY(bar.isHidden());
    bar.replaceAllAction();
    QVERIFY(bar.isReplacing());
    QTRY_VERIFY(!bar.isReplacing());
    QCOMPARE(doc->allBytes(), QByteArray(70000, 'b'));
    doc->undo();
    QCOMPARE(doc->allBytes(), original);
}

} // namespace litetext
