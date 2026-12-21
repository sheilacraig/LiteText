#include "DataTools.h"
#include "ui/MainWindow.h"
#include "ai/client/AiService.h"
#include "ai/client/AiRequestSession.h"
#include "core/data/Query.h"
#include "core/document/IEditorView.h"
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
            doc->contentVersion() != version)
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
        auto before = QString::fromUtf8(doc->readRange(range.startByte, range.selectedBytes()));
        if (name == "replace") {
            if (!obj.value("text").isString() || obj.value("text").toString().contains(QChar(0))) {
                warn("缺少有效的替换内容");
                return;
            }
            auto after = obj.value("text").toString();
            if (!review(this, "确认替换", "仅修改当前选区，不保存到磁盘。", "原文\n" + before + "\n\n替换为\n" + after,
                        true))
                return;
            if (current() != doc || !doc->replaceRange(range.startByte, range.endByte, after.toUtf8(), version))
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
            q.mode = name == "find" ? Mode::Extract : Mode::Filter;
            q.pattern = QRegularExpression::escape(needle);
            std::atomic<bool> stop{false};
            auto r = analyze(before, q, stop);
            result = QString("匹配 %1 处\n").arg(r.count) + r.output;
        }
        review(this, "工具结果", "仅本地显示，未回传。", result, false);
    }
    void dispatch() {
        if (running)
            return;
        const auto settings = w->aiSettings();
        if (!settings.enabled || prompt->toPlainText().trimmed().isEmpty()) {
            warn("请启用 AI 并输入问题");
            return;
        }
        auto* view = w->currentView();
        if (!view)
            return;
        auto* doc = view->document();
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
            question += "\n\n选区\n" + QString::fromUtf8(doc->readRange(range.startByte, range.selectedBytes()));
        }
        if (tools->isChecked())
            request.messages.append(ChatMessage{
                "system",
                R"(如需操作当前选区，只输出一个 JSON 对象。允许 {"tool":"selection"}、{"tool":"find","query":"字面文本"}、{"tool":"filter","query":"字面文本"}、{"tool":"replace","text":"完整选区建议"}。工具由用户审阅后在本地执行。)"});
        QString details;
        const int count = dual->isChecked() ? 2 : 1;
        for (int i = 0; i < count; ++i) {
            const auto url = targets[i].endpoint->text().trimmed();
            QUrl parsed(url);
            if (parsed.host().isEmpty() || !parsed.userInfo().isEmpty() || !parsed.fragment().isEmpty() ||
                (parsed.scheme() != "https" && parsed.scheme() != "http") ||
                targets[i].model->text().trimmed().isEmpty()) {
                warn("请输入目标服务完整地址及模型名");
                return;
            }
            details += QString("%1 · %2  %3\n").arg(i ? "B" : "A", targets[i].model->text(), url);
        }
        if (file->isChecked()) {
            std::atomic<bool> stop{false};
            auto source = loadText(path->text(), stop);
            if (!source.error.isEmpty()) {
                warn(source.error);
                return;
            }
            if (!lookup->text().isEmpty()) {
                Query q;
                q.mode = Mode::Filter;
                q.pattern = QRegularExpression::escape(lookup->text());
                source.text = analyze(source.text, q, stop, 0).output;
                if (source.text.isEmpty()) {
                    warn("没有匹配的文件内容");
                    return;
                }
            }
            QString filename = QFileInfo(path->text()).fileName();
            details += "文件 · " + filename + "\n";
            if (attach->isChecked()) {
                request.attachmentName = filename;
                request.attachmentUtf8 = source.text.toUtf8();
            } else
                question += "\n\n文件 " + filename + "\n" + source.text;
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
        if (!w->aiSettings().enabled || ((selection->isChecked() || tools->isChecked()) && !current())) {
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
            request.endpointUrl = target.endpoint->text().trimmed();
            request.model = target.model->text().trimmed();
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
            path->setText(QFileDialog::getOpenFileName(this, "选择文本文件"));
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
