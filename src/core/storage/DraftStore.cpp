#include "DraftStore.h"
#include "AppPaths.h"
#include "JsonConfigStore.h"
#include "TextMarks.h"
#include "core/io/AtomicFileWriter.h"
#include "core/io/FileIO.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QThread>
#include <QUuid>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace litetext {

namespace {

#ifdef _WIN32
class Win32FileLockGuard {
public:
    Win32FileLockGuard(const QString& lockPath, int maxWaitMs = 3000) {
        const QFileInfo fi(lockPath);
        if (!QDir().mkpath(fi.absolutePath())) {
            return;
        }
        const std::wstring wPath = QDir::toNativeSeparators(lockPath).toStdWString();
        const int maxAttempts = std::max(1, maxWaitMs / 2);
        for (int attempt = 0; attempt < maxAttempts; ++attempt) {
            HANDLE h = CreateFileW(
                wPath.c_str(),
                GENERIC_READ | GENERIC_WRITE,
                0, // Exclusive across both processes AND handles in the same process
                nullptr,
                OPEN_ALWAYS,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                m_handle = h;
                return;
            }
            const DWORD err = GetLastError();
            if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) {
                // Non-contention failure (e.g. path blocked / access denied) -> fail immediately
                return;
            }
            QThread::msleep(2);
        }
    }

    ~Win32FileLockGuard() {
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
        }
    }

    Win32FileLockGuard(const Win32FileLockGuard&) = delete;
    Win32FileLockGuard& operator=(const Win32FileLockGuard&) = delete;

    bool isLocked() const { return m_handle != INVALID_HANDLE_VALUE; }

private:
    HANDLE m_handle = INVALID_HANDLE_VALUE;
};
#endif

bool validDraftId(const QString& id) {
    if (!id.startsWith(QStringLiteral("draft_")) || id.size() <= 6) return false;
    for (const auto ch : QStringView(id).sliced(6)) {
        if (!ch.isLetterOrNumber() && ch != u'-' && ch != u'_') return false;
    }
    return true;
}

bool isValidEolKey(const QString& key) {
    return key == QStringLiteral("CRLF") ||
           key == QStringLiteral("LF") ||
           key == QStringLiteral("CR") ||
           key == QStringLiteral("Mixed") ||
           key == QStringLiteral("None");
}

} // namespace

DraftStore::DraftStore(const QString& baseDir)
    : m_baseDir(baseDir.trimmed().isEmpty() ? defaultDraftDir() : QDir::cleanPath(baseDir.trimmed())),
      m_instanceId(QUuid::createUuid().toString(QUuid::Id128).left(16)) {}

DraftStore::~DraftStore() {
    std::lock_guard<std::mutex> lock(m_mutex);
    releaseInstanceLockLocked();
}

QString DraftStore::defaultDraftDir() {
    return AppPaths::defaultDraftDir();
}

QString DraftStore::generateDraftId() {
    return QStringLiteral("draft_") + QUuid::createUuid().toString(QUuid::Id128).left(16);
}

QString DraftStore::sessionFilePath() const {
    return QDir(m_baseDir).filePath(QStringLiteral("litetext_draft_session.json"));
}

QString DraftStore::legacySessionFilePath() const {
    return QDir(m_baseDir).filePath(QStringLiteral("session.json"));
}

QString DraftStore::draftFilePath(const QString& draftId) const {
    return QDir(m_baseDir).filePath(draftId + QStringLiteral(".ltdraft"));
}

QString DraftStore::legacyDraftFilePath(const QString& draftId) const {
    return QDir(m_baseDir).filePath(draftId + QStringLiteral(".txt"));
}

QString DraftStore::instanceLockPath(const QString& instId) const {
    return QDir(m_baseDir).filePath(QStringLiteral("litetext_inst_%1.lock").arg(instId));
}

QString DraftStore::dirLockPath() const {
    return QDir(m_baseDir).filePath(QStringLiteral("litetext_drafts.lock"));
}

bool DraftStore::isSameDraftFile(const QString& draftId, const QString& filePath) const {
    if (draftId.isEmpty() || filePath.isEmpty()) return false;
    const QString targetKey = FileIO::canonicalPathKey(filePath);
    if (targetKey.isEmpty()) return false;
    return targetKey == FileIO::canonicalPathKey(draftFilePath(draftId)) ||
           targetKey == FileIO::canonicalPathKey(legacyDraftFilePath(draftId));
}

