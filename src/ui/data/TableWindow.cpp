#include "DataTools.h"
#include "TableGrid.h"
#include "core/io/FileIO.h"
#include "core/document/IEditorView.h"
#include "core/async/SerialTaskQueue.h"
#include "ui/MainWindow.h"
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QHeaderView>
#include <QTableView>
#include <QMenu>
#include <QToolButton>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QCloseEvent>
#include <QTimer>
#include <cmath>
#include <mutex>

namespace litetext::data {
namespace {
struct ExportGuard {
    ExportGuard() { beginBackgroundDiskWrite(); }
    ~ExportGuard() { endBackgroundDiskWrite(); }
};
struct Preview {
    std::mutex mutex;
    std::unique_ptr<Table> first;
};
class Sheet final : public QDialog {
    MainWindow* host;
    QTableView* grid = new QTableView(this);
    TableGrid model;
    QAction* escapeFormulas = nullptr;
    QLabel* state = new QLabel(this);
    QPushButton* cancel = new QPushButton("取消任务", this);
    QWidget* tools = new QWidget(this);
    QHBoxLayout* bar = new QHBoxLayout(tools);
    SerialTaskQueue queue;
    std::shared_ptr<Stop> stop;
    QTimer poll;
    bool current;
    bool readOnly = false;
    QMenu* fillMenu = nullptr;
    QPushButton* applyButton = nullptr;
    uint64_t docId = 0, version = 0;
    int column() const {
        auto* h = grid->horizontalHeader();
        const int cur = grid->currentIndex().column();
        if (cur >= 0 && cur < model.columnCount() && !h->isSectionHidden(cur)) return cur;
        for (int i = 0; i < h->count(); ++i) {
            const int logical = h->logicalIndex(i);
            if (!h->isSectionHidden(logical)) return logical;
        }
        return -1;
    }
    void info() {
        state->setText(QString("%1 行  ·  %2 列  ·  列数异常 %3 行  ·  首行已冻结  ·  可拖动列标题调整顺序")
                           .arg(model.rowCount())
                           .arg(model.columnCount())
                           .arg(model.table.inconsistent));
    }
    QMenu* menu(QString title) {
        auto* b = new QToolButton(tools);
        b->setText(title);
        b->setPopupMode(QToolButton::InstantPopup);
        auto* m = new QMenu(b);
        b->setMenu(m);
        bar->addWidget(b);
        return m;
    }
    template <typename Work> void job(QString label, Work work, bool dirty = false, std::function<void()> done = {}, bool resetView = true) {
        if (stop)
            return;
        model.locked = true;
        tools->setEnabled(false);
        cancel->setEnabled(true);
        state->setText(label);
        auto token = stop = std::make_shared<Stop>(false);
        auto next = std::make_shared<Table>(model.table);
        next->error.clear();
        queue.submit(
            [=] {
                if (!work(*next, *token) && next->error.isEmpty())
                    next->error = "操作未完成，请检查输入和源文件";
            },
            [=, this](bool ok) {
                poll.stop();
                cancel->setEnabled(false);
                tools->setEnabled(true);
                model.locked = readOnly || model.table.inconsistent;
                stop.reset();
                if (!ok || !next->error.isEmpty()) {
                    state->setText(*token ? "已取消" : ok ? next->error : "源文件变化或操作失败");
                    if (!model.table.rows() || property("loading").toBool()) {
                        setProperty("loading", false);
                        model.reset({});
                        tools->setEnabled(false);
                    }
                    return;
                }
                setProperty("loading", false);
                if (resetView) model.reset(std::move(*next));
                model.locked = readOnly || model.table.inconsistent;
                fillMenu->setEnabled(!model.locked);
                if (current) applyButton->setEnabled(!model.locked);
                model.dirty |= dirty;
                info();
                if (done)
                    done();
            });
    }
    void fill(int kind) {
        if (model.locked || model.readFailed) return;
        int col = column(), first = std::max(0, grid->currentIndex().row());
        if (col < 0 || first >= model.rowCount())
            return;
        bool ok = false;
        QString pattern;
        int start = 1, step = 1;
        if (kind == 2) {
            pattern = "{n}";
            start = QInputDialog::getInt(this, "序列编号", "起点", 1, -1000000000, 1000000000, 1, &ok);
            if (!ok)
                return;
            step = QInputDialog::getInt(this, "序列编号", "步长", 1, -1000000000, 1000000000, 1, &ok);
        } else {
            const QVariant rawVal = model.index(first, col).data(Qt::EditRole);
            if (model.readFailed || !rawVal.isValid()) {
                state->setText("源文件已变化或读取失败，请重新打开表格");
                return;
            }
            QString value = rawVal.toString();
            pattern = QInputDialog::getText(this, kind ? "快速填充" : "自动填充",
                                            kind ? "为当前单元格输入示例，推断前后缀、截取或大小写"
                                                 : "常量或模板，{value} 原值，{1} 第一列，{n} 序号",
                                            QLineEdit::Normal, value, &ok);
            if (ok && kind) {
                pattern = Table::infer(value, pattern);
                if (pattern.isEmpty()) {
                    state->setText("无法从示例推断规则，请用自动填充");
                    return;
                }
            }
        }
        if (!ok)
            return;
        const int count = QInputDialog::getInt(
            this, "确认填充", QString("从当前行向下覆盖「%1」列，规则 %2\n行数").arg(model.table.header[col], pattern),
            model.rowCount() - first, 1, model.rowCount() - first, 1, &ok);
        if (ok)
            job(
                "正在填充…",
                [=](Table& t, const Stop& s) { return t.fill(col, first, count, pattern, start, step, s); }, true);
    }
    void filter(bool invert) {
        int c = column();
        if (c < 0) return state->setText("请先显示至少一列");
        bool ok;
        auto text = QInputDialog::getText(this, "按当前列筛选", "正则条件，^$ 匹配空字段。重复筛选可叠加",
                                          QLineEdit::Normal, "^$", &ok);
        if (!ok)
            return;
        job("正在筛选…", [=](Table& t, const Stop& s) { return t.filter(c, QRegularExpression(text), invert, s); });
    }
    void sort(Sort type) {
        int c = column();
        if (c < 0) return state->setText("请先显示至少一列");
        QString format;
        bool ok = true;
        if (type == Sort::Date)
            format = QInputDialog::getText(this, "日期排序", "日期时间格式", QLineEdit::Normal, "yyyy-MM-dd", &ok);
        if (!ok)
            return;
        bool desc = type != Sort::Random &&
                    QInputDialog::getItem(this, "排序", "当前列排序方向", {"升序", "降序"}, 0, false, &ok) == "降序";
        if (!ok)
            return;
        job(
            "正在排序…",
            [=](Table& t, const Stop& s) { return t.sort(c, type, desc, format, s); },
            false,
            [this] {
                if (model.table.lastSortInvalid > 0)
                    state->setText(state->text() +
                                   QString("  ·  注意：其中 %1 行无法按所选格式解析，已归于极端位置")
                                       .arg(model.table.lastSortInvalid));
            });
    }
    void stats() {
        const int c = column();
        if (c < 0) return state->setText("请先显示至少一列");
        auto message = std::make_shared<QString>();
        job(
            "正在统计…",
            [=](Table& t, const Stop& s) {
                double sum = 0;
                int n = 0, total = 0;
                QVector<bool> selected(t.rows());
                for (int id : t.order)
                    selected[id] = true;
                for (int id = 1; id < t.rows(); ++id) {
                    if (s)
                        return false;
                    if (!selected[id])
                        continue;
                    bool ok;
                    auto x = t.cell(id, c);
                    if (!x.isEmpty())
                        ++total;
                    double val = x.toDouble(&ok);
                    if (ok && std::isfinite(val)) {
                        sum += val;
                        ++n;
                    }
                }
                *message = QString("%1  ·  非空 %2  ·  数值 %3  ·  和 %4  ·  均值 %5")
                               .arg(t.header[c], QString::number(total), QString::number(n),
                                    QString::number(sum, 'g', 15),
                                    n ? QString::number(sum / n, 'g', 15) : QStringLiteral("—"));
                return true;
            },
            false, [this, message] { state->setText(*message); }, false);
    }
    void output(Transform op, bool back = false, bool pick = false) {
        Export spec;
        spec.escapeFormulas = !back && escapeFormulas->isChecked();
        spec.key = column();
        if (spec.key < 0) {
            state->setText("当前没有可见列，请先点击“显示全部列”");
            return;
        }
        spec.transform = op;
        spec.separator = model.table.separator;
        if (model.table.inconsistent) {
            QMessageBox::warning(this, "无损保护", "检测到列数不一致，请先在原文修正后重新打开。");
            return;
        }
        if (op == Transform::Plain) {
            auto* h = grid->horizontalHeader();
            for (int i = 0; i < h->count(); ++i) {
                int c = h->logicalIndex(i);
                if (!h->isSectionHidden(c) && (!pick || grid->selectionModel()->isColumnSelected(c, {})))
                    spec.columns << c;
            }
            if (spec.columns.isEmpty()) {
                state->setText(pick ? "请点击表头选择要提取的列" : "当前没有可见列，请先点击“显示全部列”");
                return;
            }
        }
        QString other;
        if (op == Transform::Join) {
            other = QFileDialog::getOpenFileName(this, "左关联表格", {}, "表格 (*.csv *.tsv)");
            if (other.isEmpty())
                return;
        }
        bool ok = true;
        if (op == Transform::Join || op == Transform::Merge || op == Transform::Pivot) {
            spec.other = QInputDialog::getInt(this, "列号",
                                              op == Transform::Join ? "右表键列（从 1 开始）"
                                                                    : "当前列为键，输入另一列原始列号（从 1 开始）",
                                              op == Transform::Join ? 1 : 2, 1,
                                              op == Transform::Join ? INT_MAX : model.columnCount(), 1, &ok) -
                         1;
            if (!ok)
                return;
        }
        if (op == Transform::Pivot) {
            spec.value = QInputDialog::getInt(this, "透视", "值列原始列号，重复值按分隔符合并", 3, 1,
                                              model.columnCount(), 1, &ok) -
                         1;
            if (!ok)
                return;
        }
        if (op == Transform::Split || op == Transform::Merge || op == Transform::Combine || op == Transform::Pivot) {
            spec.argument = QInputDialog::getText(this, "字段处理", "分隔符", QLineEdit::Normal, "|", &ok);
            if (!ok)
                return;
        }
        QString path;
        if (!back) {
            QString selectedFilter;
            path = QFileDialog::getSaveFileName(this, "导出当前行 · 按扩展名转换格式", {}, "CSV (*.csv);;TSV (*.tsv)",
                                                &selectedFilter);
            if (path.isEmpty())
                return;
            const bool appended = !path.endsWith(".tsv", Qt::CaseInsensitive) && !path.endsWith(".csv", Qt::CaseInsensitive);
            if (appended) {
                path += selectedFilter.contains("TSV", Qt::CaseInsensitive) ? ".tsv" : ".csv";
            }
            for (int i = 0; i < host->tabCount(); ++i) {
                const auto* view = host->viewAt(i);
                if (!view || !view->document()) continue;
                const auto open = view->document()->filePath();
                if (!open.isEmpty() && FileIO::isSameFile(path, open)) {
                    state->setText("导出目标已在编辑器打开，请另选路径");
                    return;
                }
            }
            for (auto src : {model.table.path(), other})
                if (!src.isEmpty() && FileIO::isSameFile(path, src)) {
                    state->setText("请导出到不同文件，避免覆盖表格源文件");
                    return;
                }
            if (appended && QFileInfo::exists(path)) {
                QMessageBox box(QMessageBox::Question, "覆盖文件", path + " 已存在，确认覆盖？",
                                QMessageBox::Yes | QMessageBox::No, this);
                box.setTextFormat(Qt::PlainText);
                box.setDefaultButton(QMessageBox::No);
                if (box.exec() != QMessageBox::Yes) return;
            }
            spec.separator = path.endsWith(".tsv", Qt::CaseInsensitive) ? '\t' : ',';
        } else {
            bool allColumnsInOrder = spec.columns.size() == model.table.header.size();
            for (int i = 0; allColumnsInOrder && i < spec.columns.size(); ++i)
                allColumnsInOrder = spec.columns.at(i) == i;
            const bool orderChanged = !model.table.isOriginalOrder();
            const bool changed = model.table.hasEdits() || model.dirty || orderChanged || !allColumnsInOrder;
            QString message;
            if (!changed) {
                message = QStringLiteral("将当前 %1 行和 %2 个可见列写回编辑区？内容与打开时一致，可一步撤销。")
                              .arg(model.rowCount())
                              .arg(spec.columns.size());
            } else {
                message = QStringLiteral(
                    "将当前 %1 行和 %2 个可见列写回编辑区？\n"
                    "隐藏列与筛掉的行将被移除；未修改的单元格保留原有引号格式与换行，"
                    "被编辑的单元格按当前分隔符重新编码，可一步撤销。")
                              .arg(model.rowCount())
                              .arg(spec.columns.size());
            }
            if (QMessageBox::question(this, "回到原文", message) != QMessageBox::Yes)
                return;
        }
        auto bytes = std::make_shared<QByteArray>();
        const auto expected = FileIO::queryDiskMeta(path);
        // 排队时即登记写入，任务取消或异常退出时也能释放计数。
        auto guard = back ? nullptr : std::make_shared<ExportGuard>();
        job(
            "正在流式导出…",
            [=](Table& t, const Stop& s) {
                (void)guard;
                Table right;
                if (!other.isEmpty() &&
                    (!right.open(other, other.endsWith(".tsv", Qt::CaseInsensitive) ? '\t' : ',', s) ||
                     right.inconsistent)) {
                    t.error = right.error.isEmpty() ? "右表列数不一致" : right.error;
                    return false;
                }
                auto stream = [&](const auto& sink) {
                    return t.write(spec, sink, s, other.isEmpty() ? nullptr : &right);
                };
                if (back)
                    return stream([&](const char* chunk, int n) {
                        if (bytes->size() + n > FileLimits::regularBytes)
                            return false;
                        bytes->append(chunk, n);
                        return true;
                    });
                auto result = FileIO::atomicSave(path, false, &expected, stream);
                if (result.error != SaveError::None) {
                    t.error = result.errorMessage;
                    return false;
                }
                return true;
            },
            false,
            [=, this] {
                if (!back) {
                    state->setText("已导出 " + path);
                    return;
                }
                auto* view = host->currentView();
                auto* doc = view ? view->document() : nullptr;
                if (!doc || doc->docId() != docId || doc->contentVersion() != version || doc->isPaged() ||
                    doc->byteLength() < 0) {
                    state->setText("文档已变化或只读，未写回");
                    return;
                }
                bool identical = doc->byteLength() == bytes->size();
                for (qsizetype offset = 0; identical && offset < bytes->size();) {
                    const qsizetype n = std::min<qsizetype>(256 * 1024, bytes->size() - offset);
                    const QByteArray current = doc->readRange(offset, n);
                    identical = current.size() == n &&
                        QByteArrayView(current) == QByteArrayView(bytes->constData() + offset, n);
                    offset += n;
                }
                if (!identical &&
                    !doc->replaceRange(0, doc->byteLength(), *bytes, version)) {
                    state->setText("文档已变化或只读，未写回");
                    return;
                }
                model.dirty = false;
                accept();
            }, false);
    }

