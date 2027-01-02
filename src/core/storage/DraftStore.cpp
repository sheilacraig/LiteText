#include "DraftStore.h"
#include "AppPaths.h"
#include "DraftFileLock.h"
#include "JsonConfigStore.h"
#include "TextMarks.h"
#include "core/io/AtomicFileWriter.h"
#include "core/io/FileIO.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>

namespace litetext {

bool DraftStore::validDraftId(const QString& id) {
    if (!id.startsWith(QStringLiteral("draft_")) || id.size() <= 6) return false;
    for (const auto ch : QStringView(id).sliced(6)) {
        if (!ch.isLetterOrNumber() && ch != u'-' && ch != u'_') return false;
    }
    return true;
}

namespace {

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

bool DraftStore::validInstanceId(const QString& id) {
    return id.size() == 16 && std::all_of(id.cbegin(), id.cend(), [](QChar c) {
        return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f');
    });
}

QString DraftStore::instanceLockPath(const QString& instId) const {
    if (!validInstanceId(instId)) return {};
    return QDir(m_baseDir).filePath(QStringLiteral("litetext_inst_%1.lock").arg(instId));
}

QString DraftStore::dirLockPath() const {
    return QDir(m_baseDir).filePath(QStringLiteral("litetext_drafts.lock"));
}

bool DraftStore::isSameDraftFile(const QString& draftId, const QString& filePath) const {
    if (!validDraftId(draftId) || filePath.isEmpty()) return false;
    const QString targetKey = FileIO::canonicalPathKey(filePath);
    if (targetKey.isEmpty()) return false;
    return targetKey == FileIO::canonicalPathKey(draftFilePath(draftId)) ||
           targetKey == FileIO::canonicalPathKey(legacyDraftFilePath(draftId));
}

QString DraftStore::resolveExistingDraftPath(const QString& draftId) const {
    if (!validDraftId(draftId)) return {};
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
    const auto wPath = windowsFilePath(instanceLockPath(m_instanceId));
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0, // Exclusive lease held until DraftStore closes or process crashes
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_DELETE_ON_CLOSE,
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
    if (!validInstanceId(otherInstanceId)) return true;
    if (otherInstanceId == m_instanceId) {
        return false;
    }
#ifdef _WIN32
    const QString lockFile = instanceLockPath(otherInstanceId);
    const auto wPath = windowsFilePath(lockFile);
    HANDLE h = CreateFileW(
        wPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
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
    const auto instances = root.value(QStringLiteral("instances")).toObject();
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it)
        if (!validInstanceId(it.key())) return false;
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
    if (!validDraftId(draftId)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif
    const bool ok = AtomicFileWriter::writeBytes(
        draftFilePath(draftId), utf8Bytes, /*createParentDirs=*/true).error == SaveError::None;
    if (ok) m_managedDraftIds.insert(draftId);
    return ok;
}

bool DraftStore::saveDraftStream(const QString& draftId, const AtomicFileWriter::ChunkProvider& provideChunks) {
    if (!validDraftId(draftId) || !provideChunks) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif
    const bool ok = AtomicFileWriter::writeStream(
        draftFilePath(draftId), /*createParentDirs=*/true, provideChunks).error == SaveError::None;
    if (ok) m_managedDraftIds.insert(draftId);
    return ok;
}

bool DraftStore::loadDraftContent(const QString& draftId, QByteArray& outBytes) const {
    if (!validDraftId(draftId)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif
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
    DraftFileLock dirLock(dirLockPath());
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

bool DraftStore::releaseDraftOwnership(const QString& draftId, bool removeMarksIfUnshared,
                                       bool removeFileIfUnshared) {
    if (draftId.isEmpty()) return true;
    if (!validDraftId(draftId)) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    // 初次暂存就失败时可能连目录都不存在，没有旧版正文或清单需要回收。
    if (removeFileIfUnshared && !m_managedDraftIds.contains(draftId) && !QFileInfo::exists(sessionFilePath()))
        return true;
    // 即使本次更新失败，下次刷新清单时也不能删除已转为正式文件的草稿。
    if (!removeFileIfUnshared) m_preservedFiles.insert(draftId);
#ifdef _WIN32
    DraftFileLock dirLock(dirLockPath());
    if (!dirLock.isLocked()) return false;
#endif
    const auto manifest = JsonConfigStore::readObject(sessionFilePath());
    if ((!manifest || !isLiteTextV2Manifest(*manifest)) && QFileInfo::exists(sessionFilePath())) return false;
    QJsonObject root = manifest.value_or(QJsonObject{});
    auto instances = root.value(QStringLiteral("instances")).toObject();
    if (instances.contains(m_instanceId)) {
        auto mine = parseSessionObject(instances.value(m_instanceId).toObject(), nullptr);
        mine.drafts.removeIf([&](const DraftEntry& entry) { return entry.draftId == draftId; });
        if (mine.drafts.isEmpty()) {
            instances.remove(m_instanceId);
        } else {
            mine.activeDraftIndex = std::clamp(mine.activeDraftIndex, 0, int(mine.drafts.size()) - 1);
            instances.insert(m_instanceId, serializeSessionObject(mine));
        }
        root.insert(QStringLiteral("instances"), instances);
        if (instances.isEmpty() ? !QFile::remove(sessionFilePath())
                                : !JsonConfigStore::writeObject(sessionFilePath(), root)) return false;
    }
    bool shared = false;
    for (auto it = instances.constBegin(); it != instances.constEnd(); ++it) {
        if (extractIdsFromSession(it.value().toObject()).contains(draftId)) {
            shared = true;
            break;
        }
    }
    // 清单已提交，但文件可能仍被占用。清理成功后再放弃本实例的管理权。
    if (!shared && m_managedDraftIds.contains(draftId) && removeFileIfUnshared && !m_preservedFiles.contains(draftId)) {
        const auto path = draftFilePath(draftId);
        if (QFileInfo::exists(path) && !QFile::remove(path)) return false;
    }
    if (!shared && removeMarksIfUnshared && !TextMarks::remove(TextMarks::draftKey(draftId))) return false;
    m_managedDraftIds.remove(draftId);
    m_preservedFiles.remove(draftId);
    if (!instances.contains(m_instanceId) && m_managedDraftIds.isEmpty()) releaseInstanceLockLocked();
    return true;
}

void DraftStore::preserveFileIfManaged(const QString& filePath) {
    if (filePath.isEmpty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto& id : std::as_const(m_managedDraftIds)) {
        if (isSameDraftFile(id, filePath)) {
            m_preservedFiles.insert(id);
        }
    }
}

} // namespace litetext