QString DraftStore::resolveExistingDraftPath(const QString& draftId) const {
    if (draftId.isEmpty()) return {};
    const QString modern = draftFilePath(draftId);
    if (QFileInfo::exists(modern)) return modern;
    const QString legacy = legacyDraftFilePath(draftId);
    if (QFileInfo::exists(legacy)) return legacy;
    return {};
}

bool DraftStore::ensureInstanceLockLocked() {
#ifdef _WIN32
    if (m_instanceLockHandle != nullptr) return true;
    if (!QDir().mkpath(m_baseDir)) return false;
    const std::wstring wPath = QDir::toNativeSeparators(instanceLockPath(m_instanceId)).toStdWString();
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0, // Exclusive lease held until DraftStore closes or process crashes
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    m_instanceLockHandle = static_cast<void*>(h);
#endif
    return true;
}

void DraftStore::releaseInstanceLockLocked() {
#ifdef _WIN32
    if (m_instanceLockHandle != nullptr) {
        CloseHandle(static_cast<HANDLE>(m_instanceLockHandle));
        m_instanceLockHandle = nullptr;
    }
#endif
}

bool DraftStore::isInstanceActiveElsewhere(const QString& otherInstanceId) const {
    if (otherInstanceId.isEmpty() || otherInstanceId == m_instanceId) {
        return false;
    }
#ifdef _WIN32
    const QString lockFile = instanceLockPath(otherInstanceId);
    const std::wstring wPath = QDir::toNativeSeparators(lockFile).toStdWString();
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        // Lock file existed without an active handle (leftover from abnormal shutdown) -> clean up
        QFile::remove(lockFile);
        return false;
    }
    const DWORD err = GetLastError();
    // 无法确认锁已释放时，不接管其他实例的草稿。
    return err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND;
#else
    return false;
#endif
}

bool DraftStore::isLiteTextV2Manifest(const QJsonObject& root) {
    return root.value(QStringLiteral("app")).toString() == QStringLiteral("LiteText") &&
           root.value(QStringLiteral("schemaVersion")).toInt(-1) == 2 &&
           root.value(QStringLiteral("instances")).isObject();
}

bool DraftStore::isLiteTextLegacyV1Manifest(const QJsonObject& root) {
    // Strictly validate LiteText v1 schema so third-party "session.json" files are NEVER touched!
    if (root.size() != 3) return false;
    if (root.value(QStringLiteral("version")).toInt(-1) != 1) return false;
    if (!root.value(QStringLiteral("activeDraftIndex")).isDouble()) return false;
    if (!root.value(QStringLiteral("drafts")).isArray()) return false;

    const QJsonArray arr = root.value(QStringLiteral("drafts")).toArray();
    if (arr.isEmpty()) return false;
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) return false;
        const QJsonObject o = v.toObject();
        const QString id = o.value(QStringLiteral("draftId")).toString();
        if (!validDraftId(id)) return false;
        if (!o.value(QStringLiteral("title")).isString()) return false;
        if (!o.value(QStringLiteral("caretByte")).isDouble()) return false;
        if (!isValidEolKey(o.value(QStringLiteral("eol")).toString())) return false;
    }
    return true;
}

DraftSession DraftStore::parseSessionObject(const QJsonObject& obj, const DraftStore* storeForExistenceCheck) {
    DraftSession session;
    session.activeDraftIndex = obj.value(QStringLiteral("activeDraftIndex")).toInt(0);
    const QJsonArray arr = obj.value(QStringLiteral("drafts")).toArray();
    for (const QJsonValue& val : arr) {
        if (!val.isObject()) continue;
        const QJsonObject o = val.toObject();
        DraftEntry e;
        e.draftId = o.value(QStringLiteral("draftId")).toString();
        e.title = o.value(QStringLiteral("title")).toString();
        e.caretByte = o.value(QStringLiteral("caretByte")).toInteger(0);
        e.selStartByte = o.value(QStringLiteral("selStartByte")).toInteger(0);
        e.selEndByte = o.value(QStringLiteral("selEndByte")).toInteger(0);
        e.wordWrap = o.value(QStringLiteral("wordWrap")).toBool(false);
        e.language = o.value(QStringLiteral("language")).toString(QStringLiteral("auto"));
        e.hasBom = o.value(QStringLiteral("hasBom")).toBool(false);
        e.eol = eolFromKey(o.value(QStringLiteral("eol")).toString(), EolStyle::CRLF);
        if (validDraftId(e.draftId) &&
            (!storeForExistenceCheck || !storeForExistenceCheck->resolveExistingDraftPath(e.draftId).isEmpty())) {
            session.drafts.push_back(e);
        }
    }
    return session;
}

