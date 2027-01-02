#include "LargeFileDialogs.h"
#include "core/document/IEditorView.h"
#include "ui/MainWindow.h"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QStatusBar>
#include "core/io/FileIO.h"
#include <QVBoxLayout>

namespace litetext::data::largefileui {

void showExternalSortDedupeDialog(MainWindow* w) {
    QDialog dlg(w);
    dlg.setObjectName(QStringLiteral("largeFileSortDedupeDialog"));
    dlg.setWindowTitle(QStringLiteral("大文件外部排序与保序去重"));
    dlg.resize(560, 340);

    auto* root = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout();

    auto* srcEdit = new QLineEdit(&dlg);
    auto* srcBtn = new QPushButton(QStringLiteral("浏览…"), &dlg);
    auto* srcRow = new QHBoxLayout();
    srcRow->addWidget(srcEdit, 1);
    srcRow->addWidget(srcBtn);
    form->addRow(QStringLiteral("源文件："), srcRow);

    auto* outEdit = new QLineEdit(&dlg);
    auto* outBtn = new QPushButton(QStringLiteral("另存为…"), &dlg);
    auto* outRow = new QHBoxLayout();
    outRow->addWidget(outEdit, 1);
    outRow->addWidget(outBtn);
    form->addRow(QStringLiteral("输出文件："), outRow);

    auto* modeCombo = new QComboBox(&dlg);
    modeCombo->addItems({QStringLiteral("外部归并排序（支持超内存大文件）"),
                         QStringLiteral("外部保序去重（严格保持首次出现顺序）")});
    form->addRow(QStringLiteral("操作模式："), modeCombo);

    auto* caseCheck = new QCheckBox(QStringLiteral("区分大小写"), &dlg);
    caseCheck->setChecked(true);
    auto* descCheck = new QCheckBox(QStringLiteral("降序排列"), &dlg);
    auto* numCheck = new QCheckBox(QStringLiteral("按数值大小比较"), &dlg);
    auto* uniqueCheck = new QCheckBox(QStringLiteral("排序同时去除重复行"), &dlg);
    auto* optRow = new QHBoxLayout();
    optRow->addWidget(caseCheck);
    optRow->addWidget(descCheck);
    optRow->addWidget(numCheck);
    optRow->addWidget(uniqueCheck);
    optRow->addStretch();
    form->addRow(QStringLiteral("选项："), optRow);

    auto* tmpEdit = new QLineEdit(&dlg);
    tmpEdit->setPlaceholderText(QStringLiteral("留空则使用输出文件所在目录的临时子目录（完成后自动清理）"));
    auto* tmpBtn = new QPushButton(QStringLiteral("选择目录…"), &dlg);
    auto* tmpRow = new QHBoxLayout();
    tmpRow->addWidget(tmpEdit, 1);
    tmpRow->addWidget(tmpBtn);
    form->addRow(QStringLiteral("临时目录："), tmpRow);
    root->addLayout(form);

    auto* hint = new QLabel(
        QStringLiteral("提示：输出将通过安全流式写入生成新文件，绝不覆盖源文件；执行前会自动预检可用磁盘空间。"), &dlg);
    hint->setWordWrap(true);
    root->addWidget(hint);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("开始执行"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("关闭"));
    root->addWidget(buttons);

    auto suggestOutput = [&]() {
        const QFileInfo fi(srcEdit->text().trimmed());
        if (!fi.exists()) return;
        const QString suffix = modeCombo->currentIndex() == 0 ? QStringLiteral(".sorted") : QStringLiteral(".deduped");
        const QString ext = fi.completeSuffix().isEmpty() ? QString() : (QStringLiteral(".") + fi.completeSuffix());
        outEdit->setText(fi.absolutePath() + QLatin1Char('/') + fi.baseName() + suffix + ext);
    };
    if (auto* v = w->currentView(); v && v->document() && !v->document()->isUntitled()) {
        srcEdit->setText(v->document()->filePath());
        suggestOutput();
    }

    auto syncMode = [&]() {
        const bool isSort = modeCombo->currentIndex() == 0;
        descCheck->setVisible(isSort);
        numCheck->setVisible(isSort);
        uniqueCheck->setVisible(isSort);
    };
    syncMode();
    QObject::connect(modeCombo, &QComboBox::currentIndexChanged, &dlg, [&](int) {
        syncMode();
        if (outEdit->text().trimmed().isEmpty()) suggestOutput();
    });
    QObject::connect(srcBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto p = QFileDialog::getOpenFileName(&dlg, QStringLiteral("选择源大文件"));
        if (!p.isEmpty()) {
            srcEdit->setText(p);
            suggestOutput();
        }
    });
    QObject::connect(outBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto p = QFileDialog::getSaveFileName(&dlg, QStringLiteral("选择输出文件"), outEdit->text(),
                                                     {}, nullptr, QFileDialog::DontConfirmOverwrite);
        if (!p.isEmpty()) outEdit->setText(p);
    });
    QObject::connect(tmpBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto d = QFileDialog::getExistingDirectory(&dlg, QStringLiteral("选择临时目录"));
        if (!d.isEmpty()) tmpEdit->setText(d);
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    bool submitting = false;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (submitting) return;
        QScopedValueRollback<bool> busy(submitting, true);
        const QString srcPath = srcEdit->text().trimmed();
        const QString outPath = outEdit->text().trimmed();
        if (outPath.isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("大文件处理"), QStringLiteral("请指定输出文件路径。"));
            return;
        }
        QString err;
        auto source = resolveSourceFile(w, srcPath, err);
        if (!source) {
            QMessageBox::warning(&dlg, QStringLiteral("大文件处理"), err);
            return;
        }
        if (FileIO::canonicalPathKey(source->path) == FileIO::canonicalPathKey(outPath)) {
            QMessageBox::warning(&dlg, QStringLiteral("大文件处理"), QStringLiteral("输出文件不能与源文件相同。"));
            return;
        }
        if (!confirmOutput(w, &dlg, outPath)) return;
        const bool isSort = modeCombo->currentIndex() == 0;
        // 在 GUI 线程提取全部控件参数，禁止工作线程访问任何 QWidget。
        ExternalSortOptions sortOpts;
        sortOpts.caseSensitive = caseCheck->isChecked();
        sortOpts.descending = descCheck->isChecked();
        sortOpts.numeric = numCheck->isChecked();
        sortOpts.unique = uniqueCheck->isChecked();
        sortOpts.tempDir = tmpEdit->text().trimmed();
        ExternalDedupeOptions dedupeOpts;
        dedupeOpts.caseSensitive = sortOpts.caseSensitive;
        dedupeOpts.tempDir = sortOpts.tempDir;

        ExternalOpResult result;
        const bool completed = runWithProgress(
            &dlg,
            isSort ? QStringLiteral("大文件外部排序") : QStringLiteral("大文件外部去重"),
            isSort ? QStringLiteral("正在执行外部归并排序…") : QStringLiteral("正在执行外部保序去重…"),
            [source, outPath, isSort, sortOpts, dedupeOpts](const std::atomic<bool>& stop,
                                                            const LargeFileOps::Progress& prog) {
                if (isSort) return LargeFileOps::sortExternal(*source, outPath, sortOpts, stop, prog);
                return LargeFileOps::dedupeExternal(*source, outPath, dedupeOpts, stop, prog);
            },
            result);
        if (!completed) {
            w->statusBar()->showMessage(QStringLiteral("大文件操作已取消。"), 4000);
            return;
        }
        if (!result.ok) {
            QMessageBox::warning(&dlg, QStringLiteral("执行失败"), result.error);
            return;
        }
        const QString summary = QStringLiteral("处理完成！\n输入行数：%1\n输出行数：%2\n临时文件峰值：%3\n输出路径：%4")
                                    .arg(result.inputLines)
                                    .arg(result.outputLines)
                                    .arg(formatBytes(result.tempPeakBytes))
                                    .arg(outPath);
        if (QMessageBox::question(&dlg, QStringLiteral("大文件处理完成"),
                                  summary + QStringLiteral("\n\n是否在 LiteText 中打开结果文件？"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
            w->requestOpenFile(outPath);
        }
        dlg.accept();
    });

    dlg.exec();
}

