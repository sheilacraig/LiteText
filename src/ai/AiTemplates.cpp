#include "AiTemplates.h"
#include "core/storage/AppPaths.h"
#include "core/storage/JsonConfigStore.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

namespace litetext {

QString AiTemplateStore::templatesFilePath() {
    return AppPaths::aiTemplatesFile();
}

QVector<AiTemplate> AiTemplateStore::defaultTemplates() {
    return {
        {
            QStringLiteral("proofread"),
            QStringLiteral("校对"),
            QStringLiteral("你是一位严谨的中文校对助手。请修正错别字、标点错误和明显语病，保留原有注音、例句与格式结构。只输出校对后的正文，不要附加解释。"),
            QStringLiteral("请校对以下内容：\n{{selection}}"),
            true
        },
        {
            QStringLiteral("rewrite"),
            QStringLiteral("改写"),
            QStringLiteral("你是一位文字编辑。请在不改变原意的前提下改写文字，使其更准确、自然、流畅。只输出改写后的正文。"),
            QStringLiteral("请改写以下内容：\n{{selection}}"),
            true
        },
        {
            QStringLiteral("translate"),
            QStringLiteral("翻译"),
            QStringLiteral("你是专业翻译助手。中文请译为地道英文，英文请译为准确中文，保留术语和格式。只输出译文。"),
            QStringLiteral("请翻译以下内容：\n{{selection}}"),
            true
        },
        {
            QStringLiteral("summarize"),
            QStringLiteral("摘要"),
            QStringLiteral("请用简明准确的要点提炼给定文本的核心信息，不要编造未提及的内容。"),
            QStringLiteral("请总结以下内容：\n{{selection}}"),
            true
        },
        {
            QStringLiteral("explain_code"),
            QStringLiteral("解释代码"),
            QStringLiteral("请清晰说明给定代码、SQL、JSON 或日志片段的含义、关键字段与潜在风险。"),
            QStringLiteral("请解释以下内容：\n{{selection}}"),
            true
        },
        {
            QStringLiteral("gen_regex"),
            QStringLiteral("生成正则表达式"),
            QStringLiteral("请根据需求生成可直接使用的正则表达式，并附一两句简要说明。"),
            QStringLiteral("请为以下匹配需求生成正则表达式：\n{{selection}}"),
            true
        }
    };
}

QVector<AiTemplate> AiTemplateStore::load(const QString& overridePath) {
    const QString path = overridePath.isEmpty() ? templatesFilePath() : overridePath;
    const auto maybeArr = JsonConfigStore::readArray(path);
    if (!maybeArr) return defaultTemplates();

    QVector<AiTemplate> list;
    QSet<QString> seenIds;
    for (const QJsonValue& val : *maybeArr) {
        if (!val.isObject()) continue;
        const QJsonObject o = val.toObject();
        AiTemplate t;
        t.id = o.value(QStringLiteral("id")).toString().trimmed();
        t.name = o.value(QStringLiteral("name")).toString().trimmed();
        t.systemPrompt = o.value(QStringLiteral("systemPrompt")).toString();
        t.userPromptTemplate = o.value(QStringLiteral("userPromptTemplate")).toString();
        t.builtIn = o.value(QStringLiteral("builtIn")).toBool(false);
        if (!t.id.isEmpty() && !t.name.isEmpty() && !t.userPromptTemplate.trimmed().isEmpty() &&
            !t.id.contains(QChar::Null) && !t.name.contains(QChar::Null) &&
            !t.systemPrompt.contains(QChar::Null) && !t.userPromptTemplate.contains(QChar::Null) &&
            !seenIds.contains(t.id)) {
            seenIds.insert(t.id);
            list.push_back(t);
        }
    }
    return list.isEmpty() ? defaultTemplates() : list;
}

bool AiTemplateStore::save(const QVector<AiTemplate>& templates, const QString& overridePath) {
    const QString path = overridePath.isEmpty() ? templatesFilePath() : overridePath;

    QJsonArray arr;
    for (const auto& t : templates) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), t.id);
        o.insert(QStringLiteral("name"), t.name);
        o.insert(QStringLiteral("systemPrompt"), t.systemPrompt);
        o.insert(QStringLiteral("userPromptTemplate"), t.userPromptTemplate);
        o.insert(QStringLiteral("builtIn"), t.builtIn);
        arr.append(o);
    }
    return JsonConfigStore::writeArray(path, arr);
}

ExtraFieldFlags AiTemplateStore::detectExtraFields(const AiTemplate& tpl) {
    ExtraFieldFlags flags = ExtraField::None;
    const QString combined = tpl.systemPrompt + QLatin1Char('\n') + tpl.userPromptTemplate;
    if (combined.contains(QStringLiteral("{{current_line}}"))) {
        flags |= ExtraField::CurrentLine;
    }
    if (combined.contains(QStringLiteral("{{filename}}"))) {
        flags |= ExtraField::Filename;
    }
    if (combined.contains(QStringLiteral("{{cursor_context}}"))) {
        flags |= ExtraField::CursorContext;
    }
    return flags;
}

} // namespace litetext
