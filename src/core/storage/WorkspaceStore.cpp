#include "WorkspaceStore.h"
#include "AppPaths.h"
#include "DraftFileLock.h"
#include "JsonConfigStore.h"
#include "TextMarks.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QDebug>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

namespace litetext {
class WorkspaceLock {
public:
#ifdef _WIN32
    WorkspaceLock(const QString& path, int wait, bool deleteOnClose = true) : lock(path, wait, deleteOnClose) {}
    bool acquired() const { return lock.isLocked(); }
private:
    DraftFileLock lock;
#else
    WorkspaceLock(const QString& path, int wait, bool /*deleteOnClose*/ = true) : lock(path) {
        if (!wait) lock.setStaleLockTime(0);
        lock.tryLock(wait);
    }
    bool acquired() const { return lock.isLocked(); }
private:
    QLockFile lock;
#endif
};

namespace {
QString newId() { return QUuid::createUuid().toString(QUuid::Id128); }

bool validId(const QString& id) {
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));
    return pattern.match(id).hasMatch();
}

bool backupCorrupt(const QString& path) {
    const auto backup = path + ".corrupt-" + newId() + ".bak";
    if (QFileInfo(path).isSymLink() || !QFile::copy(path, backup)) return false;
    qWarning() << "工作区清单格式损坏，已备份" << backup;
    return true;
}

bool saveSessions(const QString& path, const QJsonObject& windows, const QJsonArray& quarantined) {
    QJsonObject root{{"version", 1}, {"windows", windows}};
    if (!quarantined.isEmpty()) root.insert("quarantined", quarantined);
    return JsonConfigStore::writeObject(path, root);
}

bool readSessions(const QString& path, QJsonObject& windows, QJsonArray& quarantined) {
    if (!QFile::exists(path)) return true;
    bool fullyRead = false;
    const auto obj = JsonConfigStore::readObject(path, &fullyRead);
    if (!fullyRead || (obj && obj->value("version").toInt() > 1)) return false;
    if (obj && obj->value("version").toInt() == 1 && obj->value("windows").isObject() &&
        (!obj->contains("quarantined") || obj->value("quarantined").isArray())) {
        windows = obj->value("windows").toObject();
        quarantined = obj->value("quarantined").toArray();
        return true;
    }
    if (!backupCorrupt(path)) return false;
    // 失去索引的副本仍可能包含未保存的正文，持久加入隔离清单，防止后续启动误删。
    const auto files = QFileInfo(path).dir().entryList({"*.utf8", "*.ltdiff"}, QDir::Files | QDir::NoSymLinks);
    for (const auto& name : files)
        if (validId(name.left(32))) quarantined.append(QJsonObject{{"copy", name}});
    return saveSessions(path, windows, quarantined);
}

QSet<QString> copies(const QJsonArray& tabs) {
    QSet<QString> result;
    for (const auto& tab : tabs) {
        const auto name = tab.toObject().value("copy").toString();
        if (!name.isEmpty()) result.insert(name);
    }
    return result;
}

bool hasCopy(const QJsonArray& tabs) {
    return !copies(tabs).isEmpty();
}

void removeCopy(const QString& dir, const QString& name) {
    if (!validId(name.left(32)) || (name.mid(32) != ".ltdiff" && name.mid(32) != ".utf8")) return;
    QFile::remove(dir + "/" + name);
    TextMarks::remove("workspace:" + name);
}
} // namespace

WorkspaceStore::WorkspaceStore()
    : m_dir(QDir(AppPaths::localDataDir()).absoluteFilePath("workspace")),
      m_id(newId()) {}

WorkspaceStore::~WorkspaceStore() = default;

