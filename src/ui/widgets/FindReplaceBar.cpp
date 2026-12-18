#include "FindReplaceBar.h"
#include "core/document/IEditorView.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QCheckBox>
#include <QElapsedTimer>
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
constexpr int64_t kSyncCountMaxBytes = 256 * 1024; // <= 256 KB counts synchronously (< 0.5 ms); larger runs async
} // namespace

FindReplaceBar::FindReplaceBar(QWidget* parent)
    : QWidget(parent), m_asyncCounter(this) {
    setObjectName(QStringLiteral("FindReplaceBar"));

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(8, 6, 8, 6);
    mainLayout->setSpacing(4);

    // Row 1: Find
    auto* findRow = new QHBoxLayout();
    findRow->setSpacing(6);

    auto* findLabel = new QLabel(QStringLiteral("查找："), this);
    findLabel->setFixedWidth(44);
    m_findEdit = new QLineEdit(this);
    m_findEdit->setPlaceholderText(QStringLiteral("输入查找文本..."));
    m_findEdit->setMinimumWidth(220);

    m_prevBtn = new QPushButton(AppIcons::get(IconId::FindPrev), QStringLiteral("上一个"), this);
    m_nextBtn = new QPushButton(AppIcons::get(IconId::FindNext), QStringLiteral("下一个"), this);
    m_caseCheck = new QCheckBox(QStringLiteral("区分大小写"), this);
    m_selectionOnlyCheck = new QCheckBox(QStringLiteral("仅选区"), this);

    m_matchCountLabel = new QLabel(QStringLiteral("0 处命中"), this);
    m_closeBtn = new QPushButton(AppIcons::get(IconId::CloseTab), QString(), this);
    m_closeBtn->setFixedWidth(28);
    m_closeBtn->setToolTip(QStringLiteral("关闭查找栏 (Esc)"));

    findRow->addWidget(findLabel);
    findRow->addWidget(m_findEdit, 1);
    findRow->addWidget(m_prevBtn);
    findRow->addWidget(m_nextBtn);
    findRow->addWidget(m_caseCheck);
    findRow->addWidget(m_selectionOnlyCheck);
    findRow->addWidget(m_matchCountLabel);
    findRow->addWidget(m_closeBtn);
    mainLayout->addLayout(findRow);

    // Row 2: Replace
    m_replaceRow = new QWidget(this);
    auto* repLayout = new QHBoxLayout(m_replaceRow);
    repLayout->setContentsMargins(0, 0, 0, 0);
    repLayout->setSpacing(6);

    auto* repLabel = new QLabel(QStringLiteral("替换："), m_replaceRow);
    repLabel->setFixedWidth(44);
    m_replaceEdit = new QLineEdit(m_replaceRow);
    m_replaceEdit->setPlaceholderText(QStringLiteral("输入替换文本..."));
    m_replaceEdit->setMinimumWidth(220);

    m_replaceBtn = new QPushButton(AppIcons::get(IconId::Replace), QStringLiteral("替换"), m_replaceRow);
    m_replaceAllBtn = new QPushButton(QStringLiteral("全部替换"), m_replaceRow);
    m_previewLabel = new QLabel(m_replaceRow);

    repLayout->addWidget(repLabel);
    repLayout->addWidget(m_replaceEdit, 1);
    repLayout->addWidget(m_replaceBtn);
    repLayout->addWidget(m_replaceAllBtn);
    repLayout->addWidget(m_previewLabel, 1);
    mainLayout->addWidget(m_replaceRow);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &FindReplaceBar::applyTheme);

    m_sliceTimer.setSingleShot(true);
    connect(&m_sliceTimer, &QTimer::timeout, this, &FindReplaceBar::advanceTask);
    m_editTimer.setSingleShot(true);
    m_editTimer.setInterval(75);
    connect(&m_editTimer, &QTimer::timeout, this, &FindReplaceBar::refreshMatchStatus);
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(50);
    connect(&m_debounceTimer, &QTimer::timeout, this, &FindReplaceBar::dispatchMatchCount);
    connect(&m_asyncCounter, &AsyncMatchCounter::countFinished, this, &FindReplaceBar::onAsyncCountFinished);

    // Strictly separate find-criteria changes from replace-text edits (editing replace text NEVER rescans document!)
    connect(m_findEdit, &QLineEdit::textChanged, this, &FindReplaceBar::onFindCriteriaChanged);
    connect(m_replaceEdit, &QLineEdit::textChanged, this, &FindReplaceBar::onReplaceTextChanged);
    connect(m_findEdit, &QLineEdit::returnPressed, this, &FindReplaceBar::findNextAction);
    connect(m_replaceEdit, &QLineEdit::returnPressed, this, &FindReplaceBar::onReplaceOneClicked);
    connect(m_caseCheck, &QCheckBox::toggled, this, &FindReplaceBar::onFindCriteriaChanged);
    connect(m_selectionOnlyCheck, &QCheckBox::toggled, this, &FindReplaceBar::onSelectionOnlyToggled);
    connect(m_prevBtn, &QPushButton::clicked, this, &FindReplaceBar::findPreviousAction);
    connect(m_nextBtn, &QPushButton::clicked, this, &FindReplaceBar::findNextAction);
    connect(m_replaceBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceOneClicked);
    connect(m_replaceAllBtn, &QPushButton::clicked, this, &FindReplaceBar::onReplaceAllClicked);
    connect(m_closeBtn, &QPushButton::clicked, this, [this]() {
        hide();
        if (m_view) m_view->focusEditor();
    });

    hide();
}

