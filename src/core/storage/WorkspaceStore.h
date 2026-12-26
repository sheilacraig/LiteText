#pragma once

#include <QJsonArray>
#include <QLockFile>
#include <QStringList>

namespace litetext {

// 窗口锁持续到后台写入结束。短期目录锁只保护清单的读改写。
class WorkspaceStore {
public:
    WorkspaceStore();
    bool claim(QJsonArray& tabs, bool restore);
    bool commit(const QJsonArray& tabs, const QJsonArray& newlyQuarantined = {});
    QString directory() const { return m_dir; }
    QString recoveryPath(const QString& name) const;
    static QString newName(bool paged);
    static void promote(QStringList& files, const QString& path);
    QStringList recentFiles() const;
    bool updateRecent(const QString& path) const;

private:
    const QString m_dir;
    const QString m_id;
    QLockFile m_lease;
    bool m_claimed = false;
};

} // namespace litetext
