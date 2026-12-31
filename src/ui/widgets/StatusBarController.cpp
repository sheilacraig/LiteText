#include "StatusBarController.h"
#include "core/document/IPagedDocument.h"
#include "core/document/IEditorView.h"
#include "ui/theme/ThemeManager.h"

#include <QLabel>
#include <QLocale>
#include <QStatusBar>
#include <QToolButton>
#include <QMenu>
#include <QActionGroup>

namespace litetext {

StatusBarController::StatusBarController(QStatusBar* statusBar, QObject* parent)
    : QObject(parent), m_statusBar(statusBar) {
    m_posStatus = new QLabel(QStringLiteral("行 1, 列 1"), statusBar);
    m_posStatus->setObjectName("documentPosition");
    m_selStatus = new QLabel(statusBar);
    m_encStatus = new QLabel(QStringLiteral("UTF-8"), statusBar);
    m_eolStatus = new QLabel(QStringLiteral("CRLF"), statusBar);
    m_roStatus = new QLabel(QStringLiteral("可写"), statusBar);
    m_aiStatus = new QLabel(QStringLiteral("AI 已关闭"), statusBar);
    m_aiStatus->setTextFormat(Qt::PlainText);
    m_modeButton = new QToolButton(statusBar);
    m_modeButton->setObjectName(QStringLiteral("documentModeButton"));
    m_modeButton->setAutoRaise(true);
    m_modeButton->setText(tr("常规"));
    m_modeButton->hide();
    connect(m_modeButton, &QToolButton::clicked, this, &StatusBarController::largeFileModeRequested);
    m_languageButton = new QToolButton(statusBar);
    m_languageButton->setObjectName(QStringLiteral("textLanguageButton"));
    m_languageButton->setAutoRaise(true);
    m_languageButton->setText(tr("自动 · 纯文本"));
    m_languageButton->setPopupMode(QToolButton::InstantPopup);
    m_languageMenu = new QMenu(m_languageButton);
    auto* languages = new QActionGroup(m_languageMenu);
    languages->setExclusive(true);
    const auto addLanguage = [&](TextLanguage language) {
        auto* action = m_languageMenu->addAction(languageDisplayName(language));
        action->setObjectName(QStringLiteral("language.") + languageKey(language));
        action->setCheckable(true);
        action->setData(static_cast<int>(language));
        languages->addAction(action);
        connect(action, &QAction::triggered, this, [this, language]() { emit languageSelected(language); });
    };
    addLanguage(TextLanguage::Automatic);
    m_languageMenu->addSeparator();
    for (const auto language : kTextLanguages) addLanguage(language);
    m_languageButton->setMenu(m_languageMenu);

    statusBar->addPermanentWidget(m_posStatus);
    statusBar->addPermanentWidget(m_selStatus);
    statusBar->addPermanentWidget(m_encStatus);
    statusBar->addPermanentWidget(m_eolStatus);
    statusBar->addPermanentWidget(m_roStatus);
    statusBar->addPermanentWidget(m_modeButton);
    statusBar->addPermanentWidget(m_languageButton);
    statusBar->addPermanentWidget(m_aiStatus);

    applyTheme();
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, &StatusBarController::applyTheme);
}