QJsonObject DraftStore::serializeSessionObject(const DraftSession& session) {
    QJsonArray arr;
    for (const auto& d : session.drafts) {
        QJsonObject o;
        o.insert(QStringLiteral("draftId"), d.draftId);
        o.insert(QStringLiteral("title"), d.title);
        o.insert(QStringLiteral("caretByte"), static_cast<qint64>(d.caretByte));
        o.insert(QStringLiteral("selStartByte"), static_cast<qint64>(d.selStartByte));
        o.insert(QStringLiteral("selEndByte"), static_cast<qint64>(d.selEndByte));
        o.insert(QStringLiteral("wordWrap"), d.wordWrap);
        o.insert(QStringLiteral("language"), d.language);
        o.insert(QStringLiteral("hasBom"), d.hasBom);
        o.insert(QStringLiteral("eol"), eolToKey(d.eol));
        arr.append(o);
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("activeDraftIndex"), session.activeDraftIndex);
    obj.insert(QStringLiteral("drafts"), arr);
    return obj;
}

QSet<QString> DraftStore::extractIdsFromSession(const QJsonObject& sessionObj) const {
    QSet<QString> ids;
    const QJsonArray arr = sessionObj.value(QStringLiteral("drafts")).toArray();
    for (const QJsonValue& val : arr) {
        if (!val.isObject()) continue;
        const QString id = val.toObject().value(QStringLiteral("draftId")).toString();
        if (validDraftId(id)) ids.insert(id);
    }
    return ids;
}

bool DraftStore::saveDraftContent(const QString& draftId, const QByteArray& utf8Bytes) {
    if (draftId.isEmpty()) return false;
    const bool ok = AtomicFileWriter::writeBytes(
        draftFilePath(draftId), utf8Bytes, /*createParentDirs=*/true).error == SaveError::None;
    if (ok) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_managedDraftIds.insert(draftId);
    }
    return ok;
}

bool DraftStore::saveDraftStream(const QString& draftId, const AtomicFileWriter::ChunkProvider& provideChunks) {
    if (draftId.isEmpty() || !provideChunks) return false;
    const bool ok = AtomicFileWriter::writeStream(
        draftFilePath(draftId), /*createParentDirs=*/true, provideChunks).error == SaveError::None;
    if (ok) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_managedDraftIds.insert(draftId);
    }
    return ok;
}

bool DraftStore::loadDraftContent(const QString& draftId, QByteArray& outBytes) const {
    const QString path = resolveExistingDraftPath(draftId);
    if (path.isEmpty()) return false;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    outBytes = f.readAll();
    return f.error() == QFileDevice::NoError && outBytes.size() == f.size();
}

bool DraftStore::removeDraftFile(const QString& draftId) {
    if (draftId.isEmpty()) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
#ifdef _WIN32
    Win32FileLockGuard dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif
    if (!validDraftId(draftId)) return false;
    const bool managed = m_managedDraftIds.contains(draftId);
    const QString path = draftFilePath(draftId);
    if (!managed && QFileInfo::exists(path)) return false;
    const auto maybeRoot = JsonConfigStore::readObject(sessionFilePath());
    if (QFileInfo::exists(sessionFilePath()) && (!maybeRoot || !isLiteTextV2Manifest(*maybeRoot))) return false;
    if (maybeRoot && isLiteTextV2Manifest(*maybeRoot)) {
        const QJsonObject instances = maybeRoot->value(QStringLiteral("instances")).toObject();
        for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
            if (it.key() == m_instanceId) continue;
            if (extractIdsFromSession(it.value().toObject()).contains(draftId)) {
                m_managedDraftIds.remove(draftId);
                return false;
            }
        }
    }
    const bool fileGone = !QFileInfo::exists(path) || QFile::remove(path);
    if (!fileGone) return false;
    TextMarks::remove(TextMarks::draftKey(draftId));
    m_managedDraftIds.remove(draftId);
    return true;
}