FindReplaceBar::~FindReplaceBar() {
    m_debounceTimer.stop();
    m_asyncCounter.cancel();
}

void FindReplaceBar::applyTheme() {
    const auto& tm = ThemeManager::instance();
    setStyleSheet(tm.findBarStyle());
    m_matchCountLabel->setStyleSheet(QStringLiteral("color: %1; min-width: 90px;").arg(tm.palette().textMuted.name()));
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
    m_sliceTimer.stop();
    m_snapshot = {};
    m_editTimer.stop();
    m_debounceTimer.stop();
    m_asyncCounter.cancel();
    m_cacheValid = false;
    m_countingInBackground = false;
    m_activeJobId = 0;
    m_cachedTotalMatches = 0;
    m_cachedCurrentIndex = 0;
}

void FindReplaceBar::setTargetView(IEditorView* view) {
    if (m_view == view) return;
    cancelReplacement();
    m_view = view;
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
    if (view != m_view || m_applyingReplacement || !selectionOnly() || m_scopeStart < 0) return;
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
    if (m_applyingReplacement) return;
    cancelReplacement();
    if (selectionOnly() && !m_hasSplice) {
        // 重新加载等整篇变更无法跟踪旧边界，空范围禁止误替换。
        m_scopeStart = m_scopeEnd = 0;
    }
    m_hasSplice = false;
    invalidateCache();
    if (isHidden() || m_findEdit->text().isEmpty()) return;
    if (selectionOnly() && m_scopeEnd <= m_scopeStart) {
        m_matchCountLabel->setText(QStringLiteral("请重新选择范围"));
        updatePreviewLabel();
        return;
    }
    m_countingInBackground = true;
    m_cachedTotalMatches = -1;
    updateMatchLabels();
    updatePreviewLabel();
    m_editTimer.start();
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
    cancelReplacement();
    if (isHidden()) {
        invalidateCache();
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
    if (m_replacing) return;
    m_editTimer.stop();
    auto* doc = m_view ? m_view->document() : nullptr;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!doc || !searchable || m_findEdit->text().isEmpty()) {
        invalidateCache();
        m_matchCountLabel->setText(QStringLiteral("0 处命中"));
        updatePreviewLabel();
        return;
    }

    const MatchCacheKey key = buildCacheKey();
    if (m_cacheValid && m_cacheKey == key && !m_countingInBackground) {
        // Cache hit: zero rescan!
        updateMatchLabels();
        updatePreviewLabel();
        return;
    }

    invalidateCache();
    // Calculate effective search byte range
    const int64_t totalLen = doc->byteLength();
    int64_t rangeStart = 0;
    int64_t rangeEnd = totalLen;
    if (key.selectionOnly) {
        rangeStart = std::clamp<int64_t>(m_scopeStart >= 0 ? m_scopeStart : 0, 0, totalLen);
        rangeEnd = std::clamp<int64_t>(m_scopeEnd >= 0 ? m_scopeEnd : 0, rangeStart, totalLen);
    }
    const int64_t scanBytes = rangeEnd - rangeStart;

    if (scanBytes <= kSyncCountMaxBytes) {
        m_debounceTimer.stop();
        m_asyncCounter.cancel();
        m_countingInBackground = false;
        ++m_scanDispatchCount;

        SearchOptions opts;
        opts.matchCase = key.matchCase;
        opts.scope = {key.selectionOnly, m_scopeStart, m_scopeEnd};
        const FindResult fr = searchable->countMatches(key.query, opts);

        m_cacheKey = key;
        m_cacheValid = true;
        m_cachedTotalMatches = fr.totalMatches;
        m_cachedCurrentIndex = fr.currentIndex;
        updateMatchLabels();
        updatePreviewLabel();
        return;
    }

    // Large document: cancel previous background count, display immediate responsive state, debounce async count
    m_asyncCounter.cancel();
    m_cacheKey = key;
    m_cacheValid = false;
    m_countingInBackground = true;
    m_cachedTotalMatches = -1;
    m_cachedCurrentIndex = 0;
    m_matchCountLabel->setText(QStringLiteral("正在统计..."));
    updatePreviewLabel();
    m_debounceTimer.start();
}

