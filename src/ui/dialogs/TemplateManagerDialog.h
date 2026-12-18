#pragma once

#include "ai/AiTypes.h"

#include <QDialog>
#include <QVector>

class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

namespace litetext {

class TemplateManagerDialog : public QDialog {
    Q_OBJECT
public:
    explicit TemplateManagerDialog(const QVector<AiTemplate>& templates, QWidget* parent = nullptr);

    QVector<AiTemplate> resultTemplates() const { return m_templates; }

private slots:
    void onSelectionChanged(int row);
    void onAddClicked();
    void onDeleteClicked();
    void onResetDefaultsClicked();
    void syncCurrentFields();

private:
    void reloadList(int selectRow = 0);

    QVector<AiTemplate> m_templates;
    int m_currentRow = -1;

    QListWidget* m_list = nullptr;
    QLineEdit* m_nameEdit = nullptr;
    QPlainTextEdit* m_systemEdit = nullptr;
    QPlainTextEdit* m_userEdit = nullptr;
    QPushButton* m_deleteBtn = nullptr;
};

} // namespace litetext
