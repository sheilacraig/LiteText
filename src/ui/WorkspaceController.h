#pragma once

#include "core/async/SerialTaskQueue.h"
#include "core/storage/WorkspaceStore.h"

#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <memory>

class QAction;
class QMenu;

namespace litetext {
class MainWindow;
class ScintillaEditorView;

class WorkspaceController final : public QObject {
    Q_OBJECT
public:
    WorkspaceController(MainWindow* window, bool persistent);
    void restore();
    void cancelRestore(bool silent = false);
    void watch(ScintillaEditorView* view);
    void rememberClosed(int index);
    void syncPinState();
    void schedule();
    void beginClose();
    void cancelClose();
    void finishClose(std::function<void(bool)> done);
    static bool pinned(const ScintillaEditorView* view);

signals:
    void checkpointSaved();

private:
    struct Snapshot;
    struct Recovery;
    struct Backup {
        uint64_t version;
        uint64_t markVersion;
        QJsonObject state;
    };
    void installMenu();
    void listIsolatedCopy(const QJsonObject& state);
    void recordRecent(const QString& path);
    void reopen();
    void setPinned(int index, bool value);
    void arrangePins();
    QJsonObject describe(int index) const;
    void applyView(ScintillaEditorView* view, const QJsonObject& state);
    ScintillaEditorView* restoreFile(ScintillaEditorView* view, const QJsonObject& state, bool existing, Recovery& copy);
    void finishRestore();
    void warn(const QString& message);
    void checkpoint();
    void advanceSnapshot();
    QJsonArray collect(bool closing, Snapshot* pending = nullptr);
    bool hasSyncedHandoff() const;
    bool enabled() const;

    MainWindow* m_window;
    std::shared_ptr<WorkspaceStore> m_store;
    SerialTaskQueue m_tasks;
    QTimer m_timer;
    QTimer m_slice;
    std::shared_ptr<Snapshot> m_snapshot;
    QHash<uint64_t, Backup> m_backups;
    QHash<uint64_t, QPair<uint64_t, uint64_t>> m_failedCopies;
    QJsonArray m_pending;
    QJsonArray m_last;
    QJsonArray m_unresolved;
    QJsonArray m_closeDeferred;
    QJsonArray m_quarantined;
    QVector<QPointer<ScintillaEditorView>> m_order;
    QPointer<ScintillaEditorView> m_active;
    uint64_t m_closeActive = 0;
    bool m_ready = false;
    bool m_restoring = true;
    bool m_closing = false;
    bool m_again = false;
    bool m_arranging = false;
    QString m_notice;
    QStringList m_recent;
    QList<QJsonObject> m_closed;
    QAction* m_reopen = nullptr;
    QAction* m_pin = nullptr;
    QMenu* m_recentMenu = nullptr;
    QMenu* m_isolatedMenu = nullptr;
};
} // namespace litetext
