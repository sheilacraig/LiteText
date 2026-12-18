#pragma once

#include "AiTypes.h"

#include <QString>
#include <QVector>

namespace litetext {

class AiTemplateStore {
public:
    static QString templatesFilePath();
    static QVector<AiTemplate> defaultTemplates();
    static QVector<AiTemplate> load(const QString& overridePath = {});
    static bool save(const QVector<AiTemplate>& templates, const QString& overridePath = {});

    // Inspect placeholders present in a template (text placeholders only, no scripts)
    static ExtraFieldFlags detectExtraFields(const AiTemplate& tpl);
};

} // namespace litetext
