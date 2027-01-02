#include "FindReplaceBar.h"
#include "core/document/IEditorView.h"
#include "ui/editor/ScintillaDocument.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"
#include <QCheckBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

namespace litetext {

FindReplaceBar::FindReplaceBar(QWidget* parent, IEditorHost* host)
    : QWidget(parent), m_host(host), m_orchestrator(this) {
    setAttribute(Qt::WA_StyledBackground);
    setObjectName(QStringLiteral("FindReplaceBar"));

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(8, 6, 8, 6);
    mainLayout->setSpacing(4);

    // Row 1: Find
    auto* findRow = new QHBoxLayout();
    findRow->setSpacing(6);

    auto* findLabel = new QLabel(tr("查找："), this);
    findLabel->setFixedWidth(44);
    m_findEdit = new QLineEdit(this);
    m_findEdit->setPlaceholderText(tr("输入查找文本..."));
    m_findEdit->setMinimumWidth(220);

    m_prevBtn = new QPushButton(AppIcons::get(IconId::FindPrev), tr("上一个"), this);
    m_nextBtn = new QPushButton(AppIcons::get(IconId::FindNext), tr("下一个"), this);
    m_countBtn = new QPushButton(tr("计数"), this);
    m_countBtn->setObjectName(QStringLiteral("findCountButton"));
    m_countBtn->setToolTip(tr("统计匹配总数；统计期间再次点击可取消"));
    m_caseCheck = new QCheckBox(tr("区分大小写"), this);
    m_caseCheck->setChecked(true);
    m_selectionOnlyCheck = new QCheckBox(tr("仅选区"), this);
    m_allTabsCheck = new QCheckBox(tr("全部标签页"), this);
    m_allTabsCheck->setObjectName(QStringLiteral("findAllTabs"));
    m_allTabsCheck->setVisible(m_host != nullptr);
    m_allTabsCheck->setToolTip(tr("按标签顺序循环查找。替换时跳过只读页，可在各页分别撤销。"));

    m_matchCountLabel = new QLabel(this);
    m_matchCountLabel->hide();
    m_closeBtn = new QPushButton(AppIcons::get(IconId::CloseTab), QString(), this);
    m_closeBtn->setFixedWidth(28);
    m_closeBtn->setToolTip(tr("关闭查找栏 (Esc)"));

    findRow->addWidget(findLabel);
    findRow->addWidget(m_findEdit, 1);
    findRow->addWidget(m_prevBtn);
    findRow->addWidget(m_nextBtn);
    findRow->addWidget(m_countBtn);
    findRow->addWidget(m_caseCheck);
    findRow->addWidget(m_selectionOnlyCheck);
    findRow->addWidget(m_allTabsCheck);
    findRow->addWidget(m_closeBtn);
    mainLayout->addLayout(findRow);

    // Row 2: Replace
    m_replaceRow = new QWidget(this);
    auto* repLayout = new QHBoxLayout(m_replaceRow);
    repLayout->setContentsMargins(0, 0, 0, 0);
    repLayout->setSpacing(6);

    auto* repLabel = new QLabel(tr("替换："), m_replaceRow);
    repLabel->setFixedWidth(44);
    m_replaceEdit = new QLineEdit(m_replaceRow);
    m_replaceEdit->setPlaceholderText(tr("输入替换文本..."));
    m_replaceEdit->setMinimumWidth(220);

    m_replaceBtn = new QPushButton(AppIcons::get(IconId::Replace), tr("替换"), m_replaceRow);
    m_replaceAllBtn = new QPushButton(tr("全部替换"), m_replaceRow);
    m_previewLabel = new QLabel(m_replaceRow);

    repLayout->addWidget(repLabel);
    repLayout->addWidget(m_replaceEdit, 1);
    repLayout->addWidget(m_replaceBtn);
    repLayout->addWidget(m_replaceAllBtn);
    repLayout->addWidget(m_previewLabel, 1);
    mainLayout->addWidget(m_replaceRow);
    mainLayout->addWidget(m_matchCountLabel);

    m_matchCountLabel->setTextFormat(Qt::PlainText);
    m_matchCountLabel->setWordWrap(true);
    m_previewLabel->setTextFormat(Qt::PlainText);
    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &FindReplaceBar::applyTheme);

