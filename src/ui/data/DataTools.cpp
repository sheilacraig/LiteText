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
#include <QProgressDialog>
#include <QHBoxLayout>

namespace litetext::data {
void openSearch(MainWindow*, int, bool);
namespace {
void format(MainWindow* w, bool xml, bool check) {
    auto* view = w->currentView();
    if (!view)
        return;
    auto* doc = view->document();
    if (doc->isPaged() || doc->isApplyingReplacement()) {
        QMessageBox::warning(w, "结构化文本", "请先选择普通文档");
        return;
    }
    const auto version = doc->contentVersion(), id = doc->docId();
    auto sel = doc->selection();
    const auto start = sel.isEmpty() ? 0 : sel.startByte;
    const auto end = sel.isEmpty() ? doc->byteLength() : sel.endByte;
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
    QProgressDialog progress(check ? "正在校验…" : "正在格式化…", "取消", 0, 0, w);
    QObject::connect(&progress, &QProgressDialog::canceled, &progress, [stop] { *stop = true; });
    SerialTaskQueue queue;
    queue.submit([=] { formatted->value = formatText(text, xml, formatted->error, stop.get(), eol); },
                 [&](bool ok) {
                     if (!ok)
                         formatted->error = "处理失败，请检查文件大小和内容";
                     progress.accept();
                 });
    if (progress.exec() != QDialog::Accepted) {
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
    if (w->currentView() != view || view->document()->docId() != id ||
        !doc->replaceRange(start, end, result.toUtf8(), version))
        QMessageBox::warning(w, "格式化", "文档已变化或只读");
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
    QObject::connect(l, &QScrollBar::valueChanged, r, &QScrollBar::setValue);
    QObject::connect(r, &QScrollBar::valueChanged, l, &QScrollBar::setValue);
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
                *out << x.error << y.error;
                return;
            }
            if (x.text == y.text) {
                *out << "正文完全相同"
                     << QString("左侧 %1，右侧 %2").arg(x.encoding.encodingLabel(), y.encoding.encodingLabel());
                return;
            }
            QString lh, rh;
            DiffHtmlRenderer::renderSideBySide(x.text, y.text, palette, lh, rh, stop.get());
            if (*stop)
                return;
            *out << lh << rh << "diff";
        },
        [&](bool ok) {
            if (!ok) {
                a.setPlainText("比较失败");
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
    bar->insertMenu(ai->menuAction(), menu);
    menu->addAction("打开 CSV / TSV 表格…", w, [w] {
        auto path = QFileDialog::getOpenFileName(w, "打开 UTF-8 表格", {}, "表格 (*.csv *.tsv);;全部文件 (*)");
        if (!path.isEmpty())
            showTable(w, path);
    });
    menu->addAction("当前文档切换为表格…", w, [w] {
        if (auto* v = w->currentView())
            showTable(w, v->document()->filePath(), true);
    });
    menu->addSeparator();
    auto* search = bar->findChild<QMenu*>("searchMenu");
    int idx = 0;
    for (auto title :
         {"正则查找与替换…", "批量替换规则…", "高级筛选…", "模糊匹配…", "高频串提取…", "批量编码转换…", "全部提取…"}) {
        auto* a = menu->addAction(title, w, [w, idx] { openSearch(w, idx, idx == 5); });
        if (idx == 0) {
            search->addSeparator();
            search->addAction(a);
        }
        ++idx;
    }
    auto* folder = menu->addAction("目录查找与替换…", w, [w] { openSearch(w, 0, true); });
    folder->setShortcut(QKeySequence("Ctrl+Shift+F"));
    search->addAction(folder);
    menu->addAction("比较两个文件…", w, [w] { compare(w); });
    menu->addSeparator();
    for (bool xml : {false, true})
        for (bool check : {true, false})
            menu->addAction(QString(check ? "校验 " : "格式化 ") + (xml ? "XML" : "JSON"), w,
                            [=] { format(w, xml, check); });
    menu->addSeparator();
    auto* dual = menu->addAction("AI 对比、检索与工具…", w, [w] { showAssistant(w); });
    ai->addSeparator();
    ai->addAction(dual);
    installLargeFileTools(w);
}
} // namespace litetext::data