  public:
    Sheet(MainWindow* w, const QString& path, bool active) : QDialog(w), host(w), current(active) {
        setWindowTitle("表格 · " + (active ? QString("当前文档") : path));
        state->setTextFormat(Qt::PlainText);
        resize(1080, 640);
        auto* layout = new QVBoxLayout(this);
        bar->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(tools);
        layout->addWidget(grid, 1);
        auto* bottom = new QHBoxLayout;
        bottom->addWidget(state, 1);
        bottom->addWidget(cancel);
        layout->addLayout(bottom);
        grid->setModel(&model);
        grid->setAlternatingRowColors(true);
        grid->setWordWrap(false);
        grid->horizontalHeader()->setSectionsMovable(true);
        grid->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        connect(cancel, &QPushButton::clicked, this, [this] {
            if (stop)
                *stop = true;
        });
        auto* cols = menu("列");
        cols->addAction("隐藏当前列", this, [this] {
            const int c = column();
            if (c >= 0) grid->hideColumn(c);
        });
        cols->addAction("显示全部列", this, [this] {
            for (int c = 0; c < model.columnCount(); ++c)
                grid->showColumn(c);
        });
        cols->addAction("提取选中列…", this, [this] { output(Transform::Plain, false, true); });
        fillMenu = menu("填充");
        int index = 0;
        for (auto title : {"自动填充…", "快速填充…", "序列编号…"}) {
            fillMenu->addAction(title, this, [this, index] { fill(index); });
            ++index;
        }
        auto* sorting = menu("排序");
        index = 0;
        for (auto title : {"文本", "数值", "日期时间", "IPv4", "行长", "频次", "随机"}) {
            sorting->addAction(title, this, [this, index] { sort(Sort(index)); });
            ++index;
        }
        auto* filters = menu("筛选");
        filters->addAction("保留匹配…", this, [this] { filter(false); });
        filters->addAction("排除匹配…", this, [this] { filter(true); });
        filters->addAction("恢复所有行及原顺序", this, [this] {
            job("恢复中…", [](Table& t, const Stop&) {
                t.resetRows();
                return true;
            });
        });
        auto* exportMenu = menu("转换与导出");
        index = 0;
        for (auto title : {"导出可见列…", "拆分当前列…", "合并两列…", "按当前列合并行…", "按当前列左关联…", "转置…",
                           "透视…", "逆透视…"}) {
            exportMenu->addAction(title, this, [this, index] { output(Transform(index)); });
            ++index;
        }
        exportMenu->addSeparator();
        escapeFormulas = exportMenu->addAction("导出时为疑似公式添加单引号");
        escapeFormulas->setCheckable(true);
        auto* statistics = new QPushButton("统计当前列", tools);
        bar->addWidget(statistics);
        connect(statistics, &QPushButton::clicked, this, [this] { stats(); });
        bar->addStretch();
        auto* text = new QPushButton(current ? "应用到原文" : "打开原文", tools);
        applyButton = text;
        bar->addWidget(text);
        connect(text, &QPushButton::clicked, this, [this, path] {
            if (current)
                output(Transform::Plain, true);
            else if (close())
                host->requestOpenFile(path);
        });
        char sep = path.endsWith(".tsv", Qt::CaseInsensitive) ? '\t' : ',';
        if (current) {
            auto* view = w->currentView();
            auto* doc = view ? view->document() : nullptr;
            if (!doc) return;
            readOnly = doc->isReadOnly() || doc->isApplyingReplacement();
            docId = doc->docId();
            version = doc->contentVersion();
            tools->setEnabled(false);
            state->setText("正在读取原文…");
            stop = std::make_shared<Stop>(false);
            auto bytes = std::make_shared<QByteArray>();
            const auto total = doc->byteLength();
            bytes->reserve(total);
            connect(&poll, &QTimer::timeout, this, [this, bytes, total, sep] {
                auto* view = host->currentView();
                auto* doc = view ? view->document() : nullptr;
                const auto n = std::min<qint64>(1024 * 1024, total - bytes->size());
                if (stop && !*stop && doc && doc->docId() == docId && !doc->isApplyingReplacement() &&
                    doc->contentVersion() == version && doc->byteLength() == total) {
                    auto part = doc->readRange(bytes->size(), n);
                    if (part.size() == n) {
                        bytes->append(part);
                        if (bytes->size() < total) return;
                        poll.stop();
                        stop.reset();
                        job("正在解析原文…", [bytes, sep](Table& t, const Stop& s) {
                            return t.parse(std::move(*bytes), sep, s);
                        });
                        return;
                    }
                }
                poll.stop();
                stop.reset();
                cancel->setEnabled(false);
                state->setText("读取已取消或原文已变化");
            });
            poll.start(0);
        } else {
            auto snapshot = std::make_shared<Preview>();
            setProperty("loading", true);
            connect(&poll, &QTimer::timeout, this, [this, snapshot] {
                std::lock_guard lock(snapshot->mutex);
                if (snapshot->first) {
                    model.reset(std::move(*snapshot->first));
                    snapshot->first.reset();
                    poll.stop();
                }
            });
            poll.start(25);
            job("正在建立记录索引，首屏只读…", [=](Table& t, const Stop& s) {
                return t.open(path, sep, s, [snapshot](Table page) {
                    std::lock_guard lock(snapshot->mutex);
                    snapshot->first = std::make_unique<Table>(std::move(page));
                });
            });
        }
    }
    void reject() override {
        if (stop) {
            *stop = true;
            state->setText("正在取消，请等待任务结束");
            return;
        }
        if (model.dirty &&
            QMessageBox::question(this, "关闭表格", "关闭后将丢弃表格中的临时编辑，已导出的文件不会改变。继续？") !=
                QMessageBox::Yes)
            return;
        QDialog::reject();
    }
    ~Sheet() override {
        if (stop)
            *stop = true;
    }
};
} // namespace
void showTable(MainWindow* w, const QString& path, bool current) {
    if (!w) return;
    auto* view = w->currentView();
    auto* doc = view ? view->document() : nullptr;
    if (current && (!doc || doc->isPaged() || doc->isApplyingReplacement())) {
        QMessageBox::information(w, "表格", "请用「打开 CSV/TSV」直接选择大文件。");
        return;
    }
    Sheet sheet(w, path, current);
    sheet.exec();
}
} // namespace litetext::data