    connect(&m_orchestrator, &ReplaceOrchestrator::countFinished, this, &FindReplaceBar::onAsyncCountFinished);
    connect(&m_orchestrator, &ReplaceOrchestrator::phaseChanged, this, [this]() {
        setReplacing(isReplacing());
        if (m_orchestrator.phase() == ReplaceOrchestrator::Phase::RollingBack) m_replaceAllBtn->setEnabled(false);
    });
    connect(&m_orchestrator, &ReplaceOrchestrator::statusChanged, this, &FindReplaceBar::setStatusMessage);
    connect(&m_orchestrator, &ReplaceOrchestrator::progressChanged, this, [this](int percent) {
        setStatusMessage(tr("正在替换 %1%").arg(percent));
    });
    connect(&m_orchestrator, &ReplaceOrchestrator::replacementFinished, this,
            [this](bool committed, int64_t count, int64_t growth, const QString& message, bool noMatches) {
        if (replacingTabs()) {
            completeTab(count, committed || noMatches ? QString() : message);
            return;
        }
        if (committed && selectionOnly() && m_cacheKey.selectionOnly) {
            m_scopeStart = m_cacheKey.scopeStart;
            m_scopeEnd = m_cacheKey.scopeEnd + growth;
        }
        m_lastReplacementCount = count;
        invalidateCache();
        m_previewLabel->clear();
        if (!isHidden()) refreshMatchStatus();
        setStatusMessage(message);
    });

    // Strictly separate find-criteria changes from replace-text edits (editing replace text NEVER rescans document!)
    connect(m_findEdit, &QLineEdit::textChanged, this, &FindReplaceBar::onFindCriteriaChanged);
    connect(m_replaceEdit, &QLineEdit::textChanged, this, &FindReplaceBar::onReplaceTextChanged);
    connect(m_findEdit, &QLineEdit::returnPressed, this, &FindReplaceBar::findNextAction);
    connect(m_replaceEdit, &QLineEdit::returnPressed, this, &FindReplaceBar::onReplaceOneClicked);
    connect(m_caseCheck, &QCheckBox::toggled, this, &FindReplaceBar::onFindCriteriaChanged);
    connect(m_selectionOnlyCheck, &QCheckBox::toggled, this, &FindReplaceBar::onSelectionOnlyToggled);
    connect(m_allTabsCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked) {
            const QSignalBlocker blocker(m_selectionOnlyCheck);
            setSelectionOnly(false);
            m_scopeStart = m_scopeEnd = -1;
        }
        onFindCriteriaChanged();
    });
    connect(m_prevBtn, &QPushButton::clicked, this, &FindReplaceBar::findPreviousAction);
    connect(m_nextBtn, &QPushButton::clicked, this, &FindReplaceBar::findNextAction);
    connect(m_countBtn, &QPushButton::clicked, this, &FindReplaceBar::countMatchesAction);
    connect(m_replaceBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceOneClicked);
    connect(m_replaceAllBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceAllClicked);
    connect(m_closeBtn, &QPushButton::clicked, this, [this]() {
        if (isReplacing()) return requestCancellation();
        hide();
        if (m_view) m_view->focusEditor();
    });
    m_pagedProgressTimer.setInterval(50);
    connect(&m_pagedProgressTimer, &QTimer::timeout, this, [this]() {
        if (m_stopPagedReplace && m_pagedReplacePct)
            setStatusMessage(tr("正在全文替换 %1%").arg(m_pagedReplacePct->load(std::memory_order_relaxed)));
    });

    hide();
}

FindReplaceBar::~FindReplaceBar() {
    cancelTabSearch();
    m_pagedProgressTimer.stop();
    if (m_stopCount) *m_stopCount=true;
    if (m_stopPagedReplace) *m_stopPagedReplace=true;
    m_tabBatch.reset();
    m_orchestrator.disconnect(this);
    m_orchestrator.cancel();
}

void FindReplaceBar::applyTheme() {
    const auto& tm = ThemeManager::instance();
    setStyleSheet(tm.findBarStyle());
    m_prevBtn->setIcon(AppIcons::get(IconId::FindPrev));
    m_nextBtn->setIcon(AppIcons::get(IconId::FindNext));
    m_closeBtn->setIcon(AppIcons::get(IconId::CloseTab));
    m_replaceBtn->setIcon(AppIcons::get(IconId::Replace));
    m_matchCountLabel->setStyleSheet(QStringLiteral("color: %1;").arg(tm.palette().textMuted.name()));
    m_previewLabel->setStyleSheet(QStringLiteral("color: %1;").arg(tm.palette().accent.name()));
}

QString FindReplaceBar::queryText() const { return m_findEdit->text(); }
QString FindReplaceBar::replaceText() const { return m_replaceEdit->text(); }
void FindReplaceBar::setQueryText(const QString& text) { m_findEdit->setText(text); }
void FindReplaceBar::setReplaceText(const QString& text) { m_replaceEdit->setText(text); }
bool FindReplaceBar::matchCase() const { return m_caseCheck->isChecked(); }
void FindReplaceBar::setMatchCase(bool enabled) { m_caseCheck->setChecked(enabled); }
bool FindReplaceBar::selectionOnly() const { return m_selectionOnlyCheck->isChecked(); }
void FindReplaceBar::setSelectionOnly(bool enabled) { m_selectionOnlyCheck->setChecked(enabled); }
bool FindReplaceBar::allTabs() const { return m_host && m_allTabsCheck->isChecked(); }
void FindReplaceBar::setAllTabs(bool enabled) { m_allTabsCheck->setChecked(enabled && m_host); }
QString FindReplaceBar::matchStatusText() const { return m_matchCountLabel->text(); }
QString FindReplaceBar::previewStatusText() const { return m_previewLabel->text(); }