void FindReplaceBar::dispatchMatchCount() {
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
    req.haystack.reserve(rangeEnd - rangeStart);
    if (m_replacing) req.replacement = replaceText().toUtf8();
    req.query = key.query;
    req.matchCase = key.matchCase;
    req.currentSelStart = sel.startByte;
    req.currentSelEnd = sel.endByte;

    m_cacheKey = key;
    ++m_scanDispatchCount;
    m_countingInBackground = true;
    m_snapshot = std::move(req);
    m_snapshotEnd = rangeEnd;
    m_sliceTimer.start(0);
}

void FindReplaceBar::setReplacing(bool active) {
    m_replacing = active;
    m_findEdit->setEnabled(!active);
    m_replaceEdit->setEnabled(!active);
    m_caseCheck->setEnabled(!active);
    m_selectionOnlyCheck->setEnabled(!active);
    m_prevBtn->setEnabled(!active);
    m_nextBtn->setEnabled(!active);
    m_replaceBtn->setEnabled(!active);
    m_replaceAllBtn->setEnabled(true);
    m_replaceAllBtn->setText(active ? QStringLiteral("取消替换") : QStringLiteral("全部替换"));
}

void FindReplaceBar::requestCancellation() {
    if (!m_applyingReplacement) {
        cancelReplacement();
        return;
    }
    m_rollingBack = true;
    m_replaceAllBtn->setEnabled(false);
    m_matchCountLabel->setText(QStringLiteral("正在恢复原文…"));
    m_sliceTimer.start(0);
}

void FindReplaceBar::cancelReplacement() {
    if (m_replacing) finishReplacement(false, QStringLiteral("已取消替换，正文未改动"));
}

void FindReplaceBar::finishReplacement(bool commit, const QString& message) {
    if (m_applyingReplacement) {
        if (commit && selectionOnly()) m_scopeEnd += m_shift;
        m_view->searchableDocument()->finishReplacement(commit, {selectionOnly(), m_scopeStart, m_scopeEnd});
        m_applyingReplacement = false;
    }
    m_lastReplacementCount = commit ? m_plan.totalMatches : 0;
    m_rollingBack = false;
    m_plan = {};
    invalidateCache();
    setReplacing(false);
    m_matchCountLabel->setText(message);
    m_previewLabel->clear();
    if (commit && !isHidden()) m_editTimer.start();
}

void FindReplaceBar::advanceTask() {
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!doc || doc->docId() != m_cacheKey.docId || doc->contentVersion() != m_cacheKey.docVersion) {
        cancelReplacement();
        invalidateCache();
        return;
    }
    // 控件只能在主线程访问。按时间片取快照和提交修改，在两次事件之间让出界面线程。
    QElapsedTimer slice;
    slice.start();
    if (m_rollingBack) {
        do {
            if (m_view->searchableDocument()->rollbackReplacementSlice()) {
                cancelReplacement();
                return;
            }
        } while (slice.elapsed() < 3);
        m_sliceTimer.start(0);
        return;
    }
    if (!m_applyingReplacement) {
        int64_t pos = m_snapshot.scopeStartOffset + m_snapshot.haystack.size();
        while (pos < m_snapshotEnd && slice.elapsed() < 3) {
            const auto len = std::min<int64_t>(512 * 1024, m_snapshotEnd - pos);
            const auto chunk = doc->readRange(pos, len);
            if (chunk.size() != len) {
                if (m_replacing) finishReplacement(false, QStringLiteral("无法读取完整选区，已取消"));
                else invalidateCache();
                return;
            }
            m_snapshot.haystack.append(chunk);
            pos += len;
        }
        if (pos < m_snapshotEnd) {
            m_sliceTimer.start(0);
            return;
        }
        m_activeJobId = m_asyncCounter.startCount(std::move(m_snapshot));
        return;
    }
    auto& blocks = m_plan.blocks;
    while (m_nextBlock < blocks.size() && slice.elapsed() < 3) {
        auto& block = blocks[m_nextBlock++];
        if (!m_view->searchableDocument()->applyReplacementBlock(
                block.start + m_shift, block.end + m_shift, block.bytes)) {
            finishReplacement(false, QStringLiteral("写入失败，已撤销替换"));
            return;
        }
        m_shift += block.bytes.size() - (block.end - block.start);
        block.bytes.clear();
    }
    if (m_nextBlock < blocks.size()) {
        m_matchCountLabel->setText(QStringLiteral("正在替换 %1%").arg(100 * m_nextBlock / blocks.size()));
        m_sliceTimer.start(0);
    } else {
        finishReplacement(true, QStringLiteral("已替换 %1 处").arg(m_plan.totalMatches));
    }
}

