#include "AiUnitTests.h"
#include "PhaseFourTests.h"
#include "app/SaveController.h"
#include "core/data/Query.h"
#include "core/io/LargeFileOps.h"
#include "core/io/TextCodec.h"
#include "core/storage/DraftStore.h"
#include "core/storage/TextMarks.h"
#include "core/text/ReplaceOrchestrator.h"
#include "ui/MainWindow.h"
#include "ui/data/LargeFileDialogs.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QProgressDialog>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace litetext {

void PhaseFourTests::rejectPartialSavesAndInvalidMergeInputs() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto target = dir.filePath("output.txt");
    const auto first = dir.filePath("first.txt");
    const auto second = dir.filePath("second.txt");
    QVERIFY(writeBytes(target, "keep"));
    QVERIFY(writeBytes(first, "first\n"));
    auto result = TextCodec::save(target, "UTF-16LE", false, nullptr, {QByteArray::fromHex("41e4b8")});
    QVERIFY(result.error != SaveError::None);
    QCOMPARE(readAll(target), "keep");

    struct ShortDocument : FakeDocument {
        using FakeDocument::FakeDocument;
        int64_t byteLength() const override { return 10; }
        bool isPaged() const override { return true; }
    } doc("short");
    QVERIFY(!doc.streamAllBytes([](const char*, int) { return true; }));
    SaveController saver;
    SaveRequest request;
    request.docId = doc.docId();
    request.targetPath = target;
    QSignalSpy finished(&saver, &SaveController::finished);
    QVERIFY(saver.start(request, [&] { return &doc; }));
    QTRY_COMPARE(finished.size(), 1);
    QVERIFY(finished.first()[1].value<SaveResult>().error != SaveError::None);
    request.encoding = "UTF-16LE";
    SaveSnapshot snapshot;
    snapshot.request = request;
    snapshot.paged = std::make_shared<PagedFile>(PagedFile::open(first));
    QVERIFY(SaveController::writeSnapshot(snapshot).error != SaveError::None);
    QCOMPARE(readAll(target), "keep");

    MergeOptions options;
    options.inputPaths = {first, second};
    options.outputPath = target;
    std::atomic<bool> stop{false};
    QVERIFY(writeBytes(second, "\xef\xbb\xbf" "last"));
    for (const auto& separator : {QByteArray("\0", 1), QByteArray("\xff", 1)}) {
        options.separatorEol = separator;
        QVERIFY(!LargeFileOps::mergeFiles(options, stop).ok);
        QCOMPARE(readAll(target), "keep");
    }
    options.separatorEol = "\n";
    qint64 progress = 0, total = 0;
    QVERIFY(LargeFileOps::mergeFiles(options, stop, [&](qint64 done, qint64 size) {
        progress = done;
        total = size;
    }).ok);
    QCOMPARE(progress, 10);
    QCOMPARE(total, progress);
    QCOMPARE(readAll(target), "first\nlast");
    QVERIFY(writeBytes(target, "keep"));
    for (const auto hex : {"fffe4200", "feff0042", "410042", "d6d0", "e4b8"}) {
        QVERIFY(writeBytes(second, QByteArray::fromHex(hex)));
        QVERIFY(!LargeFileOps::mergeFiles(options, stop).ok);
        QCOMPARE(readAll(target), "keep");
    }
    int checks = 0;
    result = TextCodec::save(target, "UTF-8", false, nullptr, {"overwrite"}, [&](SaveResult& error) {
        if (++checks == 1) return true;
        error.error = SaveError::WriteFailed;
        return false;
    });
    QCOMPARE(checks, 2);
    QVERIFY(result.error != SaveError::None);
    QCOMPARE(readAll(target), "keep");
    const auto fresh = dir.filePath("new.txt");
    result = TextCodec::save(fresh, "UTF-16LE", false, nullptr,
                             {QByteArray::fromHex("e4b8"), QByteArray::fromHex("ad")});
    QCOMPARE(result.error, SaveError::None);
    QCOMPARE(readAll(fresh), QByteArray::fromHex("2d4e"));
#ifdef Q_OS_WIN
    QVERIFY(!(GetFileAttributesW(fresh.toStdWString().c_str()) & FILE_ATTRIBUTE_TEMPORARY));
#endif
}