void FindReplaceBar::setStatusMessage(const QString& message) {
    m_matchCountLabel->setText(replacingTabs() && !message.isEmpty()
        ? tr("标签页 %1/%2 · %3").arg(m_tabBatch->index + 1).arg(m_cacheKey.tabs.size()).arg(message)
        : message);
    m_matchCountLabel->setVisible(!message.isEmpty());
}

void FindReplaceBar::setTargetView(IEditorView* view) {
    if (m_view == view) return;
    m_restoreReplaceSelectionOnly = false;
    cancelTabSearch();
    cancelReplacement();
    if (m_view) m_view->setSearchHighlights({}, {});
    if (m_editor) m_editor->cancelFileSearch();
    disconnect(m_matchConnection);
    m_view = view;
    m_editor=view?dynamic_cast<ScintillaDocument*>(view->document()):nullptr;
    if (m_editor) {
        m_matchConnection=connect(m_editor,&ScintillaDocument::fileMatchReady,this,[this](qint64 a,qint64 b) {
            if (m_view && !isHidden()) m_view->setCurrentSearchMatch(a,b);
        });
    }
    m_viewVersion = view && view->document() ? view->document()->viewVersion() : 0;
    m_contentVersion = view && view->document() ? view->document()->contentVersion() : 0;
    m_hasSplice = false;
    m_scopeStart = -1;
    m_scopeEnd = -1;
    if (!allTabs()) invalidateCache();
    if (!isHidden()) {
        if (m_selectionOnlyCheck->isChecked()) {
            captureSelectionScope();
        }
        refreshMatchStatus();
    }
}

void FindReplaceBar::onTextSpliced(IEditorView* view, int64_t pos, int64_t removed, int64_t inserted) {
    if (view != m_view || m_editing || m_orchestrator.isApplying() || !selectionOnly() || m_scopeStart < 0) return;
    // 用 UTF-8 实际字节数移动两个边界。紧贴左右边界插入的内容不属于原选区。
    m_hasSplice = true;
    auto shift = [=](int64_t boundary) {
        return boundary - std::clamp<int64_t>(boundary - pos, 0, removed);
    };
    m_scopeStart = shift(m_scopeStart);
    m_scopeEnd = shift(m_scopeEnd);
    if (pos <= m_scopeStart) {
        m_scopeStart += inserted;
        m_scopeEnd += inserted;
    } else if (pos < m_scopeEnd) {
        m_scopeEnd += inserted;
    }
}

void FindReplaceBar::onDocumentChanged(IEditorView* view) {
    if (!view || !view->document()) return;
    if (allTabs() && !replacingTabs() && (m_cacheValid || m_countingInBackground) &&
        !(m_cacheKey == buildCacheKey())) {
        invalidateCache();
        updatePreviewLabel();
    }
    if (view != m_view) return;
    const auto version = view->document()->viewVersion();
    if (version == m_viewVersion) return;
    m_viewVersion = version;
    const bool navigated = m_contentVersion == view->document()->contentVersion();
    m_contentVersion = view->document()->contentVersion();
    if (replacingTabs()) return;
    cancelTabSearch();
    if (navigated && !selectionOnly()) {
        if (!isHidden()) refreshMatchStatus();
        return;
    }
    if (m_editing || m_orchestrator.isApplying()) return;
    cancelReplacement();
    if (selectionOnly() && (navigated || !m_hasSplice)) m_scopeStart = m_scopeEnd = 0;
    m_hasSplice = false;
    invalidateCache();
    if (!isHidden()) refreshMatchStatus();
}

void FindReplaceBar::openFind(const QString& initialQuery) {
    if (isReplacing()) return;
    m_restoreReplaceSelectionOnly = false;
    if (isHidden()) setAllTabs(false);
    m_replaceRow->setVisible(false);
    if (!initialQuery.isEmpty() && !initialQuery.contains(QLatin1Char('\n')) && !initialQuery.contains(QLatin1Char('\r'))) {
        m_findEdit->setText(initialQuery);
    }
    if (m_selectionOnlyCheck->isChecked()) {
        captureSelectionScope();
        invalidateCache();
    }
    show();
    m_findEdit->setFocus();
    m_findEdit->selectAll();
    refreshMatchStatus();
}