bool DraftStore::releaseDraftOwnership(const QString& draftId, bool removeMarksIfUnshared) {
    if (draftId.isEmpty()) return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_managedDraftIds.remove(draftId);

#ifdef _WIN32
    Win32FileLockGuard dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif

    const auto maybeRoot = JsonConfigStore::readObject(sessionFilePath());
    if (!maybeRoot || !isLiteTextV2Manifest(*maybeRoot)) {
        const bool ok = !QFileInfo::exists(sessionFilePath());
        if (ok && removeMarksIfUnshared) TextMarks::remove(TextMarks::draftKey(draftId));
        return ok;
    }

    QJsonObject instances = maybeRoot->value(QStringLiteral("instances")).toObject();
    bool sharedByOther = false;
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        if (it.key() == m_instanceId) continue;
        if (extractIdsFromSession(it.value().toObject()).contains(draftId)) {
            sharedByOther = true;
            break;
        }
    }
    if (removeMarksIfUnshared && !sharedByOther) {
        TextMarks::remove(TextMarks::draftKey(draftId));
    }
    if (!instances.contains(m_instanceId)) {
        return true;
    }

    DraftSession mine = parseSessionObject(instances.value(m_instanceId).toObject(), nullptr);
    QVector<DraftEntry> kept;
    for (const auto& entry : mine.drafts) {
        if (entry.draftId != draftId) {
            kept.push_back(entry);
        }
    }
    mine.drafts = std::move(kept);

    if (mine.drafts.isEmpty()) {
        instances.remove(m_instanceId);
    } else {
        mine.activeDraftIndex = std::clamp(mine.activeDraftIndex, 0, static_cast<int>(mine.drafts.size()) - 1);
        instances.insert(m_instanceId, serializeSessionObject(mine));
    }

    if (instances.isEmpty()) {
        if (QFileInfo::exists(sessionFilePath())) {
            return QFile::remove(sessionFilePath());
        }
        return true;
    }

    QJsonObject root;
    root.insert(QStringLiteral("app"), QStringLiteral("LiteText"));
    root.insert(QStringLiteral("schemaVersion"), 2);
    root.insert(QStringLiteral("instances"), instances);
    return JsonConfigStore::writeObject(sessionFilePath(), root);
}

void DraftStore::setUnrestoredDrafts(const QVector<DraftEntry>& entries) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_unrestored = entries;
}

bool DraftStore::saveSession(const DraftSession& current) {
    std::lock_guard<std::mutex> lock(m_mutex);
    DraftSession session = current;
    session.drafts += m_unrestored;

    if (session.drafts.isEmpty() && !QFileInfo::exists(sessionFilePath()) && m_managedDraftIds.isEmpty()) {
        releaseInstanceLockLocked();
        return true;
    }

#ifdef _WIN32
    Win32FileLockGuard dirLock(dirLockPath());
    if (!dirLock.isLocked()) {
        return false;
    }
#endif

    if (!session.drafts.isEmpty()) {
        if (!ensureInstanceLockLocked()) {
            return false;
        }
    }

    QJsonObject instances;
    const auto maybeRoot = JsonConfigStore::readObject(sessionFilePath());
    if (maybeRoot && isLiteTextV2Manifest(*maybeRoot)) {
        instances = maybeRoot->value(QStringLiteral("instances")).toObject();
    } else if (QFileInfo::exists(sessionFilePath())) {
        // 清单被占用、损坏或属于其他程序时不能按空会话覆盖。
        return false;
    }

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
    bool ok = true;
    if (instances.isEmpty()) {
        if (QFileInfo::exists(sessionFilePath())) {
            ok = QFile::remove(sessionFilePath());
        }
    } else {
        QJsonObject root;
        root.insert(QStringLiteral("app"), QStringLiteral("LiteText"));
        root.insert(QStringLiteral("schemaVersion"), 2);
        root.insert(QStringLiteral("instances"), instances);
        ok = JsonConfigStore::writeObject(sessionFilePath(), root);
    }

    if (!ok) {
        return false;
    }

    // Compute union of ALL draftIds still referenced by ANY instance (never delete another window's drafts!)
    QSet<QString> keepAcrossAllInstances;
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        keepAcrossAllInstances.unite(extractIdsFromSession(it.value().toObject()));
    }

    // 只清理仍由本实例管理的文件。上次清单写入失败时，旧清单可能还包含已另存的正式文件。
    for (const QString& id : m_managedDraftIds) {
        if (!id.isEmpty() && !keepAcrossAllInstances.contains(id)) {
            QFile::remove(draftFilePath(id));
            TextMarks::remove(TextMarks::draftKey(id));
        }
    }

    m_managedDraftIds = nextOwnedByMe;
    if (session.drafts.isEmpty()) {
        releaseInstanceLockLocked();
    }
    return true;
}

