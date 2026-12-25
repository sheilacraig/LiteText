#include "PhaseFourTests.h"
#include "ai/AiRequestBuilder.h"
#include "core/io/AtomicFileWriter.h"
#include "core/io/FileIO.h"
#include "core/io/PagedFile.h"
#include "ui/MainWindow.h"
#include "ui/data/SearchPanel.h"
#include "ui/editor/ScintillaEditorView.h"
#include "ui/widgets/FindReplaceBar.h"
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest/QtTest>
#include "core/io/WindowsFileTarget.h"

namespace litetext {

void PhaseFourTests::windowsTargetAndReadOnlySave() {
#ifdef _WIN32
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("原件.txt");
    QVERIFY(writeBytes(path, "original"));
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA data{};
    QString resolved;
    QVERIFY(readWindowsTarget(native, data, &resolved));
    QCOMPARE(data.nFileSizeLow, DWORD(8));
    QCOMPARE(FileIO::canonicalPathKey(resolved), FileIO::canonicalPathKey(path));
    QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_READONLY));
    auto restore = qScopeGuard([&] { SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_NORMAL); });
    QCOMPARE(AtomicFileWriter::writeBytes(path, "new").error, SaveError::ReadOnlyTarget);
    QCOMPARE(readAll(path), QByteArray("original"));
    QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_NORMAL));
    const auto late = AtomicFileWriter::writeStream(path, false,
        [](const auto& write) { return write("new", 3); },
        [&](SaveResult&) { return SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_READONLY) != 0; });
    QCOMPARE(late.error, SaveError::ReadOnlyTarget);
    QCOMPARE(readAll(path), QByteArray("original"));
#else
    QSKIP("仅适用于 Windows 文件属性");
#endif
}

void PhaseFourTests::windowsSymbolicLinkSave() {
#ifdef _WIN32
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkdir("data"));
    const auto path = dir.filePath("data/原件.txt");
    const auto link = dir.filePath("link.txt");
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    const auto alias = QDir::toNativeSeparators(link).toStdWString();
    QVERIFY(writeBytes(path, "original"));
    if (!CreateSymbolicLinkW(alias.c_str(), native.c_str(), 0x2)) {
        const auto error = GetLastError();
        if (error == ERROR_PRIVILEGE_NOT_HELD) QSKIP("当前 Windows 账户无创建文件符号链接的权限");
        QFAIL(qPrintable(QString("创建文件符号链接失败，错误码 %1").arg(error)));
    }
    const auto meta = FileIO::queryDiskMeta(link);
    QVERIFY(meta == FileIO::queryDiskMeta(path));
    QCOMPARE(PagedFile::open(link).size, 8);
    QVERIFY(writeBytes(path, "external change"));
    const auto conflict = FileIO::atomicSave(link, false, &meta, [](const auto& write) { return write("new", 3); });
    QCOMPARE(conflict.error, SaveError::ExternallyModified);
    QCOMPARE(readAll(path), QByteArray("external change"));
    QCOMPARE(AtomicFileWriter::writeBytes(link, "new").error, SaveError::None);
    QVERIFY(QFileInfo(link).isSymbolicLink());
    QCOMPARE(readAll(path), QByteArray("new"));
    QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_READONLY));
    QCOMPARE(AtomicFileWriter::writeBytes(link, "denied").error, SaveError::ReadOnlyTarget);
    QVERIFY(SetFileAttributesW(native.c_str(), FILE_ATTRIBUTE_NORMAL));
    const auto other = dir.filePath("other.txt");
    QVERIFY(writeBytes(other, "untouched"));
    const auto switched = AtomicFileWriter::writeStream(link, false,
        [](const auto& write) { return write("wrong", 5); },
        [&](SaveResult&) {
            const auto next = QDir::toNativeSeparators(other).toStdWString();
            return DeleteFileW(alias.c_str()) && CreateSymbolicLinkW(alias.c_str(), next.c_str(), 0x2);
        });
    QCOMPARE(switched.error, SaveError::ExternallyModified);
    QCOMPARE(readAll(path), QByteArray("new"));
    QCOMPARE(readAll(other), QByteArray("untouched"));
    QVERIFY(QFile::remove(other));
    QVERIFY(AtomicFileWriter::writeBytes(link, "dangling").error != SaveError::None);
    const auto attrs = GetFileAttributesW(alias.c_str());
    QVERIFY(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT));