void FindReplaceBar::openReplace(const QString& initialQuery) {
    if (isReplacing()) return;
    if (isHidden()) setAllTabs(false);
    m_replaceRow->setVisible(true);
    if (!initialQuery.isEmpty() && !initialQuery.contains(QLatin1Char('\n')) && !initialQuery.contains(QLatin1Char('\r'))) {
        m_findEdit->setText(initialQuery);
    }
    if (m_view && m_view->document()) {
        const SelectionRange sel = m_view->document()->selection();
        if (!sel.isEmpty() && (m_restoreReplaceSelectionOnly || initialQuery.contains(QLatin1Char('\n')) ||
                               initialQuery.contains(QLatin1Char('\r')))) {
            m_selectionOnlyCheck->setChecked(true);
        }
    }
    m_restoreReplaceSelectionOnly = false;
    if (m_selectionOnlyCheck->isChecked()) {
        captureSelectionScope();
        invalidateCache();
    }
    show();
    m_findEdit->setFocus();
    m_findEdit->selectAll();
    refreshMatchStatus();
}

void FindReplaceBar::captureSelectionScope() {
    if (!m_view || !m_view->document()) {
        m_scopeStart = -1;
        m_scopeEnd = -1;
        return;
    }
    const SelectionRange sel = m_view->document()->selection();
    if (!sel.isEmpty()) {
        m_scopeStart = sel.startByte;
        m_scopeEnd = sel.endByte;
    } else {
        m_scopeStart = 0;
        m_scopeEnd = 0;
    }
}

void FindReplaceBar::onSelectionOnlyToggled(bool checked) {
    if (checked) {
        const QSignalBlocker blocker(m_allTabsCheck);
        setAllTabs(false);
        captureSelectionScope();
    } else {
        m_scopeStart = -1;
        m_scopeEnd = -1;
    }
    onFindCriteriaChanged();
}

void FindReplaceBar::onFindCriteriaChanged() {
    cancelTabSearch();
    if (m_editor) m_editor->cancelFileSearch();
    cancelReplacement();
    invalidateCache();
    if (isHidden()) {
        return;
    }
    refreshMatchStatus();
}

void FindReplaceBar::onReplaceTextChanged() {
    cancelReplacement();
    // Only refresh preview text using cached match count — ZERO document scan!
    updatePreviewLabel();
}

void FindReplaceBar::findNextAction() { navigate(true); }

void FindReplaceBar::findPreviousAction() { navigate(false); }

void FindReplaceBar::navigate(bool forward, bool writableOnly) {
    if (isReplacing() || !m_view || queryText().isEmpty()) return;
    if (allTabs()) {
        cancelTabSearch();
        if (m_editor) m_editor->cancelFileSearch();
        setStatusMessage({});
        return navigateTabs(forward, writableOnly);
    }
    auto* searchable = m_view->searchableDocument();
    if (!searchable) return;
    SearchOptions options;
    options.matchCase = matchCase();
    options.scope = {selectionOnly(), m_scopeStart, m_scopeEnd};
    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        const auto sel=m_editor->selectionGeometry();
        using Action=ScintillaDocument::PageAction;
        const auto origin=m_editor->pageStart()+(forward?sel.endByte:sel.startByte);
        setStatusMessage({});
        m_editor->navigate(forward?Action::NextMatch:Action::PreviousMatch,origin,queryText().toUtf8(),matchCase());
        return;
    }
    const auto hit = searchable->findNext(queryText(), forward, options);
    m_view->setCurrentSearchMatch(hit.matchStart, hit.matchEnd);
    setStatusMessage(hit.found ? QString() : tr("未找到匹配文本"));
}

void FindReplaceBar::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        m_closeBtn->click();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void FindReplaceBar::hideEvent(QHideEvent* event) {
    if (event->spontaneous()) {
        QWidget::hideEvent(event);
        return;
    }
    cancelTabSearch();
    if (m_editor) m_editor->cancelFileSearch();
    if (m_view) m_view->setSearchHighlights({}, {});
    if (isReplacing()) requestCancellation();
    else invalidateCache();
    if (isHidden()) {
        // 只记住替换栏的选区偏好，重开时从当前文档重新获取范围。
        m_restoreReplaceSelectionOnly = !m_replaceRow->isHidden() && selectionOnly();
        const QSignalBlocker blocker(m_allTabsCheck);
        m_allTabsCheck->setChecked(false);
        const QSignalBlocker selBlocker(m_selectionOnlyCheck);
        m_selectionOnlyCheck->setChecked(false);
        m_scopeStart = m_scopeEnd = -1;
        if (!isReplacing()) m_replaceAllBtn->setText(tr("全部替换"));
    }
    QWidget::hideEvent(event);
}

} // namespace litetext
