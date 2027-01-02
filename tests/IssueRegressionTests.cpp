#include "PhaseFourTests.h"

#include "app/DocumentManager.h"
#include "app/IUserInteraction.h"
#include "bootstrap/CliOptions.h"
#include "core/data/Table.h"
#include "core/io/AtomicFileWriter.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "core/storage/AppPaths.h"
#include "core/storage/AppSettings.h"
#include "ui/MainWindow.h"
#include "ui/ai/AiSidebar.h"
#include "ui/editor/ScintillaEditorView.h"

#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>
#ifdef _WIN32
#include <windows.h>
#endif

namespace litetext {
namespace {

class IssueInteraction final : public IUserInteraction {
public:
    bool confirmResult = false;
    int confirmCount = 0;
    int warningCount = 0;

    void showWarning(const QString&, const QString&) override { ++warningCount; }
    void showInfo(const QString&, const QString&) override {}
    bool askConfirm(const QString&, const QString&, bool) override {
        ++confirmCount;
        return confirmResult;
    }
    bool askSaveAfterFailure(const QString&, const QString&) override { return false; }
    SavePromptChoice askSaveBeforeClose(const QString&, bool) override { return SavePromptChoice::Cancel; }
    ExternalConflictChoice askExternalConflict(const QString&, bool) override {
        return ExternalConflictChoice::Cancel;
    }
    QString askSaveFilePath(const QString&) override { return {}; }
};

QByteArray tableOutput(const data::Table& table, const data::Export& spec, const std::atomic<bool>& stop) {
    QByteArray out;
    const bool ok = table.write(
        spec,
        [&](const char* data, int n) {
            out.append(data, n);
            return true;
        },
        stop);
    return ok ? out : QByteArray();
}

} // namespace

void PhaseFourTests::issueExternalNumericSortPrecision() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("numbers.txt"));
    const QString output = dir.filePath(QStringLiteral("sorted.txt"));
    std::atomic<bool> stop{false};
    QVERIFY(writeBytes(source, "10000000000000000000\n9999999999999999999\n"
                               "-10000000000000000000\n-9999999999999999999\n"));
    ExternalSortOptions opts;
    opts.numeric = true;
    auto result = LargeFileOps::sortExternal(PagedFile::open(source), output, opts, stop);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(readAll(output),
             QByteArray("-10000000000000000000\n-9999999999999999999\n"
                        "9999999999999999999\n10000000000000000000\n"));

    opts.descending = true;
    result = LargeFileOps::sortExternal(PagedFile::open(source), output, opts, stop);
    QVERIFY2(result.ok, qPrintable(result.error));
    QCOMPARE(readAll(output),
             QByteArray("10000000000000000000\n9999999999999999999\n"
                        "-9999999999999999999\n-10000000000000000000\n"));

    // Force the external spill/merge path: every pair must still be ordered 19-digit < 20-digit.
    QByteArray many;
    for (int i = 0; i < 2000; ++i)
        many += "10000000000000000000\n9999999999999999999\n";
    const QString manySource = dir.filePath(QStringLiteral("many_numbers.txt"));
    const QString manyOutput = dir.filePath(QStringLiteral("many_sorted.txt"));
    QVERIFY(writeBytes(manySource, many));
    ExternalSortOptions manyOpts;
    manyOpts.numeric = true;
    manyOpts.runBudgetBytes = 64 * 1024;
    result = LargeFileOps::sortExternal(PagedFile::open(manySource), manyOutput, manyOpts, stop);
    QVERIFY2(result.ok, qPrintable(result.error));
    const QList<QByteArray> lines = readAll(manyOutput).split('\n');
    QCOMPARE(lines.size(), 4001); // 4000 rows plus trailing split element
    for (int i = 0; i < 2000; ++i) QCOMPARE(lines.at(i), QByteArray("9999999999999999999"));
    for (int i = 2000; i < 4000; ++i) QCOMPARE(lines.at(i), QByteArray("10000000000000000000"));
}

