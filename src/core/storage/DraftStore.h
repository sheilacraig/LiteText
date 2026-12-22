#pragma once

#include "core/document/EolStyle.h"
#include "core/io/AtomicFileWriter.h"

#include <QByteArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QVector>
#include <cstdint>
#include <mutex>

namespace litetext {

struct DraftEntry {
    QString draftId;
    QString title;
    int64_t caretByte = 0;
    int64_t selStartByte = 0;
    int64_t selEndByte = 0;
    bool wordWrap = false;
    bool hasBom = false;
    EolStyle eol = EolStyle::CRLF;
    QString language = QStringLiteral("auto");
};

struct DraftSession {
    int activeDraftIndex = 0;
    QVector<DraftEntry> drafts;
};

// Manages automatic crash-safe persistence of unnamed/unsaved editor drafts in a dedicated directory.
// Design guarantees:
// - Uses dedicated manifest "litetext_draft_session.json" (schema v2, app="LiteText") so third-party
//   "session.json" files in custom draft directories are NEVER modified or deleted.
// - Uses OS-level exclusive locks (Win32 CreateFileW dwShareMode=0 + DELETE_ON_CLOSE) to coordinate
//   multiple windows/processes sharing the same draft directory without clobbering or double-restoring.
// - Seamlessly recovers and migrates legacy v1 "session.json" + "<draftId>.txt" drafts on upgrade.
// - Supports releasing draft ownership without file deletion when user Saves As to the draft's own path.
class DraftStore {
public:
    explicit DraftStore(const QString& baseDir = {});
    ~DraftStore();

    DraftStore(const DraftStore&) = delete;
    DraftStore& operator=(const DraftStore&) = delete;

    static QString defaultDraftDir();
    static QString generateDraftId();

    const QString& baseDir() const { return m_baseDir; }
    const QString& instanceId() const { return m_instanceId; }
    QString sessionFilePath() const;
    QString legacySessionFilePath() const;
    QString draftFilePath(const QString& draftId) const;
    QString legacyDraftFilePath(const QString& draftId) const;
    bool isSameDraftFile(const QString& draftId, const QString& filePath) const;

    bool saveDraftContent(const QString& draftId, const QByteArray& utf8Bytes);
    // Zero-copy streaming persistence (avoids duplicating large untitled documents into a contiguous QByteArray)
    bool saveDraftStream(const QString& draftId, const AtomicFileWriter::ChunkProvider& provideChunks);
    bool loadDraftContent(const QString& draftId, QByteArray& outBytes) const;
    bool removeDraftFile(const QString& draftId);
    // Detaches draftId from LiteText ownership & manifest WITHOUT deleting the file on disk
    // (critical when user Saves As directly onto the draft's own file path).
    bool releaseDraftOwnership(const QString& draftId, bool removeMarksIfUnshared = false);

    bool saveSession(const DraftSession& session);
    // Read-only inspection of recoverable drafts (v2 manifest + read-only legacy v1 fallback).
    DraftSession loadSession() const;
    // Atomically claims all unowned/unlocked sessions (including legacy v1 ".txt" migration)
    // under this instance's OS lock so concurrent windows never duplicate-restore or overwrite each other.
    DraftSession claimRecoverableSession(bool* committed = nullptr);
    // 失败项没有对应的标签，普通暂存和退出时仍需保留恢复记录。
    void setUnrestoredDrafts(const QVector<DraftEntry>& entries);

private:
    QString instanceLockPath(const QString& instId) const;
    QString dirLockPath() const;
    QString resolveExistingDraftPath(const QString& draftId) const;

    bool ensureInstanceLockLocked();
    void releaseInstanceLockLocked();
    bool isInstanceActiveElsewhere(const QString& otherInstanceId) const;

    static bool isLiteTextV2Manifest(const QJsonObject& root);
    static bool isLiteTextLegacyV1Manifest(const QJsonObject& root);
    static DraftSession parseSessionObject(const QJsonObject& obj, const DraftStore* storeForExistenceCheck);
    static QJsonObject serializeSessionObject(const DraftSession& session);
    QSet<QString> extractIdsFromSession(const QJsonObject& sessionObj) const;

    QVector<DraftEntry> m_unrestored;
    QString m_baseDir;
    QString m_instanceId;
    mutable std::mutex m_mutex;
    mutable QSet<QString> m_managedDraftIds;
    void* m_instanceLockHandle = nullptr; // Win32 HANDLE (or nullptr on non-Win32)
};

} // namespace litetext
