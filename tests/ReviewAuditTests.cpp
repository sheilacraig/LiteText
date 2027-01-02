#include "PhaseFourTests.h"

#include "ai/AiRequestBuilder.h"
#include "ai/AiSettings.h"
#include "ai/AiTemplates.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "app/DraftSessionController.h"
#include "app/IUserInteraction.h"
#include "core/data/Query.h"
#include "core/data/Table.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/storage/DraftStore.h"
#include "core/text/TextActions.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiSidebar.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/data/TableGrid.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputMethodEvent>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {
namespace {

class AuditInteraction final : public IUserInteraction {
public:
    SavePromptChoice closeChoice = SavePromptChoice::Cancel;
    bool confirmResult = false;
    int closePromptCount = 0;
    int confirmCount = 0;
    int warningCount = 0;

    void showWarning(const QString&, const QString&) override { ++warningCount; }
    void showInfo(const QString&, const QString&) override {}
    bool askConfirm(const QString&, const QString&, bool) override {
        ++confirmCount;
        return confirmResult;
    }
    bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
    SavePromptChoice askSaveBeforeClose(const QString&, bool) override {
        ++closePromptCount;
        return closeChoice;
    }
    ExternalConflictChoice askExternalConflict(const QString&, bool) override {
        return ExternalConflictChoice::Cancel;
    }
    QString askSaveFilePath(const QString&) override { return {}; }
};

QByteArrayList splitCrLfOrCrOrLfLines(const QByteArray& raw) {
    QByteArrayList lines;
    qsizetype start = 0;
    for (qsizetype i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r') {
            lines.append(raw.mid(start, i - start));
            if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
            start = i + 1;
        } else if (raw[i] == '\n') {
            lines.append(raw.mid(start, i - start));
            start = i + 1;
        }
    }
    if (start < raw.size()) lines.append(raw.mid(start));
    return lines;
}

} // namespace

// C-01, C-02, H-01, H-02:
// 1) Restored untitled draft closed after disabling draft auto-save must prompt before discarding.
// 2) Active IME composition blocks saving regular & paged documents so preedit is never written.
// 3) Failed drain on close offers an explicit exit escape hatch instead of trapping the window.
void PhaseFourTests::auditUntitledCloseAndImeSaveGuard() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString draftDir = dir.filePath(QStringLiteral("drafts"));

    // C-01: Create & persist an untitled draft, restore it, then disable draft auto-save.
    {
        MainWindow win1(false);
        win1.enableDraftAutoSave(draftDir);
        win1.currentView()->insertUtf8AtCaret(QStringLiteral("绝不能静默丢失的草稿").toUtf8());
        QSignalSpy flushSpy(win1.draftController(), &DraftSessionController::flushFinished);
        const quint64 ticket = win1.draftController()->requestFlush(2000);
        QTRY_VERIFY_WITH_TIMEOUT(std::any_of(flushSpy.cbegin(), flushSpy.cend(), [&](const QList<QVariant>& args) {
            return args.first().toULongLong() == ticket && args.last().toBool();
        }), 3000);
    }
    {
        MainWindow win2(false);
        AuditInteraction ui;
        win2.setUserInteraction(&ui);
        win2.enableDraftAutoSave(draftDir);
        QCOMPARE(win2.restoreDraftSession(), 1);
        win2.disableDraftAutoSave();

        auto* view = win2.currentView();
        QVERIFY(view && view->document()->isUntitled());
        QVERIFY(!view->document()->allBytes().isEmpty());

        ui.closeChoice = SavePromptChoice::Cancel;
        QVERIFY(!win2.closeTab(0, true));
        QCOMPARE(ui.closePromptCount, 1);
        QCOMPARE(win2.tabCount(), 1);

        ui.closeChoice = SavePromptChoice::Discard;
        QVERIFY(win2.closeTab(0, true));
        QCOMPARE(ui.closePromptCount, 2);
    }

    // C-02: IME preedit must block saving regular files.
    {
        const QString filePath = dir.filePath(QStringLiteral("ime_guard.txt"));
        QVERIFY(writeBytes(filePath, "hello"));
        MainWindow win(false);
        win.disableDraftAutoSave();
        QVERIFY(win.openFile(filePath, false) != nullptr);
        auto* view = win.currentScintillaView();
        QVERIFY(view != nullptr);
        view->setByteSelection(5, 5);
        view->insertUtf8AtCaret(" world");

        QInputMethodEvent preedit(QStringLiteral("zhong"), {});
        QApplication::sendEvent(view, &preedit);
        QVERIFY(view->isImeComposing());
        QVERIFY(!win.saveCurrentDocument(false));
        QCOMPARE(readAll(filePath), QByteArray("hello"));

        QInputMethodEvent commit;
        commit.setCommitString(QStringLiteral("中"));
        QApplication::sendEvent(view, &commit);
        QVERIFY(!view->isImeComposing());
        QSignalSpy saveSpy(win.documentManager(), &DocumentManager::saveFinished);
        QVERIFY(win.saveCurrentDocument(false));
        QTRY_VERIFY_WITH_TIMEOUT(saveSpy.count() >= 1, 3000);
        QCOMPARE(readAll(filePath), QStringLiteral("hello world中").toUtf8());
    }

    // H-01 & H-02: Failed drain asks confirmation; declining keeps window open, confirming allows exit.