void PhaseFourTests::issueUtf16NoBomDetection() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto inspect = [&](const QString& name, const QByteArray& bytes) {
        const QString path = dir.filePath(name);
        if (!writeBytes(path, bytes)) return PreflightResult{};
        return TextCodec::inspect(path, FileLimits{}, nullptr);
    };

    // A: short UTF-16LE file (6 bytes) without BOM must not be rejected as binary.
    const auto shortLe = inspect(QStringLiteral("short_le.txt"), QByteArray::fromHex("610062000a00"));
    QCOMPARE(shortLe.error, OpenError::None);
    QCOMPARE(shortLe.encoding.name, QStringLiteral("UTF-16LE"));
    QCOMPARE(shortLe.encoding.eol, EolStyle::LF);
    QCOMPARE(shortLe.initialUtf8, QByteArray("ab\n"));

    // B: pure Chinese UTF-16 without any NUL bytes must not fall back to GB18030 mojibake.
    bool valid = false;
    const QByteArray chineseLe = TextCodec::encode(QStringLiteral("中文中文"), QStringLiteral("UTF-16LE"), &valid);
    QVERIFY(valid);
    const auto pureLe = inspect(QStringLiteral("chinese_le.txt"), chineseLe);
    QCOMPARE(pureLe.error, OpenError::None);
    QCOMPARE(pureLe.encoding.name, QStringLiteral("UTF-16LE"));
    QCOMPARE(pureLe.initialUtf8, QStringLiteral("中文中文").toUtf8());

    const QByteArray chineseBe = TextCodec::encode(QStringLiteral("中文中文"), QStringLiteral("UTF-16BE"), &valid);
    QVERIFY(valid);
    const auto pureBe = inspect(QStringLiteral("chinese_be.txt"), chineseBe);
    QCOMPARE(pureBe.error, OpenError::None);
    QCOMPARE(pureBe.encoding.name, QStringLiteral("UTF-16BE"));
    QCOMPARE(pureBe.initialUtf8, QStringLiteral("中文中文").toUtf8());

    const QByteArray chineseCrlf = TextCodec::encode(QStringLiteral("中文\r\n"), QStringLiteral("UTF-16LE"), &valid);
    QVERIFY(valid);
    const auto withNewline = inspect(QStringLiteral("chinese_crlf.txt"), chineseCrlf);
    QCOMPARE(withNewline.error, OpenError::None);
    QCOMPARE(withNewline.encoding.name, QStringLiteral("UTF-16LE"));
    QCOMPARE(withNewline.encoding.eol, EolStyle::CRLF);
    QCOMPARE(withNewline.initialUtf8, QStringLiteral("中文\r\n").toUtf8());

    const auto singleLe = inspect(QStringLiteral("single_le.txt"), QByteArray::fromHex("6100"));
    QCOMPARE(singleLe.error, OpenError::None);
    QCOMPARE(singleLe.encoding.name, QStringLiteral("UTF-16LE"));
    QCOMPARE(singleLe.initialUtf8, QByteArray("a"));

    // Real GB18030 text (same length, even byte count) must still auto-detect as GB18030.
    const QByteArray gb = TextCodec::encode(QStringLiteral("中文中文"), QStringLiteral("GB18030"), &valid);
    QVERIFY(valid);
    const auto gbResult = inspect(QStringLiteral("gb.txt"), gb);
    QCOMPARE(gbResult.error, OpenError::None);
    QCOMPARE(gbResult.encoding.name, QStringLiteral("GB18030"));
    QCOMPARE(gbResult.initialUtf8, QStringLiteral("中文中文").toUtf8());

    const QString binaryPath = dir.filePath(QStringLiteral("binary.dat"));
    QVERIFY(writeBytes(binaryPath, QByteArray("PNG\0\x01\x02\x03\x04", 8)));
    QCOMPARE(TextCodec::inspect(binaryPath, FileLimits{}, nullptr).error, OpenError::SuspectedBinary);
}

void PhaseFourTests::issueCliAndPortableDirFeedback() {
    const auto help = CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("--help")});
    QVERIFY(help.showHelp);
    QVERIFY(help.error.isEmpty());
    QVERIFY(CliOptions::usageText().contains(QStringLiteral("--help")));
    QVERIFY(CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("-h")}).showHelp);
    QVERIFY(!CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("--unknown")}).error.isEmpty());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString portable = dir.filePath(QStringLiteral("portable-data"));
    const auto valid = CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("--portable-dir"), portable});
    QVERIFY2(valid.error.isEmpty(), qPrintable(valid.error));
    QVERIFY(QFileInfo(portable).isDir());
    QCOMPARE(valid.portableDir, QDir::cleanPath(QFileInfo(portable).absoluteFilePath()));

    const QString blocker = dir.filePath(QStringLiteral("blocker"));
    QVERIFY(writeBytes(blocker, "not a directory"));
    const auto badParent =
        CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("--portable-dir"), blocker + "/sub"});
    QVERIFY(!badParent.error.isEmpty());
    QVERIFY(badParent.portableDir.isEmpty());
    QVERIFY(badParent.error.contains(QStringLiteral("--portable-dir")));
    const auto badFile =
        CliOptions::parse({QStringLiteral("LiteText"), QStringLiteral("--portable-dir"), blocker});
    QVERIFY(!badFile.error.isEmpty());
    QVERIFY(badFile.portableDir.isEmpty());
    QString reason;
    QVERIFY(!CliOptions::ensurePortableDirWritable(blocker, &reason));
    QVERIFY(!reason.isEmpty());

    const QString existing = dir.filePath(QStringLiteral("exists.txt"));
    QVERIFY(writeBytes(existing, "ok"));
    QVERIFY(CliOptions::fileArgumentError(existing).isEmpty());
    QVERIFY(!CliOptions::fileArgumentError(dir.filePath(QStringLiteral("missing.txt"))).isEmpty());
    QVERIFY(!CliOptions::fileArgumentError(dir.path()).isEmpty());
    const auto verbatim = CliOptions::parse(
        {QStringLiteral("LiteText"), existing, QStringLiteral("--"), QStringLiteral("--portable-dir")});
    QVERIFY(verbatim.error.isEmpty());
    QCOMPARE(verbatim.filesToOpen, QStringList({existing, QStringLiteral("--portable-dir")}));
}