void StatusBarController::applyTheme() {
    const auto& theme = ThemeManager::instance();
    const auto& palette = theme.palette();
    m_statusBar->setStyleSheet(theme.statusBarStyle());
    const QString toolBtnStyle = QStringLiteral(
        "QToolButton { color: %1; background: transparent; border: none; padding: 0 8px; }"
        "QToolButton:hover { background: %2; color: %3; }")
        .arg(palette.textMuted.name(), palette.surfaceHoverBg.name(), palette.textPrimary.name());
    m_modeButton->setStyleSheet(toolBtnStyle);
    m_languageButton->setStyleSheet(toolBtnStyle);
    m_languageMenu->setStyleSheet(QStringLiteral(
        "QMenu { background: %1; color: %2; border: 1px solid %3; }"
        "QMenu::item { padding: 5px 24px; }"
        "QMenu::item:selected { background: %4; }")
        .arg(palette.surfaceBg.name(), palette.textPrimary.name(), palette.border.name(), palette.surfaceHoverBg.name()));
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
    const auto languageName = languageDisplayName(doc->effectiveLanguage());
    const bool automatic = doc->languageSelection() == TextLanguage::Automatic;
    m_languageButton->setText(automatic ? tr("自动 · %1").arg(languageName) : languageName);
    m_languageButton->setToolTip(automatic
        ? tr("自动识别为 %1；点击选择文本格式").arg(languageName)
        : tr("已手动选择 %1；可在菜单中恢复自动识别").arg(languageName));
    if (doc->usesLongLineMode()) {
        m_languageButton->setToolTip(tr("超长行模式：已暂停语法着色和自动换行，仍可编辑、查找和保存。"));
    }
    for (auto* action : m_languageMenu->actions()) {
        if (action->isCheckable()) action->setChecked(action->data().toInt() == static_cast<int>(doc->languageSelection()));
    }

    const QLocale locale(QLocale::Chinese,QLocale::China);
    const auto* paged = doc->isPaged() ? dynamic_cast<const IPagedDocument*>(doc) : nullptr;
    const auto offset = paged ? paged->lineOffset() : 0;
    const auto line = offset + sel.line + 1;
    const qint64 total = paged ? paged->indexedLines() : doc->lineCount();
    const auto& disk=view->diskMeta();
    const qint64 size = disk.exists && !doc->isModified() ? disk.fileSize :
                        paged ? paged->totalBytes() : doc->byteLength();
    const auto sizeText=locale.formattedDataSize(size,2,QLocale::DataSizeIecFormat);
    const auto column=sel.graphemeColumn<0?tr("统计中"):locale.toString(qint64(sel.graphemeColumn+1));
    const auto position=offset<0?tr("正在定位…"):
        tr("行 %1 / %2    列 %3").arg(locale.toString(qint64(line)),total?locale.toString(total):tr("索引中"),column);
    m_posStatus->setText(position+"    "+sizeText);
    m_posStatus->setToolTip(tr("光标行 / 总行数、列号、%1（%2 字节）").arg(
        disk.exists && !doc->isModified()?tr("文件大小"):tr("当前 UTF-8 正文大小"),locale.toString(qint64(size))));
    if (sel.isEmpty()) {
        m_selStatus->clear();
    } else if (sel.selectedGraphemes < 0) {
        m_selStatus->setText(tr("已选 %1 字节（字符数正在统计…）").arg(sel.selectedBytes()));
    } else {
        m_selStatus->setText(QStringLiteral("已选 %1 字符 (%2 字节)")
                                 .arg(sel.selectedGraphemes)
                                 .arg(sel.selectedBytes()));
    }

    const EncodingInfo enc = doc->encoding();
    m_encStatus->setText(enc.encodingLabel());
    m_eolStatus->setText(enc.eolLabel());

    if (doc->isPaged()) {
        m_modeButton->setVisible(true);
        m_modeButton->setText(tr("快速浏览"));
        m_modeButton->setToolTip(tr("大文件快速浏览模式：点击打开大文件控制器（字节/百分比跳转、切片打开或切换模式）"));
    } else if (!doc->isUntitled()) {
        m_modeButton->setVisible(true);
        m_modeButton->setText(tr("常规"));
        m_modeButton->setToolTip(tr("常规模式：点击打开大文件控制器或切换快速浏览模式"));
    } else {
        m_modeButton->setVisible(false);
    }

    if (doc->isReadOnly()) {
        m_roStatus->setText(QStringLiteral("只读"));
    } else if (doc->isUntitled() && draftAutoSaveActive && !view->draftId().isEmpty()) {
        m_roStatus->setText(view->isDraftSynced()
                                ? QStringLiteral("临时草稿·已暂存")
                                : QStringLiteral("临时草稿·暂存中"));
    } else {
        m_roStatus->setText(!doc->isPaged() && doc->usesLongLineMode() ? tr("可写 · 超长行") : QStringLiteral("可写"));
    }
}

void StatusBarController::updateAiStatus(const QString& text) {
    m_aiStatus->setText(text);
}

void StatusBarController::showTransientMessage(const QString& text, int timeoutMs) {
    m_statusBar->showMessage(text, timeoutMs);
}

} // namespace litetext