bool WorkspaceStore::claim(QJsonArray& tabs, bool restore, QJsonArray* isolated) {
    if (m_claimed || !QDir().mkpath(m_dir)) return false;
    auto lease = std::make_unique<WorkspaceLock>(m_dir + "/" + m_id + ".lock", 0);
    if (!lease->acquired()) return false;
    WorkspaceLock guard(m_dir + "/sessions.lock", 3000, false);
    if (!guard.acquired()) return false;
    const auto path = m_dir + "/sessions.json";
    QJsonObject windows;
    QJsonArray quarantined;
    if (!readSessions(path, windows, quarantined)) return false;
    bool modified = false;
    QJsonArray claimed;
    for (const auto& id : windows.keys()) {
        if (!validId(id) || !windows.value(id).isArray()) continue;
        WorkspaceLock other(m_dir + "/" + id + ".lock", 0);
        if (!other.acquired()) continue;
        const auto entries = windows.value(id).toArray();
        if (!restore) {
            // 禁用工作区恢复时清理已关闭窗口的普通会话，避免日后重新开启时复活旧标签；
            // 带恢复副本的崩溃记录仍保留，防止静默丢弃未保存修改。
            if (!hasCopy(entries)) {
                windows.remove(id);
                modified = true;
            }
            continue;
        }
        windows.remove(id);
        modified = true;
        for (const auto& entry : entries) claimed.append(entry);
    }
    if (!claimed.isEmpty()) {
        windows.insert(m_id, claimed);
        modified = true;
    }
    if (modified && !saveSessions(path, windows, quarantined)) return false;

    // 确认无其他活跃窗口时，顺带清理中途崩溃遗留的孤儿副本和过期锁文件。
    bool otherAlive = false;
    const QDir dir(m_dir);
    for (const auto& lockName : dir.entryList({"*.lock"}, QDir::Files)) {
        if (lockName == "sessions.lock" || lockName == "recent.lock" || lockName == m_id + ".lock") continue;
        const auto stem = lockName.left(lockName.size() - 5);
        if (!validId(stem)) continue;
        WorkspaceLock probe(m_dir + "/" + lockName, 0);
        if (!probe.acquired()) {
            otherAlive = true;
            break;
        }
    }
    if (!otherAlive) {
        auto referenced = copies(quarantined);
        for (const auto& window : windows) referenced.unite(copies(window.toArray()));
        for (const auto& fileName : dir.entryList({"*.utf8", "*.ltdiff"}, QDir::Files)) {
            if (!referenced.contains(fileName)) removeCopy(m_dir, fileName);
        }
    }

    if (isolated) *isolated = quarantined;
    tabs = claimed;
    m_lease = std::move(lease);
    m_claimed = true;
    return true;
}

bool WorkspaceStore::commit(const QJsonArray& tabs, const QJsonArray& newlyQuarantined) {
    if (!m_claimed) return false;
    WorkspaceLock guard(m_dir + "/sessions.lock", 1000, false);
    if (!guard.acquired()) return false;
    const auto path = m_dir + "/sessions.json";
    QJsonObject windows;
    QJsonArray quarantined;
    if (!readSessions(path, windows, quarantined)) return false;
    const auto previous = windows.value(m_id).toArray();
    bool quarantinedChanged = false;
    if (!newlyQuarantined.isEmpty()) {
        auto existingCopies = copies(quarantined);
        for (const auto& entry : newlyQuarantined) {
            const auto name = entry.toObject().value("copy").toString();
            if (!name.isEmpty() && existingCopies.contains(name)) continue;
            if (!name.isEmpty()) existingCopies.insert(name);
            quarantined.append(entry);
            quarantinedChanged = true;
        }
    }
    if (previous == tabs && !quarantinedChanged) return true;
    if (tabs.isEmpty()) windows.remove(m_id);
    else windows.insert(m_id, tabs);
    if (!saveSessions(path, windows, quarantined)) return false;

    // 新清单落盘后才能删除旧副本。其他窗口和已隔离的无法恢复项目仍可能持有引用。
    auto unused = copies(previous);
    unused.subtract(copies(quarantined));
    for (const auto& window : windows) unused.subtract(copies(window.toArray()));
    for (const auto& name : unused) removeCopy(m_dir, name);
    return true;
}

QString WorkspaceStore::newName(bool paged) {
    return newId() + (paged ? ".ltdiff" : ".utf8");
}

QString WorkspaceStore::recoveryPath(const QString& name) const {
    if (!validId(name.left(32)) || (name.mid(32) != ".ltdiff" && name.mid(32) != ".utf8")) return {};
    return m_dir + "/" + name;
}

void WorkspaceStore::promote(QStringList& files, const QString& path) {
    const auto normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
    files.removeIf([&](const QString& old) {
        return QDir::cleanPath(QDir::fromNativeSeparators(old)).compare(normalized, Qt::CaseInsensitive) == 0;
    });
    files.prepend(normalized);
    if (files.size() > 20) files.resize(20);
}

QStringList WorkspaceStore::recentFiles() const {
    QStringList result;
    const auto list = JsonConfigStore::readArray(m_dir + "/recent.json");
    if (list) {
        for (const auto& entry : *list) {
            const auto path = entry.toString();
            if (QDir::isAbsolutePath(path)) result.append(path);
            if (result.size() == 20) break;
        }
    }
    return result;
}

bool WorkspaceStore::updateRecent(const QString& path) const {
    if (!QDir().mkpath(m_dir)) return false;
    WorkspaceLock guard(m_dir + "/recent.lock", 1000, false);
    if (!guard.acquired()) return false;
    const auto recentPath = m_dir + "/recent.json";
    QStringList files;
    if (QFile::exists(recentPath)) {
        bool fullyRead = false;
        const auto list = JsonConfigStore::readArray(recentPath, &fullyRead);
        if (!fullyRead || (!list && !backupCorrupt(recentPath))) return false;
        if (list && !path.isEmpty()) {
            for (const auto& entry : *list) {
                const auto item = entry.toString();
                if (QDir::isAbsolutePath(item)) files.append(item);
                if (files.size() == 20) break;
            }
        }
    }
    if (!path.isEmpty()) promote(files, path);
    return JsonConfigStore::writeArray(recentPath, QJsonArray::fromStringList(files));
}

} // namespace litetext