void PhaseFourTests::migrateLongDraftPathsAndRemoveEmptyManifests() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    bool committed = false;
    DraftStore empty(dir.path());
    for (const auto& invalid : {QByteArray("{"), QByteArray(R"({"app":"LiteText","schemaVersion":99})"),
            QByteArray(R"({"app":"LiteText","schemaVersion":2,"instances":{"invalid_id":{"drafts":[]}}})")}) {
        QTemporaryDir broken;
        QVERIFY(broken.isValid());
        DraftStore store(broken.path());
        QVERIFY(writeBytes(store.draftFilePath("draft_old"), "orphan"));
        QVERIFY(writeBytes(store.sessionFilePath(), invalid));
        QString backup;
        QVERIFY(store.claimRecoverableSession(&committed, nullptr, &backup).drafts.isEmpty());
        QVERIFY(committed);
        const auto files = QDir(broken.path()).entryList({"*.bak"});
        QCOMPARE(files.size(), 1);
        QCOMPARE(backup, broken.filePath(files.first()));
        QCOMPARE(readAll(backup), invalid);
        QVERIFY(writeBytes(store.sessionFilePath(), invalid));
        QVERIFY(store.saveDraftContent("draft_new", "new"));
        DraftSession session;
        session.drafts.append(DraftEntry{});
        session.drafts.first().draftId = "draft_new";
        QVERIFY(store.saveSession(session));
        QCOMPARE(store.loadSession().drafts.size(), 1);
        QCOMPARE(QDir(broken.path()).entryList({"*.bak"}).size(), 2);
        QCOMPARE(readAll(store.draftFilePath("draft_old")), "orphan");
    }
    for (const auto& instances : {"{}", R"({"deadbeef00000001":{"drafts":[]}})"}) {
        const QByteArray manifest = QByteArray(R"({"app":"LiteText","schemaVersion":2,"instances":)") + instances + "}";
        QVERIFY(writeBytes(empty.sessionFilePath(), manifest));
        QVERIFY(empty.claimRecoverableSession(&committed).drafts.isEmpty());
        QVERIFY(committed);
        QVERIFY(!QFile::exists(empty.sessionFilePath()));
    }

#ifdef Q_OS_WIN
    // 让旧正文、新正文、目录锁及实例锁都超过 MAX_PATH。
    QString base = dir.path();
    while (base.size() < MAX_PATH) base += QStringLiteral("/draft-recovery");
    QVERIFY(QDir().mkpath(base));
    const QString id = QStringLiteral("draft_present");
    {
        DraftStore store(base);
        QVERIFY(writeBytes(store.legacySessionFilePath(), R"({"version":1,"activeDraftIndex":0,"drafts":[
            {"draftId":"draft_present","title":"present","caretByte":0,"eol":"LF"}]})"));
        QVERIFY(writeBytes(store.legacyDraftFilePath(id), "long draft"));
        auto claimed = store.claimRecoverableSession(&committed);
        QVERIFY(committed);
        QCOMPARE(claimed.drafts.size(), 1);
        QCOMPARE(claimed.drafts.first().draftId, id);
        QCOMPARE(readAll(store.draftFilePath(id)), "long draft");
        QVERIFY(!QFile::exists(store.legacySessionFilePath()));
        DraftStore other(base);
        QVERIFY(other.claimRecoverableSession(&committed).drafts.isEmpty());
        QVERIFY(committed);
    }
    DraftStore reopened(base);
    QCOMPARE(reopened.claimRecoverableSession(&committed).drafts.size(), 1);
    QVERIFY(committed);
    QByteArray content;
    QVERIFY(reopened.loadDraftContent(id, content));
    QCOMPARE(content, "long draft");
#endif
}

