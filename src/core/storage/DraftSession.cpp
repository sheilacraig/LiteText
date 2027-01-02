#include "DraftStore.h"
#include "DraftFileLock.h"
#include "JsonConfigStore.h"
#include "TextMarks.h"
#include "core/io/AtomicFileWriter.h"
#include <QFile>
#include <QScopeGuard>
#include <QFileInfo>
#include <QUuid>
#include <QDebug>
#include <algorithm>

namespace litetext {

static bool definitelyMissing(const QString& path);

bool DraftStore::readInstancesLocked(QJsonObject& instances, QString* backupPath) const {
    const auto path = sessionFilePath();
    if (definitelyMissing(path)) return true;
    bool fullyRead = false;
    const auto root = JsonConfigStore::readObject(path, &fullyRead);
    if (!fullyRead) return false;
    if (root && isLiteTextV2Manifest(*root)) {
        instances = root->value(QStringLiteral("instances")).toObject();
        return true;
    }
    // 只隔离完整读出的新版清单。旧版 session.json 可能属于其他程序。
    if (root && root->contains("app") && root->value("app").toString() != "LiteText") return false;
    const auto backup = path + ".corrupt-" + QUuid::createUuid().toString(QUuid::Id128) + ".bak";
    if (!QFile::rename(path, backup)) return false;
    if (backupPath) *backupPath = backup;
    qWarning() << "草稿清单格式损坏或版本不兼容，已保留原件和草稿正文" << backup;
    return true;
}

static bool writeInstances(const QString& path, const QJsonObject& instances) {
    if (instances.isEmpty()) return !QFileInfo::exists(path) || QFile::remove(path);
    return JsonConfigStore::writeObject(path, {
        {QStringLiteral("app"), QStringLiteral("LiteText")},
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("instances"), instances}
    });
}

void DraftStore::setUnrestoredDrafts(const QVector<DraftEntry>& entries) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_unrestored = entries;
}

bool DraftStore::saveSession(const DraftSession& current, QString* backupPath, const std::atomic_bool* invalidated) {
    if (backupPath) backupPath->clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    DraftSession session = current;
    QSet<QString> seen;
    for (const auto& entry : current.drafts) {
        if (!validDraftId(entry.draftId) || seen.contains(entry.draftId)) return false;
        seen.insert(entry.draftId);
    }
    for (const auto& entry : m_unrestored) {
        if (!validDraftId(entry.draftId)) return false;
        if (seen.contains(entry.draftId)) continue;
        session.drafts.push_back(entry);
        seen.insert(entry.draftId);
    }

    if (session.drafts.isEmpty() && !QFileInfo::exists(sessionFilePath()) && m_managedDraftIds.isEmpty()) {
        releaseInstanceLockLocked();
        return true;
    }

#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) {
        return false;
    }
#endif

    const bool hadLock = m_instanceLockHandle != nullptr;
    auto rollback = qScopeGuard([&] { if (!hadLock) releaseInstanceLockLocked(); });
    if (!session.drafts.isEmpty()) {
        if (!ensureInstanceLockLocked()) {
            return false;
        }
    }

    QJsonObject instances;
    if (!readInstancesLocked(instances, backupPath)) return false;

    QSet<QString> nextOwnedByMe;
    if (session.drafts.isEmpty()) {
        instances.remove(m_instanceId);
    } else {
        for (const auto& d : session.drafts) {
            if (!d.draftId.isEmpty()) {
                nextOwnedByMe.insert(d.draftId);
            }
        }
        instances.insert(m_instanceId, serializeSessionObject(session));
    }

    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        if (it.key() != m_instanceId && nextOwnedByMe.intersects(extractIdsFromSession(it.value().toObject()))) {
            return false;
        }
    }
    if (invalidated && *invalidated) return false;
    if (!writeInstances(sessionFilePath(), instances)) {
        return false;
    }

    rollback.dismiss();
    // Compute union of ALL draftIds still referenced by ANY instance (never delete another window's drafts!)
    QSet<QString> keepAcrossAllInstances;
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        keepAcrossAllInstances.unite(extractIdsFromSession(it.value().toObject()));
    }

    // 只清理仍由本实例管理的文件。上次清单写入失败时，旧清单可能还包含已另存的正式文件。
    bool cleaned = true;
    for (const QString& id : m_managedDraftIds) {
        if (!id.isEmpty() && !keepAcrossAllInstances.contains(id)) {
            const auto path = draftFilePath(id);
            if ((!m_preservedFiles.contains(id) && QFileInfo::exists(path) && !QFile::remove(path)) ||
                !TextMarks::remove(TextMarks::draftKey(id))) {
                nextOwnedByMe.insert(id);
                cleaned = false;
            }
        }
    }

    m_preservedFiles.intersect(nextOwnedByMe);
    m_managedDraftIds = nextOwnedByMe;
    if (m_managedDraftIds.isEmpty()) {
        releaseInstanceLockLocked();
    }
    return cleaned;
}