void showSplitFileDialog(MainWindow* w) {
    QDialog dlg(w);
    dlg.setObjectName(QStringLiteral("largeFileSplitDialog"));
    dlg.setWindowTitle(QStringLiteral("拆分大文件"));
    dlg.resize(520, 270);

    auto* root = new QVBoxLayout(&dlg);
    auto* form = new QFormLayout();

    auto* srcEdit = new QLineEdit(&dlg);
    auto* srcBtn = new QPushButton(QStringLiteral("浏览…"), &dlg);
    auto* srcRow = new QHBoxLayout();
    srcRow->addWidget(srcEdit, 1);
    srcRow->addWidget(srcBtn);
    form->addRow(QStringLiteral("源文件："), srcRow);

    auto* modeCombo = new QComboBox(&dlg);
    modeCombo->addItems({QStringLiteral("按大小拆分（每份字节上限）"),
                         QStringLiteral("按行数拆分（每份固定行数）"),
                         QStringLiteral("按份数平均拆分")});
    form->addRow(QStringLiteral("拆分方式："), modeCombo);

    auto* valEdit = new QLineEdit(QStringLiteral("50 MB"), &dlg);
    form->addRow(QStringLiteral("参数值："), valEdit);

    auto* dirEdit = new QLineEdit(&dlg);
    auto* dirBtn = new QPushButton(QStringLiteral("选择目录…"), &dlg);
    auto* dirRow = new QHBoxLayout();
    dirRow->addWidget(dirEdit, 1);
    dirRow->addWidget(dirBtn);
    form->addRow(QStringLiteral("输出目录："), dirRow);

    auto* bomCheck = new QCheckBox(QStringLiteral("若源文件带 UTF-8 BOM，各拆分文件保留 BOM"), &dlg);
    bomCheck->setChecked(true);
    form->addRow(QString(), bomCheck);
    root->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("开始拆分"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("关闭"));
    root->addWidget(buttons);

    if (auto* v = w->currentView(); v && v->document() && !v->document()->isUntitled()) {
        const QString p = v->document()->filePath();
        srcEdit->setText(p);
        dirEdit->setText(QFileInfo(p).absolutePath());
    }
    QObject::connect(modeCombo, &QComboBox::currentIndexChanged, &dlg, [&](int idx) {
        if (idx == 0) valEdit->setText(QStringLiteral("50 MB"));
        else if (idx == 1) valEdit->setText(QStringLiteral("100000"));
        else valEdit->setText(QStringLiteral("4"));
    });
    QObject::connect(srcBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto p = QFileDialog::getOpenFileName(&dlg, QStringLiteral("选择要拆分的源文件"));
        if (!p.isEmpty()) {
            srcEdit->setText(p);
            if (dirEdit->text().trimmed().isEmpty()) dirEdit->setText(QFileInfo(p).absolutePath());
        }
    });
    QObject::connect(dirBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto d = QFileDialog::getExistingDirectory(&dlg, QStringLiteral("选择拆分输出目录"), dirEdit->text());
        if (!d.isEmpty()) dirEdit->setText(d);
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    bool submitting = false;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (submitting) return;
        QScopedValueRollback<bool> busy(submitting, true);
        QString err;
        auto source = resolveSourceFile(w, srcEdit->text().trimmed(), err);
        if (!source) {
            QMessageBox::warning(&dlg, QStringLiteral("拆分大文件"), err);
            return;
        }
        SplitOptions opts;
        opts.mode = SplitMode(modeCombo->currentIndex());
        opts.outputDir = dirEdit->text().trimmed();
        opts.preserveBom = bomCheck->isChecked();
        if (opts.mode == SplitMode::ByBytes) {
            if (!parseByteAmount(valEdit->text(), opts.value) || opts.value <= 0) {
                QMessageBox::warning(&dlg, QStringLiteral("拆分大文件"), QStringLiteral("请输入有效的每份大小（如 50 MB）。"));
                return;
            }
            if ((source->size + opts.value - 1) / opts.value > 10'000) {
                QMessageBox::warning(&dlg, QStringLiteral("拆分大文件"),
                                     QStringLiteral("按当前分片大小预计将超过 10,000 个文件，请调大分片大小。"));
                return;
            }
        } else {
            bool okVal = false;
            opts.value = valEdit->text().trimmed().toLongLong(&okVal);
            if (!okVal || opts.value <= 0) {
                QMessageBox::warning(&dlg, QStringLiteral("拆分大文件"), QStringLiteral("请输入大于 0 的整数。"));
                return;
            }
            if (opts.mode == SplitMode::ByParts && opts.value > 10'000) {
                QMessageBox::warning(&dlg, QStringLiteral("拆分大文件"), QStringLiteral("拆分份数不能超过 10,000 份。"));
                return;
            }
        }
        ExternalOpResult result;
        const bool completed = runWithProgress(
            &dlg, QStringLiteral("拆分大文件"), QStringLiteral("正在按行与 UTF-8 边界拆分文件…"),
            [=](const std::atomic<bool>& stop, const LargeFileOps::Progress& prog) {
                return LargeFileOps::splitFile(*source, opts, stop, prog);
            },
            result);
        if (!completed) {
            w->statusBar()->showMessage(QStringLiteral("大文件操作已取消。"), 4000);
            return;
        }
        if (!result.ok) {
            QMessageBox::warning(&dlg, QStringLiteral("拆分失败"), result.error);
            return;
        }
        QMessageBox::information(&dlg, QStringLiteral("拆分完成"),
                                 QStringLiteral("已拆分为 %1 个文件（总计 %2 行），保存至：\n%3")
                                     .arg(result.outputFiles.size())
                                     .arg(result.outputLines)
                                     .arg(opts.outputDir));
        dlg.accept();
    });

    dlg.exec();
}