void FindReplaceBar::onAsyncCountFinished(const MatchCountResult& result) {
    if (result.cancelled || result.jobId != m_activeJobId) return;
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!doc || doc->docId() != result.docId || doc->contentVersion() != result.docVersion) {
        cancelReplacement();
        invalidateCache();
        if (doc && !isHidden()) m_editTimer.start();
        return;
    }

    m_countingInBackground = false;
    if (!result.error.isEmpty()) {
        if (m_replacing) finishReplacement(false, result.error);
        else {
            invalidateCache();
            m_matchCountLabel->setText(result.error);
        }
        return;
    }
    if (m_replacing) {
        if (result.blocks.isEmpty()) {
            finishReplacement(false, QStringLiteral("无匹配项"));
            return;
        }
        if (m_cacheKey != buildCacheKey() || !m_view->searchableDocument()->beginReplacement(result.docVersion)) {
            cancelReplacement();
            return;
        }
        m_applyingReplacement = true;
        m_plan = result;
        m_nextBlock = 0;
        m_shift = 0;
        m_sliceTimer.start(0);
        return;
    }
    m_cacheValid = true;
    m_cachedTotalMatches = result.totalMatches;
    m_cachedCurrentIndex = result.currentIndex;
    updateMatchLabels();
    updatePreviewLabel();
}

void FindReplaceBar::updateMatchLabels() {
    if (m_countingInBackground) {
        m_matchCountLabel->setText(QStringLiteral("正在统计..."));
    } else if (m_cachedTotalMatches == 0) {
        m_matchCountLabel->setText(QStringLiteral("无命中"));
    } else if (m_cachedCurrentIndex > 0) {
        m_matchCountLabel->setText(
            QStringLiteral("第 %1 / %2 处").arg(m_cachedCurrentIndex).arg(m_cachedTotalMatches));
    } else {
        m_matchCountLabel->setText(QStringLiteral("共 %1 处命中").arg(m_cachedTotalMatches));
    }
}

void FindReplaceBar::updatePreviewLabel() {
    if (m_replaceRow->isHidden() || m_findEdit->text().isEmpty()) {
        m_previewLabel->clear();
        return;
    }
    const QString scopeText = m_selectionOnlyCheck->isChecked() ? QStringLiteral("选区内") : QStringLiteral("全文");
    if (m_countingInBackground) {
        m_previewLabel->setText(QStringLiteral("预览：正在后台统计%1匹配数...").arg(scopeText));
        return;
    }
    if (m_cachedTotalMatches <= 0) {
        m_previewLabel->setText(QStringLiteral("预览：%1无匹配项").arg(scopeText));
    } else {
        const QString src = m_findEdit->text().left(16);
        const QString dst = m_replaceEdit->text().left(16);
        m_previewLabel->setText(
            QStringLiteral("预览：%1将替换 %2 处「%3」→「%4」")
                .arg(scopeText).arg(m_cachedTotalMatches).arg(src, dst));
    }
}

void FindReplaceBar::findNextAction() {
    if (m_replacing) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!searchable || !doc || m_findEdit->text().isEmpty()) return;

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};
    const FindResult hit = searchable->findNext(m_findEdit->text(), true, opts);

    if (doc->byteLength() <= kSyncCountMaxBytes) {
        // Small document: update exact current index instantaneously
        invalidateCache();
        refreshMatchStatus();
    } else {
        // Large document: show immediate hit confirmation without blocking for a full recount!
        if (!hit.found) {
            m_cachedTotalMatches = 0;
            m_cachedCurrentIndex = 0;
            m_cacheValid = true;
            m_countingInBackground = false;
            m_matchCountLabel->setText(QStringLiteral("无命中"));
        } else if (!m_cacheValid && !m_countingInBackground) {
            refreshMatchStatus();
        } else if (m_cacheValid) {
            m_cachedCurrentIndex = 0;
            updateMatchLabels();
        }
        updatePreviewLabel();
    }
}