DraftSession DraftStore::loadSession() const {
    std::lock_guard<std::mutex> lock(m_mutex);
#ifdef _WIN32
    // 读清单与核对正文必须处于同一个目录锁内，不能读到另存为清理的中间状态。
    if (!QFileInfo::exists(m_baseDir)) return {};
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) return {};
#endif
    DraftSession combined;
    QSet<QString> seenIds;

    const auto maybeRoot = JsonConfigStore::readObject(sessionFilePath());
    if (maybeRoot && isLiteTextV2Manifest(*maybeRoot)) {
        const QJsonObject instances = maybeRoot->value(QStringLiteral("instances")).toObject();
        for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
            const DraftSession part = parseSessionObject(it.value().toObject(), this);
            const int baseOffset = static_cast<int>(combined.drafts.size());
            for (const auto& d : part.drafts) {
                if (!seenIds.contains(d.draftId)) {
                    seenIds.insert(d.draftId);
                    combined.drafts.push_back(d);
                }
            }
            if (baseOffset == 0 && !part.drafts.isEmpty()) {
                combined.activeDraftIndex = std::clamp(part.activeDraftIndex, 0, static_cast<int>(part.drafts.size()) - 1);
            }
        }
    }

    // Read-only fallback for legacy LiteText v1 session.json + .txt drafts
    const auto maybeLegacy = JsonConfigStore::readObject(legacySessionFilePath());
    if (maybeLegacy && isLiteTextLegacyV1Manifest(*maybeLegacy)) {
        const DraftSession legacy = parseSessionObject(*maybeLegacy, this);
        const int baseOffset = static_cast<int>(combined.drafts.size());
        for (const auto& d : legacy.drafts) {
            if (!seenIds.contains(d.draftId)) {
                seenIds.insert(d.draftId);
                combined.drafts.push_back(d);
            }
        }
        if (baseOffset == 0 && !legacy.drafts.isEmpty()) {
            combined.activeDraftIndex = std::clamp(legacy.activeDraftIndex, 0, static_cast<int>(legacy.drafts.size()) - 1);
        }
    }

    return combined;
}