void showMergeFilesDialog(MainWindow* w) {
    QDialog dlg(w);
    dlg.setObjectName(QStringLiteral("largeFileMergeDialog"));
    dlg.setWindowTitle(QStringLiteral("合并多个文件"));
    dlg.resize(560, 380);

    auto* root = new QVBoxLayout(&dlg);
    auto* list = new QListWidget(&dlg);
    auto* listRow = new QHBoxLayout();
    listRow->addWidget(list, 1);

    auto* sideBtns = new QVBoxLayout();
    auto* addBtn = new QPushButton(QStringLiteral("添加文件…"), &dlg);
    auto* upBtn = new QPushButton(QStringLiteral("上移"), &dlg);
    auto* downBtn = new QPushButton(QStringLiteral("下移"), &dlg);
    auto* remBtn = new QPushButton(QStringLiteral("移除"), &dlg);
    sideBtns->addWidget(addBtn);
    sideBtns->addWidget(upBtn);
    sideBtns->addWidget(downBtn);
    sideBtns->addWidget(remBtn);
    sideBtns->addStretch();
    listRow->addLayout(sideBtns);
    root->addLayout(listRow, 1);

    auto* form = new QFormLayout();
    auto* outEdit = new QLineEdit(&dlg);
    auto* outBtn = new QPushButton(QStringLiteral("另存为…"), &dlg);
    auto* outRow = new QHBoxLayout();
    outRow->addWidget(outEdit, 1);
    outRow->addWidget(outBtn);
    form->addRow(QStringLiteral("合并输出："), outRow);

    auto* nlCheck = new QCheckBox(QStringLiteral("文件间若缺少结尾换行则自动补换行"), &dlg);
    nlCheck->setChecked(true);
    auto* eolCombo = new QComboBox(&dlg);
    eolCombo->addItems({QStringLiteral("LF (\\n)"), QStringLiteral("CRLF (\\r\\n)")});
    auto* eolRow = new QHBoxLayout();
    eolRow->addWidget(nlCheck);
    eolRow->addWidget(eolCombo);
    eolRow->addStretch();
    form->addRow(QStringLiteral("拼接选项："), eolRow);
    root->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("开始合并"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("关闭"));
    root->addWidget(buttons);

    QObject::connect(addBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto paths = QFileDialog::getOpenFileNames(&dlg, QStringLiteral("选择要合并的文件"));
        for (const auto& p : paths) list->addItem(p);
        if (outEdit->text().trimmed().isEmpty() && !paths.isEmpty()) {
            const QFileInfo fi(paths.first());
            outEdit->setText(fi.absolutePath() + QLatin1Char('/') + fi.baseName() + QStringLiteral(".merged.") +
                             (fi.completeSuffix().isEmpty() ? QStringLiteral("txt") : fi.completeSuffix()));
        }
    });
    QObject::connect(upBtn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r > 0) {
            auto* it = list->takeItem(r);
            list->insertItem(r - 1, it);
            list->setCurrentRow(r - 1);
        }
    });
    QObject::connect(downBtn, &QPushButton::clicked, &dlg, [&]() {
        const int r = list->currentRow();
        if (r >= 0 && r + 1 < list->count()) {
            auto* it = list->takeItem(r);
            list->insertItem(r + 1, it);
            list->setCurrentRow(r + 1);
        }
    });
    QObject::connect(remBtn, &QPushButton::clicked, &dlg, [&]() {
        delete list->takeItem(list->currentRow());
    });
    QObject::connect(outBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto p = QFileDialog::getSaveFileName(&dlg, QStringLiteral("选择合并输出文件"), outEdit->text(),
                                                     {}, nullptr, QFileDialog::DontConfirmOverwrite);
        if (!p.isEmpty()) outEdit->setText(p);
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    bool submitting = false;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (submitting) return;
        QScopedValueRollback<bool> busy(submitting, true);
        MergeOptions opts;
        for (int i = 0; i < list->count(); ++i) opts.inputPaths << list->item(i)->text();
        opts.outputPath = outEdit->text().trimmed();
        opts.ensureNewlineBetween = nlCheck->isChecked();
        opts.separatorEol = eolCombo->currentIndex() == 1 ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
        if (opts.inputPaths.isEmpty() || opts.outputPath.isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("合并文件"), QStringLiteral("请添加输入文件并指定输出路径。"));
            return;
        }
        for (const auto& path : std::as_const(opts.inputPaths)) {
            const auto key = FileIO::canonicalPathKey(path);
            for (int i = 0; i < w->tabCount(); ++i) {
                auto* view = w->viewAt(i);
                auto* doc = view ? view->document() : nullptr;
                if (doc && !doc->isUntitled() && FileIO::canonicalPathKey(doc->filePath()) == key &&
                    (doc->isModified() || doc->isApplyingReplacement() || view->isImeComposing())) {
                    QMessageBox::warning(&dlg, "合并文件", "请先保存源文件的修改。");
                    return;
                }
            }
        }
        if (!confirmOutput(w, &dlg, opts.outputPath)) return;
        ExternalOpResult result;
        const bool completed = runWithProgress(
            &dlg, QStringLiteral("合并文件"), QStringLiteral("正在流式合并文件（自动去除中间 UTF-8 BOM）…"),
            [=](const std::atomic<bool>& stop, const LargeFileOps::Progress& prog) {
                return LargeFileOps::mergeFiles(opts, stop, prog);
            },
            result);
        if (!completed) {
            w->statusBar()->showMessage(QStringLiteral("大文件操作已取消。"), 4000);
            return;
        }
        if (!result.ok) {
            QMessageBox::warning(&dlg, QStringLiteral("合并失败"), result.error);
            return;
        }
        if (QMessageBox::question(&dlg, QStringLiteral("合并完成"),
                                  QStringLiteral("已合并 %1 个文件到：\n%2\n\n是否立即打开？")
                                      .arg(opts.inputPaths.size())
                                      .arg(opts.outputPath),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
            w->requestOpenFile(opts.outputPath);
        }
        dlg.accept();
    });

    dlg.exec();
}

} // namespace litetext::data::largefileui
