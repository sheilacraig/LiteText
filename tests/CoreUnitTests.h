#pragma once

#include "core/document/EolStyle.h"
#include "core/io/FileIO.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "core/io/Utf8Validator.h"
#include "core/storage/AppPaths.h"
#include "core/storage/AppSettings.h"
#include "core/storage/DraftStore.h"
#include "core/storage/JsonConfigStore.h"
#include "core/text/AsyncMatchCounter.h"
#include "core/text/DiffEngine.h"
#include "core/text/GraphemeUtils.h"
#include "core/text/LanguageDetector.h"

#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSemaphore>
#include <stdexcept>
#include <thread>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace litetext {

class CoreUnitTests : public QObject {
    Q_OBJECT
private slots:
    void test_retired_queue_from_worker_is_joined_on_exit() {
        std::atomic<bool> done{false};
        QSemaphore release;
        std::thread owner([&] {
            SerialTaskQueue queue;
            queue.submit([&] { release.acquire(); done = true; });
        });
        owner.join();
        release.release();
        SerialTaskQueue::waitForRetiredWorkers();
        QVERIFY(done);
    }

    void test_atomic_target_and_stream_integrity() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        bool provided = false;
        const auto saved = AtomicFileWriter::writeStream(dir.path(), false, [&](const auto&) {
            provided = true;
            return true;
        });
        QVERIFY(saved.error != SaveError::None);
        QVERIFY(!provided);
        const auto path = dir.filePath("data.txt");
        const auto bytes = QByteArray(FileIO::kStreamChunkSize + 32768, 'x');
        QCOMPARE(AtomicFileWriter::writeBytes(path, bytes).error, SaveError::None);
        bool shortened = false;
        QString error;
        QVERIFY(!FileIO::streamReadPayload(path, false, [&](const char*, int) {
            if (!shortened) shortened = QFile::resize(path, 10);
            return true;
        }, &error));
        QVERIFY(shortened);
        QVERIFY(!error.isEmpty());
        QFile reader(path);
        QVERIFY(FileIO::openSharedRead(reader));
        QCOMPARE(AtomicFileWriter::writeBytes(path, "new").error, SaveError::None);
        QCOMPARE(reader.readAll(), QByteArray(10, 'x'));
    }

    void test_paged_reverse_count_overlap_and_boundaries() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("data.txt");
        const std::atomic<bool> stop{false};
        for (const auto& first : {QByteArray("中"), QByteArray("\r\n")}) {
            const auto data = first + "aaa" + QByteArray(FileIO::kStreamChunkSize, '.') + "aAa";
            QCOMPARE(AtomicFileWriter::writeBytes(path, data).error, SaveError::None);
            auto file = PagedFile::open(path);
            const auto page = file.page(1, true);
            QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
            QCOMPARE(page.bytes, first);
            QCOMPARE(file.search("aa", file.size, false, false, true, stop).count, 2);
            QCOMPARE(file.search("aa", file.size, false, false, false, stop).start, file.size - 2);
            file.replace(file.size - 2, 1, "a");
            QCOMPARE(file.search("aa", file.size, false, true, true, stop).count, 2);
        }
    }

    void test_codec_empty_ranges_and_config_bom() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("empty");
        QVERIFY(TextCodec::save(path, "invalid", false, nullptr, {}).error != SaveError::None);
        QVERIFY(!QFile::exists(path));
        QCOMPARE(AtomicFileWriter::writeBytes(path, {}).error, SaveError::None);
        FileLimits limits;
        limits.sliceLength = 100;
        for (auto offset : {-1, 1}) {
            limits.sliceStart = offset;
            QVERIFY(TextCodec::inspect(path, limits, nullptr).error != OpenError::None);
        }
        limits.sliceStart = 0;
        QCOMPARE(TextCodec::inspect(path, limits, nullptr).error, OpenError::None);
        QCOMPARE(AtomicFileWriter::writeBytes(path, "\xef\xbb\xbf{\"version\":1}").error, SaveError::None);
        const auto object = JsonConfigStore::readObject(path);
        QVERIFY(object.has_value());
        QCOMPARE(object->value("version").toInt(), 1);
    }

    void test_grapheme_columns_and_language_detection() {
        for (const auto& cluster : {QByteArray("\r\n"), QByteArray("e\xcc\x81"), QByteArray("🇨🇳"), QByteArray("👨‍💻")}) {
            const auto line = "a" + cluster + "b";
            for (int i = 1; i <= cluster.size(); ++i)
                QCOMPARE(GraphemeUtils::utf8OffsetToGraphemeColumn(line, i), 1);
            QCOMPARE(GraphemeUtils::utf8OffsetToGraphemeColumn(line, cluster.size() + 1), 2);
        }
        QCOMPARE(LanguageDetector::detect("x.log", "[2026-12-30 10:11] INFO ok").language, TextLanguage::PlainText);
        QCOMPARE(LanguageDetector::detect("x.txt", "---\r\nitem: demo\r\n").language, TextLanguage::Yaml);
    }

    void test_serial_tasks_keep_order_and_report_failure() {
        SerialTaskQueue tasks;
        QSignalSpy finished(&tasks, &SerialTaskQueue::taskFinished);
        auto values = std::make_shared<QVector<int>>();
        const auto first = tasks.submit([values]() { values->push_back(1); });
        const auto failed = tasks.submit([]() { throw std::runtime_error("test failure"); });
        const auto last = tasks.submit([values]() { values->push_back(3); });
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 3, 2000);
        QCOMPARE(*values, (QVector<int>{1, 3}));
        QCOMPARE(finished[0][0].toULongLong(), first);
        QCOMPARE(finished[1][0].toULongLong(), failed);
        QVERIFY(!finished[1][1].toBool());
        QCOMPARE(finished[2][0].toULongLong(), last);
        QVERIFY(finished[2][1].toBool());
    }

    void test_serial_queue_destruction_does_not_wait_or_deliver_callbacks() {
        auto release = std::make_shared<QSemaphore>();
        auto completed = std::make_shared<QSemaphore>();
        bool callbackCalled = false;
        {
            SerialTaskQueue tasks;
            tasks.submit([release, completed]() {
                release->acquire();
                completed->release();
            }, [&callbackCalled](bool) { callbackCalled = true; });
        }
        release->release();
        QVERIFY(completed->tryAcquire(1, 2000));
        QCoreApplication::processEvents();
        QVERIFY(!callbackCalled);
    }

    void test_exit_waits_for_final_writes_without_event_loop() {
        auto release = std::make_shared<QSemaphore>();
        auto finished = std::make_shared<QSemaphore>();
        {
            SerialTaskQueue tasks;
            tasks.submit([release] { release->acquire(); });
            tasks.submit([finished] { finished->release(); });
        }
        QCOMPARE(finished->available(), 0);
        release->release();
        SerialTaskQueue::waitForRetiredWorkers();
        QCOMPARE(finished->available(), 1);
        SerialTaskQueue::waitForRetiredWorkers();
    }

    void test_eol_serialization_and_labels() {
        QCOMPARE(eolToKey(EolStyle::CRLF), QStringLiteral("CRLF"));
        QCOMPARE(eolToKey(EolStyle::LF), QStringLiteral("LF"));
        QCOMPARE(eolToKey(EolStyle::CR), QStringLiteral("CR"));
        QCOMPARE(eolToKey(EolStyle::Mixed), QStringLiteral("Mixed"));
        QCOMPARE(eolToKey(EolStyle::None), QStringLiteral("None"));

        QCOMPARE(eolFromKey(QStringLiteral("LF")), EolStyle::LF);
        QCOMPARE(eolFromKey(QStringLiteral("Mixed")), EolStyle::Mixed);
        QCOMPARE(eolFromKey(QStringLiteral("unknown"), EolStyle::LF), EolStyle::LF);
    }

    void test_utf8_validator_chunk_boundaries() {
        // Multi-byte UTF-8 sequence split across chunk boundary: '中' (E4 B8 AD) + '𠀀' (F0 A0 80 80)
        const QByteArray valid = QStringLiteral("A中𠀀😀Z").toUtf8();
        Utf8StreamValidator v;
        for (int i = 0; i < valid.size(); ++i) {
            const auto b = static_cast<uint8_t>(valid[i]);
            QVERIFY(v.feed(&b, 1, i));
        }
        QVERIFY(v.finish(valid.size()));

        // Overlong sequence must be rejected
        const uint8_t overlong[2] = {0xC0, 0xAF};
        Utf8StreamValidator v2;
        QVERIFY(!v2.feed(overlong, 2, 0));
    }

    // Regression for Bug #3 (ASCII CRLF grapheme consistency) & Bug #4 (surrogate-safe slicing)
    void test_grapheme_ascii_crlf_consistency_and_surrogate_slicing() {
        const QByteArray asciiCrlf("ab\r\ncd");
        const QString unicodeCrlf = QString::fromUtf8(asciiCrlf);
        // Both pure-ASCII fast path and QTextBoundaryFinder must agree CRLF = 1 grapheme (total 5)
        QCOMPARE(GraphemeUtils::countGraphemes(asciiCrlf), 5);
        QCOMPARE(GraphemeUtils::countGraphemes(unicodeCrlf), 5);

        // Surrogate-safe slicing across CJK Ext-B (𠀀) and Emoji ZWJ (👨‍👩‍👧‍👦)
        const QString complex = QStringLiteral("前𠀀👨‍👩‍👧‍👦后");
        QCOMPARE(GraphemeUtils::countGraphemes(complex), 4);
        QCOMPARE(GraphemeUtils::sliceFirstGraphemes(complex, 2), QStringLiteral("前𠀀"));
        QCOMPARE(GraphemeUtils::sliceLastGraphemes(complex, 2), QStringLiteral("👨‍👩‍👧‍👦后"));
        // Verify no dangling UTF-16 surrogates
        const QString head2 = GraphemeUtils::sliceFirstGraphemes(complex, 2);
        QVERIFY(!head2.back().isHighSurrogate());
        const QString tail2 = GraphemeUtils::sliceLastGraphemes(complex, 2);
        QVERIFY(!tail2.front().isLowSurrogate());
    }

    void test_diff_engine_cjk_grapheme_diff() {
        const auto segs = DiffEngine::compute(QStringLiteral("今日天气晴郎。"), QStringLiteral("今日天气晴朗。"));
        bool sawDel = false;
        bool sawIns = false;
        for (const auto& s : segs) {
            if (s.kind == DiffSegment::Kind::Delete && s.text == QStringLiteral("郎")) sawDel = true;
            if (s.kind == DiffSegment::Kind::Insert && s.text == QStringLiteral("朗")) sawIns = true;
        }
        QVERIFY(sawDel);
        QVERIFY(sawIns);
    }

    void test_app_paths_portable_mode_and_atomic_settings() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const auto previous = AppPaths::portableBaseDir();
        const auto restore = qScopeGuard([&] { AppPaths::setPortableBaseDir(previous); });
        AppPaths::setPortableBaseDir(tempDir.path());

        QVERIFY(AppPaths::appSettingsFile().startsWith(QDir::cleanPath(tempDir.path())));
        QVERIFY(AppPaths::defaultDraftDir().startsWith(QDir::cleanPath(tempDir.path())));

        AppSettings s;
        s.tabWidth = 2;
        s.themeId = QStringLiteral("dark");
        QVERIFY(AppSettingsStore::save(s));
        const AppSettings loaded = AppSettingsStore::load();
        QCOMPARE(loaded.tabWidth, 2);
        QCOMPARE(loaded.themeId, QStringLiteral("dark"));

    }

    void test_E02_invalid_utf8_and_binary_blocked() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString badUtf8Path = QDir(tempDir.path()).filePath(QStringLiteral("bad_utf8.txt"));
        const QByteArray badUtf8("hello \xFF\xFE\x80 world", 15);
        {
            QFile f(badUtf8Path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(badUtf8);
        }

        const QString binPath = QDir(tempDir.path()).filePath(QStringLiteral("binary.dat"));
        const QByteArray binData("PNG\0\x01\x02\x03\x04", 8);
        {
            QFile f(binPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(binData);
        }

        QCOMPARE(FileIO::preflightCheck(badUtf8Path).error, OpenError::InvalidUtf8);
        QCOMPARE(FileIO::preflightCheck(binPath).error, OpenError::SuspectedBinary);

        QFile f1(badUtf8Path); QVERIFY(f1.open(QIODevice::ReadOnly)); QCOMPARE(f1.readAll(), badUtf8);
        QFile f2(binPath); QVERIFY(f2.open(QIODevice::ReadOnly)); QCOMPARE(f2.readAll(), binData);
    }

    // Regression: DraftStore orphan cleanup MUST ONLY delete LiteText-tracked drafts, never user draft_*.txt files!
    void test_draft_store_never_deletes_user_files() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString userFile1 = QDir(tempDir.path()).filePath(QStringLiteral("draft_report.txt"));
        const QString userFile2 = QDir(tempDir.path()).filePath(QStringLiteral("draft_0123456789abcdef.txt"));
        const QString unmanagedLtdraft = QDir(tempDir.path()).filePath(QStringLiteral("draft_unmanaged0000000.ltdraft"));
        for (const QString& p : {userFile1, userFile2, unmanagedLtdraft}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("USER_PRECIOUS_DATA");
        }

        DraftStore store(tempDir.path());
        const QString id1 = DraftStore::generateDraftId();
        const QString id2 = DraftStore::generateDraftId();
        QVERIFY(store.saveDraftContent(id1, "draft one"));
        QVERIFY(store.saveDraftContent(id2, "draft two"));

        DraftSession s1;
        s1.drafts.push_back({id1, QStringLiteral("无标题 1")});
        s1.drafts.push_back({id2, QStringLiteral("无标题 2")});
        QVERIFY(store.saveSession(s1));

        // Drop id2 from active session -> id2 should be pruned, user files MUST survive untouched
        DraftSession s2;
        s2.drafts.push_back({id1, QStringLiteral("无标题 1")});
        QVERIFY(store.saveSession(s2));

        QVERIFY(QFileInfo::exists(store.draftFilePath(id1)));
        QVERIFY(!QFileInfo::exists(store.draftFilePath(id2)));
        QVERIFY(QFileInfo::exists(userFile1));
        QVERIFY(QFileInfo::exists(userFile2));
        QVERIFY(QFileInfo::exists(unmanagedLtdraft));

        // Empty session clears id1 and session.json, still leaving all user files intact
        QVERIFY(store.saveSession(DraftSession{}));
        QVERIFY(!QFileInfo::exists(store.draftFilePath(id1)));
        QVERIFY(!QFileInfo::exists(store.sessionFilePath()));
        for (const QString& p : {userFile1, userFile2, unmanagedLtdraft}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), QByteArray("USER_PRECIOUS_DATA"));
        }
    }

    // Regression: external modification occurring DURING temp-file write MUST be caught before atomic replace!
    void test_fileio_atomic_save_detects_mid_write_external_modification() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString target = QDir(tempDir.path()).filePath(QStringLiteral("race_target.txt"));
        {
            QFile f(target);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("ORIGINAL_V1");
        }
        const FileDiskMeta origMeta = FileIO::queryDiskMeta(target);
        QVERIFY(origMeta.exists);

        // Simulate external program overwriting target right while our temp file is being streamed
        const SaveResult res = FileIO::atomicSave(
            target, false, &origMeta,
            [&target](const std::function<bool(const char*, int)>& writeChunk) -> bool {
                if (!writeChunk("EDITOR_NEW_DATA", 15)) return false;
                QFile ext(target);
                if (!ext.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
                ext.write("EXTERNAL_CONCURRENT_WRITE_MUST_SURVIVE");
                ext.flush();
                return true;
            });

        QCOMPARE(res.error, SaveError::ExternallyModified);
        QFile check(target);
        QVERIFY(check.open(QIODevice::ReadOnly));
        QCOMPARE(check.readAll(), QByteArray("EXTERNAL_CONCURRENT_WRITE_MUST_SURVIVE"));
    }

    // Regression: AsyncMatchCounter handles Unicode Kelvin case-folding, large hit counts, and cancellation
    void test_async_match_counter_unicode_and_cancel() {
        AsyncMatchCounter counter;
        QSignalSpy doneSpy(&counter, &AsyncMatchCounter::countFinished);

        // Kelvin sign (U+212A, 3 bytes) + ASCII 'k' (1 byte)
        const QByteArray kelvinBytes = QStringLiteral("\u212Ak").toUtf8();
        MatchCountRequest req1;
        req1.haystack = kelvinBytes;
        req1.query = QStringLiteral("k");
        req1.matchCase = false;
        const uint64_t tok1 = counter.startCount(req1);
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 2000);
        const auto res1 = doneSpy.last().at(0).value<MatchCountResult>();
        QCOMPARE(res1.jobId, tok1);
        QCOMPARE(res1.totalMatches, 2LL);

        MatchCountRequest req2 = req1;
        req2.matchCase = true;
        const uint64_t tok2 = counter.startCount(req2);
        QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 2, 2000);
        const auto res2 = doneSpy.last().at(0).value<MatchCountResult>();
        QCOMPARE(res2.jobId, tok2);
        QCOMPARE(res2.totalMatches, 1LL);

        // 50,000 hits in a 1 MB buffer
        QByteArray largeBuf;
        largeBuf.reserve(50000 * 20);
        const QByteArray line("0123456_KWD_123456\r\n");
        for (int i = 0; i < 50000; ++i) largeBuf.append(line);

        MatchCountRequest reqBig;
        reqBig.haystack = largeBuf;
        reqBig.query = QStringLiteral("KWD");
        reqBig.matchCase = true;

        // Start a job and immediately supersede it with a newer token
        counter.startCount(reqBig);
        const uint64_t tokFinal = counter.startCount(reqBig);
        QTRY_VERIFY_WITH_TIMEOUT(
            !doneSpy.isEmpty() && doneSpy.last().at(0).value<MatchCountResult>().jobId == tokFinal,
            3000);
        QCOMPARE(doneSpy.last().at(0).value<MatchCountResult>().totalMatches, 50000LL);
    }

    void test_draft_store_streaming_roundtrip() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        DraftStore store(tempDir.path());
        const QString id = DraftStore::generateDraftId();
        const QByteArray part1("第一段流式草稿\r\n");
        const QByteArray part2("第二段流式草稿😀");
        QVERIFY(store.saveDraftStream(id, [&](const AtomicFileWriter::ChunkWriter& writeChunk) {
            return writeChunk(part1.constData(), static_cast<int>(part1.size())) &&
                   writeChunk(part2.constData(), static_cast<int>(part2.size()));
        }));
        QByteArray loaded;
        QVERIFY(store.loadDraftContent(id, loaded));
        QCOMPARE(loaded, part1 + part2);
    }

    // Regression: third-party session.json in custom draft directory MUST NEVER be overwritten or deleted!
    void test_draft_store_third_party_session_json_untouched() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString foreignSessionPath = QDir(tempDir.path()).filePath(QStringLiteral("session.json"));
        const QByteArray foreignPayload("{\"thirdPartyApp\":\"OtherTool\",\"sessionToken\":\"keep-me\"}");
        {
            QFile f(foreignSessionPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(foreignPayload);
        }

        DraftStore store(tempDir.path());
        const QString id1 = DraftStore::generateDraftId();
        QVERIFY(store.saveDraftContent(id1, "my draft"));
        DraftSession s1;
        s1.drafts.push_back({id1, QStringLiteral("无标题 1")});
        QVERIFY(store.saveSession(s1));

        // Verify foreign session.json untouched after non-empty save
        {
            QFile f(foreignSessionPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), foreignPayload);
        }

        // Save empty session -> LiteText manifest removed, foreign session.json MUST survive untouched!
        QVERIFY(store.saveSession(DraftSession{}));
        QVERIFY(!QFileInfo::exists(store.sessionFilePath()));
        QVERIFY(QFileInfo::exists(foreignSessionPath));
        {
            QFile f(foreignSessionPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), foreignPayload);
        }
    }

    // Regression: two independent DraftStore instances sharing one directory MUST NOT delete or double-claim each other's drafts!
    void test_draft_store_multi_instance_isolation_and_claim() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        QString id1;
        {
            DraftStore store1(tempDir.path());
            DraftStore store2(tempDir.path());

            id1 = DraftStore::generateDraftId();
            const QString id2 = DraftStore::generateDraftId();
            QVERIFY(store1.saveDraftContent(id1, "window1 content"));
            DraftSession s1;
            s1.drafts.push_back({id1, QStringLiteral("无标题 1")});
            QVERIFY(store1.saveSession(s1));

            // store2 saves its own draft and then clears to empty -> MUST NOT delete store1's draft!
            QVERIFY(store2.saveDraftContent(id2, "window2 content"));
            DraftSession s2;
            s2.drafts.push_back({id2, QStringLiteral("无标题 2")});
            QVERIFY(store2.saveSession(s2));
            QVERIFY(store2.saveSession(DraftSession{}));

            QVERIFY(QFileInfo::exists(store1.draftFilePath(id1)));
            QVERIFY(!QFileInfo::exists(store2.draftFilePath(id2)));

            // While store1 is alive (holding OS instance lock), store2 MUST NOT duplicate-claim store1's draft!
            const DraftSession claimedWhileLive = store2.claimRecoverableSession();
            QVERIFY(claimedWhileLive.drafts.isEmpty());
        }

        // After store1 closes (lock released), a new instance CAN claim and recover id1
        DraftStore store3(tempDir.path());
        const DraftSession recovered = store3.claimRecoverableSession();
        QCOMPARE(recovered.drafts.size(), 1);
        QCOMPARE(recovered.drafts.first().draftId, id1);
        QByteArray content;
        QVERIFY(store3.loadDraftContent(id1, content));
        QCOMPARE(content, QByteArray("window1 content"));
    }

    // Regression: legacy v1 session.json + <draftId>.txt drafts MUST auto-recover and migrate cleanly to v2 + .ltdraft
    void test_draft_store_legacy_v1_txt_migration() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        const QString legacyId = QStringLiteral("draft_legacy00012345");
        const QString legacyTxt = QDir(tempDir.path()).filePath(legacyId + QStringLiteral(".txt"));
        const QString legacyManifest = QDir(tempDir.path()).filePath(QStringLiteral("session.json"));
        {
            QFile f(legacyTxt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral("旧版草稿自动恢复内容").toUtf8());
        }
        {
            QFile f(legacyManifest);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"({"version":1,"activeDraftIndex":0,"drafts":[{"draftId":"draft_legacy00012345","title":"无标题 1","caretByte":6,"selStartByte":6,"selEndByte":6,"wordWrap":true,"hasBom":false,"eol":"CRLF"}]})");
        }

        DraftStore store(tempDir.path());
        const DraftSession migrated = store.claimRecoverableSession();
        QCOMPARE(migrated.drafts.size(), 1);
        QCOMPARE(migrated.drafts.first().draftId, legacyId);
        QVERIFY(migrated.drafts.first().wordWrap);

        QByteArray bytes;
        QVERIFY(store.loadDraftContent(legacyId, bytes));
        QCOMPARE(QString::fromUtf8(bytes), QStringLiteral("旧版草稿自动恢复内容"));
        QVERIFY(QFileInfo::exists(store.draftFilePath(legacyId)));
        QVERIFY(QFileInfo::exists(store.sessionFilePath()));
        QVERIFY(!QFileInfo::exists(legacyTxt));
        QVERIFY(!QFileInfo::exists(legacyManifest));
    }
};

} // namespace litetext
