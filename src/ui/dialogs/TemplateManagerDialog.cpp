#include "TemplateManagerDialog.h"
#include "ai/AiTemplates.h"
#include "ui/icons/AppIcons.h"
#include "ui/theme/ThemeManager.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>

namespace litetext {
namespace {
bool hasToolbarAction(const QString& id) {
    return id == "proofread" || id == "rewrite" || id == "translate";
}
}

TemplateManagerDialog::TemplateManagerDialog(const QVector<AiTemplate>& templates, QWidget* parent)
    : QDialog(parent), m_templates(templates) {
    setWindowTitle(QStringLiteral("AI 提示词模板管理"));
    setWindowIcon(AppIcons::get(IconId::AiTemplates));
    resize(700, 460);

    auto* root = new QVBoxLayout(this);

    auto* hint = new QLabel(
        QStringLiteral("模板仅支持纯文本与占位符，不能执行脚本。支持占位符：{{selection}}（默认）、{{current_line}}、{{filename}}、{{cursor_context}}（后三项发送前逐项授权）。"),
        this);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: %1;").arg(ThemeManager::instance().palette().textMuted.name()));
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, hint, [hint]() {
        hint->setStyleSheet(ThemeManager::instance().mutedHintStyle());
    });
    root->addWidget(hint);

    auto* body = new QHBoxLayout();

    auto* leftCol = new QVBoxLayout();
    m_list = new QListWidget(this);
    m_list->setFixedWidth(180);
    leftCol->addWidget(m_list, 1);

    auto* listBtns = new QHBoxLayout();
    auto* addBtn = new QPushButton(QStringLiteral("新增"), this);
    m_deleteBtn = new QPushButton(QStringLiteral("删除"), this);
    listBtns->addWidget(addBtn);
    listBtns->addWidget(m_deleteBtn);
    leftCol->addLayout(listBtns);

    auto* resetBtn = new QPushButton(QStringLiteral("恢复预置模板"), this);
    leftCol->addWidget(resetBtn);
    body->addLayout(leftCol);

    auto* rightCol = new QFormLayout();
    m_nameEdit = new QLineEdit(this);
    m_systemEdit = new QPlainTextEdit(this);
    m_systemEdit->setMaximumHeight(110);
    m_userEdit = new QPlainTextEdit(this);

    rightCol->addRow(QStringLiteral("模板名称："), m_nameEdit);
    rightCol->addRow(QStringLiteral("系统指令："), m_systemEdit);
    rightCol->addRow(QStringLiteral("用户模板："), m_userEdit);
    body->addLayout(rightCol, 1);
    root->addLayout(body, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        syncCurrentFields();
        if (m_templates.isEmpty()) {
            QMessageBox::warning(this, tr("模板列表为空"), tr("至少保留一个有效模板。"));
            return;
        }
        QSet<QString> names;
        QSet<QString> ids;
        for (int i = 0; i < m_templates.size(); ++i) {
            auto& tpl = m_templates[i];
            tpl.id = tpl.id.trimmed();
            const auto name = tpl.name.trimmed().toCaseFolded();
            if (name.isEmpty() || names.contains(name) || tpl.id.isEmpty() || ids.contains(tpl.id)) {
                m_list->setCurrentRow(i);
                m_nameEdit->setFocus();
                QMessageBox::warning(this, tr("模板名称无效"), tr("请填写非空且不重复的模板名称。"));
                return;
            }
            if (tpl.userPromptTemplate.trimmed().isEmpty()) {
                m_list->setCurrentRow(i);
                m_userEdit->setFocus();
                QMessageBox::warning(this, tr("用户模板为空"), tr("请填写用户提示词。"));
                return;
            }
            names.insert(name);
            ids.insert(tpl.id);
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);

    connect(m_list, &QListWidget::currentRowChanged, this, &TemplateManagerDialog::onSelectionChanged);
    connect(addBtn, &QPushButton::clicked, this, &TemplateManagerDialog::onAddClicked);
    connect(m_deleteBtn, &QPushButton::clicked, this, &TemplateManagerDialog::onDeleteClicked);
    connect(resetBtn, &QPushButton::clicked, this, &TemplateManagerDialog::onResetDefaultsClicked);
    connect(m_nameEdit, &QLineEdit::textEdited, this, [this](const QString& text) {
        if (m_currentRow >= 0 && m_currentRow < m_templates.size()) {
            m_templates[m_currentRow].name = text;
            if (auto* item = m_list->item(m_currentRow)) item->setText(text);
        }
    });

    reloadList(0);
}

void TemplateManagerDialog::reloadList(int selectRow) {
    m_currentRow = -1;
    m_list->clear();
    for (const auto& t : m_templates) {
        m_list->addItem(t.name);
    }
    if (!m_templates.isEmpty()) {
        const int target = std::clamp(selectRow, 0, static_cast<int>(m_templates.size()) - 1);
        m_list->setCurrentRow(target);
    } else {
        onSelectionChanged(-1);
    }
}

void TemplateManagerDialog::syncCurrentFields() {
    if (m_currentRow >= 0 && m_currentRow < m_templates.size()) {
        const QString trimmedName = m_nameEdit->text().trimmed();
        m_templates[m_currentRow].name = trimmedName;
        if (auto* item = m_list->item(m_currentRow)) item->setText(trimmedName);
        m_templates[m_currentRow].systemPrompt = m_systemEdit->toPlainText();
        m_templates[m_currentRow].userPromptTemplate = m_userEdit->toPlainText();
    }
}

void TemplateManagerDialog::onSelectionChanged(int row) {
    syncCurrentFields();
    m_currentRow = row;
    const bool valid = (row >= 0 && row < m_templates.size());
    m_nameEdit->setEnabled(valid);
    m_systemEdit->setEnabled(valid);
    m_userEdit->setEnabled(valid);
    m_deleteBtn->setEnabled(valid && m_templates.size() > 1 && !hasToolbarAction(m_templates.at(row).id));
    if (!valid) return;

    const auto& t = m_templates[row];
    m_nameEdit->setText(t.name);
    m_systemEdit->setPlainText(t.systemPrompt);
    m_userEdit->setPlainText(t.userPromptTemplate);
}

void TemplateManagerDialog::onAddClicked() {
    syncCurrentFields();
    AiTemplate t;
    do {
        t.id = QStringLiteral("custom_") + QUuid::createUuid().toString(QUuid::Id128);
    } while (std::any_of(m_templates.cbegin(), m_templates.cend(), [&](const auto& item) { return item.id == t.id; }));
    t.name = QStringLiteral("自定义模板");
    t.systemPrompt = QStringLiteral("请按要求处理给定文本。");
    t.userPromptTemplate = QStringLiteral("请处理以下选区：\n{{selection}}");
    t.builtIn = false;
    m_templates.push_back(t);
    reloadList(static_cast<int>(m_templates.size()) - 1);
}

void TemplateManagerDialog::onDeleteClicked() {
    if (m_currentRow < 0 || m_currentRow >= m_templates.size() || m_templates.size() <= 1 ||
        hasToolbarAction(m_templates.at(m_currentRow).id)) return;
    m_templates.removeAt(m_currentRow);
    reloadList(std::max(0, m_currentRow - 1));
}

void TemplateManagerDialog::onResetDefaultsClicked() {
    if (QMessageBox::question(this, tr("恢复预置模板"), tr("将清除自定义模板及预置模板的修改，是否继续？"),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    m_templates = AiTemplateStore::defaultTemplates();
    reloadList(0);
}

} // namespace litetext