void PhaseFourTests::migrateAvailableDraftsAndRetryRelease() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto id = DraftStore::generateDraftId();
    {
        DraftStore store(dir.path());
        DraftSession s;
        s.drafts.push_back({id, "modern"});
        QVERIFY(store.saveDraftContent(id, "abc"));
        QVERIFY(store.saveSession(s));
    }
    DraftStore store(dir.path());
    QVERIFY(writeBytes(store.legacySessionFilePath(), R"({"version":1,"activeDraftIndex":0,"drafts":[
        {"draftId":"draft_missing","title":"missing","caretByte":0,"eol":"LF"},
        {"draftId":"draft_present","title":"present","caretByte":0,"eol":"LF"}]})"));
    QVERIFY(writeBytes(store.legacyDraftFilePath("draft_present"), "legacy"));
    // 上次迁移已生成新版正文，但新版清单未成功提交。
    QVERIFY(writeBytes(store.draftFilePath("draft_present"), "legacy"));
    bool committed = false;
    auto claimed = store.claimRecoverableSession(&committed);
    QVERIFY(committed);
    QCOMPARE(claimed.drafts.size(), 2);
    QCOMPARE(readAll(store.draftFilePath("draft_present")), "legacy");
    QVERIFY(!QFile::exists(store.legacyDraftFilePath("draft_present")));
    QVERIFY(!QFile::exists(store.legacySessionFilePath()));
#ifdef Q_OS_WIN
    // 另一个窗口仍拥有这些草稿时，新窗口只清理重复的失效实例记录。
    auto root = QJsonDocument::fromJson(readAll(store.sessionFilePath())).object();
    auto instances = root.value("instances").toObject();
    instances.insert("deadbeef00000001", instances.value(store.instanceId()));
    root.insert("instances", instances);
    QVERIFY(writeBytes(store.sessionFilePath(), QJsonDocument(root).toJson()));
    DraftStore second(dir.path());
    QVERIFY(second.claimRecoverableSession(&committed).drafts.isEmpty());
    QVERIFY(committed);
    QVERIFY(!readAll(store.sessionFilePath()).contains("deadbeef00000001"));
#endif
    const auto key = TextMarks::draftKey(id);
    QVERIFY(TextMarks::write(key, "revision", {{0, 1, {0, -1, 0}}}));
    const auto manifest = readAll(store.sessionFilePath());
    QVERIFY(writeBytes(store.sessionFilePath(), "invalid"));
    QVERIFY(!store.releaseDraftOwnership(id, true, true));
    QVERIFY(QFile::exists(TextMarks::storagePath(key)));
    QCOMPARE(readAll(store.draftFilePath(id)), "abc");
    QVERIFY(writeBytes(store.sessionFilePath(), manifest));
#ifdef Q_OS_WIN
    // 模拟清单已提交、正文仍被外部程序占用的窗口。
    const HANDLE held = CreateFileW(store.draftFilePath(id).toStdWString().c_str(), GENERIC_READ,
                                    FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(held != INVALID_HANDLE_VALUE);
    const bool released = store.releaseDraftOwnership(id, true, true);
    CloseHandle(held);
    QVERIFY(!released);
    QVERIFY(QFile::exists(store.draftFilePath(id)));
    QVERIFY(QFile::exists(TextMarks::storagePath(key)));
#endif
    QVERIFY(store.releaseDraftOwnership(id, true, true));
    QVERIFY(!QFile::exists(TextMarks::storagePath(key)));
    QVERIFY(!QFile::exists(store.draftFilePath(id)));
    QVERIFY(store.releaseDraftOwnership("draft_present", true, true));
#ifdef Q_OS_WIN
    QVERIFY(!QFile::exists(dir.filePath("litetext_inst_" + store.instanceId() + ".lock")));
    QVERIFY(QFile::exists(dir.filePath("litetext_drafts.lock")));
#endif
}

void PhaseFourTests::restoreGroupedDeletionsInOrder() {
    TextMarks marks;
    const TextMarks::Spans expected{{0, 1, {1, -1, 0}}, {1, 2, {2, -1, 0}}};
    marks.reset(expected);
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 2; ++i) marks.splice(0, 1, false, 3, false, round != 0);
        QVERIFY(marks.spans().isEmpty());
        for (int i = 0; i < 2; ++i) marks.splice(0, 1, true, 3, true, false);
        QVERIFY(marks.spans() == expected);
    }
    marks.splice(0, 2, false, 4, false, false);
    marks.splice(0, 2, true, 4, false, false);
    QVERIFY(marks.spans().isEmpty());
    marks.splice(0, 2, false, 4, true, false);
    marks.splice(0, 2, true, 4, true, false);
    QVERIFY(marks.spans() == expected);
    marks.splice(0, 2, false, 4, false, true);
    marks.splice(0, 2, true, 4, false, true);
    QVERIFY(marks.spans().isEmpty());
}