#ifdef _WIN32
    {
        const QString drainDir = dir.filePath(QStringLiteral("drain_fail"));
        MainWindow win(false);
        AuditInteraction ui;
        win.setUserInteraction(&ui);
        win.enableDraftAutoSave(drainDir);
        win.currentView()->insertUtf8AtCaret("draft content");
        QSignalSpy flushSpy(win.draftController(), &DraftSessionController::flushFinished);
        const quint64 ticket = win.draftController()->requestFlush(2000);
        QTRY_VERIFY_WITH_TIMEOUT(std::any_of(flushSpy.cbegin(), flushSpy.cend(), [&](const QList<QVariant>& args) {
            return args.first().toULongLong() == ticket && args.last().toBool();
        }), 3000);

        win.disableDraftAutoSave();
        const QString sessionPath = DraftStore(drainDir).sessionFilePath();
        HANDLE lock = CreateFileW(reinterpret_cast<LPCWSTR>(sessionPath.utf16()), GENERIC_READ,
                                  FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(lock != INVALID_HANDLE_VALUE);
        const auto unlock = qScopeGuard([lock] { CloseHandle(lock); });

        // User discards the unsaved draft, then paused-session drain fails due to locked session.json.
        ui.closeChoice = SavePromptChoice::Discard;
        ui.confirmResult = false;
        QSignalSpy closeSpy(&win, &MainWindow::closeFinished);
        win.close();
        QTRY_COMPARE_WITH_TIMEOUT(closeSpy.count(), 1, 3000);
        QCOMPARE(closeSpy.last().first().toBool(), false);
        QVERIFY(ui.confirmCount >= 1);

        // User confirms forced exit on failed drain -> window closes cleanly instead of being trapped.
        ui.confirmResult = true;
        win.close();
        QTRY_COMPARE_WITH_TIMEOUT(closeSpy.count(), 2, 3000);
        QCOMPARE(closeSpy.last().first().toBool(), true);
    }
#endif
}

