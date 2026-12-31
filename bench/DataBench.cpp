#include "core/data/Table.h"
#include "core/data/Query.h"
#include "core/platform/ProcessMetrics.h"
#include "core/document/IEditorView.h"
#include "ui/MainWindow.h"
#include "ui/data/DataTools.h"
#include "core/async/SerialTaskQueue.h"
#include <QScopeGuard>
#include <QApplication>
#include "core/storage/AppPaths.h"
#include <QDialog>
#include <QDockWidget>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTableView>
#include <QTimer>
#include <QTreeWidget>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
using namespace litetext;
using namespace litetext::data;

static bool measureTable(const QString& path, int rows, QTextStream& out) {
    MainWindow w(false);
    QElapsedTimer clock;
    QTimer timer;
    qint64 first = -1;
    bool success = false;
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dlg)
            return;
        if (clock.elapsed() > 30000) {
            dlg->accept();
            return;
        }
        auto* table = dlg->findChild<QTableView*>();
        if (!table || !table->model()->rowCount())
            return;
        if (first < 0) {
            table->viewport()->repaint();
            first = clock.elapsed();
        }
        if (table->model()->rowCount() != rows)
            return;
        timer.stop();
        QElapsedTimer paint;
        paint.start();
        constexpr int frames = 100;
        for (int i = 0; i < frames; ++i) {
            table->verticalScrollBar()->setValue(5 * (i + 1));
            table->viewport()->repaint();
        }
        out << "table_ui_ms=" << first << " platform=" << QApplication::platformName()
            << " scroll_repaints_per_sec=" << frames * 1e9 / paint.nsecsElapsed() << Qt::endl;
        success = table->verticalScrollBar()->value() > 0;
        dlg->accept();
    });
    timer.start(10);
    clock.start();
    showTable(&w, path);
    return success;
}

static int measureRegex(QTextStream& out, bool quick) {
    MainWindow w(false);
    w.show();
    auto* view = w.currentView();
    auto* doc = view->document();
    const int count = quick ? 100 : 10000;
    const auto row = "KWD0001" + QByteArray(9992, 'a') + "\n";
    const auto text = row.repeated(count);
    view->setInitialContent(text, true);
    auto* menu = w.findChild<QMenu*>("dataMenu");
    for (auto* action : menu->actions())
        if (action->text().startsWith("正则"))
            action->trigger();
    auto* panel = w.findChild<QDockWidget*>("dataSearch");
    panel->findChild<QPlainTextEdit*>()->setPlainText(R"(KWD(\d+))");
    for (auto* e : panel->findChildren<QLineEdit*>())
        if (e->placeholderText().startsWith("替换为"))
            e->setText("ID-$1");
    auto* tree = panel->findChild<QTreeWidget*>();
    QPushButton *search = nullptr, *apply = nullptr;
    for (auto* b : panel->findChildren<QPushButton*>()) {
        if (b->text() == "查找并预览")
            search = b;
        if (b->text() == "应用勾选")
            apply = b;
    }
    if (!search || !apply)
        return 20;
    QApplication::processEvents();
    QElapsedTimer clock;
    clock.start();
    search->click();
    qint64 first = -1;
    while (!search->isEnabled() && clock.elapsed() < 30000) {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        if (first < 0 && tree->topLevelItemCount())
            first = clock.elapsed();
        QThread::msleep(1);
    }
    if (!apply->isEnabled())
        return 21;
    const auto preview = clock.restart();
    apply->click();
    const auto replace = clock.elapsed();
    if (doc->allBytes() != QByteArray(text).replace("KWD", "ID-"))
        return 22;
    clock.restart();
    doc->undo();
    const auto undo = clock.elapsed();
    if (doc->allBytes() != text)
        return 23;
    out << "regex_bytes=" << text.size() << " matches=" << count << " first_ms=" << first << " preview_ms=" << preview
        << " apply_ms=" << replace << " undo_ms=" << undo
        << " peak_MB=" << ProcessMetrics::captureCurrentProcess().peakWorkingSetBytes / 1e6 << Qt::endl;
    return 0;
}

