#pragma once

#include "core/document/IDocument.h"

#include <QObject>
#include <QString>

class QLabel;
class QStatusBar;
class QToolButton;
class QMenu;

namespace litetext {

class IEditorView;

// Manages status bar segments cleanly outside MainWindow.
class StatusBarController : public QObject {
    Q_OBJECT
public:
    explicit StatusBarController(QStatusBar* statusBar, QObject* parent = nullptr);

    void updateDocumentState(const IEditorView* view, bool draftAutoSaveActive);
    void updateDocumentState(const IEditorView* view, const SelectionRange& sel, bool draftAutoSaveActive);
    void updateAiStatus(const QString& text);
    void showTransientMessage(const QString& text, int timeoutMs = 3000);

signals:
    void languageSelected(litetext::TextLanguage language);
    void largeFileModeRequested();

private:
    void applyTheme();

    QStatusBar* m_statusBar = nullptr;
    QLabel* m_posStatus = nullptr;
    QLabel* m_selStatus = nullptr;
    QLabel* m_encStatus = nullptr;
    QLabel* m_eolStatus = nullptr;
    QLabel* m_roStatus = nullptr;
    QLabel* m_aiStatus = nullptr;
    QToolButton* m_modeButton = nullptr;
    QToolButton* m_languageButton = nullptr;
    QMenu* m_languageMenu = nullptr;
};

} // namespace litetext
