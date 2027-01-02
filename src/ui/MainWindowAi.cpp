#include "MainWindow.h"
#include "app/AiController.h"
#include "core/document/EolStyle.h"
#include "core/document/IEditorView.h"
#include "ui/ai/AiSidebar.h"
#include "ui/commands/CommandRegistry.h"
#include "ui/dialogs/AiSettingsDialog.h"
#include "ui/dialogs/TemplateManagerDialog.h"
#include "ui/editor/EditorTools.h"
#include "ui/widgets/StatusBarController.h"
#include <QSplitter>

namespace litetext {

void MainWindow::connectAiSignals() {
    connect(m_ai, &AiController::settingsChanged, this, [this](const AiSettings& s) {
        m_commands->syncAiSettingsState(s);
        if (m_aiSidebar) m_aiSidebar->updateSettingsSummary(s);
    });
    connect(m_ai, &AiController::templatesChanged, this, [this](const QVector<AiTemplate>& tpls) {
        m_commands->rebuildAiTemplateMenus(tpls, [this](const AiTemplate& tpl) {
            m_ai->invokeSelectionTemplate(tpl, true);
        });
    });
    connect(m_ai, &AiController::selectionProposalReady, this,
            [this](const AiRequestSnapshot& snap, const AiSettings& settings) {
                showAiSidebar();
                auto* sb = m_aiSidebar;
                auto* v = currentView();
                sb->setActiveDocument(v ? v->document() : nullptr);
                sb->startSelectionProposal(snap, settings);
            });
    connect(m_ai, &AiController::statusTextChanged, m_statusBar, &StatusBarController::updateAiStatus);
    connect(m_ai, &AiController::transientMessage, m_statusBar, &StatusBarController::showTransientMessage);
}

AiService* MainWindow::ensureAiService() {
    return m_ai->ensureAiService();
}

AiSidebar* MainWindow::ensureAiSidebar() {
    if (!m_aiSidebar) {
        m_aiSidebar = new AiSidebar(m_ai->ensureAiService(), m_mainSplitter);
        m_aiSidebar->updateSettingsSummary(m_ai->settings());
        auto* active = currentView();
        m_aiSidebar->setActiveDocument(active ? active->document() : nullptr);
        m_mainSplitter->setSizes({820, 360});

        connect(m_aiSidebar, &AiSidebar::openSettingsRequested, this, &MainWindow::openAiSettingsDialog);
        connect(m_aiSidebar, &AiSidebar::applyReplaceSelectionRequested, this,
                [this](uint64_t docId, uint64_t ver, int64_t start, int64_t end, const QString& text) {
                    if (m_ai->applyReplaceSelection(docId, ver, start, end, text)) {
                        if (auto* v = currentView()) v->focusEditor();
                    } else if (m_aiSidebar) {
                        m_aiSidebar->refreshTargetStaleness();
                    }
                });
        connect(m_aiSidebar, &AiSidebar::insertAtCaretRequested, this, [this](const QString& text) {
            if (auto* v = currentView(); v && v->document()) {
                v->insertUtf8AtCaret(normalizeEolUtf8(text, v->document()->encoding().eol));
                v->focusEditor();
            }
        });
        connect(m_aiSidebar, &AiSidebar::openInNewTabRequested, this, [this](const QString& title, const QString& text) {
            createNewTab(title, normalizeEolUtf8(text, m_appSettings.defaultNewFileEol), false);
        });
        connect(m_aiSidebar, &AiSidebar::statusTextChanged, this, [this](const QString& text) {
            m_statusBar->updateAiStatus(text.isEmpty() ? m_ai->formattedStatusText() : text);
        });
    }
    return m_aiSidebar;
}

void MainWindow::openAiSettingsDialog() {
    const auto revision = m_ai->settingsRevision();
    AiSettingsDialog dlg(m_ai->settings(), this);
    if (dlg.exec() == QDialog::Accepted && revision == m_ai->settingsRevision()) {
        m_ai->setSettings(dlg.resultSettings(), true);
    }
}

void MainWindow::openTemplateManagerDialog() {
    const auto revision = m_ai->templatesRevision();
    TemplateManagerDialog dlg(m_ai->templates(), this);
    if (dlg.exec() == QDialog::Accepted && revision == m_ai->templatesRevision()) {
        m_ai->setTemplates(dlg.resultTemplates(), true);
    }
}

void MainWindow::toggleAiSidebar() {
    auto* sb = ensureAiSidebar();
    const bool showNow = !sb->isVisible();
    sb->setVisible(showNow);
    m_commands->syncAiSidebarChecked(showNow);
}

void MainWindow::showAiSidebar() {
    ensureAiSidebar()->show();
    m_commands->syncAiSidebarChecked(true);
}

void MainWindow::openAiChat(bool attachSelection) {
    showAiSidebar();
    m_aiSidebar->focusChat(attachSelection);
}

const AiSettings& MainWindow::aiSettings() const { return m_ai->settings(); }
void MainWindow::setAiSettings(const AiSettings& settings, bool persist) { m_ai->setSettings(settings, persist); }
const QVector<AiTemplate>& MainWindow::aiTemplates() const { return m_ai->templates(); }
void MainWindow::setAiTemplates(const QVector<AiTemplate>& templates, bool persist) { m_ai->setTemplates(templates, persist); }

bool MainWindow::invokeSelectionTemplate(const AiTemplate& tpl,
                                         bool interactive,
                                         ExtraFieldFlags preAuthorizedExtras,
                                         const AiRequestSnapshot* prebuiltSnapshot) {
    return m_ai->invokeSelectionTemplate(tpl, interactive, preAuthorizedExtras, prebuiltSnapshot);
}

bool MainWindow::triggerManualInlineCompletion(bool interactive) {
    if (m_tools) m_tools->cancelAutoCompletion();
    return m_ai->triggerManualInlineCompletion(interactive);
}

void MainWindow::cancelInlineCompletion() { m_ai->cancelInlineCompletion(); }

} // namespace litetext
