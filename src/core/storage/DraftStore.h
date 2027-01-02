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
#include <atomic>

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
// 目录锁文件持久保留，实例锁随句柄关闭删除。两个锁均不共享句柄。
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
    void preserveFileIfManaged(const QString& filePath);

    bool saveDraftContent(const QString& draftId, const QByteArray& utf8Bytes);
    // Zero-copy streaming persistence (avoids duplicating large untitled documents into a contiguous QByteArray)
    bool saveDraftStream(const QString& draftId, const AtomicFileWriter::ChunkProvider& provideChunks);
    bool loadDraftContent(const QString& draftId, QByteArray& outBytes) const;
    bool removeDraftFile(const QString& draftId);
    // 先提交清单，再清理不再共享的标注。另存到草稿原路径时必须保留正文。
    bool releaseDraftOwnership(const QString& draftId, bool removeMarksIfUnshared = false,
                               bool removeFileIfUnshared = false);

    bool saveSession(const DraftSession& session, QString* backupPath = nullptr,
                     const std::atomic_bool* invalidated = nullptr);
    // Read-only inspection of recoverable drafts (v2 manifest + read-only legacy v1 fallback).
    DraftSession loadSession() const;
    // Atomically claims all unowned/unlocked sessions (including legacy v1 ".txt" migration)
    // under this instance's OS lock so concurrent windows never duplicate-restore or overwrite each other.
    DraftSession claimRecoverableSession(bool* committed = nullptr, bool* legacyPending = nullptr,
                                         QString* backupPath = nullptr);
    // 失败项没有对应的标签，普通暂存和退出时仍需保留恢复记录。
    void setUnrestoredDrafts(const QVector<DraftEntry>& entries);

private:
    static bool validDraftId(const QString& id);
    static bool validInstanceId(const QString& id);
    QString instanceLockPath(const QString& instId) const;
    QString dirLockPath() const;
    QString resolveExistingDraftPath(const QString& draftId) const;

    bool ensureInstanceLockLocked();
    void releaseInstanceLockLocked();
    bool isInstanceActiveElsewhere(const QString& otherInstanceId) const;

    static bool isLiteTextV2Manifest(const QJsonObject& root);
    bool readInstancesLocked(QJsonObject& instances, QString* backupPath) const;
    static bool isLiteTextLegacyV1Manifest(const QJsonObject& root);
    static DraftSession parseSessionObject(const QJsonObject& obj, const DraftStore* storeForExistenceCheck);
    static QJsonObject serializeSessionObject(const DraftSession& session);
    QSet<QString> extractIdsFromSession(const QJsonObject& sessionObj) const;

    QVector<DraftEntry> m_unrestored;
    QString m_baseDir;
    QString m_instanceId;
    mutable std::mutex m_mutex;
    mutable QSet<QString> m_managedDraftIds;
    QSet<QString> m_preservedFiles;
    void* m_instanceLockHandle = nullptr; // Win32 HANDLE (or nullptr on non-Win32)
};

} // namespace litetext