// H-03, H-04, H-05, H-07, H-15, Medium #3, #6, #7:
// Detached paged doc safety, CR + empty LF non-fusion across Sort/Dedupe/Filter/Merge/TextActions,
// EOF paged navigation, canonicalPathKey for non-existent leaves, and FileDiskMeta identity.
void PhaseFourTests::auditLargeFileCrLfAndPagedSafety() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    std::atomic<bool> stop{false};

    // H-03: Detached ScintillaDocument must not crash in paged diff/undo helpers.
    {
        const QString pagedPath = dir.filePath(QStringLiteral("detach_paged.txt"));
        QVERIFY(writeBytes(pagedPath, QByteArray("row\r\n").repeated(80000)));
        std::shared_ptr<ScintillaDocument> doc;
        {
            ScintillaEditorView tempView;
            doc = tempView.scintillaDocument();
            FileLimits limits;
            limits.forcePaged = true;
            QCOMPARE(doc->loadFromFile(pagedPath, limits).error, OpenError::None);
            QVERIFY(doc->isPaged());
        }
        const QString diffPath = dir.filePath(QStringLiteral("detached.diff"));
        QVERIFY(!doc->loadDiff(diffPath));
        QVERIFY(!doc->saveDiff(diffPath));
        doc->undo();
        doc->redo();
    }

    // H-04: External sort on consecutive CR + LF empty lines must preserve all 4 lines without CR+LF fusion.
    {
        const QString src = dir.filePath(QStringLiteral("cr_lf_sort.txt"));
        const QString out = dir.filePath(QStringLiteral("cr_lf_sorted.txt"));
        QVERIFY(writeBytes(src, QByteArray("\r\ra\n\n")));
        ExternalSortOptions opts;
        opts.runBudgetBytes = 64 * 1024;
        const auto res = LargeFileOps::sortExternal(PagedFile::open(src), out, opts, stop);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.inputLines, qint64(4));
        QCOMPARE(res.outputLines, qint64(4));
        QCOMPARE(splitCrLfOrCrOrLfLines(readAll(out)).size(), 4);
    }

    // H-05: Dedupe (fast & external), FilterToFile, QueryPaged(Filter), MergeFiles, TextActions::clean
    // must never fuse a CR-terminated line with a following empty LF-terminated line.
    {
        const QString src = dir.filePath(QStringLiteral("cr_lf_dedupe.txt"));
        const QString outFast = dir.filePath(QStringLiteral("dedupe_fast.txt"));
        const QString outExt = dir.filePath(QStringLiteral("dedupe_ext.txt"));
        // 4 distinct lines: "keep\r", "drop\n", "drop\n" (dup), "\n" -> kept: "keep\r", "drop\n", "\n" (3 lines)
        // Better: "keep\r", "keep\r" (dup), "\n" -> kept: "keep\r" + "\n" MUST stay 2 lines!
        const QByteArray payload = QByteArray("keep\rkeep\r\n");
        QVERIFY(writeBytes(src, payload));
        ExternalDedupeOptions fastOpts;
        fastOpts.memoryBudgetBytes = 1024 * 1024;
        const auto fastRes = LargeFileOps::dedupeExternal(PagedFile::open(src), outFast, fastOpts, stop);
        QVERIFY2(fastRes.ok, qPrintable(fastRes.error));
        QCOMPARE(fastRes.outputLines, qint64(2));
        QCOMPARE(splitCrLfOrCrOrLfLines(readAll(outFast)).size(), 2);

        ExternalDedupeOptions extOpts;
        extOpts.memoryBudgetBytes = 1; // Force external multi-pass path
        extOpts.tempDir = dir.path();
        const auto extRes = LargeFileOps::dedupeExternal(PagedFile::open(src), outExt, extOpts, stop);
        QVERIFY2(extRes.ok, qPrintable(extRes.error));
        QCOMPARE(extRes.outputLines, qint64(2));
        QCOMPARE(splitCrLfOrCrOrLfLines(readAll(outExt)).size(), 2);

        // FilterToFile & queryPaged(Filter): "keep\r" + dropped "drop\n" + kept "\n"
        const QString filterSrc = dir.filePath(QStringLiteral("cr_lf_filter.txt"));
        const QString filterOut = dir.filePath(QStringLiteral("cr_lf_filtered.txt"));
        QVERIFY(writeBytes(filterSrc, QByteArray("keep\rdrop\n\n")));
        data::Query fq;
        fq.mode = data::Mode::Filter;
        fq.pattern = QStringLiteral("^(keep|)$");
        fq.sensitive = true;
        const auto fRes = LargeFileOps::filterToFile(PagedFile::open(filterSrc), fq, filterOut, stop);
        QVERIFY2(fRes.ok, qPrintable(fRes.error));
        QCOMPARE(fRes.outputLines, qint64(2));
        QCOMPARE(splitCrLfOrCrOrLfLines(readAll(filterOut)).size(), 2);

        const auto qRes = LargeFileOps::queryPaged(PagedFile::open(filterSrc), fq, stop);
        QVERIFY2(qRes.error.isEmpty(), qPrintable(qRes.error));
        QCOMPARE(qRes.count, qint64(2));
        QCOMPARE(splitCrLfOrCrOrLfLines(qRes.extracted).size(), 2);

        // Medium #3: MergeFiles across trailing '\r' + leading '\n'
        const QString m1 = dir.filePath(QStringLiteral("m1.txt"));
        const QString m2 = dir.filePath(QStringLiteral("m2.txt"));
        const QString merged = dir.filePath(QStringLiteral("merged.txt"));
        QVERIFY(writeBytes(m1, QByteArray("first\r")));
        QVERIFY(writeBytes(m2, QByteArray("\nsecond")));
        MergeOptions mergeOpts;
        mergeOpts.inputPaths = {m1, m2};
        mergeOpts.outputPath = merged;
        mergeOpts.ensureNewlineBetween = false;
        const auto mRes = LargeFileOps::mergeFiles(mergeOpts, stop);
        QVERIFY2(mRes.ok, qPrintable(mRes.error));
        QCOMPARE(splitCrLfOrCrOrLfLines(readAll(merged)).size(), 3);

        // Medium #7: TextActions::clean (Exclude "drop") on "keep\rdrop\n\n"
        const auto cleaned = transformText(QByteArray("keep\rdrop\n\n"), TextAction::Exclude, QStringLiteral("drop"), stop);
        QVERIFY2(cleaned.error.isEmpty(), qPrintable(cleaned.error));
        QCOMPARE(splitCrLfOrCrOrLfLines(cleaned.bytes).size(), 2);
    }

    // H-07: Paged jump to EOF loads a non-empty final page.
    {
        const QString pagedPath = dir.filePath(QStringLiteral("eof_paged.txt"));
        QVERIFY(writeBytes(pagedPath, QByteArray("abcdef\r\n").repeated(80000)));
        ScintillaEditorView view;
        auto doc = view.scintillaDocument();
        FileLimits limits;
        limits.forcePaged = true;
        QCOMPARE(doc->loadFromFile(pagedPath, limits).error, OpenError::None);
        doc->navigate(ScintillaDocument::PageAction::Previous, doc->totalBytes());
        QTRY_VERIFY_WITH_TIMEOUT(!doc->pageMoving(), 3000);
        QVERIFY(doc->byteLength() > 0);
        QCOMPARE(doc->pageStart() + doc->byteLength(), doc->totalBytes());
    }

    // H-15 & Medium #6: canonicalPathKey normalizes non-existent leaf under existing directory,
    // and queryDiskMeta populates Windows file identity fields.
    {
        const QString sub = dir.filePath(QStringLiteral("sub"));
        QVERIFY(QDir().mkpath(sub));
        const QString direct = dir.filePath(QStringLiteral("new_leaf.txt"));
        const QString dotdot = sub + QStringLiteral("/../new_leaf.txt");
        QCOMPARE(FileIO::canonicalPathKey(dotdot), FileIO::canonicalPathKey(direct));

        const QString idFile = dir.filePath(QStringLiteral("id_meta.txt"));
        QVERIFY(writeBytes(idFile, "meta"));
        const FileDiskMeta meta = FileIO::queryDiskMeta(idFile);
        QVERIFY(meta.exists);
#ifdef _WIN32
        QVERIFY(meta.volumeSerial != 0 || meta.fileIndex != 0);
#endif
    }
}

