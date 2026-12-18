#pragma once

#include "ai/AiTypes.h"
#include "core/document/IDocument.h"

#include <QDialog>

class QCheckBox;
class QPlainTextEdit;

namespace litetext {

class RequestPreviewDialog : public QDialog {
    Q_OBJECT
public:
    RequestPreviewDialog(const AiSettings& settings,
                         const AiTemplate& tpl,
                         const IDocument& doc,
                         QWidget* parent = nullptr);

    AiRequestSnapshot confirmedSnapshot() const { return m_snapshot; }
    ExtraFieldFlags authorizedExtras() const { return m_authorizedExtras; }

private slots:
    void rebuildPreview();

private:
    const AiSettings& m_settings;
    const AiTemplate& m_template;
    const IDocument& m_doc;

    ExtraFieldFlags m_requestedExtras = ExtraField::None;
    ExtraFieldFlags m_authorizedExtras = ExtraField::None;
    AiRequestSnapshot m_snapshot;

    QCheckBox* m_currentLineCheck = nullptr;
    QCheckBox* m_filenameCheck = nullptr;
    QCheckBox* m_cursorContextCheck = nullptr;
    QPlainTextEdit* m_previewEdit = nullptr;
};

} // namespace litetext