DraftSession DraftStore::loadSession() const {
    std::lock_guard<std::mutex> lock(m_mutex);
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

DraftSession DraftStore::claimRecoverableSession(bool* committed) {
    if (committed) *committed = false;
    std::lock_guard<std::mutex> lock(m_mutex);
    DraftSession claimed;

    // If neither modern nor legacy manifest exists, don't create directories or locks unnecessarily
    const bool hasModern = QFileInfo::exists(sessionFilePath());
    const bool hasLegacy = QFileInfo::exists(legacySessionFilePath());
    if (!hasModern && !hasLegacy) {
        if (committed) *committed = true;
        return claimed;
    }

#ifdef _WIN32
    Win32FileLockGuard dirLock(dirLockPath());
    if (!dirLock.isLocked()) {
        return claimed;
    }
#endif

    QJsonObject instances;
    if (QFileInfo::exists(sessionFilePath())) {
        const auto maybeRoot = JsonConfigStore::readObject(sessionFilePath());
        if (!maybeRoot || !isLiteTextV2Manifest(*maybeRoot)) return {};
        instances = maybeRoot->value(QStringLiteral("instances")).toObject();
    }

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
        if (!setActiveIndex && !part.drafts.isEmpty()) {
            claimed.activeDraftIndex = baseOffset + std::clamp(part.activeDraftIndex, 0, static_cast<int>(part.drafts.size()) - 1);
            setActiveIndex = true;
        }
        if (instKey != m_instanceId) {
            claimedOldInstanceKeys.push_back(instKey);
        }
    }

    // 2. Migrate genuine legacy LiteText v1 session.json + <draftId>.txt drafts (NEVER touches third-party session.json!)
    bool migratedLegacyManifest = false;
    QStringList legacyTxtFilesToCleanup;
    if (hasLegacy) {
        const auto maybeLegacy = JsonConfigStore::readObject(legacySessionFilePath());
        if (maybeLegacy && isLiteTextLegacyV1Manifest(*maybeLegacy)) {
            const DraftSession legacy = parseSessionObject(*maybeLegacy, nullptr);
            bool allLegacyMigrated = true;
            const int baseOffset = static_cast<int>(claimed.drafts.size());
            for (const auto& d : legacy.drafts) {
                if (seenIds.contains(d.draftId)) continue;
                const QString modernPath = draftFilePath(d.draftId);
                const QString oldTxtPath = legacyDraftFilePath(d.draftId);
                if (!QFileInfo::exists(modernPath) && QFileInfo::exists(oldTxtPath)) {
                    QFile oldFile(oldTxtPath);
                    if (oldFile.open(QIODevice::ReadOnly)) {
                        const QByteArray bytes = oldFile.readAll();
                        const bool complete = oldFile.error() == QFileDevice::NoError && bytes.size() == oldFile.size();
                        oldFile.close();
                        const bool copiedOk = complete && AtomicFileWriter::writeBytes(modernPath, bytes, true).error == SaveError::None;
                        if (copiedOk) {
                            legacyTxtFilesToCleanup.push_back(oldTxtPath);
                        } else {
                            allLegacyMigrated = false;
                        }
                    } else {
                        allLegacyMigrated = false;
                    }
                }
                if (!QFileInfo::exists(modernPath)) {
                    allLegacyMigrated = false;
                    continue;
                }
                seenIds.insert(d.draftId);
                claimed.drafts.push_back(d);
            }
            if (!setActiveIndex && !legacy.drafts.isEmpty() && baseOffset < claimed.drafts.size()) {
                claimed.activeDraftIndex = baseOffset +
                    std::clamp(legacy.activeDraftIndex, 0, static_cast<int>(claimed.drafts.size()) - baseOffset - 1);
                setActiveIndex = true;
            }
            if (!allLegacyMigrated) return {};
            migratedLegacyManifest = true;
        }
    }

    if (claimed.drafts.isEmpty()) {
        if (committed) *committed = true;
        return {};
    }

    // Transfer claimed ownership atomically to THIS instance while holding our OS instance lock
    if (!ensureInstanceLockLocked()) {
        return DraftSession{};
    }

    for (const QString& k : claimedOldInstanceKeys) {
        instances.remove(k);
    }
    instances.insert(m_instanceId, serializeSessionObject(claimed));

    QJsonObject root;
    root.insert(QStringLiteral("app"), QStringLiteral("LiteText"));
    root.insert(QStringLiteral("schemaVersion"), 2);
    root.insert(QStringLiteral("instances"), instances);

    if (!JsonConfigStore::writeObject(sessionFilePath(), root)) {
        // 清单没有原子提交，所有权仍属于原会话。重试失败也不能释放当前打开的草稿。
        if (m_managedDraftIds.isEmpty()) releaseInstanceLockLocked();
        return {};
    }
    for (const auto& d : claimed.drafts) m_managedDraftIds.insert(d.draftId);
    if (migratedLegacyManifest && QFile::remove(legacySessionFilePath())) {
        for (const QString& oldTxt : legacyTxtFilesToCleanup) QFile::remove(oldTxt);
    }
    if (committed) *committed = true;
    return claimed;
}

} // namespace litetext
