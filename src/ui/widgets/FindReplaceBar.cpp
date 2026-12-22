#include "FindReplaceBar.h"
#include "ui/editor/ScintillaDocument.h"
#include "core/document/IEditorView.h"
#include "core/io/LargeFileOps.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QScopedValueRollback>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace litetext {

namespace {
constexpr int64_t kSyncReplaceMaxBytes = 256 * 1024;
} // namespace

FindReplaceBar::FindReplaceBar(QWidget* parent)
    : QWidget(parent), m_orchestrator(this) {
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
    m_selectionOnlyCheck = new QCheckBox(tr("仅选区"), this);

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
            [this](bool committed, int64_t count, int64_t growth, const QString& message) {
        if (committed && selectionOnly()) m_scopeEnd += growth;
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
    connect(m_prevBtn, &QPushButton::clicked, this, &FindReplaceBar::findPreviousAction);
    connect(m_nextBtn, &QPushButton::clicked, this, &FindReplaceBar::findNextAction);
    connect(m_countBtn, &QPushButton::clicked, this, &FindReplaceBar::countMatchesAction);
    connect(m_replaceBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceOneClicked);
    connect(m_replaceAllBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceAllClicked);
    connect(m_closeBtn, &QPushButton::clicked, this, [this]() {
        invalidateCache();
        hide();
        if (m_view) m_view->focusEditor();
    });

    hide();
}

FindReplaceBar::~FindReplaceBar() {
    if (m_stopCount) *m_stopCount=true;
    if (m_stopPagedReplace) *m_stopPagedReplace=true;
    m_orchestrator.cancel();
}

void FindReplaceBar::applyTheme() {
    const auto& tm = ThemeManager::instance();
    setStyleSheet(tm.findBarStyle());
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
QString FindReplaceBar::matchStatusText() const { return m_matchCountLabel->text(); }
QString FindReplaceBar::previewStatusText() const { return m_previewLabel->text(); }

FindReplaceBar::MatchCacheKey FindReplaceBar::buildCacheKey() const {
    MatchCacheKey key;
    if (m_view && m_view->document()) {
        key.docId = m_view->document()->docId();
        key.docVersion = m_view->document()->contentVersion();
    }
    key.query = m_findEdit->text();
    key.matchCase = m_caseCheck->isChecked();
    key.selectionOnly = m_selectionOnlyCheck->isChecked();
    key.scopeStart = m_scopeStart;
    key.scopeEnd = m_scopeEnd;
    return key;
}

void FindReplaceBar::invalidateCache() {
    if (m_stopCount) *m_stopCount=true;
    m_stopCount.reset();
    m_orchestrator.cancel();
    m_cacheValid = false;
    m_countingInBackground = false;
    m_cachedTotalMatches = -1;
    updateMatchLabels();
}

void FindReplaceBar::setStatusMessage(const QString& message) {
    m_matchCountLabel->setText(message);
    m_matchCountLabel->setVisible(!message.isEmpty());
}

void FindReplaceBar::setTargetView(IEditorView* view) {
    if (m_view == view) return;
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
    m_viewVersion = view && view->document() ? view->document()->contentVersion() : 0;
    m_hasSplice = false;
    m_scopeStart = -1;
    m_scopeEnd = -1;
    invalidateCache();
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
    if (!view || view != m_view || !view->document()) return;
    const auto version = view->document()->contentVersion();
    if (version == m_viewVersion) return;
    m_viewVersion = version;
    if (m_editing || m_orchestrator.isApplying()) return;
    cancelReplacement();
    if (selectionOnly() && !m_hasSplice) m_scopeStart = m_scopeEnd = 0;
    m_hasSplice = false;
    invalidateCache();
    if (!isHidden()) refreshMatchStatus();
}

void FindReplaceBar::openFind(const QString& initialQuery) {
    cancelReplacement();
    m_replaceRow->setVisible(false);
    if (!initialQuery.isEmpty() && !initialQuery.contains(QLatin1Char('\n'))) {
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
    cancelReplacement();
    m_replaceRow->setVisible(true);
    if (!initialQuery.isEmpty() && !initialQuery.contains(QLatin1Char('\n'))) {
        m_findEdit->setText(initialQuery);
    }
    if (m_view && m_view->document()) {
        const SelectionRange sel = m_view->document()->selection();
        if (!sel.isEmpty() && sel.selectedBytes() > 0 && initialQuery.contains(QLatin1Char('\n'))) {
            m_selectionOnlyCheck->setChecked(true);
        }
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
        captureSelectionScope();
    } else {
        m_scopeStart = -1;
        m_scopeEnd = -1;
    }
    onFindCriteriaChanged();
}

void FindReplaceBar::onFindCriteriaChanged() {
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

void FindReplaceBar::refreshMatchStatus() {
    if (isReplacing()) return;
    if (!m_view || !m_view->document()) {
        invalidateCache();
        updatePreviewLabel();
        return;
    }
    const auto key = buildCacheKey();
    if ((m_cacheValid || m_countingInBackground) && !(key == m_cacheKey)) invalidateCache();
    SearchOptions options;
    options.matchCase = key.matchCase;
    options.scope = {key.selectionOnly, m_scopeStart, m_scopeEnd};
    m_view->setSearchHighlights(isHidden() ? QString() : key.query, options);
    setStatusMessage(key.selectionOnly && m_scopeEnd <= m_scopeStart ? tr("请重新选择范围") : QString());
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::countMatchesAction() {
    if (isReplacing()) return;
    if (m_countingInBackground) {
        invalidateCache();
        updatePreviewLabel();
        return;
    }
    if (!m_view || queryText().isEmpty()) {
        setStatusMessage(tr("请输入查找文本"));
        return;
    }
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        setStatusMessage(tr("请重新选择范围"));
        return;
    }
    invalidateCache();
    setStatusMessage({});
    dispatchMatchCount();
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::dispatchMatchCount(bool replacing) {
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!doc || m_findEdit->text().isEmpty() || isHidden()) {
        m_countingInBackground = false;
        return;
    }

    const MatchCacheKey key = buildCacheKey();
    const int64_t totalLen = doc->byteLength();
    int64_t rangeStart = 0;
    int64_t rangeEnd = totalLen;
    if (key.selectionOnly) {
        rangeStart = std::clamp<int64_t>(m_scopeStart >= 0 ? m_scopeStart : 0, 0, totalLen);
        rangeEnd = std::clamp<int64_t>(m_scopeEnd >= 0 ? m_scopeEnd : 0, rangeStart, totalLen);
    }

    const SelectionRange sel = doc->selection();
    MatchCountRequest req;
    req.docId = key.docId;
    req.docVersion = key.docVersion;
    req.scopeStartOffset = rangeStart;
    if (replacing) req.replacement = replaceText().toUtf8();
    req.query = key.query;
    req.matchCase = key.matchCase;
    req.currentSelStart = sel.startByte;
    req.currentSelEnd = sel.endByte;

    m_cacheKey = key;
    ++m_scanDispatchCount;
    m_countingInBackground = !replacing;
    m_cacheValid = false;
    if (!replacing && doc->isPaged() && !key.selectionOnly) {
        const auto file=doc->pagedSnapshot();
        auto stop=m_stopCount=std::make_shared<std::atomic<bool>>(false);
        auto count=std::make_shared<qint64>(-1);
        m_fileCounts.submit([file,stop,count,key] {
            if (file) *count=file->search(key.query.toUtf8(),0,true,key.matchCase,true,*stop).count;
        },[this,stop,count,key](bool ok) {
            if (*stop || !(key==buildCacheKey())) return;
            m_countingInBackground=false;
            m_cacheValid=ok && *count>=0;
            m_cachedTotalMatches=*count;
            if (!m_cacheValid) setStatusMessage(tr("文件读取失败，无法完成统计"));
            updateMatchLabels();
            updatePreviewLabel();
        });
        return;
    }
    m_orchestrator.start(doc, m_view->searchableDocument(), std::move(req), rangeEnd, key.selectionOnly);
}

void FindReplaceBar::setReplacing(bool active) {
    m_findEdit->setEnabled(!active);
    m_replaceEdit->setEnabled(!active);
    m_caseCheck->setEnabled(!active);
    m_selectionOnlyCheck->setEnabled(!active);
    m_prevBtn->setEnabled(!active);
    m_nextBtn->setEnabled(!active);
    m_countBtn->setEnabled(!active);
    m_replaceBtn->setEnabled(!active);
    m_replaceAllBtn->setEnabled(true);
    m_replaceAllBtn->setText(active ? tr("取消替换") : tr("全部替换"));
}

void FindReplaceBar::requestCancellation() {
    if (m_pagedReplacing) {
        if (m_stopPagedReplace) *m_stopPagedReplace = true;
        setStatusMessage(tr("正在取消替换…"));
        return;
    }
    m_orchestrator.requestCancellation();
}

void FindReplaceBar::cancelReplacement() {
    if (m_pagedReplacing) {
        if (m_stopPagedReplace) *m_stopPagedReplace = true;
        m_pagedReplacing = false;
        m_stopPagedReplace.reset();
        setReplacing(false);
    }
    if (m_orchestrator.isReplacing()) m_orchestrator.cancel();
}

void FindReplaceBar::onAsyncCountFinished(const MatchCountResult& result) {
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!m_countingInBackground || !(m_cacheKey == buildCacheKey()) || !doc ||
        doc->docId() != result.docId || doc->contentVersion() != result.docVersion) return;
    m_countingInBackground = false;
    if (!result.error.isEmpty()) {
        invalidateCache();
        setStatusMessage(result.error);
        return;
    }
    m_cacheValid = true;
    m_cachedTotalMatches = result.totalMatches;
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::updateMatchLabels() {
    m_countBtn->setText(m_countingInBackground ? tr("取消计数")
        : m_cacheValid ? tr("计数：%1").arg(m_cachedTotalMatches) : tr("计数"));
}

void FindReplaceBar::updatePreviewLabel() {
    const bool paged=m_editor && m_editor->isPaged() && !selectionOnly();
    if (!isReplacing()) m_replaceAllBtn->setText(tr("全部替换"));
    if (m_replaceRow->isHidden() || m_findEdit->text().isEmpty()) {
        m_previewLabel->clear();
        return;
    }
    const QString scopeText = m_selectionOnlyCheck->isChecked() ? tr("选区内") : tr("全文");
    if (m_countingInBackground) {
        m_previewLabel->setText(tr("预览：正在后台统计%1匹配数...").arg(scopeText));
        return;
    }
    if (!m_cacheValid) {
        m_previewLabel->setText(paged
            ? tr("预览：全文「%1」→「%2」（大文件全文替换，点击计数查看匹配数）")
                .arg(queryText().left(16), replaceText().left(16))
            : tr("预览：%1「%2」→「%3」（点击计数查看匹配数）")
                .arg(scopeText, queryText().left(16), replaceText().left(16)));
    } else if (m_cachedTotalMatches <= 0) {
        m_previewLabel->setText(tr("预览：%1无匹配项").arg(scopeText));
    } else {
        const QString src = m_findEdit->text().left(16);
        const QString dst = m_replaceEdit->text().left(16);
        m_previewLabel->setText(
            tr("预览：%1将替换 %2 处「%3」→「%4」")
                .arg(scopeText).arg(m_cachedTotalMatches).arg(src, dst));
    }
}

void FindReplaceBar::findNextAction() { navigate(true); }

void FindReplaceBar::findPreviousAction() { navigate(false); }

void FindReplaceBar::navigate(bool forward) {
    if (isReplacing() || !m_view || queryText().isEmpty()) return;
    auto* searchable = m_view->searchableDocument();
    if (!searchable) return;
    SearchOptions options;
    options.matchCase = matchCase();
    options.scope = {selectionOnly(), m_scopeStart, m_scopeEnd};
    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        const auto sel=m_editor->selection();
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

void FindReplaceBar::replaceOneAction() {
    onReplaceOneClicked();
}

void FindReplaceBar::replaceAllAction() {
    onReplaceAllClicked();
}

void FindReplaceBar::onReplaceOneClicked() {
    if (isReplacing()) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!searchable || m_findEdit->text().isEmpty()) return;

    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        const auto snapshot = m_editor->pagedSnapshot();
        if (!snapshot) return;
        const uint64_t expectedDocId = m_editor->docId();
        const uint64_t expectedVer = m_editor->contentVersion();
        const QString query = queryText();
        const QString repl = replaceText();
        const bool cs = matchCase();
        invalidateCache();
        m_lastReplacementCount = 0;
        m_pagedReplacing = true;
        auto stop = m_stopPagedReplace = std::make_shared<std::atomic<bool>>(false);
        auto result = std::make_shared<LargeReplaceResult>();
        auto lastPct = std::make_shared<std::atomic<int>>(-1);
        setReplacing(true);
        m_previewLabel->clear();
        setStatusMessage(tr("正在全文替换 0%"));
        QPointer<FindReplaceBar> self(this);
        m_pagedReplaceQueue.submit(
            [snapshot, query, repl, cs, stop, result, lastPct, self]() {
                *result = LargeFileOps::replaceAll(
                    *snapshot, query, repl, false, cs, {}, *stop,
                    [self, stop, lastPct](qint64 done, qint64 total) {
                        if (*stop || total <= 0) return;
                        const int pct = int(std::min<qint64>(100, done * 100 / total));
                        int prev = lastPct->load(std::memory_order_relaxed);
                        if (pct > prev && lastPct->compare_exchange_strong(prev, pct)) {
                            QMetaObject::invokeMethod(self, [self, pct, stop]() {
                                if (self && self->m_pagedReplacing && self->m_stopPagedReplace == stop)
                                    self->setStatusMessage(tr("正在全文替换 %1%").arg(pct));
                            }, Qt::QueuedConnection);
                        }
                    });
            },
            [this, stop, result, expectedDocId, expectedVer](bool ok) {
                if (m_stopPagedReplace != stop) return;
                m_pagedReplacing = false;
                m_stopPagedReplace.reset();
                setReplacing(false);
                if (*stop) {
                    setStatusMessage(tr("已取消替换，原文未修改"));
                    updatePreviewLabel();
                    return;
                }
                if (!ok || !result->error.isEmpty()) {
                    setStatusMessage(ok ? result->error : tr("大文件替换失败"));
                    updatePreviewLabel();
                    return;
                }
                if (!m_editor || m_editor->docId() != expectedDocId || m_editor->contentVersion() != expectedVer ||
                    m_editor->isReadOnly()) {
                    setStatusMessage(tr("文档已变化或只读，未应用替换"));
                    updatePreviewLabel();
                    return;
                }
                m_lastReplacementCount = result->replacedCount;
                if (result->replacedCount == 0) {
                    invalidateCache();
                    refreshMatchStatus();
                    setStatusMessage(tr("全文无匹配项"));
                    return;
                }
                QScopedValueRollback<bool> applying(m_editing, true);
                if (!m_editor->applyPagedFileEdit(std::move(result->patched))) {
                    setStatusMessage(tr("未能应用替换，请检查源文件状态"));
                    return;
                }
                invalidateCache();
                refreshMatchStatus();
                m_previewLabel->setText(tr("已完成：全文共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(m_lastReplacementCount));
            });
        return;
    }

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    QScopedValueRollback<bool> applying(m_editing, true);
    const ReplaceOneResult rep = searchable->replaceCurrentSelection(
        m_findEdit->text(), m_replaceEdit->text(), opts);

    if (rep.replaced && selectionOnly() && m_scopeEnd>=m_scopeStart)
        m_scopeEnd+=rep.insertedBytes-rep.matchedBytes;
    navigate(true);
    invalidateCache();
    refreshMatchStatus();
}

void FindReplaceBar::onReplaceAllClicked() {
    if (isReplacing()) {
        requestCancellation();
        return;
    }
    if (!m_view || !m_view->document() || m_view->document()->isReadOnly()) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!searchable || m_findEdit->text().isEmpty()) return;

    if (m_editor && m_editor->isPaged() && !selectionOnly()) {
        const auto snapshot = m_editor->pagedSnapshot();
        if (!snapshot) return;
        const uint64_t expectedDocId = m_editor->docId();
        const uint64_t expectedVer = m_editor->contentVersion();
        const QString query = queryText();
        const QString repl = replaceText();
        const bool cs = matchCase();
        invalidateCache();
        m_lastReplacementCount = 0;
        m_pagedReplacing = true;
        auto stop = m_stopPagedReplace = std::make_shared<std::atomic<bool>>(false);
        auto result = std::make_shared<LargeReplaceResult>();
        auto lastPct = std::make_shared<std::atomic<int>>(-1);
        setReplacing(true);
        m_previewLabel->clear();
        setStatusMessage(tr("正在全文替换 0%"));
        QPointer<FindReplaceBar> self(this);
        m_pagedReplaceQueue.submit(
            [snapshot, query, repl, cs, stop, result, lastPct, self]() {
                *result = LargeFileOps::replaceAll(
                    *snapshot, query, repl, false, cs, {}, *stop,
                    [self, stop, lastPct](qint64 done, qint64 total) {
                        if (*stop || total <= 0) return;
                        const int pct = int(std::min<qint64>(100, done * 100 / total));
                        int prev = lastPct->load(std::memory_order_relaxed);
                        if (pct > prev && lastPct->compare_exchange_strong(prev, pct)) {
                            QMetaObject::invokeMethod(self, [self, pct, stop]() {
                                if (self && self->m_pagedReplacing && self->m_stopPagedReplace == stop)
                                    self->setStatusMessage(tr("正在全文替换 %1%").arg(pct));
                            }, Qt::QueuedConnection);
                        }
                    });
            },
            [this, stop, result, expectedDocId, expectedVer](bool ok) {
                if (m_stopPagedReplace != stop) return;
                m_pagedReplacing = false;
                m_stopPagedReplace.reset();
                setReplacing(false);
                if (*stop) {
                    setStatusMessage(tr("已取消替换，原文未修改"));
                    updatePreviewLabel();
                    return;
                }
                if (!ok || !result->error.isEmpty()) {
                    setStatusMessage(ok ? result->error : tr("大文件替换失败"));
                    updatePreviewLabel();
                    return;
                }
                if (!m_editor || m_editor->docId() != expectedDocId || m_editor->contentVersion() != expectedVer ||
                    m_editor->isReadOnly()) {
                    setStatusMessage(tr("文档已变化或只读，未应用替换"));
                    updatePreviewLabel();
                    return;
                }
                m_lastReplacementCount = result->replacedCount;
                if (result->replacedCount == 0) {
                    invalidateCache();
                    refreshMatchStatus();
                    setStatusMessage(tr("全文无匹配项"));
                    return;
                }
                QScopedValueRollback<bool> applying(m_editing, true);
                if (!m_editor->applyPagedFileEdit(std::move(result->patched))) {
                    setStatusMessage(tr("未能应用替换，请检查源文件状态"));
                    return;
                }
                invalidateCache();
                refreshMatchStatus();
                m_previewLabel->setText(tr("已完成：全文共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(m_lastReplacementCount));
            });
        return;
    }

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    const auto span = selectionOnly() ? (m_scopeEnd - m_scopeStart) : m_view->document()->byteLength();
    // 短选区也可能被扩展为超大正文，按每个字节均命中的上限判断。
    if (!isHidden() && (span > 64 * 1024 || span * replaceText().toUtf8().size() > kSyncReplaceMaxBytes)) {
        invalidateCache();
        m_lastReplacementCount = 0;
        m_previewLabel->clear();
        dispatchMatchCount(true);
        return;
    }
    QScopedValueRollback<bool> applying(m_editing, true);
    const ReplaceAllResult r = searchable->replaceAll(m_findEdit->text(), m_replaceEdit->text(), opts);
    m_lastReplacementCount = r.replacedCount;
    if (m_selectionOnlyCheck->isChecked()) {
        m_scopeStart = r.finalSelectionStart;
        m_scopeEnd = r.finalSelectionEnd;
    }
    invalidateCache();
    refreshMatchStatus();
    m_previewLabel->setText(tr("已完成：共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(r.replacedCount));
}

void FindReplaceBar::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        hide();
        if (m_view) m_view->focusEditor();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void FindReplaceBar::hideEvent(QHideEvent* event) {
    if (m_editor) m_editor->cancelFileSearch();
    if (m_view) m_view->setSearchHighlights({}, {});
    if (isReplacing()) requestCancellation();
    else invalidateCache();
    QWidget::hideEvent(event);
}

} // namespace litetext