// H-08, H-09, H-10, H-17:
// Rectangular selection rejected by AI, AI replace normalizes EOL to document style,
// AiController does not rebind foreign apiKeyBoundEndpoint key, and EditUndo works when focus
// is on a button inside AiSidebar.
void PhaseFourTests::auditAiSelectionEolAndEndpointBinding() {
    MainWindow win(false);
    win.disableDraftAutoSave();
    auto* view = win.currentScintillaView();
    auto doc = view->scintillaDocument();
    view->setInitialContent(QByteArray("abcd\r\nefgh\r\n"), true);
    QCOMPARE(doc->encoding().eol, EolStyle::CRLF);

    // H-08: Rectangular selection is rejected by builder and applyReplaceSelection.
    view->send(SCI_SETSELECTIONMODE, SC_SEL_RECTANGLE);
    view->send(SCI_SETRECTANGULARSELECTIONANCHOR, 0);
    view->send(SCI_SETRECTANGULARSELECTIONCARET, 8);
    QVERIFY(!doc->hasSingleLinearSelection());
    AiTemplate tpl;
    tpl.id = QStringLiteral("t1");
    tpl.name = QStringLiteral("test");
    tpl.userPromptTemplate = QStringLiteral("{{selection}}");
    const auto selSnap = AiRequestBuilder::buildSelectionSnapshot({}, tpl, *doc, ExtraField::None);
    QVERIFY(!selSnap.validationError.isEmpty());
    const auto chatSnap = AiRequestBuilder::buildChatSnapshot({}, {}, QStringLiteral("hi"), doc.get(), true);
    QVERIFY(!chatSnap.validationError.isEmpty());
    QVERIFY(!win.aiController()->applyReplaceSelection(
        doc->docId(), doc->contentVersion(), 0, 4, QStringLiteral("X")));

    // H-09: Linear selection replacement normalizes '\n' to CRLF.
    view->send(SCI_SETSELECTIONMODE, SC_SEL_STREAM);
    view->setByteSelection(0, 4);
    QVERIFY(doc->hasSingleLinearSelection());
    QVERIFY(win.aiController()->applyReplaceSelection(
        doc->docId(), doc->contentVersion(), 0, 4, QStringLiteral("line1\nline2")));
    QCOMPARE(doc->allBytes(), QByteArray("line1\r\nline2\r\nefgh\r\n"));

    // H-17: EditUndo still acts on editor when focus is on a QPushButton inside AiSidebar.
    auto* sidebar = win.ensureAiSidebar();
    win.showAiSidebar();
    win.show();
    if (auto* btn = sidebar->findChild<QPushButton*>()) {
        btn->setFocus();
        QCoreApplication::processEvents();
    }
    auto* undoAction = win.commandRegistry()->action(CommandId::EditUndo);
    QVERIFY(undoAction != nullptr);
    undoAction->trigger();
    QCOMPARE(doc->allBytes(), QByteArray("abcd\r\nefgh\r\n"));

    // H-10: Changing endpoint while carrying a key bound to endpoint A must not bind it to endpoint B.
    AiSettings sA;
    sA.enabled = true;
    sA.endpointUrl = QStringLiteral("https://a.example/v1/chat/completions");
    sA.model = QStringLiteral("m1");
    sA.apiKey = QStringLiteral("key-for-A");
    sA.apiKeyBoundEndpoint = AiSettings::normalizeEndpointKey(sA.endpointUrl);
    win.setAiSettings(sA, false);
    QCOMPARE(win.aiSettings().apiKeyForEndpoint(sA.endpointUrl), QStringLiteral("key-for-A"));

    AiSettings sB = win.aiSettings();
    sB.endpointUrl = QStringLiteral("https://b.example/v1/chat/completions");
    // Deliberately keep sB.apiKey == "key-for-A" and sB.apiKeyBoundEndpoint == A.
    win.setAiSettings(sB, false);
    QVERIFY(win.aiSettings().apiKeyForEndpoint(sB.endpointUrl).isEmpty());
    QCOMPARE(win.aiSettings().apiKeyForEndpoint(sA.endpointUrl), QStringLiteral("key-for-A"));
}

