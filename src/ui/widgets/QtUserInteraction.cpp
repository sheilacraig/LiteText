#include "QtUserInteraction.h"
#include "ui/dialogs/RequestPreviewDialog.h"

#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>

namespace litetext {

static int plainMessage(QWidget* parent, QMessageBox::Icon icon, const QString& title, const QString& text,
                        QMessageBox::StandardButtons buttons = QMessageBox::Ok,
                        QMessageBox::StandardButton defaultButton = QMessageBox::NoButton) {
    QMessageBox box(icon, title, text, buttons, parent);
    box.setTextFormat(Qt::PlainText);
    if (defaultButton != QMessageBox::NoButton) box.setDefaultButton(defaultButton);
    return box.exec();
}

QtUserInteraction::QtUserInteraction(QWidget* parentWindow,
                                     std::function<void()> openAiSettingsCallback)
    : m_parent(parentWindow), m_openAiSettingsCb(std::move(openAiSettingsCallback)) {}

void QtUserInteraction::showWarning(const QString& title, const QString& message) {
    plainMessage(m_parent, QMessageBox::Warning, title, message);
}

void QtUserInteraction::showInfo(const QString& title, const QString& message) {
    plainMessage(m_parent, QMessageBox::Information, title, message);
}

bool QtUserInteraction::askConfirm(const QString& title, const QString& message, bool defaultYes) {
    QMessageBox box(QMessageBox::Question, title, message, QMessageBox::Yes | QMessageBox::No, m_parent);
    box.setTextFormat(Qt::PlainText);
    box.setDefaultButton(defaultYes ? QMessageBox::Yes : QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

bool QtUserInteraction::askSaveAfterFailure(const QString& title, const QString& errorMessage) {
    const auto reply = plainMessage(
        m_parent, QMessageBox::Warning,
        title,
        errorMessage + QStringLiteral("\n\n是否选择「另存为」保存到其他路径？"),
        QMessageBox::Save | QMessageBox::Cancel);
    return reply == QMessageBox::Save;
}

SavePromptChoice QtUserInteraction::askSaveBeforeClose(const QString& displayName, bool isUntitledDraft) {
    const QString title = isUntitledDraft ? QStringLiteral("关闭临时草稿") : QStringLiteral("保存未保存的更改");
    const QString msg = isUntitledDraft
        ? QStringLiteral("「%1」尚未保存到正式文件，是否先另存为，或直接丢弃此临时草稿？").arg(displayName)
        : QStringLiteral("文档「%1」有未保存的更改，关闭前是否保存？").arg(displayName);

    const auto ans = plainMessage(
        m_parent, QMessageBox::Question,
        title,
        msg,
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);

    if (ans == QMessageBox::Save) return SavePromptChoice::Save;
    if (ans == QMessageBox::Discard) return SavePromptChoice::Discard;
    return SavePromptChoice::Cancel;
}

ExternalConflictChoice QtUserInteraction::askExternalConflict(const QString& displayName, bool allowReload) {
    QMessageBox box(m_parent);
    box.setIcon(QMessageBox::Warning);
    box.setTextFormat(Qt::PlainText);
    box.setWindowTitle(QStringLiteral("文件已被外部修改"));
    box.setText(QStringLiteral("磁盘上的文件「%1」已被其他程序修改，已阻止静默覆盖。请选择处理方式：").arg(displayName));
    auto* btnReload = allowReload
        ? box.addButton(QStringLiteral("放弃本地修改并重新加载"), QMessageBox::ActionRole) : nullptr;
    auto* btnOverwrite = box.addButton(QStringLiteral("仍要覆盖原文件"), QMessageBox::DestructiveRole);
    auto* btnSaveAs = box.addButton(QStringLiteral("另存为..."), QMessageBox::AcceptRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.exec();

    if (btnReload && box.clickedButton() == btnReload) return ExternalConflictChoice::Reload;
    if (box.clickedButton() == btnOverwrite) return ExternalConflictChoice::Overwrite;
    if (box.clickedButton() == btnSaveAs) return ExternalConflictChoice::SaveAs;
    return ExternalConflictChoice::Cancel;
}

QString QtUserInteraction::askSaveFilePath(const QString& initialPath) {
    return QFileDialog::getSaveFileName(
        m_parent,
        QStringLiteral("另存为"),
        initialPath,
        QStringLiteral("文本文件 (*.txt *.md *.csv *.tsv *.json *.xml *.log);;所有文件 (*.*)"));
}

bool QtUserInteraction::askEnableAiSettings(const QString& title, const QString& message) {
    return askConfirm(title, message, true);
}

void QtUserInteraction::openAiSettings() {
    if (m_openAiSettingsCb) m_openAiSettingsCb();
}

std::optional<AiRequestSnapshot> QtUserInteraction::askSelectionRequestPreview(
    const AiSettings& settings,
    const AiTemplate& tpl,
    const IDocument& doc) {
    RequestPreviewDialog dlg(settings, tpl, doc, m_parent);
    if (dlg.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    return dlg.confirmedSnapshot();
}

} // namespace litetext
