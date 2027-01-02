#include "SearchPanel.h"
#include "core/document/IPagedDocument.h"
#include "core/io/FileIO.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSpinBox>
#include <QTreeWidget>
#include <algorithm>
#include <mutex>
#include <optional>

namespace litetext::data {

struct SearchPanel::Inbox {
    std::mutex mutex;
    QVector<FilePreview> pending;
    std::optional<Hit> first;
    void post(FilePreview file) {
        std::lock_guard lock(mutex);
        pending.append(std::move(file));
    }
};

void SearchPanel::drain() {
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
        if (plan.mode == Mode::Rules && file.changed && file.error.isEmpty())
            parent->setText(3, "规则依次执行，仅支持按文件勾选");
        if (!complete && file.changed && file.error.isEmpty() &&
            plan.mode != Mode::Convert && plan.mode != Mode::Frequency)
            parent->setText(3, QString("仅展示前 %1 条，勾选将应用整份文件").arg(file.hits.size()));
        else if (!complete && file.error.isEmpty() &&
                 plan.mode != Mode::Convert && plan.mode != Mode::Frequency)
            parent->setText(3, QString("仅展示前 %1 条").arg(file.hits.size()));
        if (files.isEmpty())
            parent->setExpanded(true);
        files.append(std::move(file));
    }
    status->setText(QString("%1 个结果 · %2 处 · %3 个错误").arg(files.size()).arg(hitCount).arg(failures));
}

void SearchPanel::run() {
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
        if (!doc || doc->isApplyingReplacement()) {
            status->setText("请等待当前替换结束");
            return;
        }
        previewVersion = doc->viewVersion();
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
            if (auto* paged = dynamic_cast<IPagedDocument*>(doc)) pagedSnap = paged->pagedSnapshot();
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
                        box->first = Hit{0, 0, static_cast<qsizetype>(h.line), h.before, h.after};
                    });
                QVector<Hit> previewHits;
                previewHits.reserve(largeRes->hits.size());
                for (const auto& h : largeRes->hits)
                    previewHits.append({0, 0, static_cast<qsizetype>(h.line), h.before, h.after});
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
                if (q.mode != Mode::Rules) indexHitOffsets(*text, r.hits, *token);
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
                if (!folder && files.isEmpty()) list->clear();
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

void SearchPanel::locate(QTreeWidgetItem* item) {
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
    stopLocating();
    auto* view = w->currentView();
    if (folder) {
        if (file.disk != FileIO::queryDiskMeta(file.path)) {
            status->setText("文件已更改");
            return;
        }
        view = w->openFile(file.path, false);
    }
    auto* doc = view ? view->document() : nullptr;
    if (!doc || doc->isApplyingReplacement() ||
        (folder ? doc->isModified() || doc->encoding().name != file.encoding || view->diskMeta() != file.disk
                : doc->docId() != docId || doc->contentVersion() != version ||
                  (!pagedMode && doc->viewVersion() != previewVersion))) {
        status->setText("无法打开或文档状态、编码已变化，请重新预览");
        return;
    }
    const qint64 base = folder ? 0 : start;
    qint64 a = base + hit.byteStart, b = base + hit.byteEnd;
    if (!folder && pagedMode) {
        const int index = parent->indexOfChild(item);
        if (index < 0 || index >= pagedHits.size()) return status->setText("结果已失效，请重新预览");
        a = pagedHits[index].byteStart;
        b = pagedHits[index].byteEnd;
    } else if (hit.byteStart < 0 || hit.byteEnd < hit.byteStart) {
        status->setText("无法定位该结果，请重新预览");
        return;
    }
    if (!doc->isPaged() || (!folder && !pagedMode)) {
        if (b > doc->byteLength()) return status->setText("位置已超出文档范围，请重新预览");
        view->setByteSelection(a, b);
        view->focusEditor();
        return;
    }
    auto* scView = w->currentScintillaView();
    auto scDoc = scView ? scView->scintillaDocument() : nullptr;
    if (!scDoc || scDoc.get() != doc) return status->setText("文档已切换，请重新预览");
    if (scDoc->pageMoving()) return status->setText("正在切换分段，请稍后重试");
    QPointer<ScintillaDocument> target(scDoc.get());
    QPointer<ScintillaEditorView> editor(scView);
    auto select = [this, target, editor, a, b, expected = doc->contentVersion()] {
        if (!target) {
            stopLocating();
            return status->setText("文档已关闭，请重新预览");
        }
        if (target->pageMoving()) return status->setText("正在定位匹配项…");
        stopLocating();
        if (!editor || w->currentScintillaView() != editor || target->contentVersion() != expected ||
            a < target->pageStart() || b > target->pageStart() + target->byteLength()) {
            status->setText("无法定位到该页，请重试");
            return;
        }
        target->setByteSelection(a - target->pageStart(), b - target->pageStart());
        status->setText("已定位到匹配项");
        editor->focusEditor();
    };
    if (a >= scDoc->pageStart() && b <= scDoc->pageStart() + scDoc->byteLength()) return select();
    status->setText("正在定位匹配项…");
    cancelLocateConn = connect(scDoc.get(), &ScintillaDocument::pageNavigationCancelled, this, [this] {
        stopLocating();
        status->setText("已取消定位，可重新选择结果");
    });
    locateConn = connect(scDoc.get(), &ScintillaDocument::stateChanged, this, select);
    scDoc->navigate(ScintillaDocument::PageAction::Jump, std::max<qint64>(0, a - 4096));
    if (!scDoc->pageMoving() && locateConn) {
        stopLocating();
        status->setText("无法切换分段，请稍后重试");
    }
}

} // namespace litetext::data
