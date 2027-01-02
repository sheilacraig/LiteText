#include "SearchPanel.h"
#include "LargeFileDialogs.h"
#include "app/DocumentManager.h"
#include <QPointer>
#include "core/io/FileIO.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QComboBox>
#include <QFileDialog>
#include <QLabel>
#include <QMessageBox>
#include <QTreeWidget>

namespace litetext::data {

struct SearchPanel::Change {
    int index;
    FilePreview file;
    QSet<int> skip;
    QString status;
    std::shared_ptr<std::atomic<bool>> opened = std::make_shared<std::atomic<bool>>(false);
};

// GUI 线程在打开和另存时只置位，后台在开始和原子替换前各复核一次。
static QObject* observePaths(MainWindow* window, QObject* parent,
                             const QHash<QString, std::shared_ptr<std::atomic<bool>>>& paths) {
    auto* observer = new QObject(parent);
    auto mark = [paths](IEditorView* view) {
        if (!view || !view->document() || view->document()->isUntitled()) return;
        if (auto flag = paths.value(FileIO::canonicalPathKey(view->document()->filePath()))) *flag = true;
    };
    auto* manager = window->documentManager();
    QObject::connect(manager, &DocumentManager::documentOpened, observer, mark);
    QObject::connect(manager, &DocumentManager::documentSaved, observer, mark);
    for (int i = 0; i < window->tabCount(); ++i) mark(window->viewAt(i));
    return observer;
}

void SearchPanel::protectOutput(const QString& path) {
    pathObserver = observePaths(w, this, {{FileIO::canonicalPathKey(path), stop}});
}

void SearchPanel::applySelected() {
    if (stop) return;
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
    if (folder)
        applyToFolder(std::move(jobs));
    else if (pagedMode)
        applyToPagedFile();
    else
        applyToDocument(jobs->first().skip);
}

void SearchPanel::applyToDocument(const QSet<int>& skip) {
    auto* view = w->currentView();
    auto* doc = view ? view->document() : nullptr;
    if (!doc || doc->docId() != docId || doc->contentVersion() != version || doc->viewVersion() != previewVersion || doc->isReadOnly() ||
        doc->isApplyingReplacement()) {
        status->setText("文档已切换、改变或只读，请重新预览");
        return;
    }
    if (!edits.isEmpty()) {
        qint64 size = length;
        for (int i = 0; i < edits.size(); ++i)
            if (!skip.contains(i))
                size += edits[i].bytes.size() - (edits[i].end - edits[i].start);
        if (!size) {
            busy(true);
            QPointer<SearchPanel> self(this);
            const auto answer = QMessageBox::question(this, "确认清空", "结果为空，确认删除当前范围的全部内容？");
            if (!self) return;
            busy(false);
            updateActions();
            if (answer != QMessageBox::Yes) return;
        }
        if (w->currentView() != view || view->document() != doc || !doc || doc->docId() != docId ||
            doc->contentVersion() != version || doc->viewVersion() != previewVersion || doc->isReadOnly() ||
            doc->isApplyingReplacement() || edits.isEmpty()) {
            status->setText("文档或预览状态已变化，请重新预览");
            return;
        }
        MatchCountRequest request;
        request.docId = docId;
        request.docVersion = version;
        request.scopeStartOffset = start;
        request.replacement = QByteArray{};
        MatchCountResult prepared;
        prepared.growth = size - length;
        for (int i = 0; i < edits.size(); ++i) {
            const auto& e = edits[i];
            if (!skip.contains(i)) prepared.blocks.append({start + e.start, start + e.end, e.bytes});
        }
        prepared.totalMatches = prepared.blocks.size();
        busy(true);
        status->setText("正在应用勾选的替换…");
        replacement.start(doc, view->searchableDocument(), std::move(request), start + length,
                          scope->currentIndex() == 1, &prepared);
        return;
    }
    busy(true);
    status->setText("正在计算勾选结果…");
    auto token = stop;
    auto result = std::make_shared<QByteArray>();
    auto error = std::make_shared<QString>();
    tasks.submit([token, result, error, skip, text = source, q = plan, full = output] {
        if (skip.isEmpty()) *result = full.toUtf8();
        else {
            auto subset = analyze(text, q, *token, 0, skip);
            *error = subset.error;
            if (!*token && error->isEmpty()) *result = subset.output.toUtf8();
        }
    }, [this, token, result, error](bool ok) {
        busy(false);
        updateActions();
        if (!ok || *token || !error->isEmpty()) {
            status->setText(*token ? tr("已取消") : !ok ? tr("计算失败") : *error);
            return;
        }
        applyText(*result);
    });
}

void SearchPanel::applyText(const QByteArray& bytes) {
    if (bytes.isEmpty()) {
        busy(true);
        QPointer<SearchPanel> self(this);
        const auto answer = QMessageBox::question(this, "确认清空", "结果为空，确认删除当前范围的全部内容？");
        if (!self) return;
        busy(false);
        updateActions();
        if (answer != QMessageBox::Yes) return;
    }
    auto* view = w->currentView();
    auto* doc = view ? view->document() : nullptr;
    if (!doc || doc->docId() != docId || doc->contentVersion() != version || doc->viewVersion() != previewVersion || doc->isApplyingReplacement() ||
        doc->isReadOnly() || bytes.size() > FileLimits::regularBytes - (doc->byteLength() - length) ||
        !doc->replaceRange(start, start + length, bytes, version)) {
        status->setText("文档已变化、只读或结果过大，请重新预览");
        return;
    }
    invalidate();
    status->setText("已应用，可一步撤销");
}

void SearchPanel::applyToPagedFile() {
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
            QPointer<SearchPanel> self(this);
            if (!ok || *token) {
                busy(false);
                status->setText(*token ? "已取消替换，原文未修改" : "大文件替换失败");
                updateActions();
                return;
            }
            if (!res->error.isEmpty()) {
                if (res->exceededInMemoryLimit &&
                    QMessageBox::question(this, QStringLiteral("大文件流式导出替换"),
                                          res->error + QStringLiteral("\n\n是否选择新文件执行流式替换并导出？"),
                                          QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
                    if (!self) return;
                    const auto outPath = QFileDialog::getSaveFileName(this, QStringLiteral("流式替换导出到文件"),
                                                                      {}, {}, nullptr, QFileDialog::DontConfirmOverwrite);
                    if (self && !*token && !outPath.isEmpty() &&
                        largefileui::confirmOutput(w, this, outPath) && self && !*token) {
                        exportReplacements(snap, q, outPath);
                        return;
                    }
                }
                if (!self) return;
                busy(false);
                status->setText(res->error);
                updateActions();
                return;
            }
            busy(false);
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
            if (!res->appliedInMemory || !res->patched.unchanged() ||
                !curDoc->applyPagedFileEdit(std::move(res->patched))) {
                status->setText("应用替换失败，请检查源文件状态");
                updateActions();
                return;
            }
            invalidate();
            status->setText(QStringLiteral("已全文替换 %1 处，可按 Ctrl+Z 一步撤销").arg(res->replacedCount));
        });
}

