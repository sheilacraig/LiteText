#include "DataTools.h"
#include "core/data/Query.h"
#include "core/async/SerialTaskQueue.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/document/IEditorView.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaDocument.h"
#include "ui/editor/ScintillaEditorView.h"
#include "app/DocumentManager.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDockWidget>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QTimer>
#include <QHash>
#include <algorithm>
#include <mutex>
#include <optional>

namespace litetext::data {
namespace {
using Cancel = std::shared_ptr<std::atomic<bool>>;
struct Inbox {
    std::mutex mutex;
    QVector<FilePreview> pending;
    std::optional<Hit> first;
    void post(FilePreview file) {
        std::lock_guard lock(mutex);
        pending.append(std::move(file));
    }
};
struct Change {
    int index;
    FilePreview file;
    QSet<int> skip;
    QString status;
};
class SearchPanel final : public QDockWidget {
    MainWindow* w;
    QWidget* pane = new QWidget(this);
    QWidget* conditions = new QWidget(pane);
    QComboBox* mode = new QComboBox;
    QComboBox* scope = new QComboBox;
    QComboBox* encoding = new QComboBox;
    QLineEdit* directory = new QLineEdit;
    QLineEdit* mask = new QLineEdit("*.txt;*.csv;*.tsv;*.md;*.json;*.xml");
    QLineEdit* omit = new QLineEdit("*.bak;*~;*.tmp");
    QPlainTextEdit* pattern = new QPlainTextEdit;
    QLineEdit* replace = new QLineEdit;
    QCheckBox* sensitive = new QCheckBox("区分大小写");
    QCheckBox* invert = new QCheckBox("反向");
    QCheckBox* any = new QCheckBox("组内 OR");
    QSpinBox* distance = new QSpinBox;
    QTreeWidget* list = new QTreeWidget;
    QLabel* status = new QLabel;
    QPushButton* preview = new QPushButton("查找并预览");
    QPushButton* apply = new QPushButton("应用勾选");
    QPushButton* extract = new QPushButton("提取到新标签");
    QPushButton* cancel = new QPushButton("停止");
    SerialTaskQueue tasks;
    QTimer tick;
    Cancel stop;
    std::shared_ptr<Inbox> inbox;
    QVector<FilePreview> files;
    Query plan;
    uint64_t docId = 0, version = 0;
    qint64 start = 0, length = 0, hitCount = 0;
    QString source, output;
    QVector<Edit> edits;
    QVector<LargeHit> pagedHits;
    std::shared_ptr<const PagedFile> pagedFile;
    QMetaObject::Connection locateConn;
    bool pagedMode = false;
    bool pagedTruncated = false;
    bool folder = false;
    bool writing = false;
    int failures = 0;
    void updateActions() {
        const bool idle = !stop;
        apply->setEnabled(idle && std::any_of(files.cbegin(), files.cend(), [](const auto& f) { return f.changed; }));
        extract->setEnabled(idle && !files.isEmpty() && (!failures || folder) && plan.mode != Mode::Convert);
    }
    void busy(bool active) {
        conditions->setEnabled(!active);
        preview->setEnabled(!active);
        cancel->setEnabled(active);
        apply->setEnabled(false);
        extract->setEnabled(false);
        if (active)
            stop = std::make_shared<std::atomic<bool>>(false);
        else
            stop.reset();
    }
    void invalidate() {
        if (stop)
            return;
        QObject::disconnect(locateConn);
        apply->setEnabled(false);
        extract->setEnabled(false);
        list->clear();
        files.clear();
        source.clear();
        output.clear();
        edits.clear();
        pagedHits.clear();
        pagedFile.reset();
        pagedMode = false;
        pagedTruncated = false;
        status->clear();
    }
    void drain() {
        QVector<FilePreview> batch;
        std::optional<Hit> first;
        {
            std::lock_guard lock(inbox->mutex);
            batch.swap(inbox->pending);
            first.swap(inbox->first);
        }
        if (batch.isEmpty()) {
            if (first) {
                auto* item = new QTreeWidgetItem(list);
                item->setText(0, QString("第 %1 行 · 扫描中").arg(first->line));
                item->setText(2, first->before);
                item->setText(3, first->after);
            }
            return;
        }
        if (!folder)
            list->clear();
        for (auto& file : batch) {
            auto* parent = new QTreeWidgetItem(list);
            parent->setText(0, file.path);
            parent->setToolTip(0, file.path);
            parent->setText(1, QString::number(file.count));
            parent->setText(2, file.encoding);
            parent->setText(3, file.error.isEmpty() ? (plan.mode == Mode::Convert ? plan.encoding
                                                       : file.changed             ? "可替换"
                                                                                  : "仅查看")
                                                    : file.error);
            hitCount += file.count;
            failures += !file.error.isEmpty();
            const bool complete = file.hits.size() == file.count;
            const bool choices = !pagedMode && plan.mode == Mode::Regex && complete && file.changed;
            if (file.changed && file.error.isEmpty()) {
                parent->setCheckState(0, Qt::Unchecked);
                if (choices)
                    parent->setFlags(parent->flags() | Qt::ItemIsAutoTristate);
            }
            for (auto& hit : file.hits) {
                auto* item = new QTreeWidgetItem(parent);
                item->setText(0, QString("第 %1 行").arg(hit.line));
                item->setText(2, hit.before);
                item->setText(3, hit.after);
                if (choices)
                    item->setCheckState(0, Qt::Unchecked);
            }
            if (!complete && plan.mode != Mode::Convert && plan.mode != Mode::Frequency)
                parent->setText(3, QString("仅展示前 %1 条，勾选将应用整份文件").arg(file.hits.size()));
            if (files.isEmpty())
                parent->setExpanded(true);
            files.append(std::move(file));
        }
        status->setText(QString("%1 个结果 · %2 处 · %3 个错误").arg(files.size()).arg(hitCount).arg(failures));
    }
    void run() {
        if (stop)
            return;
        invalidate();
        hitCount = 0;
        failures = 0;
        plan = {Mode(mode->currentIndex()), pattern->toPlainText(), replace->text(),  encoding->currentText(),
                sensitive->isChecked(),     invert->isChecked(),    any->isChecked(), distance->value()};
        folder = scope->currentIndex() == 2;
        if (plan.mode != Mode::Convert && plan.pattern.isEmpty()) {
            status->setText("请输入条件");
            return;
        }
        if (plan.mode == Mode::Convert && !folder) {
            status->setText("批量转换请先选择目录");
            return;
        }
        const auto root = directory->text().trimmed();
        if (folder && !QFileInfo(root).isDir()) {
            status->setText("请选择有效目录");
            return;
        }
        auto bytes = std::make_shared<QByteArray>();
        std::shared_ptr<const PagedFile> pagedSnap;
        QString pagedTitle;
        if (!folder) {
            auto* view = w->currentView();
            if (!view)
                return;
            auto* doc = view->document();
            if (doc->isApplyingReplacement()) {
                status->setText("请等待当前替换结束");
                return;
            }
            auto sel = doc->selection();
            bool selected = scope->currentIndex() == 1;
            if (selected && sel.isEmpty()) {
                status->setText("请先选择文本");
                return;
            }
            if (doc->isPaged() && !selected) {
                if (plan.mode != Mode::Regex && plan.mode != Mode::Filter &&
                    plan.mode != Mode::Extract && plan.mode != Mode::Frequency) {
                    status->setText("大文件整文件扫描支持正则查找替换、高级筛选、高频串提取与全部提取；其他模式请先选中片段");
                    return;
                }
                pagedSnap = doc->pagedSnapshot();
                if (!pagedSnap) {
                    status->setText("无法读取大文件快照");
                    return;
                }
                pagedMode = true;
                pagedFile = pagedSnap;
                pagedTitle = doc->displayName() + QStringLiteral("（大文件全文）");
                docId = doc->docId();
                version = doc->contentVersion();
            } else {
                start = selected ? sel.startByte : 0;
                length = selected ? sel.selectedBytes() : doc->byteLength();
                docId = doc->docId();
                version = doc->contentVersion();
                *bytes = doc->readRange(start, length);
            }
        }
        busy(true);
        status->setText("扫描中…");
        inbox = std::make_shared<Inbox>();
        auto box = inbox;
        auto token = stop;
        auto q = plan;
        auto text = std::make_shared<QString>();
        auto out = std::make_shared<QString>();
        auto changes = std::make_shared<RegexPreview>();
        auto largeRes = std::make_shared<LargeQueryResult>();
        auto splitMasks = [](const QString& text) {
            QStringList out;
            for (const auto& part : text.split(';', Qt::SkipEmptyParts))
                if (const auto item = part.trimmed(); !item.isEmpty())
                    out << item;
            return out;
        };
        auto masks = splitMasks(mask->text()), exclusions = splitMasks(omit->text());
        bool scan = folder;
        const bool isPagedRun = bool(pagedSnap);
        tick.start(scan || isPagedRun ? 40 : 8);
        tasks.submit(
            [=] {
                if (scan)
                    scanDirectory(root, masks, exclusions, q, *token,
                                  [box](FilePreview f) { box->post(std::move(f)); });
                else if (isPagedRun) {
                    *largeRes = LargeFileOps::queryPaged(
                        *pagedSnap, q, *token, 5000, FileLimits::regularBytes,
                        [box](const LargeHit& h) {
                            std::lock_guard lock(box->mutex);
                            box->first = Hit{0, 0, int(std::min<qint64>(h.line, INT_MAX)), h.before, h.after};
                        });
                    QVector<Hit> previewHits;
                    previewHits.reserve(largeRes->hits.size());
                    for (const auto& h : largeRes->hits)
                        previewHits.append({0, 0, int(std::min<qint64>(h.line, INT_MAX)), h.before, h.after});
                    *out = QString::fromUtf8(largeRes->extracted);
                    box->post({pagedTitle, largeRes->error, QStringLiteral("UTF-8"), {},
                               std::move(previewHits), largeRes->count,
                               q.mode == Mode::Regex && largeRes->changed && largeRes->error.isEmpty()});
                } else {
                    *text = QString::fromUtf8(*bytes);
                    bytes->clear();
                    changes->first = [box](Hit h) {
                        std::lock_guard lock(box->mutex);
                        box->first = std::move(h);
                    };
                    auto r = analyze(*text, q, *token, 5000, {}, changes.get());
                    *out = std::move(r.output);
                    box->post(
                        {"当前范围", r.error, "UTF-8", {}, std::move(r.hits), r.count, r.changed && r.error.isEmpty()});
                }
            },
            [=, this](bool ok) {
                tick.stop();
                drain();
                busy(false);
                if (!ok || *token) {
                    status->setText(*token ? "扫描已取消" : "读取失败");
                    return;
                }
                source = std::move(*text);
                output = std::move(*out);
                edits = std::move(changes->edits);
                if (isPagedRun) {
                    pagedHits = std::move(largeRes->hits);
                    pagedTruncated = largeRes->truncated;
                }
                updateActions();
                if (!folder && files.size() == 1 && files.first().changed)
                    list->topLevelItem(0)->setCheckState(0, Qt::Checked);
                if (!folder && failures)
                    status->setText(files.first().error);
                else if (isPagedRun && pagedTruncated)
                    status->setText(status->text() + QStringLiteral("（提取预览已达上限，点击提取可流式导出到文件）"));
            });
    }
    void applySelected() {
        auto jobs = std::make_shared<QVector<Change>>();
        for (int i = 0; i < files.size(); ++i) {
            auto* item = list->topLevelItem(i);
            if (!files[i].changed || item->checkState(0) == Qt::Unchecked)
                continue;
            Change job{i, files[i], {}, {}};
            if (item->checkState(0) == Qt::PartiallyChecked)
                for (int j = 0; j < item->childCount(); ++j)
                    if (item->child(j)->checkState(0) != Qt::Checked)
                        job.skip.insert(j);
            jobs->append(std::move(job));
        }
        if (jobs->isEmpty()) {
            status->setText("请先勾选要应用的变更");
            return;
        }
        if (!folder && pagedMode) {
            auto* view = w->currentScintillaView();
            auto doc = view ? view->scintillaDocument() : std::shared_ptr<ScintillaDocument>{};
            if (!doc || !doc->isPaged() || doc->docId() != docId || doc->contentVersion() != version ||
                doc->isReadOnly() || doc->isApplyingReplacement()) {
                status->setText("文档已切换、改变或只读，请重新预览");
                return;
            }
            auto snap = doc->pagedSnapshot();
            if (!snap) return;
            busy(true);
            status->setText("正在执行大文件全文正则替换…");
            auto token = stop;
            auto q = plan;
            auto res = std::make_shared<LargeReplaceResult>();
            const auto expectedId = docId;
            const auto expectedVer = version;
            tasks.submit(
                [snap, q, token, res] {
                    *res = LargeFileOps::replaceAll(*snap, q.pattern, q.replacement, true, q.sensitive, {}, *token);
                },
                [this, snap, q, token, res, expectedId, expectedVer](bool ok) {
                    busy(false);
                    if (!ok || *token) {
                        status->setText(*token ? "已取消替换，原文未修改" : "大文件替换失败");
                        updateActions();
                        return;
                    }
                    if (!res->error.isEmpty()) {
                        if (res->exceededInMemoryLimit &&
                            QMessageBox::question(this, QStringLiteral("大文件流式导出替换"),
                                                  res->error + QStringLiteral("\n\n是否选择新文件执行流式替换并导出？"),
                                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
                            const auto outPath = QFileDialog::getSaveFileName(this, QStringLiteral("流式替换导出到文件"));
                            if (!outPath.isEmpty()) {
                                writing = true;
                                busy(true);
                                status->setText("正在流式替换并导出…");
                                auto exportToken = stop;
                                auto exportRes = std::make_shared<LargeReplaceResult>();
                                tasks.submit(
                                    [snap, q, outPath, exportToken, exportRes] {
                                        *exportRes = LargeFileOps::replaceAll(
                                            *snap, q.pattern, q.replacement, true, q.sensitive, outPath, *exportToken);
                                    },
                                    [this, exportToken, exportRes, outPath](bool exportOk) {
                                        writing = false;
                                        busy(false);
                                        updateActions();
                                        if (exportOk && !*exportToken && exportRes->error.isEmpty())
                                            status->setText(QStringLiteral("已流式替换 %1 处并导出至 %2")
                                                                .arg(exportRes->replacedCount)
                                                                .arg(outPath));
                                        else
                                            status->setText(exportRes->error.isEmpty() ? QStringLiteral("流式导出取消或失败")
                                                                                       : exportRes->error);
                                    });
                                return;
                            }
                        }
                        status->setText(res->error);
                        updateActions();
                        return;
                    }
                    auto* curView = w->currentScintillaView();
                    auto curDoc = curView ? curView->scintillaDocument() : std::shared_ptr<ScintillaDocument>{};
                    if (!curDoc || curDoc->docId() != expectedId || curDoc->contentVersion() != expectedVer ||
                        curDoc->isReadOnly()) {
                        status->setText("文档已切换或变化，未应用替换");
                        updateActions();
                        return;
                    }
                    if (res->replacedCount == 0) {
                        status->setText("全文无匹配项");
                        updateActions();
                        return;
                    }
                    if (!curDoc->applyPagedFileEdit(std::move(res->patched))) {
                        status->setText("应用替换失败，请检查源文件状态");
                        updateActions();
                        return;
                    }
                    invalidate();
                    status->setText(QStringLiteral("已全文替换 %1 处，可按 Ctrl+Z 一步撤销").arg(res->replacedCount));
                });
            return;
        }
        if (!folder) {
            auto* view = w->currentView();
            auto* doc = view ? view->document() : nullptr;
            if (!doc || doc->docId() != docId || doc->contentVersion() != version || doc->isReadOnly() ||
                doc->isApplyingReplacement()) {
                status->setText("文档已切换、改变或只读，请重新预览");
                return;
            }
            if (!edits.isEmpty()) {
                const auto& skip = jobs->first().skip;
                qint64 size = length;
                for (int i = 0; i < edits.size(); ++i)
                    if (!skip.contains(i))
                        size += edits[i].bytes.size() - (edits[i].end - edits[i].start);
                if (!size && QMessageBox::question(this, "确认清空", "结果为空，确认删除当前范围的全部内容？") !=
                                 QMessageBox::Yes)
                    return;
                if (w->currentView() != view || view->document()->docId() != docId)
                    return;
                auto* search = view->searchableDocument();
                if (!search || !search->beginReplacement(version)) {
                    status->setText("未能开始替换");
                    return;
                }
                bool ok = true;
                for (int i = int(edits.size()) - 1; i >= 0 && ok; --i) {
                    const auto& e = edits[i];
                    if (!skip.contains(i))
                        ok = search->applyReplacementBlock(start + e.start, start + e.end, e.bytes);
                }
                search->finishReplacement(ok, {scope->currentIndex() == 1, start, start + size});
                invalidate();
                status->setText(ok ? "已应用，可一步撤销" : "替换失败，已回滚");
                return;
            }
            QString updated = output;
            if (!jobs->first().skip.isEmpty()) {
                std::atomic<bool> flag{false};
                auto subset = analyze(source, plan, flag, 0, jobs->first().skip);
                if (!subset.error.isEmpty()) {
                    status->setText(subset.error);
                    return;
                }
                updated = std::move(subset.output);
            }
            if (updated.isEmpty() &&
                QMessageBox::question(this, "确认清空", "结果为空，确认删除当前范围的全部内容？") != QMessageBox::Yes)
                return;
            if (w->currentView() != view || !doc->replaceRange(start, start + length, updated.toUtf8(), version)) {
                status->setText("未应用，请重试");
                return;
            }
            invalidate();
            status->setText("已应用，可一步撤销");
            return;
        }
        if (QMessageBox::question(this, "批量写入",
                                  QString("将直接修改勾选的 %1 "
                                          "个磁盘文件。整份勾选包含未展开的命中。已打开、被外部修改的文件跳过。此操作不"
                                          "能用编辑器撤销，继续？")
                                      .arg(jobs->size()),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        QSet<QString> open;
        for (int i = 0; i < w->tabCount(); ++i)
            open.insert(FileIO::canonicalPathKey(w->viewAt(i)->document()->filePath()));
        writing = true;
        busy(true);
        list->setEnabled(false);
        status->setText("正在写入…");
        auto token = stop;
        auto q = plan;
        tasks.submit(
            [=] {
                for (auto& job : *jobs) {
                    if (*token) {
                        job.status = "已取消";
                        continue;
                    }
                    job.status = open.contains(FileIO::canonicalPathKey(job.file.path))
                                     ? "已打开，跳过"
                                     : applyFile(job.file, q, job.skip, *token);
                }
            },
            [=, this](bool ok) {
                writing = false;
                busy(false);
                list->setEnabled(true);
                int written = 0;
                for (auto& job : *jobs) {
                    if (ok && job.status.isEmpty())
                        ++written;
                    list->topLevelItem(job.index)->setText(3, !ok                    ? "需重新核对"
                                                              : job.status.isEmpty() ? "已写入"
                                                                                     : job.status);
                }
                status->setText(QString("写入 %1，跳过或失败 %2，请重新扫描").arg(written).arg(jobs->size() - written));
            });
    }
    void collect() {
        if (!folder && pagedMode) {
            if (!pagedTruncated && plan.mode != Mode::Regex) {
                w->createNewTab("提取结果", output.toUtf8(), false);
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
            const QString outPath = QFileDialog::getSaveFileName(this, QStringLiteral("流式导出提取结果"));
            if (outPath.isEmpty()) return;
            writing = true;
            busy(true);
            status->setText("正在流式导出…");
            auto token = stop;
            auto res = std::make_shared<ExternalOpResult>();
            tasks.submit(
                [snap, query, outPath, token, res] {
                    *res = LargeFileOps::filterToFile(*snap, query, outPath, *token);
                },
                [this, token, res, outPath](bool ok) {
                    writing = false;
                    busy(false);
                    updateActions();
                    if (ok && !*token && res->ok)
                        status->setText(QStringLiteral("已流式导出 %1 条至 %2").arg(res->outputLines).arg(outPath));
                    else
                        status->setText(res->error.isEmpty() ? QStringLiteral("流式导出取消或失败") : res->error);
                });
            return;
        }
        if (!folder && plan.mode != Mode::Regex) {
            w->createNewTab("提取结果", output.toUtf8(), false);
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
                    if (!file.error.isEmpty())
                        continue;
                    if (scan) {
                        auto doc = loadText(file.path, *token);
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
    void locate(QTreeWidgetItem* item) {
        if (stop)
            return;
        auto* parent = item->parent();
        if (!parent)
            return;
        const auto& file = files.at(list->indexOfTopLevelItem(parent));
        const auto hit = file.hits.at(parent->indexOfChild(item));
        if (plan.mode == Mode::Rules) {
            status->setText("多轮规则的位置对应各轮中间结果");
            return;
        }
        if (!folder && pagedMode) {
            const int hitIdx = parent->indexOfChild(item);
            if (hitIdx < 0 || hitIdx >= pagedHits.size()) return;
            const auto largeHit = pagedHits.at(hitIdx);
            auto* scView = w->currentScintillaView();
            auto scDoc = scView ? scView->scintillaDocument() : std::shared_ptr<ScintillaDocument>{};
            if (!scDoc || !scDoc->isPaged() || scDoc->docId() != docId || scDoc->contentVersion() != version) {
                status->setText("请回到原文档或重新预览");
                return;
            }
            if (largeHit.byteStart >= scDoc->pageStart() && largeHit.byteEnd <= scDoc->pageStart() + scDoc->byteLength()) {
                scDoc->setByteSelection(largeHit.byteStart - scDoc->pageStart(), largeHit.byteEnd - scDoc->pageStart());
                scView->focusEditor();
                return;
            }
            QObject::disconnect(locateConn);
            QPointer<ScintillaDocument> docPtr(scDoc.get());
            QPointer<ScintillaEditorView> viewPtr(scView);
            locateConn = QObject::connect(scDoc.get(), &ScintillaDocument::stateChanged, this, [this, docPtr, viewPtr, largeHit]() {
                if (!docPtr || docPtr->pageMoving()) return;
                if (largeHit.byteStart >= docPtr->pageStart() && largeHit.byteEnd <= docPtr->pageStart() + docPtr->byteLength()) {
                    QObject::disconnect(locateConn);
                    docPtr->setByteSelection(largeHit.byteStart - docPtr->pageStart(), largeHit.byteEnd - docPtr->pageStart());
                    if (viewPtr) viewPtr->focusEditor();
                }
            });
            scDoc->navigate(ScintillaDocument::PageAction::Jump, std::max<qint64>(0, largeHit.byteStart - 4096));
            return;
        }
        auto* view = w->currentView();
        if (folder) {
            if (file.disk != FileIO::queryDiskMeta(file.path)) {
                status->setText("文件已更改");
                return;
            }
            view = w->openFile(file.path, false);
            if (!view || view->document()->isModified()) {
                status->setText("文件未能打开或存在未保存修改");
                return;
            }
        } else if (!view || view->document()->docId() != docId || view->document()->contentVersion() != version) {
            status->setText("请回到原文档或重新预览");
            return;
        }
        const auto text = folder ? QString::fromUtf8(view->document()->allBytes()) : source;
        auto a = (folder ? 0 : start) + text.left(hit.pos).toUtf8().size();
        view->setByteSelection(a, a + text.mid(hit.pos, hit.len).toUtf8().size());
        view->focusEditor();
    }

  public:
    explicit SearchPanel(MainWindow* host) : QDockWidget("检索与批量处理", host), w(host) {
        setObjectName("dataSearch");
        directory->setObjectName("searchDirectory");
        setWidget(pane);
        auto* layout = new QVBoxLayout(pane);
        auto* form = new QVBoxLayout(conditions);
        form->setContentsMargins(0, 0, 0, 0);
        auto* options = new QHBoxLayout;
        scope->addItems({"当前文档", "仅选区", "目录及子目录"});
        mode->addItems({"正则查找替换", "批量规则", "高级筛选", "模糊匹配", "高频串提取", "批量编码转换", "全部提取"});
        encoding->addItems({"UTF-8", "UTF-16LE", "UTF-16BE", "GB18030"});
        distance->setRange(0, 10);
        distance->setValue(1);
        distance->setPrefix("编辑距离 ");
        options->addWidget(scope);
        options->addWidget(mode);
        options->addWidget(sensitive);
        options->addWidget(any);
        options->addWidget(invert);
        options->addWidget(distance);
        options->addWidget(encoding);
        options->addStretch();
        form->addLayout(options);
        auto* paths = new QWidget;
        auto* row = new QHBoxLayout(paths);
        row->setContentsMargins(0, 0, 0, 0);
        auto* browse = new QPushButton("选择目录…");
        row->addWidget(directory, 2);
        row->addWidget(browse);
        row->addWidget(new QLabel("包含"));
        row->addWidget(mask);
        row->addWidget(new QLabel("排除"));
        row->addWidget(omit);
        form->addWidget(paths);
        connect(browse, &QPushButton::clicked, this, [this] {
            auto path = QFileDialog::getExistingDirectory(this, "扫描目录");
            if (!path.isEmpty())
                directory->setText(path);
        });
        pattern->setMaximumHeight(72);
        pattern->setTabChangesFocus(true);
        replace->setPlaceholderText("替换为，支持 $1、\\1、${name} 和 \\n，留空表示删除");
        form->addWidget(pattern);
        form->addWidget(replace);
        layout->addWidget(conditions);
        auto* actions = new QHBoxLayout;
        for (auto* b : {preview, apply, extract, cancel})
            actions->addWidget(b);
        actions->addWidget(status, 1);
        layout->addLayout(actions);
        list->setHeaderLabels({"文件 / 行号", "命中", "原文 / 编码", "预览 / 状态"});
        list->setColumnWidth(0, 320);
        list->setColumnWidth(1, 75);
        list->setColumnWidth(2, 265);
        list->setUniformRowHeights(true);
        layout->addWidget(list, 1);
        auto update = [=, this] {
            auto type = Mode(mode->currentIndex());
            if (type == Mode::Convert)
                scope->setCurrentIndex(2);
            paths->setVisible(scope->currentIndex() == 2);
            encoding->setVisible(type == Mode::Convert);
            replace->setVisible(type == Mode::Regex);
            distance->setVisible(type == Mode::Fuzzy);
            any->setVisible(type == Mode::Filter);
            invert->setVisible(type == Mode::Filter || type == Mode::Fuzzy);
            pattern->setVisible(type != Mode::Convert);
            pattern->setPlaceholderText(type == Mode::Rules       ? "每行 正则=>替换 ，从上到下依次执行"
                                        : type == Mode::Filter    ? "每行一个正则，组内默认 AND，空行分隔下一级"
                                        : type == Mode::Fuzzy     ? "输入要近似匹配的文字"
                                        : type == Mode::Frequency ? "输入要统计的正则，例如 [\\p{Han}]{2,}"
                                                                  : "输入正则表达式，双击命中定位");
            invalidate();
        };
        connect(mode, &QComboBox::currentIndexChanged, this, update);
        connect(scope, &QComboBox::currentIndexChanged, this, update);
        for (auto* edit : {replace, directory, mask, omit})
            connect(edit, &QLineEdit::textChanged, this, &SearchPanel::invalidate);
        connect(pattern, &QPlainTextEdit::textChanged, this, &SearchPanel::invalidate);
        for (auto* b : {any, invert, sensitive})
            connect(b, &QCheckBox::toggled, this, &SearchPanel::invalidate);
        connect(encoding, &QComboBox::currentIndexChanged, this, &SearchPanel::invalidate);
        connect(distance, &QSpinBox::valueChanged, this, &SearchPanel::invalidate);
        connect(list, &QTreeWidget::itemDoubleClicked, this, &SearchPanel::locate);
        connect(preview, &QPushButton::clicked, this, &SearchPanel::run);
        connect(apply, &QPushButton::clicked, this, &SearchPanel::applySelected);
        connect(extract, &QPushButton::clicked, this, &SearchPanel::collect);
        connect(cancel, &QPushButton::clicked, this, [this] {
            if (stop)
                *stop = true;
        });
        connect(&tick, &QTimer::timeout, this, &SearchPanel::drain);
        busy(false);
        update();
    }
    void closeEvent(QCloseEvent* event) override {
        if (stop) {
            event->ignore();
            status->setText("任务正在进行，可先停止再关闭");
            return;
        }
        invalidate();
        inbox.reset();
        QDockWidget::closeEvent(event);
    }
    ~SearchPanel() override {
        if (stop)
            *stop = true;
    }
    void select(int index, bool dir) {
        if (!stop) {
            mode->setCurrentIndex(index);
            scope->setCurrentIndex(dir ? 2 : 0);
            pattern->setFocus();
        }
    }
    bool isWriting() const { return writing && bool(stop); }
    void cancelReadOnlyTask() {
        if (stop && !writing)
            *stop = true;
    }
};
} // namespace
void openSearch(MainWindow* w, int mode, bool directory) {
    auto* dock = w->findChild<QDockWidget*>("dataSearch");
    if (!dock) {
        dock = new SearchPanel(w);
        w->addDockWidget(Qt::BottomDockWidgetArea, dock);
    }
    dock->show();
    dock->raise();
    static_cast<SearchPanel*>(dock)->select(mode, directory);
}
namespace {
std::atomic<int> g_bgDiskWrites{0};
} // namespace
void beginBackgroundDiskWrite() { g_bgDiskWrites.fetch_add(1, std::memory_order_acq_rel); }
void endBackgroundDiskWrite() { g_bgDiskWrites.fetch_sub(1, std::memory_order_acq_rel); }
bool hasActiveDiskWrite(MainWindow* w) {
    if (g_bgDiskWrites.load(std::memory_order_acquire) > 0)
        return true;
    if (!w)
        return false;
    auto* dock = w->findChild<QDockWidget*>("dataSearch");
    return dock && static_cast<SearchPanel*>(dock)->isWriting();
}
void cancelBackgroundTasks(MainWindow* w) {
    if (!w)
        return;
    if (auto* dock = w->findChild<QDockWidget*>("dataSearch"))
        static_cast<SearchPanel*>(dock)->cancelReadOnlyTask();
}
} // namespace litetext::data
