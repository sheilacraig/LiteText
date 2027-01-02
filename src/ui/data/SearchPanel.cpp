#include "SearchPanel.h"
#include "ui/MainWindow.h"
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace litetext::data {

SearchPanel::SearchPanel(MainWindow* host) : QDockWidget("检索与批量处理", host), w(host) {
    buildControls();
    connect(mode, &QComboBox::currentIndexChanged, this, &SearchPanel::updateOptions);
    connect(scope, &QComboBox::currentIndexChanged, this, &SearchPanel::updateOptions);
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
    connect(&replacement, &ReplaceOrchestrator::replacementFinished, this,
            [this](bool committed, qint64, qint64, const QString& message) {
        busy(false);
        if (committed) invalidate();
        else updateActions();
        status->setText(committed ? tr("已应用，可一步撤销") : message);
    });
    connect(&replacement, &ReplaceOrchestrator::statusChanged, status, &QLabel::setText);
    connect(cancel, &QPushButton::clicked, this, [this] {
        if (replacement.isReplacing()) return replacement.requestCancellation();
        if (stop)
            *stop = true;
    });
    connect(&tick, &QTimer::timeout, this, &SearchPanel::drain);
    busy(false);
    updateOptions();
}

void SearchPanel::buildControls() {
    auto* pane = new QWidget(this);
    conditions = new QWidget(pane);
    mode = new QComboBox;
    scope = new QComboBox;
    encoding = new QComboBox;
    directory = new QLineEdit;
    mask = new QLineEdit("*.txt;*.csv;*.tsv;*.md;*.json;*.xml");
    omit = new QLineEdit("*.bak;*~;*.tmp");
    pattern = new QPlainTextEdit;
    replace = new QLineEdit;
    sensitive = new QCheckBox("区分大小写");
    sensitive->setChecked(true);
    invert = new QCheckBox("反向");
    any = new QCheckBox("组内 OR");
    distance = new QSpinBox;
    list = new QTreeWidget;
    status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    preview = new QPushButton("查找并预览");
    apply = new QPushButton("应用勾选");
    extract = new QPushButton("提取到新标签");
    cancel = new QPushButton("停止");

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
    directoryRow = new QWidget;
    auto* row = new QHBoxLayout(directoryRow);
    row->setContentsMargins(0, 0, 0, 0);
    auto* browse = new QPushButton("选择目录…");
    row->addWidget(directory, 2);
    row->addWidget(browse);
    row->addWidget(new QLabel("包含"));
    row->addWidget(mask);
    row->addWidget(new QLabel("排除"));
    row->addWidget(omit);
    form->addWidget(directoryRow);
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
}

void SearchPanel::updateOptions() {
    auto type = Mode(mode->currentIndex());
    if (type == Mode::Convert)
        scope->setCurrentIndex(2);
    directoryRow->setVisible(scope->currentIndex() == 2);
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
}

SearchPanel::~SearchPanel() {
    disconnect(&replacement, nullptr, this, nullptr);
    replacement.cancel();
    if (stop)
        *stop = true;
}

void SearchPanel::closeEvent(QCloseEvent* event) {
    if (stop) {
        event->ignore();
        status->setText("任务正在进行，可先停止再关闭");
        return;
    }
    invalidate();
    inbox.reset();
    QDockWidget::closeEvent(event);
}

void SearchPanel::select(int index, bool dir) {
    if (!stop) {
        mode->setCurrentIndex(index);
        scope->setCurrentIndex(dir ? 2 : 0);
        pattern->setFocus();
    }
}

void SearchPanel::cancelReadOnlyTask() {
    if (replacement.isReplacing()) replacement.cancel();
    if (stop && !writing)
        *stop = true;
}

void SearchPanel::updateActions() {
    const bool idle = !stop;
    apply->setEnabled(idle && std::any_of(files.cbegin(), files.cend(), [](const auto& f) { return f.changed; }));
    extract->setEnabled(idle && !files.isEmpty() && (!failures || folder) && plan.mode != Mode::Convert);
}

void SearchPanel::busy(bool active) {
    conditions->setEnabled(!active);
    preview->setEnabled(!active);
    cancel->setEnabled(active);
    apply->setEnabled(false);
    extract->setEnabled(false);
    if (active)
        stop = std::make_shared<std::atomic<bool>>(false);
    else {
        delete pathObserver;
        pathObserver = nullptr;
        stop.reset();
    }
}

void SearchPanel::invalidate() {
    if (stop)
        return;
    stopLocating();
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