void SearchPanel::exportReplacements(std::shared_ptr<const PagedFile> snap, const Query& q, const QString& outPath) {
    writing = true;
    protectOutput(outPath);
    status->setText("正在流式替换并导出…");
    auto exportToken = stop;
    auto exportRes = std::make_shared<LargeReplaceResult>();
    tasks.submit(
        [snap, q, outPath, exportToken, exportRes] {
            *exportRes = LargeFileOps::replaceAll(
                *snap, q.pattern, q.replacement, true, q.sensitive, outPath, *exportToken);
        },
        [this, exportRes, outPath](bool exportOk) {
            writing = false;
            busy(false);
            updateActions();
            if (exportOk && exportRes->error.isEmpty())
                status->setText(QStringLiteral("已流式替换 %1 处并导出至 %2")
                                    .arg(exportRes->replacedCount)
                                    .arg(outPath));
            else
                status->setText(exportRes->error.isEmpty() ? QStringLiteral("流式导出取消或失败")
                                                           : exportRes->error);
        });
}

void SearchPanel::applyToFolder(std::shared_ptr<QVector<Change>> jobs) {
    QPointer<SearchPanel> self(this);
    busy(true);
    if (QMessageBox::question(this, "批量写入",
                              QString("将直接修改勾选的 %1 "
                                      "个磁盘文件。整份勾选包含未展开的命中。已打开、被外部修改的文件跳过。此操作不"
                                      "能用编辑器撤销，继续？")
                                  .arg(jobs->size()),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || !self || *stop) {
        if (self) {
            busy(false);
            updateActions();
        }
        return;
    }
    QHash<QString, std::shared_ptr<std::atomic<bool>>> paths;
    for (const auto& job : std::as_const(*jobs)) paths.insert(FileIO::canonicalPathKey(job.file.path), job.opened);
    pathObserver = observePaths(w, this, paths);
    writing = true;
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
                job.status = *job.opened
                                 ? "已打开，跳过"
                                 : applyFile(job.file, q, job.skip, *token, job.opened.get());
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

} // namespace litetext::data