void PhaseFourTests::issueTableApplyPreservesBytes() {
    std::atomic<bool> stop{false};
    const QByteArray mixed("\"abc\",1\r\ndef,2\n\"ghi\",3\r\n");
    data::Table table;
    QVERIFY2(table.parse(mixed, ',', stop), qPrintable(table.error));
    data::Export plain;
    plain.separator = ',';
    QCOMPARE(tableOutput(table, plain, stop), mixed);

    data::Export firstColumn;
    firstColumn.separator = ',';
    firstColumn.columns = {0};
    QCOMPARE(tableOutput(table, firstColumn, stop), QByteArray("\"abc\"\r\ndef\n\"ghi\"\r\n"));

    // Editing one cell must keep untouched field quoting and each row's original line ending.
    data::Table edited;
    QVERIFY(edited.parse(mixed, ',', stop));
    QVERIFY(edited.hasEdits() == false);
    QVERIFY(edited.edit(1, 1, QStringLiteral("42")));
    QVERIFY(edited.hasEdits());
    QCOMPARE(tableOutput(edited, plain, stop), QByteArray("\"abc\",1\r\ndef,42\n\"ghi\",3\r\n"));

    // Sorting reorders rows but keeps their raw bytes and original terminators.
    data::Table sorted;
    QVERIFY(sorted.parse(mixed, ',', stop));
    QVERIFY(sorted.sort(0, data::Sort::Text, true, QString(), stop));
    QVERIFY(!sorted.isOriginalOrder());
    QCOMPARE(tableOutput(sorted, plain, stop), QByteArray("\"abc\",1\r\n\"ghi\",3\r\ndef,2\n"));

}

void PhaseFourTests::issueSplitBomCountsTowardLimit() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString source = dir.filePath(QStringLiteral("bom_source.txt"));
    const QString outputDir = dir.filePath(QStringLiteral("parts"));
    QVERIFY(QDir().mkpath(outputDir));
    const QByteArray bom = QByteArray::fromHex("efbbbf");
    QByteArray body;
    for (int i = 0; i < 2000; ++i) body += "a\n";
    QVERIFY(writeBytes(source, bom + body));

    SplitOptions opts;
    opts.mode = SplitMode::ByBytes;
    opts.value = 1024;
    opts.outputDir = outputDir;
    opts.baseName = QStringLiteral("bounded");
    opts.preserveBom = true;
    std::atomic<bool> stop{false};
    const auto result = LargeFileOps::splitFile(PagedFile::open(source), opts, stop);
    QVERIFY2(result.ok, qPrintable(result.error));
    QVERIFY(result.outputFiles.size() > 1);
    QByteArray rejoined;
    for (const QString& path : result.outputFiles) {
        const QByteArray part = readAll(path);
        QVERIFY(part.startsWith(bom));
        QVERIFY2(part.size() <= opts.value,
                 qPrintable(QStringLiteral("part size %1 exceeds limit").arg(part.size())));
        rejoined += part.mid(bom.size());
    }
    QCOMPARE(rejoined, body);
    QCOMPARE(readAll(source), bom + body);

    SplitOptions impossible = opts;
    impossible.value = 3; // BOM alone fills the limit; content cannot fit in any part.
    impossible.baseName = QStringLiteral("impossible");
    const auto failed = LargeFileOps::splitFile(PagedFile::open(source), impossible, stop);
    QVERIFY(!failed.ok);
    QVERIFY(!failed.error.isEmpty());
    for (const QString& path : failed.outputFiles) QVERIFY(!QFileInfo::exists(path));

    // ByLines uses a line-count limit, so the BOM byte checks above must not reject it.
    const QString lineSource = dir.filePath(QStringLiteral("line_source.txt"));
    QVERIFY(writeBytes(lineSource, bom + "a\nb\n"));
    SplitOptions byLines;
    byLines.mode = SplitMode::ByLines;
    byLines.value = 1;
    byLines.outputDir = outputDir;
    byLines.baseName = QStringLiteral("lines");
    byLines.preserveBom = true;
    const auto linesResult = LargeFileOps::splitFile(PagedFile::open(lineSource), byLines, stop);
    QVERIFY2(linesResult.ok, qPrintable(linesResult.error));
    QCOMPARE(linesResult.outputFiles.size(), 2);
    QCOMPARE(readAll(linesResult.outputFiles.at(0)), bom + "a\n");
    QCOMPARE(readAll(linesResult.outputFiles.at(1)), bom + "b\n");
}

