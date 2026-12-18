#include "StatusBarController.h"
#include "core/document/IEditorView.h"
#include "ui/theme/ThemeManager.h"

#include <QLabel>
#include <QStatusBar>

namespace litetext {

StatusBarController::StatusBarController(QStatusBar* statusBar, QObject* parent)
    : QObject(parent), m_statusBar(statusBar) {
    m_posStatus = new QLabel(QStringLiteral("行 1, 列 1"), statusBar);
    m_selStatus = new QLabel(statusBar);
    m_encStatus = new QLabel(QStringLiteral("UTF-8"), statusBar);
    m_eolStatus = new QLabel(QStringLiteral("CRLF"), statusBar);
    m_roStatus = new QLabel(QStringLiteral("可写"), statusBar);
    m_aiStatus = new QLabel(QStringLiteral("AI 已关闭"), statusBar);

    statusBar->addPermanentWidget(m_posStatus);
    statusBar->addPermanentWidget(m_selStatus);
    statusBar->addPermanentWidget(m_encStatus);
    statusBar->addPermanentWidget(m_eolStatus);
    statusBar->addPermanentWidget(m_roStatus);
    statusBar->addPermanentWidget(m_aiStatus);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &StatusBarController::applyTheme);
}

void StatusBarController::applyTheme() {
    m_statusBar->setStyleSheet(ThemeManager::instance().statusBarStyle());
}

void StatusBarController::updateDocumentState(const IEditorView* view, bool draftAutoSaveActive) {
    if (!view || !view->document()) return;
    updateDocumentState(view, view->document()->selection(), draftAutoSaveActive);
}

void StatusBarController::updateDocumentState(const IEditorView* view,
                                              const SelectionRange& sel,
                                              bool draftAutoSaveActive) {
    if (!view || !view->document()) return;
    const IDocument* doc = view->document();

    m_posStatus->setText(QStringLiteral("行 %1, 列 %2").arg(sel.line + 1).arg(sel.graphemeColumn + 1));
    if (sel.isEmpty()) {
        m_selStatus->clear();
    } else {
        m_selStatus->setText(QStringLiteral("已选 %1 字符 (%2 字节)")
                                 .arg(sel.selectedGraphemes)
                                 .arg(sel.selectedBytes()));
    }

    const EncodingInfo enc = doc->encoding();
    m_encStatus->setText(enc.encodingLabel());
    m_eolStatus->setText(enc.eolLabel());

    if (doc->isReadOnly()) {
        m_roStatus->setText(QStringLiteral("只读"));
    } else if (doc->isUntitled() && draftAutoSaveActive && !view->draftId().isEmpty()) {
        m_roStatus->setText(view->isDraftSynced()
                                ? QStringLiteral("临时草稿·已暂存")
                                : QStringLiteral("临时草稿·暂存中"));
    } else {
        m_roStatus->setText(QStringLiteral("可写"));
    }
}

void StatusBarController::updateAiStatus(const QString& text) {
    m_aiStatus->setText(text);
}

void StatusBarController::showTransientMessage(const QString& text, int timeoutMs) {
    m_statusBar->showMessage(text, timeoutMs);
}

} // namespace litetext