#else
    QSKIP("仅适用于 Windows 文件符号链接");
#endif
}

void PhaseFourTests::pagedPreviewAcrossPages() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("pages.txt");
    const auto filler = QByteArray("abcdefg\n").repeated(50000);
    const auto bytes = filler + "needle\n" + filler + "needle\n";
    QVERIFY(writeBytes(path, bytes));
    MainWindow window(false);
    FileLimits limits;
    limits.forcePaged = true;
    QVERIFY(window.openFile(path, false, limits));
    auto doc = window.currentScintillaView()->scintillaDocument();
    auto* bar = window.findReplaceBar();
    bar->openReplace("needle");
    bar->countMatchesAction();
    QTRY_COMPARE(bar->cachedMatchCount(), 2);
    const auto scans = bar->matchScanDispatchCount();
    const auto version = doc->contentVersion();
    const auto view = doc->viewVersion();
    doc->setByteSelection(1, 4);
    AiTemplate tpl;
    tpl.userPromptTemplate = "{{selection}}";
    const auto preview = AiRequestBuilder::buildSelectionSnapshot({}, tpl, *doc, ExtraField::None);

    data::SearchPanel panel(&window);
    panel.select(0, false);
    panel.findChild<QPlainTextEdit*>()->setPlainText("needle");
    for (auto* edit : panel.findChildren<QLineEdit*>())
        if (edit->placeholderText().startsWith("替换为")) edit->setText("changed");
    QPushButton *search = nullptr, *apply = nullptr;
    for (auto* button : panel.findChildren<QPushButton*>()) {
        if (button->text() == "查找并预览") search = button;
        if (button->text() == "应用勾选") apply = button;
    }
    QVERIFY(search && apply);
    search->click();
    QTRY_VERIFY(search->isEnabled() && apply->isEnabled());
    auto* tree = panel.findChild<QTreeWidget*>();
    auto* group = tree->topLevelItem(0);
    QVERIFY(group && group->childCount() == 2);
    for (int i = 0; i < 2; ++i) {
        tree->itemDoubleClicked(group->child(i), 0);
        QTRY_VERIFY(!doc->pageMoving());
        QCOMPARE(doc->pageStart() + doc->selection().startByte, (i+1)*filler.size() + i*7);
        QCOMPARE(doc->contentVersion(), version);
        QVERIFY(doc->viewVersion() != view);
        QCOMPARE(bar->cachedMatchCount(), 2);
        QCOMPARE(bar->matchScanDispatchCount(), scans);
    }
    doc->setByteSelection(1, 4);
    QVERIFY(!AiRequestBuilder::isSnapshotValidForSend(preview, {}, doc.get()));
    apply->click();
    QTRY_VERIFY(doc->contentVersion() > version);
    const auto patched = doc->pagedSnapshot();
    QCOMPARE(patched->read(0, patched->size), QByteArray(bytes).replace("needle", "changed"));
    const auto changed = doc->contentVersion();
    doc->undo();
    QVERIFY(doc->contentVersion() > changed);
    QCOMPARE(doc->pagedSnapshot()->read(0, bytes.size()), bytes);
    doc->setByteSelection(0, 4);
    bar->setSelectionOnly(true);
    doc->navigate(ScintillaDocument::PageAction::Jump, 0);
    QTRY_VERIFY(!doc->pageMoving());
    bar->countMatchesAction();
    QVERIFY(bar->matchStatusText().contains("请重新选择范围"));
    bar->setSelectionOnly(false);
    bar->setReplaceText("done");
    doc->navigate(ScintillaDocument::PageAction::Jump, filler.size());
    bar->replaceAllAction();
    QTRY_VERIFY(!bar->isReplacing() && !doc->pageMoving());
    QCOMPARE(bar->lastReplacementCount(), 2);
    const auto fromBar = doc->pagedSnapshot();
    QCOMPARE(fromBar->read(0, fromBar->size), QByteArray(bytes).replace("needle", "done"));
}

} // namespace litetext