void FindReplaceBar::findPreviousAction() {
    if (m_replacing) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    auto* doc = m_view ? m_view->document() : nullptr;
    if (!searchable || !doc || m_findEdit->text().isEmpty()) return;

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};
    const FindResult hit = searchable->findNext(m_findEdit->text(), false, opts);

    if (doc->byteLength() <= kSyncCountMaxBytes) {
        invalidateCache();
        refreshMatchStatus();
    } else {
        if (!hit.found) {
            m_cachedTotalMatches = 0;
            m_cachedCurrentIndex = 0;
            m_cacheValid = true;
            m_countingInBackground = false;
            m_matchCountLabel->setText(QStringLiteral("无命中"));
        } else if (!m_cacheValid && !m_countingInBackground) {
            refreshMatchStatus();
        } else if (m_cacheValid) {
            m_cachedCurrentIndex = 0;
            updateMatchLabels();
        }
        updatePreviewLabel();
    }
}

void FindReplaceBar::replaceOneAction() {
    onReplaceOneClicked();
}

void FindReplaceBar::replaceAllAction() {
    onReplaceAllClicked();
}

void FindReplaceBar::onReplaceOneClicked() {
    if (m_replacing) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!searchable || m_findEdit->text().isEmpty()) return;

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    QScopedValueRollback<bool> applying(m_applyingReplacement, true);
    const ReplaceOneResult rep = searchable->replaceCurrentSelection(
        m_findEdit->text(), m_replaceEdit->text(), opts);

    if (!rep.replaced) {
        // Current selection didn't match OR was outside locked selection scope -> jump to next valid hit inside scope
        searchable->findNext(m_findEdit->text(), true, opts);
    } else {
        if (m_selectionOnlyCheck->isChecked() && m_scopeEnd >= m_scopeStart) {
            // Adjust locked scope using ACTUAL matched byte length (handles Unicode case-folding like K -> x)
            m_scopeEnd += (rep.insertedBytes - rep.matchedBytes);
            opts.scope.endByte = m_scopeEnd;
        }
        searchable->findNext(m_findEdit->text(), true, opts);
    }
    invalidateCache();
    refreshMatchStatus();
}

void FindReplaceBar::onReplaceAllClicked() {
    if (m_replacing) {
        requestCancellation();
        return;
    }
    if (!m_view || !m_view->document() || m_view->document()->isReadOnly()) return;
    auto* searchable = m_view ? m_view->searchableDocument() : nullptr;
    if (!searchable || m_findEdit->text().isEmpty()) return;

    SearchOptions opts;
    opts.matchCase = m_caseCheck->isChecked();
    opts.scope = {m_selectionOnlyCheck->isChecked(), m_scopeStart, m_scopeEnd};

    const auto span = selectionOnly() ? (m_scopeEnd - m_scopeStart) : m_view->document()->byteLength();
    // 短选区也可能被扩展为超大正文，按每个字节均命中的上限判断。
    if (!isHidden() && (span > 64 * 1024 || span * replaceText().toUtf8().size() > kSyncCountMaxBytes)) {
        invalidateCache();
        m_lastReplacementCount = 0;
        setReplacing(true);
        m_matchCountLabel->setText(QStringLiteral("正在查找替换位置…"));
        m_previewLabel->clear();
        dispatchMatchCount();
        return;
    }
    QScopedValueRollback<bool> applying(m_applyingReplacement, true);
    const ReplaceAllResult r = searchable->replaceAll(m_findEdit->text(), m_replaceEdit->text(), opts);
    m_lastReplacementCount = r.replacedCount;
    if (m_selectionOnlyCheck->isChecked()) {
        m_scopeStart = r.finalSelectionStart;
        m_scopeEnd = r.finalSelectionEnd;
    }
    invalidateCache();
    refreshMatchStatus();
    m_previewLabel->setText(QStringLiteral("已完成：共替换 %1 处（可按 Ctrl+Z 一步撤销）").arg(r.replacedCount));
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
    if (m_replacing) requestCancellation();
    else invalidateCache();
    QWidget::hideEvent(event);
}

} // namespace litetext
