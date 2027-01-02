#include "DataTools.h"
#include "core/async/SerialTaskQueue.h"
#include "core/data/Query.h"
#include "core/document/IEditorView.h"
#include "ui/MainWindow.h"
#include "ui/theme/ThemeManager.h"
#include "ui/theme/DiffHtmlRenderer.h"
#include <QMenuBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QTextEdit>
#include <QScrollBar>
#include "TaskProgress.h"
#include <QHBoxLayout>

namespace litetext::data {
namespace {
void format(MainWindow* w, bool xml, bool check) {
    auto* view = w->currentView();
    auto* doc = view ? view->document() : nullptr;
    if (!doc || doc->isPaged() || doc->isApplyingReplacement()) {
        QMessageBox::warning(w, "结构化文本", "请先选择普通文档");
        return;
    }
    if (!check && doc->isReadOnly()) {
        QMessageBox::warning(w, "格式化", "当前文档为只读状态，无法写入格式化结果。");
        return;
    }
    const auto version = doc->contentVersion(), id = doc->docId();
    auto sel = doc->selection();
    const auto start = sel.isEmpty() ? 0 : sel.startByte;
    const auto end = sel.isEmpty() ? doc->byteLength() : sel.endByte;
    constexpr int64_t kMaxFormatBytes = 32 * 1024 * 1024;
    if (end - start > kMaxFormatBytes) {
        QMessageBox::warning(w, "结构化文本", "格式化文本过大（超过 32 MB），请缩小选区后重试");
        return;
    }
    auto text = QString::fromUtf8(doc->readRange(start, end - start));
    QString eol = QStringLiteral("\n");
    if (text.contains(QStringLiteral("\r\n")) || (!text.contains(QLatin1Char('\n')) && doc->encoding().eol == EolStyle::CRLF))
        eol = QStringLiteral("\r\n");
    else if (!text.contains(QLatin1Char('\n')) && (text.contains(QLatin1Char('\r')) || doc->encoding().eol == EolStyle::CR))
        eol = QStringLiteral("\r");
    struct LayoutResult {
        QString error, value;
    };
    auto formatted = std::make_shared<LayoutResult>();
    auto stop = std::make_shared<std::atomic<bool>>(false);
    TaskProgress progress(check ? "正在校验…" : "正在格式化…", 0, w, *stop);
    SerialTaskQueue queue;
    queue.submit([=] { formatted->value = formatText(text, xml, formatted->error, stop.get(), eol); },
                 [&](bool ok) {
                     if (!ok)
                         formatted->error = "处理失败，请检查文件大小和内容";
                     progress.complete();
                 });
    if (!progress.waitForTask()) {
        *stop = true;
        return;
    }
    auto& error = formatted->error;
    auto& result = formatted->value;
    if (!error.isEmpty()) {
        QMessageBox::warning(w, "校验失败", error);
        return;
    }
    if (check || result == text) {
        QMessageBox::information(w, "校验通过", check ? "语法正确" : "无需变更或已保留混合内容");
        return;
    }
    auto* active = w->currentView();
    auto* currentDoc = active ? active->document() : nullptr;
    if (active != view || !currentDoc || currentDoc->docId() != id || currentDoc->contentVersion() != version ||
        currentDoc->isReadOnly()) {
        QMessageBox::warning(w, "格式化", "文档已变化或只读");
        return;
    }
    const auto bytes = result.toUtf8();
    if (currentDoc->byteLength() - (end - start) + bytes.size() > FileLimits::regularBytes) {
        QMessageBox::warning(w, "格式化", "结果超出普通文档容量，未写入。");
        return;
    }
    if (!currentDoc->replaceRange(start, end, bytes, version))
        QMessageBox::warning(w, "格式化", "文档已变化或只读");
}
// 大差异仅展示首个差异点附近的原文，限制 QTextDocument 在界面线程中的排版工作量。
static QString diffContext(const QString& text, qsizetype at) {
    auto start = std::max<qsizetype>(0, at - 512);
    if (start < text.size() && text.at(start).isLowSurrogate()) ++start;
    auto len = std::min<qsizetype>(4096, text.size() - start);
    if (len > 0 && text.at(start + len - 1).isHighSurrogate()) --len;
    const auto part = QStringView(text).sliced(start, len);
    return QStringLiteral("差异较大，仅预览首处差异附近的内容（第 %1 个字符）\n\n%2%3%4")
        .arg(at + 1).arg(start ? QStringLiteral("…") : QString(), part.toString(),
                         start + part.size() < text.size() ? QStringLiteral("…") : QString());
}

void compare(MainWindow* w) {
    auto left = QFileDialog::getOpenFileName(w, "选择左侧文件");
    if (left.isEmpty())
        return;
    auto right = QFileDialog::getOpenFileName(w, "选择右侧文件");
    if (right.isEmpty())
        return;
    QDialog dlg(w);
    dlg.setWindowTitle("文件比较 · " + left + " ↔ " + right);
    dlg.resize(1080, 650);
    QHBoxLayout layout(&dlg);
    QTextEdit a, b;
    for (auto* e : {&a, &b}) {
        e->setReadOnly(true);
        e->setLineWrapMode(QTextEdit::NoWrap);
        layout.addWidget(e);
    }
    auto* l = a.verticalScrollBar();
    auto* r = b.verticalScrollBar();
    bool syncingScroll = false;
    QObject::connect(l, &QScrollBar::valueChanged, r, [r, &syncingScroll](int v) {
        if (syncingScroll) return;
        syncingScroll = true;
        r->setValue(v);
        syncingScroll = false;
    });
    QObject::connect(r, &QScrollBar::valueChanged, l, [l, &syncingScroll](int v) {
        if (syncingScroll) return;
        syncingScroll = true;
        l->setValue(v);
        syncingScroll = false;
    });
    auto out = std::make_shared<QStringList>();
    auto stop = std::make_shared<std::atomic<bool>>(false);
    auto palette = ThemeManager::instance().palette();
    a.setPlainText("正在比较…");
    SerialTaskQueue queue;
    queue.submit(
        [=] {
            auto x = loadText(left, *stop), y = loadText(right, *stop);
            if (*stop)
                return;
            if (!x.error.isEmpty() || !y.error.isEmpty()) {
                *out << (x.error.isEmpty() ? QStringLiteral("右侧文件读取失败，无法比较") : x.error)
                     << (y.error.isEmpty() ? QStringLiteral("左侧文件读取失败，无法比较") : y.error);
                return;
            }
            if (x.text == y.text) {
                *out << "正文完全相同"
                     << QString("左侧 %1，右侧 %2").arg(x.encoding.encodingLabel(), y.encoding.encodingLabel());
                return;
            }
            QString lh, rh;
            constexpr qsizetype maxInput = 128 * 1024;
            constexpr qsizetype maxHtml = 512 * 1024;
            if (x.text.size() + y.text.size() <= maxInput &&
                x.text.count('\n') + y.text.count('\n') + x.text.count('\r') + y.text.count('\r') <= 4096) {
                DiffHtmlRenderer::renderSideBySide(x.text, y.text, palette, lh, rh, stop.get());
            }
            if (lh.isEmpty() || rh.isEmpty() || lh.size() + rh.size() > maxHtml) {
                qsizetype pos = 0;
                const auto size = std::min(x.text.size(), y.text.size());
                while (pos < size && x.text.at(pos) == y.text.at(pos)) {
                    if (!(pos & 4095) && *stop) return;
                    ++pos;
                }
                *out << diffContext(x.text, pos) << diffContext(y.text, pos);
                return;
            }
            if (*stop)
                return;
            *out << lh << rh << "diff";
        },
        [&](bool ok) {
            if (!ok) {
                a.setPlainText("比较失败");
                b.setPlainText("比较失败");
                return;
            }
            if (out->size() == 3) {
                a.setHtml(out->at(0));
                b.setHtml(out->at(1));
            } else {
                a.setPlainText(out->value(0));
                b.setPlainText(out->value(1));
            }
        });
    dlg.exec();
    *stop = true;
}
} // namespace
void install(MainWindow* w) {
    auto* bar = w->menuBar();
    auto* menu = new QMenu("数据(&D)", bar);
    menu->setObjectName("dataMenu");
    auto* ai = bar->findChild<QMenu*>("aiMenu");
    if (ai) bar->insertMenu(ai->menuAction(), menu);
    else bar->addMenu(menu);
    menu->addAction("打开 CSV / TSV 表格…", w, [w] {
        auto path = QFileDialog::getOpenFileName(w, "打开 UTF-8 表格", {}, "表格 (*.csv *.tsv);;全部文件 (*)");
        if (!path.isEmpty())
            showTable(w, path);
    });
    menu->addAction("当前文档切换为表格…", w, [w] {
        auto* view = w->currentView();
        if (auto* doc = view ? view->document() : nullptr)
            showTable(w, doc->filePath(), true);
    });
    menu->addSeparator();
    auto* search = bar->findChild<QMenu*>("searchMenu");
    int idx = 0;
    for (auto title :
         {"正则查找与替换…", "批量替换规则…", "高级筛选…", "模糊匹配…", "高频串提取…", "批量编码转换…", "全部提取…"}) {
        auto* a = menu->addAction(title, w, [w, idx] { openSearch(w, idx, idx == 5); });
        if (idx == 0 && search) {
            search->addSeparator();
            search->addAction(a);
        }
        ++idx;
    }
    auto* folder = menu->addAction("目录查找与替换…", w, [w] { openSearch(w, 0, true); });
    folder->setShortcut(QKeySequence("Ctrl+Shift+F"));
    if (search) search->addAction(folder);
    menu->addAction("比较两个文件…", w, [w] { compare(w); });
    menu->addSeparator();
    for (bool xml : {false, true})
        for (bool check : {true, false})
            menu->addAction(QString(check ? "校验 " : "格式化 ") + (xml ? "XML" : "JSON"), w,
                            [=] { format(w, xml, check); });
    menu->addSeparator();
    auto* dual = menu->addAction("AI 对比、检索与工具…", w, [w] { showAssistant(w); });
    if (ai) {
        ai->addSeparator();
        ai->addAction(dual);
    }
    installLargeFileTools(w);
}
} // namespace litetext::data