static int measureDirectory(const QString& root, int files, QTextStream& out) {
    MainWindow w(false);
    w.show();
    for (auto* action : w.findChild<QMenu*>("dataMenu")->actions())
        if (action->text().startsWith("目录查找"))
            action->trigger();
    auto* panel = w.findChild<QDockWidget*>("dataSearch");
    panel->findChild<QLineEdit*>("searchDirectory")->setText(root);
    panel->findChild<QPlainTextEdit*>()->setPlainText(R"(KWD(\d+))");
    auto* list = panel->findChild<QTreeWidget*>();
    QPushButton *search = nullptr, *cancel = nullptr;
    for (auto* b : panel->findChildren<QPushButton*>()) {
        if (b->text() == "查找并预览")
            search = b;
        if (b->text() == "停止")
            cancel = b;
    }
    if (!search || !cancel)
        return 30;
    QApplication::processEvents();
    for (bool interrupt : {false, true}) {
        QElapsedTimer clock;
        clock.start();
        search->click();
        qint64 first = -1;
        while (!search->isEnabled() && clock.elapsed() < 30000) {
            QApplication::processEvents(QEventLoop::AllEvents, 10);
            if (first < 0 && list->topLevelItemCount()) {
                list->viewport()->repaint();
                first = clock.elapsed();
                if (interrupt)
                    cancel->click();
            }
            QThread::msleep(1);
        }
        if (first < 0 || !search->isEnabled())
            return 31;
        if (interrupt)
            out << "directory_ui_cancel_ms=" << clock.elapsed() - first << Qt::endl;
        else {
            out << "directory_ui_count=" << list->topLevelItemCount() << " first_ms=" << first
                << " total_ms=" << clock.elapsed() << Qt::endl;
            if (list->topLevelItemCount() != files)
                return 32;
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir profile;
    if (!profile.isValid()) return 1;
    litetext::AppPaths::setPortableBaseDir(profile.path());
    const auto shutdown = qScopeGuard(&litetext::SerialTaskQueue::waitForRetiredWorkers);
    const bool quick = app.arguments().contains("--quick");
    const int count = quick ? 10000 : 1000000;
    const int files = quick ? 50 : 5000;
    QTextStream out(stdout);
    if (app.arguments().contains("--regex"))
        return measureRegex(out, quick);
    QTemporaryDir dir;
    if (!dir.isValid())
        return 1;
    QElapsedTimer clock;
    Stop stop{false};
    if (app.arguments().contains("--filter")) {
        QString text = QString("中文词典" + QByteArray(87, '1') + "\n").repeated(count);
        Query q;
        q.mode = Mode::Filter;
        q.pattern = "词典\n1$";
        clock.start();
        auto result = analyze(text, q, stop);
        const auto elapsed = clock.elapsed();
        out << "filter_bytes=" << text.toUtf8().size() << " lines=" << result.count << " filter_ms=" << elapsed
            << Qt::endl;
        return result.output == text && result.count == count ? 0 : 33;
    }
    if (!app.arguments().contains("--directory-only")) {
        QTemporaryDir tableDir;
        if (!tableDir.isValid())
            return 1;
        QFile f(tableDir.filePath("table.csv"));
        if (!f.open(QIODevice::WriteOnly))
            return 2;
        const auto body = QByteArray(",123456789").repeated(18) + ",00000000\r\n";
        QCryptographicHash expected(QCryptographicHash::Sha256), actual(QCryptographicHash::Sha256);
        QByteArray block;
        block += "record_id" + body;
        for (int i = 0; i < count; ++i) {
            block += QByteArray::number(count - i).rightJustified(9, '0');
            block += body;
            if (i % 10000 == 9999) {
                expected.addData(QByteArrayView(block));
                if (f.write(block) != block.size())
                    return 3;
                block.clear();
            }
        }
        f.close();
        if (app.arguments().contains("--scroll"))
            return measureTable(f.fileName(), count, out) ? 0 : 24;
        Table table;
        clock.start();
        qint64 first = -1;
        if (!table.open(f.fileName(), ',', stop, [&](Table preview) {
                if (preview.row(1).size() == 20)
                    first = clock.elapsed();
            })) {
            out << table.error;
            return 4;
        }
        out << "CSV bytes=" << f.size() << " rows=" << table.order.size() << " cols=" << table.header.size()
            << " first129_ms=" << first << " index_ms=" << clock.restart() << " index_bytes=" << table.indexBytes()
            << Qt::endl;
        if (table.inconsistent || table.rows() != count + 1 || table.header.size() != 20 || first < 0)
            return 5;
        if (!table.write(
                {},
                [&](const char* data, int n) {
                    actual.addData(QByteArrayView(data, n));
                    return true;
                },
                stop) ||
            expected.result() != actual.result())
            return 6;
        out << "export_sha256=OK export_ms=" << clock.restart() << Qt::endl;
        if (!table.sort(0, Sort::Numeric, false, "", stop) || table.order.first() != count)
            return 7;
        out << "sort_ms=" << clock.restart() << Qt::endl;
        if (!table.filter(0, QRegularExpression("[02468]$"), false, stop) || table.order.size() != count / 2)
            return 8;
        out << "filter_ms=" << clock.restart() << Qt::endl;
        int fill = std::min(count / 2, 100000);
        if (!table.fill(1, 0, fill, "{n}", 1, 1, stop) || table.cell(table.order[fill - 1], 1) != QString::number(fill))
            return 9;
        out << "fill_rows=" << fill << " fill_ms=" << clock.elapsed()
            << " peak_MB=" << ProcessMetrics::captureCurrentProcess().peakWorkingSetBytes / 1e6 << Qt::endl;
    }
    if (app.arguments().contains("--table-only"))
        return 0;
    auto bytes = QByteArray("KWD0001\n") + QByteArray(99992, 'a');
    for (int i = 0; i < files; ++i) {
        QFile f(dir.filePath(QString::number(i) + ".txt"));
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
            return 10;
    }
    Query q;
    q.pattern = R"(KWD(\d+))";
    q.replacement = "ID-$1";
    qint64 first = -1, found = 0;
    clock.start();
    scanDirectory(dir.path(), {"*.txt"}, {}, q, stop, [&](FilePreview f) {
        if (!found)
            first = clock.elapsed();
        if (f.error.isEmpty() && f.hits.size() == 1 && f.hits.first().after == "ID-0001")
            ++found;
    });
    out << "files=" << found << " first_ms=" << first << " total_ms=" << clock.elapsed() << Qt::endl;
    if (found != files)
        return 11;
    qint64 after = -1;
    int delivered = 0;
    clock.start();
    scanDirectory(dir.path(), {"*.txt"}, {}, q, stop, [&](FilePreview) {
        ++delivered;
        stop = true;
        after = clock.elapsed();
    });
    out << "cancel_ms=" << clock.elapsed() - after << Qt::endl;
    if (delivered != 1)
        return 12;
    return measureDirectory(dir.path(), files, out);
}
