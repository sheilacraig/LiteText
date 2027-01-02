#pragma once
#include "core/async/SerialTaskQueue.h"
#include "core/text/TextActions.h"
#include <QPointer>
#include <QQueue>
#include <atomic>
#include <memory>

class QMenu;
class QSplitter;
class QTabWidget;
class QToolBar;
class QVBoxLayout;
class QTimer;
class QProgressDialog;

namespace litetext {
class MainWindow;
class ScintillaEditorView;

class EditorTools final : public QObject {
public:
    EditorTools(MainWindow* window, QVBoxLayout* layout, QTabWidget* tabs, QToolBar* styleToolBar);
    ~EditorTools() override;
    void bind(ScintillaEditorView* view);
    void run(TextAction action, const QString& argument = {});
    void setMarkers(const QStringList& terms);
    void split(Qt::Orientation orientation, int tab);
    void unsplit();
    ScintillaEditorView* activeSplit() const { return m_secondActive ? m_second : nullptr; }
    ScintillaEditorView* splitSource() const;
    ScintillaEditorView* secondView() const { return m_second; }
    void activateSplit(bool second);
    void cancelTextJob();
    void cancelAutoCompletion();
    bool busy() const { return bool(m_stop); }

private:
    ScintillaEditorView* current() const;
    void message(const QString& text);
    void installMarks(QMenu* edit);
    void syncMarks();
    void installEditing(QMenu* edit, QMenu* search, QMenu* view);
    void installText(QMenu* file, QMenu* menu);
    void installPanels(QMenu* edit, QMenu* view);
    void installAi(QMenu* ai);
    void applyChunks(QProgressDialog* progress, const std::shared_ptr<QByteArray>& input,
                     const std::shared_ptr<TextResult>& result, qint64 start, bool selected,
                     TextAction action, const QString& summary);
    void goLine();
    void bookmarks(int mode);
    void markVisible(ScintillaEditorView* view);
    void undoPanel();
    void clipboardPanel();
    void focusSelection();
    void insertCharacter();
    void spellCheck();
    void armCompletion(ScintillaEditorView* view);
    MainWindow* m_window;
    QToolBar* m_styleToolBar;
    QSplitter* m_split = nullptr;
    ScintillaEditorView* m_second = nullptr;
    bool m_secondActive = false;
    QPointer<ScintillaEditorView> m_splitSource;
    QPointer<ScintillaEditorView> m_splitLeft;
    bool m_syncScroll = true;
    bool m_indent = true;
    bool m_scrolling = false;
    struct ClipboardEntry { QString text, html; };
    QQueue<ClipboardEntry> m_history;
    SerialTaskQueue m_tasks;
    std::weak_ptr<class ScintillaDocument> m_applying;
    std::shared_ptr<std::atomic<bool>> m_stop;
    QTimer* m_completionTimer = nullptr;
};
} // namespace litetext
