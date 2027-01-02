#include "SearchPanel.h"
#include "LargeFileDialogs.h"
#include <QPointer>
#include "ui/MainWindow.h"
#include <QFileDialog>
#include <QHash>
#include <QLabel>
#include <QRegularExpression>
#include <algorithm>

namespace litetext::data {

void SearchPanel::collectPaged() {
    if (!pagedTruncated && plan.mode != Mode::Regex) {
        const auto bytes = output.toUtf8();
        if (bytes.size() > FileLimits::regularBytes) return status->setText("提取结果超出普通文档容量");
        w->createNewTab("提取结果", bytes, false);
        return;
    }
    auto snap = pagedFile;
    if (!snap) return;
    auto query = plan;
    if (query.mode == Mode::Regex) query.mode = Mode::Extract;
    if (query.mode == Mode::Frequency) {
        w->createNewTab("高频统计（前段）", output.toUtf8(), false);
        return;
    }
    if (stop) return;
    busy(true);
    QPointer<SearchPanel> self(this);
    const QString outPath = QFileDialog::getSaveFileName(this, QStringLiteral("流式导出提取结果"),
                                                        {}, {}, nullptr, QFileDialog::DontConfirmOverwrite);
    if (!self || *stop || outPath.isEmpty() || !largefileui::confirmOutput(w, this, outPath) || !self || *stop) {
        if (self) {
            busy(false);
            updateActions();
        }
        return;
    }
    writing = true;
    protectOutput(outPath);
    status->setText("正在流式导出…");
    auto token = stop;
    auto res = std::make_shared<ExternalOpResult>();
    tasks.submit(
        [snap, query, outPath, token, res] {
            *res = LargeFileOps::filterToFile(*snap, query, outPath, *token);
        },
        [this, res, outPath](bool ok) {
            writing = false;
            busy(false);
            updateActions();
            if (ok && res->ok)
                status->setText(QStringLiteral("已流式导出 %1 条至 %2").arg(res->outputLines).arg(outPath));
            else
                status->setText(res->error.isEmpty() ? QStringLiteral("流式导出取消或失败") : res->error);
        });
}

void SearchPanel::collect() {
    if (!folder && pagedMode) return collectPaged();
    if (!folder && plan.mode != Mode::Regex) {
        const auto bytes = output.toUtf8();
        if (bytes.size() > FileLimits::regularBytes) return status->setText("提取结果超出普通文档容量");
        w->createNewTab("提取结果", bytes, false);
        return;
    }
    auto text = std::make_shared<QByteArray>();
    auto items = files;
    auto query = plan;
    auto input = source;
    bool scan = folder;
    if (query.mode == Mode::Regex)
        query.mode = Mode::Extract;
    auto error = std::make_shared<QString>();
    busy(true);
    auto token = stop;
    tasks.submit(
        [=]() mutable {
            if (scan && query.mode == Mode::Frequency) {
                auto options = QRegularExpression::UseUnicodePropertiesOption | QRegularExpression::MultilineOption;
                if (!query.sensitive)
                    options |= QRegularExpression::CaseInsensitiveOption;
                QRegularExpression re(query.pattern, options);
                if (!re.isValid()) {
                    *error = re.errorString();
                    return;
                }
                QHash<QString, qint64> counts;
                for (const auto& file : items) {
                    if (*token)
                        return;
                    if (!file.error.isEmpty())
                        continue;
                    auto doc = loadText(file.path, *token);
                    if (*token) return;
                    if (!doc.error.isEmpty() || doc.disk != file.disk) {
                        *error = "文件已变化，请重新扫描";
                        return;
                    }
                    auto it = re.globalMatch(doc.text);
                    while (it.hasNext()) {
                        if (*token)
                            return;
                        const auto key = it.next().captured();
                        if (!key.isEmpty()) {
                            ++counts[query.sensitive ? key : key.toCaseFolded()];
                            if (counts.size() > 2'000'000) {
                                *error = "唯一词条超过 200 万上限，请缩小正则范围";
                                return;
                            }
                        }
                    }
                    if (!it.isValid()) {
                        *error = "正则匹配中止，请简化表达式";
                        return;
                    }
                }
                auto keys = counts.keys();
                std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
                    return counts.value(a) == counts.value(b) ? a < b : counts.value(a) > counts.value(b);
                });
                for (const auto& key : keys) {
                    text->append((QString::number(counts.value(key)) + "\t" + key + "\n").toUtf8());
                    if (text->size() > FileLimits::regularBytes) {
                        *error = "提取结果超出普通文档容量";
                        return;
                    }
                }
                return;
            }
            for (const auto& file : items) {
                if (*token) return;
                if (!file.error.isEmpty())
                    continue;
                if (scan) {
                    auto doc = loadText(file.path, *token);
                    if (*token) return;
                    if (!doc.error.isEmpty() || doc.disk != file.disk) {
                        *error = "文件已变化，请重新扫描";
                        return;
                    }
                    input = std::move(doc.text);
                }
                auto r = analyze(input, query, *token, 0);
                if (!r.error.isEmpty()) {
                    *error = r.error;
                    return;
                }
                if (scan && query.mode == Mode::Rules && !r.changed)
                    continue;
                if (!text->isEmpty() && !text->endsWith('\n'))
                    text->append('\n');
                if (scan && query.mode == Mode::Rules)
                    text->append(("=== " + file.path + " ===\n").toUtf8());
                text->append(r.output.toUtf8());
                if (text->size() > FileLimits::regularBytes) {
                    *error = "提取结果超出普通文档容量";
                    return;
                }
            }
        },
        [=, this](bool ok) {
            busy(false);
            updateActions();
            if (ok && error->isEmpty() && !*token)
                w->createNewTab("提取结果", *text, false);
            else
                status->setText(error->isEmpty() ? "提取取消或失败" : *error);
        });
}

} // namespace litetext::data