void PhaseFourTests::issueCorruptSettingsBackup() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString previous = AppPaths::portableBaseDir();
    const auto restore = qScopeGuard([&] { AppPaths::setPortableBaseDir(previous); });
    AppPaths::setPortableBaseDir(dir.path());

    const QString settingsPath = AppSettingsStore::configFilePath();
    QVERIFY(QDir().mkpath(QFileInfo(settingsPath).absolutePath()));
    const QByteArray corrupt("{ broken json");
    QVERIFY(writeBytes(settingsPath, corrupt));
    AppSettingsLoadStatus status;
    const AppSettings loaded = AppSettingsStore::load(QString(), &status);
    QVERIFY(status.corrupt);
    QVERIFY(status.backupCreated);
    QVERIFY(!status.backupFailed);
    QVERIFY(status.backupPath.contains(QStringLiteral(".corrupt-")));
    QCOMPARE(readAll(status.backupPath), corrupt);
    QVERIFY(!QFileInfo::exists(settingsPath));
    QCOMPARE(loaded.themeId, QStringLiteral("system"));
    QVERIFY(loaded.draftAutoSaveEnabled);

    AppSettings changed = loaded;
    changed.themeId = QStringLiteral("dark");
    QVERIFY(AppSettingsStore::save(changed));
    QCOMPARE(AppSettingsStore::load().themeId, QStringLiteral("dark"));
    QCOMPARE(readAll(status.backupPath), corrupt);

    const QString typedPath = dir.filePath(QStringLiteral("typed_settings.json"));
    QVERIFY(writeBytes(typedPath, "[]"));
    AppSettingsLoadStatus typedStatus;
    AppSettingsStore::load(typedPath, &typedStatus);
    QVERIFY(typedStatus.corrupt);
    QVERIFY(typedStatus.backupCreated);
    QCOMPARE(readAll(typedStatus.backupPath), QByteArray("[]"));
    QVERIFY(!QFileInfo::exists(typedPath));

    QVERIFY(writeBytes(settingsPath, corrupt));
    MainWindow window(true);
    QVERIFY(window.settingsLoadStatus().corrupt);
    QVERIFY(window.settingsLoadStatus().backupCreated);
    QVERIFY(!window.settingsLoadStatus().backupPath.isEmpty());
    QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("设置文件损坏")));
}

