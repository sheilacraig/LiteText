#include "MainWindow.h"
#include "core/io/FileIO.h"
#include <QTextDocument>
#include "WorkspaceController.h"
#include "app/AiController.h"
#include "app/DocumentManager.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/widgets/FindReplaceBar.h"
#include "ui/editor/EditorTools.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/widgets/ExternalChangeBanner.h"
#include "ui/widgets/StatusBarController.h"
#include "ui/ai/AiSidebar.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QStatusBar>
#include <QTabWidget>

namespace litetext {

IEditorView* MainWindow::createEditorView() {
    auto* view = new ScintillaEditorView(m_tabs);
    bindEditorView(view);
    return view;
}

void MainWindow::bindEditorView(ScintillaEditorView* view) {
    if (m_workspace) m_workspace->watch(view);
    m_tools->bind(view);
    connect(view, &ScintillaEditorView::languageChanged, this, [this, view]() {
        if (view == currentView()) m_statusBar->updateDocumentState(view, m_drafts->isEnabled());
        if (view->document()->isUntitled() && m_drafts->isEnabled()) m_drafts->scheduleFlush();
    });
    connect(view, &ScintillaEditorView::textSpliced, this, [this, view](int64_t pos, int64_t removed, int64_t inserted) {
        m_drafts->onTextSpliced(view, pos, removed, inserted);
        auto* active = currentView();
        if (active && active->document() == view->document())
            m_findBar->onTextSpliced(active, pos, removed, inserted);
    });
    connect(view, &ScintillaEditorView::documentStateChanged, this, [this, view]() {
        auto* doc = view->document();
        if (!doc) return;
        if (currentView() && currentView()->document() == doc && view != currentView()) return;
        m_findBar->onDocumentChanged(view);
        m_ai->onDocumentVersionChanged(doc->docId(), doc->viewVersion());
        if (doc->isUntitled() && m_drafts->isEnabled()) {
            m_drafts->scheduleFlush();
        }
        const bool draftActive = m_drafts->isEnabled();
        m_docs->refreshAllTabTitles(draftActive, [this](const IEditorView* v) {
            return m_drafts->tooltipForDraft(v);
        });
        if (view == currentView()) {
            setWindowTitle(m_docs->formatWindowTitle(view, draftActive));
            const SelectionRange sel = doc->selection();
            m_statusBar->updateDocumentState(view, sel, draftActive);
            m_commands->syncEditorActionStates(view, sel);
            if (m_aiSidebar) m_aiSidebar->setActiveDocument(doc);
        }
    });
    connect(view, &ScintillaEditorView::selectionOrCaretChanged, this, [this, view]() {
        if (view != currentView()) return;
        auto* doc = view->document();
        if (!doc) return;
        const SelectionRange sel = doc->selection();
        m_ai->onCaretPositionChanged(doc->docId(), sel.caretByte);
        m_statusBar->updateDocumentState(view, sel, m_drafts->isEnabled());
        m_commands->syncEditorActionStates(view, sel);
        if (m_aiSidebar) m_aiSidebar->setActiveDocument(doc);
    });
    connect(view, &ScintillaEditorView::ghostSuggestionDismissed, this, [this, view]() {
        if (auto* doc = view->document()) {
            m_ai->onGhostDismissed(doc->docId());
        }
    });
    connect(view, &ScintillaEditorView::contextMenuRequested, this, [this, view](const QPoint& globalPos) {
        m_commands->execEditorContextMenu(
            globalPos,
            view,
            m_ai->settings(),
            m_ai->templates(),
            [this](const AiTemplate& tpl) { m_ai->invokeSelectionTemplate(tpl, true); },
            [this]() { openAiChat(true); },
            this);
    });
    connect(view, &ScintillaEditorView::localFilesDropped, this, [this](const QStringList& paths) {
        if (m_closePhase != ClosePhase::Idle) return;
        for (const QString& path : paths) {
            requestOpenFile(path);
        }
    });
}

int MainWindow::addViewTab(IEditorView* view, const QString& label) {
    auto* widget = dynamic_cast<QWidget*>(view);
    if (!widget) return -1;
    const int index = m_tabs->addTab(widget, QString(label).replace("&", "&&"));
    m_findBar->onTabsChanged();
    return index;
}

void MainWindow::removeAndDestroyTab(int index) {
    m_workspace->rememberClosed(index);
    m_tools->unsplit();
    QWidget* w = m_tabs->widget(index);
    m_tabs->removeTab(index);
    m_findBar->onTabsChanged();
    delete w;
}

int MainWindow::tabCount() const { return m_tabs ? m_tabs->count() : 0; }
bool MainWindow::isTabPinned(int index) const { return WorkspaceController::pinned(scintillaViewAt(index)); }
int MainWindow::currentTabIndex() const { return indexOfView(currentView()); }
void MainWindow::setCurrentTabIndex(int index) {
    if (!m_tabs) return;
    if (m_tools) m_tools->activateSplit(false);
    m_tabs->setCurrentIndex(index);
}

IEditorView* MainWindow::viewAt(int index) const {
    return m_tabs ? dynamic_cast<IEditorView*>(m_tabs->widget(index)) : nullptr;
}

IEditorView* MainWindow::currentView() const {
    return currentScintillaView();
}

int MainWindow::indexOfView(const IEditorView* view) const {
    if (!m_tabs || !view) return -1;
    if (m_tools && view == m_tools->secondView()) view = m_tools->splitSource();
    auto* w = dynamic_cast<QWidget*>(const_cast<IEditorView*>(view));
    return w ? m_tabs->indexOf(w) : -1;
}

void MainWindow::setTabTitleAndTooltip(int index, const QString& title, const QString& tooltip) {
    const auto label = QString(title).replace("&", "&&");
    m_tabs->setTabText(index, WorkspaceController::pinned(scintillaViewAt(index)) ? tr("[固定] ") + label : label);
    m_tabs->setTabToolTip(index, Qt::mightBeRichText(tooltip) ? Qt::convertFromPlainText(tooltip) : tooltip);
}

ScintillaEditorView* MainWindow::currentScintillaView() const {
    if (m_tools && m_tools->activeSplit()) return m_tools->activeSplit();
    return m_tabs ? qobject_cast<ScintillaEditorView*>(m_tabs->currentWidget()) : nullptr;
}

ScintillaEditorView* MainWindow::scintillaViewAt(int index) const {
    return m_tabs ? qobject_cast<ScintillaEditorView*>(m_tabs->widget(index)) : nullptr;
}

void MainWindow::syncAllUiState() {
    const bool draftActive = m_drafts->isEnabled();
    m_docs->refreshAllTabTitles(draftActive, [this](const IEditorView* v) {
        return m_drafts->tooltipForDraft(v);
    });

    auto* active = currentView();
    const SelectionRange sel = (active && active->document()) ? active->document()->selection() : SelectionRange{};
    setWindowTitle(m_docs->formatWindowTitle(active, draftActive));
    m_findBar->setTargetView(active);
    m_commands->syncEditorActionStates(active, sel);
    if (m_workspace) m_workspace->syncPinState();
    m_statusBar->updateDocumentState(active, sel, draftActive);
    m_statusBar->updateAiStatus(m_ai->formattedStatusText());
    updateExternalBanner();

    if (m_aiSidebar) {
        m_aiSidebar->setActiveDocument(active ? active->document() : nullptr);
    }
}

void MainWindow::updateExternalBanner() {
    auto* active = currentView();
    auto* doc = active ? active->document() : nullptr;
    if (doc && !doc->isUntitled()) {
        const auto disk = FileIO::queryDiskMeta(doc->filePath());
        const bool modified = (!disk.exists && active->diskMeta().exists) || (disk.exists && disk != active->diskMeta());
        if (modified) {
            const auto ignored = m_ignoredChanges.constFind(doc->docId());
            if (ignored == m_ignoredChanges.cend() || ignored.value() != disk) {
                return m_extChangeBanner->showForDocument(doc->displayName());
            }
        } else {
            m_ignoredChanges.remove(doc->docId());
        }
    } else if (doc) {
        m_ignoredChanges.remove(doc->docId());
    }
    m_extChangeBanner->hide();
}

bool MainWindow::isExternalBannerVisible() const {
    return m_extChangeBanner && m_extChangeBanner->isVisible();
}

IEditorView* MainWindow::createNewTab(const QString& title, const QByteArray& initialUtf8, bool markClean) {
    return m_docs->createNewTab(title, initialUtf8, markClean);
}

void MainWindow::requestOpenFile(const QString& path, bool interactive, const FileLimits& limits) {
    if (m_closePhase == ClosePhase::Idle) m_fileOpen->enqueue(path, interactive, limits);
}

bool MainWindow::requestModeChange(uint64_t id, uint64_t version, bool paged, const QString& encoding) {
    if (m_closePhase != ClosePhase::Idle || !currentView() || m_docs->isSaving()) return false;
    auto* doc = currentView()->document();
    if (!doc || doc->docId() != id || doc->contentVersion() != version || doc->filePath().isEmpty() ||
        doc->isApplyingReplacement()) return false;
    m_findBar->cancelReplacement();
    m_tools->cancelTextJob();
    FileLimits limits;
    limits.forcePaged = paged;
    limits.requestedEncoding = encoding;
    m_fileOpen->enqueue(doc->filePath(), true, limits, id, version);
    return true;
}

bool MainWindow::isOpeningFile() const { return m_fileOpen->busy(); }
void MainWindow::cancelFileOpen() {
    m_fileOpen->cancel();
    if (m_workspace) m_workspace->cancelRestore();
}

IEditorView* MainWindow::openFile(const QString& path, bool interactive, const FileLimits& limits) {
    return m_docs->openFile(path, interactive, limits);
}

bool MainWindow::closeTab(int index, bool interactive) {
    if (m_closePhase != ClosePhase::Idle) return false;
    if (WorkspaceController::pinned(scintillaViewAt(index))) {
        statusBar()->showMessage(tr("请先取消固定，再关闭标签。"), 3000);
        return false;
    }
    if (index == currentTabIndex() || m_findBar->allTabs() || m_findBar->isReplacingAllTabs())
        m_findBar->cancelReplacement();
    if (index == currentTabIndex()) m_tools->cancelTextJob();
    auto* view = viewAt(index);
    if (view && view->document() && view->document()->isApplyingReplacement()) {
        statusBar()->showMessage(tr("替换或回滚尚未结束，请稍后关闭标签"), 3000);
        return false;
    }
    return m_docs->closeTab(index, interactive, m_drafts->isEnabled());
}

bool MainWindow::saveCurrentDocument(bool interactive) {
    if (m_findBar->isReplacing()) {
        statusBar()->showMessage(QStringLiteral("正在替换，请等替换完成或取消后再保存"), 3000);
        return false;
    }
    return m_docs->saveCurrentDocument(interactive);
}

bool MainWindow::saveDocumentAs(IEditorView* view, const QString& explicitPath, bool interactive) {
    if (m_findBar->isReplacing() &&
        (view == currentView() || m_findBar->allTabs() || m_findBar->isReplacingAllTabs())) {
        statusBar()->showMessage(QStringLiteral("正在替换，请等替换完成或取消后再保存"), 3000);
        return false;
    }
    return m_docs->saveDocumentAs(view, explicitPath, interactive);
}

QString MainWindow::resolveInitialSavePath(const IEditorView* view) const {
    return m_docs->resolveInitialSavePath(view);
}

} // namespace litetext