// H-16, H-19, Medium #23:
// FindReplaceBar explicit hide resets selectionOnly scope; TableGrid returns invalid EditRole
// and locks editing when disk read fails.
void PhaseFourTests::auditFindBarAndTableGridGuards() {
    // Medium #23: Explicit hide resets selectionOnly so reopening Find doesn't stay stuck on stale scope.
    {
        MainWindow win(false);
        win.disableDraftAutoSave();
        auto* view = win.currentScintillaView();
        view->setInitialContent("alpha\nbeta\ngamma\n", true);
        view->setByteSelection(0, 10);
        auto* bar = win.findReplaceBar();
        bar->openFind(QStringLiteral("alpha"));
        bar->setSelectionOnly(true);
        QVERIFY(bar->selectionOnly());
        bar->hide();
        QVERIFY(!bar->selectionOnly());
    }

    // H-19: TableGrid read failure returns invalid EditRole and locks further edits.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString csv = dir.filePath(QStringLiteral("grid_fail.csv"));
        QVERIFY(writeBytes(csv, "colA,colB\n1,2\n3,4\n"));
        data::Table table;
        std::atomic<bool> stop{false};
        QVERIFY(table.open(csv, ',', stop));
        data::TableGrid grid;
        grid.locked = false;
        grid.reset(std::move(table));
        QCOMPARE(grid.data(grid.index(0, 0), Qt::EditRole).toString(), QStringLiteral("1"));

        // Remove underlying file and force cache miss on row 1.
        QVERIFY(QFile::remove(csv));
        const QVariant editVal = grid.data(grid.index(1, 0), Qt::EditRole);
        QVERIFY(!editVal.isValid());
        QVERIFY(grid.readFailed);
        QVERIFY(!(grid.flags(grid.index(1, 0)) & Qt::ItemIsEditable));
        QVERIFY(!grid.setData(grid.index(1, 0), QStringLiteral("overwrite"), Qt::EditRole));
        QVERIFY(!grid.dirty);
    }
}

} // namespace litetext