void PhaseFourTests::issueAiInsertEolAndSliceLimit() {
    MainWindow window(false);
    window.disableDraftAutoSave();
    auto* view = window.currentScintillaView();
    auto doc = view->scintillaDocument();
    view->setInitialContent("abcd\r\nefgh\r\n", true);
    QCOMPARE(doc->encoding().eol, EolStyle::CRLF);
    view->setByteSelection(2, 2);
    auto* sidebar = window.ensureAiSidebar();
    sidebar->insertAtCaretRequested(QStringLiteral("x\ny"));
    QCOMPARE(doc->allBytes(), QByteArray("abx\r\nycd\r\nefgh\r\n"));
    QCOMPARE(normalizeEolUtf8(QStringLiteral("a\nb\r\nc\rd"), EolStyle::CR),
             QByteArray("a\rb\rc\rd"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("slice.txt"));
    QVERIFY(writeBytes(path, QByteArray("0123456789").repeated(100)));
    FileLimits limits;
    limits.sliceLength = FileLimits::regularBytes + 1;
    const auto rejected = TextCodec::inspect(path, limits, nullptr);
    QCOMPARE(rejected.error, OpenError::ExceedsFileSizeLimit);
    QVERIFY(!rejected.errorMessage.isEmpty());
    QVERIFY(!PagedFile::readSlice(path, 0, FileLimits::regularBytes + 1).error.isEmpty());
    limits.sliceLength = 50;
    const auto allowed = TextCodec::inspect(path, limits, nullptr);
    QCOMPARE(allowed.error, OpenError::None);
    QVERIFY(allowed.isSlice);
    QCOMPARE(allowed.initialUtf8.size(), 50);
}

void PhaseFourTests::issueHardLinkSaveProtection() {
#ifdef _WIN32
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = dir.filePath(QStringLiteral("a.txt"));
    const QString second = dir.filePath(QStringLiteral("b.txt"));
    QVERIFY(writeBytes(first, "original"));
    const std::wstring firstW = QDir::toNativeSeparators(first).toStdWString();
    const std::wstring secondW = QDir::toNativeSeparators(second).toStdWString();
    QVERIFY(CreateHardLinkW(secondW.c_str(), firstW.c_str(), nullptr) != 0);
    QCOMPARE(FileIO::hardLinkCount(first), 2);
    QVERIFY(FileIO::isSameFile(first, second));
    QVERIFY(!FileIO::isSameFile(first, dir.filePath(QStringLiteral("other.txt"))));

    const auto denied = AtomicFileWriter::writeBytes(first, "new");
    QCOMPARE(denied.error, SaveError::HardLinkConflict);
    QVERIFY(!denied.errorMessage.isEmpty());
    QCOMPARE(readAll(first), QByteArray("original"));
    QCOMPARE(readAll(second), QByteArray("original"));

    const auto allowed = AtomicFileWriter::writeBytes(first, "new", true, true);
    QCOMPARE(allowed.error, SaveError::None);
    QCOMPARE(readAll(first), QByteArray("new"));
    QCOMPARE(readAll(second), QByteArray("original"));

    // Recreate the hard link and verify the interactive editor save asks first.
    QVERIFY(QFile::remove(second));
    QVERIFY(CreateHardLinkW(secondW.c_str(), firstW.c_str(), nullptr) != 0);
    MainWindow window(false);
    window.disableDraftAutoSave();
    IssueInteraction interaction;
    window.setUserInteraction(&interaction);
    auto* editor = window.openFile(first, false);
    QVERIFY(editor != nullptr);
    auto document = editor->document();
    QVERIFY(document->replaceRange(0, document->byteLength(), QByteArray("changed"),
                                   document->contentVersion()));
    interaction.confirmResult = false;
    QVERIFY(!window.saveCurrentDocument(true));
    QCOMPARE(interaction.confirmCount, 1);
    QCOMPARE(readAll(first), QByteArray("new"));
    QCOMPARE(readAll(second), QByteArray("new"));

    QSignalSpy saveSpy(window.documentManager(), &DocumentManager::saveFinished);
    interaction.confirmResult = true;
    QVERIFY(window.saveCurrentDocument(true));
    QTRY_VERIFY_WITH_TIMEOUT(saveSpy.count() >= 1, 3000);
    QCOMPARE(saveSpy.last().at(1).toBool(), true);
    QCOMPARE(interaction.confirmCount, 2);
    QCOMPARE(readAll(first), QByteArray("changed"));
    QCOMPARE(readAll(second), QByteArray("new"));
    QCOMPARE(FileIO::hardLinkCount(first), 1);

    // Large-file output path that is a hard link of the source must be rejected as the same file.
    const QString source = dir.filePath(QStringLiteral("sort_source.txt"));
    const QString linkedOutput = dir.filePath(QStringLiteral("sort_output.txt"));
    QVERIFY(writeBytes(source, "b\na\n"));
    const std::wstring sourceW = QDir::toNativeSeparators(source).toStdWString();
    const std::wstring linkedOutputW = QDir::toNativeSeparators(linkedOutput).toStdWString();
    QVERIFY(CreateHardLinkW(linkedOutputW.c_str(), sourceW.c_str(), nullptr) != 0);
    std::atomic<bool> stop{false};
    ExternalSortOptions options;
    const auto rejected = LargeFileOps::sortExternal(PagedFile::open(source), linkedOutput, options, stop);
    QVERIFY(!rejected.ok);
    QVERIFY(!rejected.error.isEmpty());
    QCOMPARE(readAll(source), QByteArray("b\na\n"));
#else
    QSKIP("硬链接测试依赖 Windows CreateHardLinkW");
#endif
}

} // namespace litetext