void PhaseFourTests::pagedEndAndCancelledCount() {
    QTemporaryDir dir;
    const auto path = dir.filePath("end.txt");
    const auto bytes = QByteArray("line\r\n").repeated(60000);
    QVERIFY(writeBytes(path, bytes));
    ScintillaEditorView view;
    auto doc = view.scintillaDocument();
    FileLimits limits;
    limits.forcePaged = true;
    QCOMPARE(doc->loadFromFile(path, limits).error, OpenError::None);
    doc->navigate(ScintillaDocument::PageAction::Line, 60001);
    QTRY_VERIFY(!doc->pageMoving());
    QVERIFY(doc->byteLength() > 0);
    QCOMPARE(doc->pageStart() + doc->byteLength(), bytes.size());
    QCOMPARE(view.send(SCI_GETCURRENTPOS), doc->byteLength());
    QCOMPARE(doc->lineOffset() + doc->lineCount(), 60001);
    auto snap = doc->pagedSnapshot();
    std::atomic<bool> stop{true};
    QCOMPARE(snap->search("line", 0, true, true, true, stop).count, -1);
    stop = false;
    QVERIFY(writeBytes(path, "external"));
    QCOMPARE(snap->search("line", 0, true, false, true, stop).count, -1);
}

void PhaseFourTests::cancelWaitsForWorker() {
    MainWindow window(false);
    for (int operation : {0, 1, 2}) {
        const bool committed = operation == 2;
        std::atomic<bool> ended{false};
        bool observed = false;
        QTimer cancelDialog;
        connect(&cancelDialog, &QTimer::timeout, &window, [&] {
            if (auto* dialog = window.findChild<QProgressDialog*>(); dialog && dialog->isVisible()) {
                cancelDialog.stop();
                if (operation != 1) dialog->findChild<QPushButton*>()->click();
                else dialog->reject();
            }
        });
        cancelDialog.start(10);
        ExternalOpResult result;
        const bool ok = data::largefileui::runWithProgress(&window, "取消测试", "工作中",
            [&](const std::atomic<bool>& stop, const auto&) {
                for (int i = 0; !stop && i < 500; ++i) QThread::msleep(2);
                observed = stop;
                QThread::msleep(25);
                ended = true;
                ExternalOpResult output;
                output.ok = committed;
                return output;
            }, result);
        QCOMPARE(ok, committed);
        QCOMPARE(result.ok, committed);
        QVERIFY(ended);
        QVERIFY(observed);
    }
}

void PhaseFourTests::replacementCompletionIsNotReentrant() {
    ScintillaEditorView view;
    auto doc = view.scintillaDocument();
    view.setInitialContent("foo", true);
    ReplaceOrchestrator orchestrator;
    MatchCountRequest req;
    req.docId = doc->docId();
    req.docVersion = doc->contentVersion();
    req.query = "foo";
    req.replacement = "bar";
    QSignalSpy done(&orchestrator, &ReplaceOrchestrator::replacementFinished);
    connect(doc.get(), &ScintillaDocument::stateChanged, &orchestrator, [&] {
        if (!doc->isApplyingReplacement()) orchestrator.cancel();
    });
    orchestrator.start(doc.get(), doc.get(), req, doc->byteLength());
    QTRY_COMPARE(done.size(), 1);
    QVERIFY(done.first().first().toBool());
    QCOMPARE(doc->allBytes(), "bar");
}

void PhaseFourTests::structuredOutputAndMixedContent() {
    QString error;
    for (const auto input : {"<item><!-- c -->val</item>", "<item><?p a?> </item>"}) {
        QCOMPARE(data::formatText(input, true, error, nullptr, "\n"), QString::fromUtf8(input));
        QVERIFY(error.isEmpty());
    }
    const auto deep = QString(512, '[') + "0" + QString(512, ']');
    const auto formatted = data::formatText(deep, false, error, nullptr, "\n");
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(!formatted.contains(QString(129, ' ')));
    const auto expanded = QString(128, '[') + QStringLiteral("1,").repeated(270000) + "1" + QString(128, ']');
    QVERIFY(data::formatText(expanded, false, error, nullptr, "\n").isEmpty());
    QVERIFY(!error.isEmpty());
}

} // namespace litetext
