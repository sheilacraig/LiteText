#include "DataTools.h"
#include "ui/MainWindow.h"
#include "app/AiController.h"
#include "ai/client/AiService.h"
#include "ai/AiSettings.h"
#include "ai/client/AiRequestSession.h"
#include "core/async/SerialTaskQueue.h"
#include "core/data/Query.h"
#include "core/document/EolStyle.h"
#include "core/document/FileMetadata.h"
#include "core/document/IEditorView.h"
#include <algorithm>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include "TaskProgress.h"
#include <QPushButton>
#include <QPointer>
#include <QTextCursor>

namespace litetext::data {
namespace {
bool review(QWidget* parent, const QString& title, const QString& label, const QString& text, bool confirm) {
    QDialog d(parent);
    d.setWindowTitle(title);
    d.resize(710, 510);
    QVBoxLayout box(&d);
    QLabel hint;
    hint.setTextFormat(Qt::PlainText);
    hint.setWordWrap(true);
    hint.setText(label);
    QPlainTextEdit preview;
    preview.setPlainText(text);
    preview.setReadOnly(true);
    box.addWidget(&hint);
    box.addWidget(&preview);
    QDialogButtonBox actions(confirm ? QDialogButtonBox::Ok | QDialogButtonBox::Cancel : QDialogButtonBox::Close);
    if (confirm) {
        actions.button(QDialogButtonBox::Ok)->setText("确认");
        actions.button(QDialogButtonBox::Cancel)->setDefault(true);
    }
    QObject::connect(&actions, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(&actions, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    box.addWidget(&actions);
    return d.exec() == QDialog::Accepted;
}
struct Target {
    QLineEdit* endpoint = new QLineEdit;
    QLineEdit* model = new QLineEdit;
    QPlainTextEdit* response = new QPlainTextEdit;
    QPushButton* tool = new QPushButton("审阅工具请求");
    QPointer<AiRequestSession> session;
};
class Assistant final : public QDialog {
    MainWindow* w;
    Target targets[2];
    QCheckBox* dual = new QCheckBox("同时发送到 B");
    QCheckBox* selection = new QCheckBox("附带当前选区");
    QCheckBox* file = new QCheckBox("授权发送文件内容");
    QCheckBox* attach = new QCheckBox("作为文件附件");
    QCheckBox* online = new QCheckBox("授权联网搜索");
    QCheckBox* tools = new QCheckBox("允许提出工具请求");
    QLineEdit* path = new QLineEdit;
    QLineEdit* lookup = new QLineEdit;
    QPlainTextEdit* prompt = new QPlainTextEdit;
    QPushButton* send = new QPushButton("预览并发送");
    QPushButton* cancel = new QPushButton("停止");
    uint64_t docId = 0, version = 0;
    SelectionRange range;
    int running = 0;
    void warn(QString message) { QMessageBox::warning(this, "AI", message); }
    void stopAll() {
        for (auto& target : targets)
            if (target.session)
                target.session->cancel();
    }
    IDocument* current() {
        auto* view = w->currentView();
        auto* doc = view ? view->document() : nullptr;
        if (!doc || doc->isPaged() || doc->isApplyingReplacement() || doc->docId() != docId ||
            doc->contentVersion() != version || !doc->hasSingleLinearSelection())
            return nullptr;
        auto sel = doc->selection();
        return sel.startByte == range.startByte && sel.endByte == range.endByte ? doc : nullptr;
    }
    void toolRequest(Target& target) {
        auto* doc = current();
        if (!doc) {
            warn("文档或选区已变化，工具请求已失效");
            return;
        }
        auto obj = QJsonDocument::fromJson(target.response->toPlainText().toUtf8()).object();
        auto name = obj.value("tool").toString();
        if (name != "selection" && name != "find" && name != "filter" && name != "replace") {
            warn("仅接受选区读取、查找、筛选和替换请求");
            return;
        }
        if (range.isEmpty()) {
            warn("请在打开窗口前选定工具可访问的文本");
            return;
        }
        if (range.selectedBytes() > AiRequestSnapshot::maxSelectionBytes)
            return warn("请将选区缩小到 4 MiB 以内。");
        auto before = QString::fromUtf8(doc->readRange(range.startByte, range.selectedBytes()));
        if (name == "replace") {
            if (doc->isReadOnly()) {
                warn("当前文档为只读，无法替换选区");
                return;
            }
            if (!obj.value("text").isString() || obj.value("text").toString().contains(QChar(0))) {
                warn("缺少有效的替换内容");
                return;
            }
            const auto after = obj.value("text").toString();
            const QByteArray normalized = normalizeEolUtf8(after, doc->encoding().eol);
            if (doc->byteLength() - range.selectedBytes() + normalized.size() > FileLimits::regularBytes) {
                warn("替换后文档大小超过常规编辑上限");
                return;
            }
            if (!review(this, "确认替换", "仅修改当前选区，不保存到磁盘。", "原文\n" + before + "\n\n替换为\n" + after,
                        true))
                return;
            if (current() != doc || doc->isReadOnly() ||
                doc->byteLength() - range.selectedBytes() + normalized.size() > FileLimits::regularBytes ||
                !doc->replaceRange(range.startByte, range.endByte, normalized, version))
                warn("文档状态已变化，未应用");
            else
                accept();
            return;
        }
        // 模型只提交请求，查找使用字面量，结果仅展示在本地，绝不自动发回服务。
        QString result = before;
        if (name != "selection") {
            auto needle = obj.value("query").toString();
            if (needle.isEmpty()) {
                warn("查找内容为空");
                return;
            }
            Query q;
            q.mode = name == "find" ? Mode::Regex : Mode::Filter;
            q.pattern = QRegularExpression::escape(needle);
            auto stop = std::make_shared<std::atomic<bool>>(false);
            auto response = std::make_shared<Result>();
            TaskProgress progress("正在查询选区…", 0, this, *stop);
            SerialTaskQueue worker;
            worker.submit([=] { *response = analyze(before, q, *stop, 200); }, [&](bool ok) {
                if (!ok) response->error = "选区查询失败";
                progress.complete();
            });
            if (!progress.waitForTask()) return;
            if (current() != doc) return warn("文档或选区已变化，查询结果已失效");
            const auto& r = *response;
            if (!r.error.isEmpty()) {
                warn(r.error);
                return;
            }
            if (name == "find") {
                QStringList lines;
                constexpr int kMaxPreviewHits = 200;
                constexpr qsizetype kContextRadius = 256;
                constexpr qsizetype kMaxSnippetChars = 256;
                constexpr qsizetype kLeadChars = 80;
                int shown = 0;
                for (const auto& hit : r.hits) {
                    if (shown >= kMaxPreviewHits) break;
                    const qsizetype minStart = std::max<qsizetype>(0, hit.pos - kContextRadius);
                    qsizetype lineStart = hit.pos;
                    while (lineStart > minStart && before[lineStart - 1] != '\n' && before[lineStart - 1] != '\r')
                        --lineStart;
                    const qsizetype maxEnd = std::min<qsizetype>(before.size(), hit.pos + hit.len + kContextRadius);
                    qsizetype lineEnd = hit.pos + hit.len;
                    while (lineEnd < maxEnd && before[lineEnd] != '\n' && before[lineEnd] != '\r')
                        ++lineEnd;
                    qsizetype snippetStart = lineStart;
                    if (lineEnd - lineStart > kMaxSnippetChars) {
                        snippetStart = std::max(lineStart, hit.pos - kLeadChars);
                        snippetStart = std::min(snippetStart, lineEnd - kMaxSnippetChars);
                    }
                    qsizetype snippetEnd = std::min(lineEnd, snippetStart + kMaxSnippetChars);
                    if (snippetStart > 0 && snippetStart < snippetEnd && before[snippetStart].isLowSurrogate())
                        ++snippetStart;
                    if (snippetEnd > snippetStart && snippetEnd < before.size() && before[snippetEnd - 1].isHighSurrogate())
                        --snippetEnd;
                    QString snippet = QStringView(before).sliced(snippetStart, snippetEnd - snippetStart).toString();
                    if (snippetStart > 0 && before[snippetStart - 1] != '\n' && before[snippetStart - 1] != '\r')
                        snippet.prepend(QStringLiteral("…"));
                    if (snippetEnd < before.size() && before[snippetEnd] != '\n' && before[snippetEnd] != '\r')
                        snippet.append(QStringLiteral("…"));
                    lines << QString("第 %1 行 · %2").arg(hit.line).arg(snippet);
                    ++shown;
                }
                if (r.count > shown)
                    lines << QString("…（共 %1 处，仅展示前 %2 处）").arg(r.count).arg(shown);
                result = QString("匹配 %1 处\n").arg(r.count) + lines.join('\n');
            } else {
                result = QString("匹配 %1 处\n").arg(r.count) + r.output;
            }
        }
        review(this, "工具结果", "仅本地显示，未回传。", result, false);
    }
    void dispatch() {
        if (running)
            return;
        const auto settings = w->aiSettings();
        const auto revision = w->aiController()->settingsRevision();
        if (!settings.enabled || prompt->toPlainText().trimmed().isEmpty()) {
            warn("请启用 AI 并输入问题");
            return;
        }
        auto* view = w->currentView();
        if (!view)
            return;
        auto* doc = view->document();
        if (!doc) return warn("没有可用文档");
        if ((selection->isChecked() || tools->isChecked()) && (doc->isPaged() || doc->isApplyingReplacement())) {
            warn("分页大文件或正在替换的文档暂不支持选区与工具操作");
            return;
        }
        if ((selection->isChecked() || tools->isChecked()) && !doc->hasSingleLinearSelection()) {
            warn("暂不支持多选区或列选区，请改用单段连续选区");
            return;
        }
        docId = doc->docId();
        version = doc->contentVersion();
        range = doc->selection();
        AiRequestSnapshot request;
        request.webSearch = online->isChecked();
        QString question = prompt->toPlainText();
        if (selection->isChecked()) {
            if (range.isEmpty()) {
                warn("没有选中文本");
                return;
            }
            if (range.selectedBytes() > AiRequestSnapshot::maxSelectionBytes)
                return warn("请将选区缩小到 4 MiB 以内。");
            question += "\n\n选区\n" + QString::fromUtf8(doc->readRange(range.startByte, range.selectedBytes()));
        }
        if (tools->isChecked())
            request.messages.append(ChatMessage{
                "system",
                R"(如需操作当前选区，只输出一个 JSON 对象。允许 {"tool":"selection"}、{"tool":"find","query":"字面文本"}、{"tool":"filter","query":"字面文本"}、{"tool":"replace","text":"完整选区建议"}。工具由用户审阅后在本地执行。)"});
        QString details;
        const int count = dual->isChecked() ? 2 : 1;
        QString urls[2], models[2];
        for (int i = 0; i < count; ++i) {
            const auto url = targets[i].endpoint->text().trimmed();
            const auto modelName = targets[i].model->text().trimmed();
            if (AiSettings::normalizeEndpointKey(url).isEmpty() || modelName.isEmpty()) {
                warn("请输入目标服务完整地址及模型名");
                return;
            }
            urls[i] = url;
            models[i] = modelName;
            details += QString("%1 · %2  %3\n").arg(i ? "B" : "A", modelName, url);
            if (usesRemoteHttp(url)) details += "该服务使用 HTTP，密钥与正文会明文传输。\n";
        }
        if (file->isChecked()) {
            const auto filePath = path->text().trimmed();
            if (filePath.isEmpty()) {
                warn("请先选择要发送的文件");
                return;
            }
            const auto filterNeedle = lookup->text();
            constexpr auto kMaxAiFileBytes = AiRequestSnapshot::maxSelectionBytes;
            if (filterNeedle.isEmpty()) {
                const QFileInfo fi(filePath);
                if (fi.exists() && fi.size() > kMaxAiFileBytes) {
                    warn("待发送文件超过 4 MiB，请先填写本地检索词缩小范围");
                    return;
                }
            }
            auto loaded = std::make_shared<Source>();
            auto stop = std::make_shared<std::atomic<bool>>(false);
            TaskProgress progress("正在读取文件…", 0, this, *stop);
            SerialTaskQueue loader;
            loader.submit(
                [=] {
                    *loaded = filterNeedle.isEmpty() ? loadText(filePath, *stop)
                        : loadMatchingLines(filePath, filterNeedle, kMaxAiFileBytes, *stop);
                },
                [&](bool ok) {
                    if (!ok && loaded->error.isEmpty())
                        loaded->error = "读取文件失败";
                    progress.complete();
                });
            if (!progress.waitForTask()) {
                *stop = true;
                return;
            }
            if (!loaded->error.isEmpty()) {
                warn(loaded->error);
                return;
            }
            const auto utf8 = loaded->text.toUtf8();
            if (utf8.size() > kMaxAiFileBytes) {
                warn("待发送文件内容超过 4 MiB，请先用本地检索词缩小范围");
                return;
            }
            QString filename = QFileInfo(filePath).fileName();
            details += "文件 · " + filename + "\n";
            if (attach->isChecked()) {
                request.attachmentName = filename;
                request.attachmentUtf8 = utf8;
            } else
                question += "\n\n文件 " + filename + "\n" + loaded->text;
        }
        request.messages.append(ChatMessage{"user", question});
        QString body;
        for (auto& msg : request.messages)
            body += msg.role + "\n" + msg.content + "\n\n";
        if (!request.attachmentName.isEmpty())
            body += "UTF-8 附件 · " + request.attachmentName + "\n" + QString::fromUtf8(request.attachmentUtf8);
        details += request.webSearch ? "已请求联网搜索，内容可能发送给搜索服务。" : "未请求联网搜索。";
        details += "各目标可能分别计费。联网和附件需要服务支持，失败不会切换服务。";
        if (!review(this, "核对发送内容", details, body, true))
            return;
        if (!w->aiSettings().enabled || revision != w->aiController()->settingsRevision() ||
            ((selection->isChecked() || tools->isChecked()) && !current())) {
            warn("授权范围或文档已变化");
            return;
        }
        running = count;
        send->setEnabled(false);
        cancel->setEnabled(true);
        for (auto& t : targets) {
            t.endpoint->setEnabled(false);
            t.model->setEnabled(false);
            t.tool->setEnabled(false);
            t.response->clear();
        }
        const bool allowed = tools->isChecked();
        for (int i = 0; i < count; ++i) {
            auto& target = targets[i];
            request.endpointUrl = urls[i];
            request.model = models[i];
            AiSettings config = settings;
            config.apiKey = settings.apiKeyForEndpoint(request.endpointUrl);
            config.apiKeyBoundEndpoint = AiSettings::normalizeEndpointKey(request.endpointUrl);
            config.endpointUrl = request.endpointUrl;
            config.model = request.model;
            auto* session = w->ensureAiService()->createSession(request, config, true, this);
            target.session = session;
            connect(session, &AiRequestSession::deltaReceived, this, [&target](auto, const QString& part) {
                target.response->moveCursor(QTextCursor::End);
                target.response->insertPlainText(part);
            });
            connect(session, &AiRequestSession::finished, this, [&target, allowed](auto, const QString& full) {
                target.response->setPlainText(full);
                target.tool->setEnabled(allowed);
            });
            connect(
                session, &AiRequestSession::failed, this,
                [&target](auto, auto, const QString& error, const QString&) { target.response->setPlainText(error); });
            connect(session, &AiRequestSession::cancelled, this,
                    [&target](auto) { target.response->setPlainText("已停止"); });
            connect(session, &AiRequestSession::completed, this, [this, session] {
                session->deleteLater();
                if (!--running) {
                    for (auto& t : targets) {
                        t.endpoint->setEnabled(true);
                        t.model->setEnabled(true);
                    }
                    send->setEnabled(true);
                    cancel->setEnabled(false);
                }
            });
            session->start();
        }
        for (auto* box : {file, selection, online, tools, attach, dual})
            box->setChecked(false);
    }

  public:
    Assistant(MainWindow* host) : QDialog(host), w(host) {
        resize(980, 640);
        setWindowTitle("AI · 模型对比、检索与工具");
        auto* layout = new QVBoxLayout(this);
        auto* columns = new QHBoxLayout;
        int i = 0;
        for (auto& target : targets) {
            target.endpoint->setText(w->aiSettings().endpointUrl);
            if (!i)
                target.model->setText(w->aiSettings().model);
            target.model->setPlaceholderText("输入模型名");
            target.response->setReadOnly(true);
            auto* column = new QVBoxLayout;
            auto* settings = new QFormLayout;
            settings->addRow(i ? "服务 B" : "服务 A", target.endpoint);
            settings->addRow("模型", target.model);
            column->addLayout(settings);
            column->addWidget(target.response);
            column->addWidget(target.tool);
            columns->addLayout(column);
            target.tool->setEnabled(false);
            connect(target.tool, &QPushButton::clicked, this, [this, &target] { toolRequest(target); });
            auto reset = [this, &target] {
                target.tool->setEnabled(false);
                target.response->clear();
                for (auto* c : {file, selection, online, tools, attach, dual})
                    c->setChecked(false);
            };
            connect(target.endpoint, &QLineEdit::textChanged, this, reset);
            connect(target.model, &QLineEdit::textChanged, this, reset);
            ++i;
        }
        layout->addLayout(columns, 1);
        auto* pathRow = new QHBoxLayout;
        auto* browse = new QPushButton("选择文件…");
        path->setReadOnly(true);
        lookup->setPlaceholderText("本地检索词，留空为全文");
        pathRow->addWidget(browse);
        pathRow->addWidget(path, 1);
        pathRow->addWidget(lookup);
        pathRow->addWidget(attach);
        layout->addLayout(pathRow);
        connect(browse, &QPushButton::clicked, this, [this] {
            const auto selectedPath = QFileDialog::getOpenFileName(this, "选择文本文件");
            if (selectedPath.isEmpty()) return;
            path->setText(selectedPath);
            file->setChecked(false);
        });
        auto* options = new QHBoxLayout;
        for (auto* c : {dual, selection, file, online, tools})
            options->addWidget(c);
        layout->addLayout(options);
        prompt->setPlaceholderText("问题或处理要求，文件与联网分别授权，仅本次有效");
        prompt->setMaximumHeight(95);
        layout->addWidget(prompt);
        auto* buttons = new QHBoxLayout;
        buttons->addStretch();
        buttons->addWidget(cancel);
        buttons->addWidget(send);
        layout->addLayout(buttons);
        cancel->setEnabled(false);
        connect(send, &QPushButton::clicked, this, &Assistant::dispatch);
        connect(cancel, &QPushButton::clicked, this, &Assistant::stopAll);
    }
    ~Assistant() override { stopAll(); }
};
} // namespace
void showAssistant(MainWindow* w) {
    if (!w->aiSettings().enabled) {
        QMessageBox::information(w, "AI", "请先在设置中启用 AI。");
        return;
    }
    Assistant dialog(w);
    dialog.exec();
}
} // namespace litetext::data
