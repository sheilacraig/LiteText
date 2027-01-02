#include "EditorTools.h"
#include "ScintillaEditorView.h"
#include "ui/MainWindow.h"
#include "app/AiController.h"
#include "ai/AiSettings.h"
#include <algorithm>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSpinBox>
#include <QTimer>

namespace litetext {
void EditorTools::installAi(QMenu* ai) {
    m_completionTimer=new QTimer(this);
    m_completionTimer->setSingleShot(true);
    connect(m_window->aiController(),&AiController::settingsChanged,m_completionTimer,&QTimer::stop);
    ai->addAction(tr("换一个补全候选（提高温度）"),this,[this] {
        m_completionTimer->stop();
        m_window->aiController()->triggerManualInlineCompletion(true,true);
    });
    ai->addAction(tr("自动补全设置…"),this,[this] {
        auto* controller=m_window->aiController();
        const auto revision=controller->settingsRevision();
        auto s=controller->settings();
        QDialog dialog(m_window);
        dialog.setWindowTitle(tr("自动补全"));
        QFormLayout form(&dialog);
        QCheckBox enabled(tr("允许在输入停顿后发送上下文"));
        enabled.setChecked(s.autoInline);
        form.addRow(&enabled);
        QSpinBox delay;
        delay.setRange(100,10000);
        delay.setValue(s.inlineDelayMs);
        form.addRow(tr("触发延迟（毫秒）"),&delay);
        QDoubleSpinBox confidence;
        confidence.setRange(0,1);
        confidence.setSingleStep(0.05);
        confidence.setValue(s.inlineConfidence);
        form.addRow(tr("最低置信度（0 关闭）"),&confidence);
        QLineEdit skip(s.inlineSkip),types(s.inlineSuffixes);
        form.addRow(tr("这些字符后跳过"),&skip);
        form.addRow(tr("允许的扩展名（逗号分隔）"),&types);
        form.addRow(new QLabel(tr("用 * 允许所有类型，含未命名文档。阈值大于 0 时需服务支持 logprobs。\nCtrl+→ 接受一个字符，Tab 接受全部，Esc 取消。")));
        QDialogButtonBox box(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        form.addRow(&box);
        connect(&box,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(&box,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if (dialog.exec()!=QDialog::Accepted || revision!=controller->settingsRevision()) return;
        s.autoInline=enabled.isChecked();
        s.inlineDelayMs=delay.value();
        s.inlineConfidence=confidence.value();
        s.inlineSkip=skip.text();
        s.inlineSuffixes=inlineExtensions(types.text()).join(',');
        if (s.autoInline) {
            if (AiSettings::normalizeEndpointKey(s.endpointUrl).isEmpty() || s.model.trimmed().isEmpty()) {
                QMessageBox::warning(m_window, tr("无法启用自动补全"),
                                     tr("请先在 AI 设置中填写有效的服务地址和模型名称。"));
                return;
            }
            if (s.inlineSuffixes.isEmpty()) {
                QMessageBox::warning(m_window, tr("扩展名为空"),
                                     tr("请至少填写一个允许的文件扩展名（或使用 * 允许全部）。"));
                return;
            }
            QMessageBox prompt(QMessageBox::Question,tr("授权自动发送编辑内容"),
                tr("开启 AI 后，允许自动向 %1（%2）发送光标前 %3 字、后 %4 字吗？\n文件类型  %5")
                .arg(s.endpointUrl, s.model, QString::number(s.inlineContextBeforeChars),
                     QString::number(s.inlineContextAfterChars), s.inlineSuffixes),
                QMessageBox::Yes|QMessageBox::No,m_window);
            prompt.setTextFormat(Qt::PlainText);
            prompt.setDefaultButton(QMessageBox::No);
            if (prompt.exec()!=QMessageBox::Yes || revision!=controller->settingsRevision()) return;
            s.grantInlineContextAuthorization();
            s.automaticEndpoint=s.inlineAuthorizedEndpoint;
            s.automaticModel=s.inlineAuthorizedModel;
            s.automaticBefore=s.inlineContextBeforeChars;
            s.automaticAfter=s.inlineContextAfterChars;
        }
        controller->setSettings(s,true);
    });
}

void EditorTools::cancelAutoCompletion() {
    if (m_completionTimer) m_completionTimer->stop();
}

void EditorTools::armCompletion(ScintillaEditorView* v) {
    m_completionTimer->stop();
    const auto& settings=m_window->aiController()->settings();
    if (!settings.automaticAllowed()) return;
    auto d=v->scintillaDocument();
    const auto caret=d->selectionGeometry().caretByte;
    const auto version=d->viewVersion();
    const auto allowed = inlineExtensions(settings.inlineSuffixes);
    const auto fileName = QFileInfo(d->filePath()).fileName().toLower();
    if (std::none_of(allowed.cbegin(), allowed.cend(), [&](const QString& ext) {
            return ext == "*" || fileName.endsWith('.' + ext);
        })) return;
    const auto start=std::max<int64_t>(0,caret-4);
    auto prev=QString::fromUtf8(d->readRange(start,caret-start));
    if (prev.isEmpty()) return;
    const int length = prev.size() >= 2 && prev.back().isLowSurrogate() &&
                       prev.at(prev.size() - 2).isHighSurrogate() ? 2 : 1;
    if (settings.inlineSkip.contains(prev.right(length))) return;
    disconnect(m_completionTimer,&QTimer::timeout,nullptr,nullptr);
    connect(m_completionTimer,&QTimer::timeout,v,[this,v,version,caret] {
        if (v!=current() || !v->hasFocus() || v->isImeComposing() || v->send(SCI_GETSELECTIONS)!=1) return;
        auto* ai=m_window->aiController();
        auto* doc=v->document();
        auto sel=v->scintillaDocument()->selectionGeometry();
        if (!ai->settings().automaticAllowed() || ai->hasActiveInlineCompletion() || doc->viewVersion()!=version ||
            sel.caretByte!=caret || sel.startByte!=sel.endByte || v->hasGhostSuggestion()) return;
        const auto allowedNow = inlineExtensions(ai->settings().inlineSuffixes);
        const auto nameNow = QFileInfo(doc->filePath()).fileName().toLower();
        if (std::none_of(allowedNow.cbegin(), allowedNow.cend(), [&](const QString& ext) {
                return ext == "*" || nameNow.endsWith('.' + ext);
            })) return;
        ai->triggerManualInlineCompletion(false);
    });
    m_completionTimer->start(qBound(100,settings.inlineDelayMs,10000));
}
} // namespace litetext