static bool definitelyMissing(const QString& path) {
#ifdef _WIN32
    const auto native = windowsFilePath(path);
    if (GetFileAttributesW(native.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
#else
    return !QFileInfo::exists(path);
#endif
}

// 上次已写出正文却未能提交清单时，仅清理逐字节确认相同的旧副本。
static bool identicalDrafts(const QString& oldPath, const QString& modernPath) {
    QFile oldFile(oldPath), modern(modernPath);
    if (!oldFile.open(QIODevice::ReadOnly) || !modern.open(QIODevice::ReadOnly)
        || oldFile.size() != modern.size()) return false;
    while (!oldFile.atEnd()) {
        const auto chunk = oldFile.read(64 * 1024);
        if (chunk.isEmpty() || chunk != modern.read(chunk.size())) return false;
    }
    return modern.atEnd() && oldFile.error() == QFileDevice::NoError && modern.error() == QFileDevice::NoError;
}

DraftSession DraftStore::claimRecoverableSession(bool* committed, bool* legacyPending, QString* backupPath) {
    if (backupPath) backupPath->clear();
    if (legacyPending) *legacyPending = false;
    if (committed) *committed = false;
    std::lock_guard<std::mutex> lock(m_mutex);
    DraftSession claimed;

    // If neither modern nor legacy manifest exists, don't create directories or locks unnecessarily
    const bool hasModern = !definitelyMissing(sessionFilePath());
    const bool hasLegacy = QFileInfo::exists(legacySessionFilePath());
    if (!hasModern && !hasLegacy) {
        if (committed) *committed = true;
        return claimed;
    }

#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) {
        return claimed;
    }
#endif

    QJsonObject instances;
    if (!readInstancesLocked(instances, backupPath)) return {};
    const bool hasManifest = QFileInfo::exists(sessionFilePath());

    // 旧版可能在开关暂存后为同一 ID 留下两条记录，存活的实例始终优先。
    QSet<QString> liveInstances;
    QSet<QString> seenIds;
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        if (it.key() != m_instanceId && isInstanceActiveElsewhere(it.key())) {
            liveInstances.insert(it.key());
            seenIds.unite(extractIdsFromSession(it.value().toObject()));
        }
    }
    QStringList claimedOldInstanceKeys;
    bool setActiveIndex = false;

    // 1. Claim ONLY unlocked (non-live) instances from litetext_draft_session.json
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        const QString instKey = it.key();
        if (liveInstances.contains(instKey)) {
            // Owned by another currently running window/process -> NEVER duplicate-restore or touch!
            continue;
        }
        // 暂时缺失和被占用的文件也要保留索引，等控制器实际读取后再决定是否需要重试。
        const DraftSession part = parseSessionObject(it.value().toObject(), nullptr);
        const int baseOffset = static_cast<int>(claimed.drafts.size());
        for (const auto& d : part.drafts) {
            if (!seenIds.contains(d.draftId)) {
                seenIds.insert(d.draftId);
                claimed.drafts.push_back(d);
            }
        }
        const int added = static_cast<int>(claimed.drafts.size()) - baseOffset;
        if (!setActiveIndex && added > 0) {
            claimed.activeDraftIndex = baseOffset + std::clamp(part.activeDraftIndex, 0, added - 1);
            setActiveIndex = true;
        }
        if (instKey != m_instanceId) {
            claimedOldInstanceKeys.push_back(instKey);
        }
    }

    // 2. Migrate genuine legacy LiteText v1 session.json + <draftId>.txt drafts (NEVER touches third-party session.json!)
    bool migratedLegacyManifest = false;
    DraftSession retry;
    QStringList legacyTxtFilesToCleanup;
    if (hasLegacy) {
        const auto maybeLegacy = JsonConfigStore::readObject(legacySessionFilePath());
        if (maybeLegacy && isLiteTextLegacyV1Manifest(*maybeLegacy)) {
            const DraftSession legacy = parseSessionObject(*maybeLegacy, nullptr);
            const int baseOffset = static_cast<int>(claimed.drafts.size());
            for (const auto& d : legacy.drafts) {
                const QString modernPath = draftFilePath(d.draftId);
                const QString oldTxtPath = legacyDraftFilePath(d.draftId);
                if (!definitelyMissing(oldTxtPath) && !definitelyMissing(modernPath) &&
                    identicalDrafts(oldTxtPath, modernPath)) legacyTxtFilesToCleanup.push_back(oldTxtPath);
                if (seenIds.contains(d.draftId)) continue;
                if (definitelyMissing(modernPath)) {
                    if (definitelyMissing(oldTxtPath)) continue;
                    QFile oldFile(oldTxtPath);
                    if (!oldFile.open(QIODevice::ReadOnly)) {
                        retry.drafts.push_back(d);
                        continue;
                    }
                    const QByteArray bytes = oldFile.readAll();
                    if (oldFile.error() != QFileDevice::NoError || bytes.size() != oldFile.size() ||
                        AtomicFileWriter::writeBytes(modernPath, bytes, true).error != SaveError::None) {
                        retry.drafts.push_back(d);
                        continue;
                    }
                    legacyTxtFilesToCleanup.push_back(oldTxtPath);
                }
                seenIds.insert(d.draftId);
                claimed.drafts.push_back(d);
            }
            if (!setActiveIndex && !legacy.drafts.isEmpty() && baseOffset < claimed.drafts.size()) {
                claimed.activeDraftIndex = baseOffset +
                    std::clamp(legacy.activeDraftIndex, 0, static_cast<int>(claimed.drafts.size()) - baseOffset - 1);
                setActiveIndex = true;
            }
            migratedLegacyManifest = true;
        }
    }

    if (claimed.drafts.isEmpty() && claimedOldInstanceKeys.isEmpty() && !migratedLegacyManifest &&
        (!hasManifest || !instances.isEmpty())) {
        if (committed) *committed = true;
        return {};
    }

    // Transfer claimed ownership atomically to THIS instance while holding our OS instance lock
    if (!claimed.drafts.isEmpty() && !ensureInstanceLockLocked()) {
        return DraftSession{};
    }

    for (const QString& k : claimedOldInstanceKeys) {
        instances.remove(k);
    }
    if (!claimed.drafts.isEmpty()) instances.insert(m_instanceId, serializeSessionObject(claimed));

    if (!writeInstances(sessionFilePath(), instances)) {
        // 清单没有原子提交，所有权仍属于原会话。重试失败也不能释放当前打开的草稿。
        if (m_managedDraftIds.isEmpty()) releaseInstanceLockLocked();
        return {};
    }
    for (const auto& d : claimed.drafts) m_managedDraftIds.insert(d.draftId);
    if (migratedLegacyManifest) {
        auto remaining = serializeSessionObject(retry);
        remaining.insert(QStringLiteral("version"), 1);
        const bool updated = retry.drafts.isEmpty() ? QFile::remove(legacySessionFilePath())
            : JsonConfigStore::writeObject(legacySessionFilePath(), remaining);
        if (legacyPending) *legacyPending = !updated || !retry.drafts.isEmpty();
        if (updated) {
            for (const QString& oldTxt : legacyTxtFilesToCleanup) QFile::remove(oldTxt);
        }
    }
    if (committed) *committed = true;
    return claimed;
}

} // namespace litetext
