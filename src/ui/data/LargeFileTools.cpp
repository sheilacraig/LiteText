#include "DataTools.h"
#include "app/DocumentManager.h"
#include "core/async/SerialTaskQueue.h"
#include "core/document/FileMetadata.h"
#include "core/io/FileIO.h"
#include "core/io/LargeFileOps.h"
#include "core/io/PagedFile.h"
#include "core/io/TextCodec.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaDocument.h"
#include "ui/editor/ScintillaEditorView.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

namespace litetext::data {
void openSearch(MainWindow*, int, bool);

namespace {

QString formatBytes(qint64 bytes) {
    const QLocale locale(QLocale::Chinese, QLocale::China);
    return locale.formattedDataSize(bytes, 2, QLocale::DataSizeIecFormat);
}

// 支持 "1048576" / "10 MB" / "2.5 GB" / "512 KB" 等人类可读字节输入
bool parseByteAmount(const QString& raw, qint64& out) {
    QString s = raw.trimmed().toUpper();
    if (s.isEmpty()) return false;
    s.remove(QLatin1Char(','));
    s.remove(QLatin1Char('_'));
    double mult = 1.0;
    auto strip = [&](const QString& suffix, double factor) {
        if (s.endsWith(suffix)) {
            s.chop(suffix.size());
            mult = factor;
            return true;
        }
        return false;
    };
    if (!strip("GIB", 1024.0 * 1024.0 * 1024.0) && !strip("GB", 1024.0 * 1024.0 * 1024.0) &&
        !strip("MIB", 1024.0 * 1024.0) && !strip("MB", 1024.0 * 1024.0) &&
        !strip("KIB", 1024.0) && !strip("KB", 1024.0) &&
        !strip("B", 1.0) && !strip("G", 1024.0 * 1024.0 * 1024.0) &&
        !strip("M", 1024.0 * 1024.0) && !strip("K", 1024.0)) {
        mult = 1.0;
    }
    bool ok = false;
    const double val = s.trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(val) || val < 0.0) return false;
    const double scaled = val * mult;
    if (scaled > double(std::numeric_limits<qint64>::max() / 2)) return false;
    out = static_cast<qint64>(std::llround(scaled));
    return true;
}

std::shared_ptr<const PagedFile> resolveSourceFile(MainWindow* w, const QString& path, QString& err) {
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        err = QStringLiteral("请选择存在的源文件。");
        return {};
    }
    if (auto* view = w->currentScintillaView()) {
        auto doc = view->scintillaDocument();
        if (doc && doc->isPaged() &&
            FileIO::canonicalPathKey(doc->filePath()) == FileIO::canonicalPathKey(path)) {
            return doc->pagedSnapshot();
        }
    }
    FileLimits limits;
    limits.forcePaged = true;
    const auto pre = TextCodec::inspect(path, limits, nullptr);
    if (pre.error != OpenError::None) {
        err = pre.errorMessage.isEmpty()
                  ? QStringLiteral("仅支持有效 UTF-8 文本文件，非 UTF-8 文件请先转码后再操作。")
                  : pre.errorMessage;
        return {};
    }
    auto opened = std::make_shared<PagedFile>(PagedFile::open(path));
    if (!opened->valid()) {
        err = QStringLiteral("无法打开源文件（仅支持存在的 UTF-8 本地文件）。");
        return {};
    }
    // 除首段外，额外抽检中段与尾段 UTF-8 有效性以尽早拒绝头部 ASCII、后部 GBK/二进制的文件
    // （实际流式处理期间 streamLines 仍会对全文件每个字节做严格 UTF-8 校验）。
    if (opened->size > 512 * 1024) {
        const qint64 midOff = opened->size / 2;
        const qint64 tailOff = std::max<qint64>(0, opened->size - 64 * 1024);
        for (qint64 probeOff : {midOff, tailOff}) {
            const auto sample = PagedFile::readSlice(path, probeOff, 64 * 1024);
            if (!sample.error.isEmpty()) {
                err = QStringLiteral("源文件非有效 UTF-8 文本（偏移 %1 校验失败），请先转码后再操作。").arg(probeOff);
                return {};
            }
        }
    }
    return opened;
}

bool confirmOutput(MainWindow* w, QWidget* dialog, const QString& path) {
    const auto key = FileIO::canonicalPathKey(path);
    for (int i = 0; i < w->tabCount(); ++i) {
        const auto open = w->viewAt(i)->document()->filePath();
        if (!open.isEmpty() && FileIO::canonicalPathKey(open) == key) {
            QMessageBox::warning(dialog, QStringLiteral("输出文件"), QStringLiteral("目标已在编辑器中打开，请另选路径。"));
            return false;
        }
    }
    return !QFileInfo::exists(path) ||
           QMessageBox::question(dialog, QStringLiteral("确认覆盖"), QStringLiteral("覆盖已有文件 %1？").arg(path),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

bool runWithProgress(MainWindow* w,
                     const QString& title,
                     const QString& label,
                     std::function<ExternalOpResult(const std::atomic<bool>&, const LargeFileOps::Progress&)> work,
                     ExternalOpResult& outResult) {
    auto stop = std::make_shared<std::atomic<bool>>(false);
    auto pctAtomic = std::make_shared<std::atomic<int>>(0);
    auto res = std::make_shared<ExternalOpResult>();
    auto finished = std::make_shared<bool>(false);
    QProgressDialog progress(label, QStringLiteral("取消"), 0, 100, w);
    progress.setWindowTitle(title);
    progress.setWindowModality(Qt::WindowModal);
    progress.setAutoReset(false);
    progress.setAutoClose(false);
    progress.setMinimumDuration(150);
    progress.setValue(0);
    QObject::connect(&progress, &QProgressDialog::canceled, &progress, [stop] { *stop = true; });

    QTimer poll(&progress);
    poll.setInterval(40);
    QObject::connect(&poll, &QTimer::timeout, &progress, [&progress, pctAtomic] {
        progress.setValue(pctAtomic->load(std::memory_order_relaxed));
    });
    poll.start();

    QPointer<QProgressDialog> dlgPtr(&progress);
    SerialTaskQueue queue;
    queue.submit(
        [work = std::move(work), stop, pctAtomic, res]() {
            struct WriteGuard {
                WriteGuard() { beginBackgroundDiskWrite(); }
                ~WriteGuard() { endBackgroundDiskWrite(); }
            } guard;
            *res = work(*stop, [stop, pctAtomic](qint64 done, qint64 total) {
                if (*stop || total <= 0) return;
                const int pct = int(std::min<qint64>(99, done * 100 / total));
                pctAtomic->store(pct, std::memory_order_relaxed);
            });
            if (!*stop && res->ok) pctAtomic->store(100, std::memory_order_relaxed);
        },
        [dlgPtr, finished, res](bool ok) {
            if (!ok && res->error.isEmpty()) res->error = QStringLiteral("后台任务执行异常。");
            *finished = true;
            if (dlgPtr) {
                dlgPtr->setValue(100);
                dlgPtr->accept();
            }
        });

    if (progress.exec() != QDialog::Accepted || !*finished) {
        *stop = true;
        return false;
    }
    outResult = std::move(*res);
    return outResult.ok || !*stop;
}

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
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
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
            w,
            isSort ? QStringLiteral("大文件外部排序") : QStringLiteral("大文件外部去重"),
            isSort ? QStringLiteral("正在执行外部归并排序…") : QStringLiteral("正在执行外部保序去重…"),
            [source, outPath, isSort, sortOpts, dedupeOpts](const std::atomic<bool>& stop,
                                                            const LargeFileOps::Progress& prog) {
                if (isSort) return LargeFileOps::sortExternal(*source, outPath, sortOpts, stop, prog);
                return LargeFileOps::dedupeExternal(*source, outPath, dedupeOpts, stop, prog);
            },
            result);
        if (!completed) return;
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
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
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
            if (source->size / opts.value > 10'000) {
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
            w, QStringLiteral("拆分大文件"), QStringLiteral("正在按行与 UTF-8 边界拆分文件…"),
            [=](const std::atomic<bool>& stop, const LargeFileOps::Progress& prog) {
                return LargeFileOps::splitFile(*source, opts, stop, prog);
            },
            result);
        if (!completed) return;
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
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        MergeOptions opts;
        for (int i = 0; i < list->count(); ++i) opts.inputPaths << list->item(i)->text();
        opts.outputPath = outEdit->text().trimmed();
        opts.ensureNewlineBetween = nlCheck->isChecked();
        opts.separatorEol = eolCombo->currentIndex() == 1 ? QByteArrayLiteral("\r\n") : QByteArrayLiteral("\n");
        if (opts.inputPaths.isEmpty() || opts.outputPath.isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("合并文件"), QStringLiteral("请添加输入文件并指定输出路径。"));
            return;
        }
        if (!confirmOutput(w, &dlg, opts.outputPath)) return;
        ExternalOpResult result;
        const bool completed = runWithProgress(
            w, QStringLiteral("合并文件"), QStringLiteral("正在流式合并文件（自动去除中间 UTF-8 BOM）…"),
            [=](const std::atomic<bool>& stop, const LargeFileOps::Progress& prog) {
                return LargeFileOps::mergeFiles(opts, stop, prog);
            },
            result);
        if (!completed) return;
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

} // namespace

void showLargeFileController(MainWindow* w) {
    if (!w) return;
    auto* view = w->currentScintillaView();
    auto doc = view ? view->scintillaDocument() : std::shared_ptr<ScintillaDocument>{};

    QDialog dlg(w);
    dlg.setObjectName(QStringLiteral("largeFileControllerDialog"));
    dlg.setWindowTitle(QStringLiteral("大文件控制器"));
    dlg.resize(560, 440);

    auto* root = new QVBoxLayout(&dlg);

    // 1. 当前文档状态与模式切换
    auto* infoBox = new QGroupBox(QStringLiteral("当前文档与浏览模式"), &dlg);
    auto* infoLayout = new QVBoxLayout(infoBox);
    auto* statusLbl = new QLabel(&dlg);
    statusLbl->setWordWrap(true);
    infoLayout->addWidget(statusLbl);

    auto* modeRow = new QHBoxLayout();
    auto* switchModeBtn = new QPushButton(&dlg);
    switchModeBtn->setObjectName(QStringLiteral("switchBrowseModeButton"));
    modeRow->addWidget(switchModeBtn);
    modeRow->addStretch();
    infoLayout->addLayout(modeRow);
    root->addWidget(infoBox);

    auto refreshInfo = [&]() {
        if (!doc) {
            statusLbl->setText(QStringLiteral("当前无活动文档。"));
            switchModeBtn->setEnabled(false);
            switchModeBtn->setText(QStringLiteral("切换浏览模式"));
            return;
        }
        const bool paged = doc->isPaged();
        const qint64 total = doc->totalBytes();
        const qint64 lines = doc->indexedLines();
        QString text = QStringLiteral("文件：%1\n模式：%2　｜　总大小：%3（%4 字节）　｜　总行数：%5")
                           .arg(doc->isUntitled() ? doc->displayName() : doc->filePath())
                           .arg(paged ? QStringLiteral("快速浏览（分段加载）") : QStringLiteral("常规模式"))
                           .arg(formatBytes(total))
                           .arg(total)
                           .arg(lines > 0 ? QString::number(lines) : QStringLiteral("后台索引中…"));
        if (paged) {
            text += QStringLiteral("\n当前加载窗口：%1 ~ %2（%3）")
                        .arg(formatBytes(doc->pageStart()))
                        .arg(formatBytes(doc->pageStart() + doc->byteLength()))
                        .arg(formatBytes(doc->byteLength()));
        }
        statusLbl->setText(text);
        const bool hasFile = !doc->isUntitled() && QFileInfo::exists(doc->filePath());
        if (!hasFile) {
            switchModeBtn->setText(QStringLiteral("未保存草稿不支持切换"));
            switchModeBtn->setEnabled(false);
        } else if (paged) {
            const bool canRegular = total <= FileLimits::regularBytes;
            switchModeBtn->setText(canRegular
                                       ? QStringLiteral("切换为常规模式")
                                       : QStringLiteral("文件超过 %1（请使用下方切片打开）")
                                             .arg(formatBytes(FileLimits::regularBytes)));
            switchModeBtn->setEnabled(canRegular);
        } else {
            switchModeBtn->setText(QStringLiteral("切换为快速浏览模式"));
            switchModeBtn->setEnabled(true);
        }
    };
    refreshInfo();

    QObject::connect(switchModeBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!doc || doc->isUntitled() || w->documentManager()->isSaving() || doc->isApplyingReplacement()) return;
        if (doc->isModified() &&
            QMessageBox::question(&dlg, QStringLiteral("切换浏览模式"),
                                  QStringLiteral("切换浏览模式会重新加载磁盘文件并丢弃未保存修改，是否继续？"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        FileLimits limits;
        limits.forcePaged = !doc->isPaged();
        const auto res = doc->loadFromFile(doc->filePath(), limits);
        if (res.error != OpenError::None) {
            QMessageBox::warning(&dlg, QStringLiteral("切换失败"), res.errorMessage);
            return;
        }
        w->statusBar()->showMessage(
            doc->isPaged() ? QStringLiteral("已切换为大文件快速浏览模式") : QStringLiteral("已切换为常规浏览模式"), 4000);
        dlg.accept();
    });

    // 2. 精准跳转（字节偏移 / 百分比 / 行号）
    auto* jumpBox = new QGroupBox(QStringLiteral("快速定位（快速浏览模式）"), &dlg);
    auto* jumpForm = new QFormLayout(jumpBox);
    jumpBox->setEnabled(doc && doc->isPaged());

    auto* offsetEdit = new QLineEdit(doc && doc->isPaged() ? QString::number(doc->pageStart()) : QStringLiteral("0"), &dlg);
    offsetEdit->setPlaceholderText(QStringLiteral("字节数或带单位，如 1048576 / 50 MB / 2.5 GB"));
    auto* offsetBtn = new QPushButton(QStringLiteral("跳转偏移"), &dlg);
    auto* offsetRow = new QHBoxLayout();
    offsetRow->addWidget(offsetEdit, 1);
    offsetRow->addWidget(offsetBtn);
    jumpForm->addRow(QStringLiteral("字节偏移："), offsetRow);

    auto* pctSpin = new QDoubleSpinBox(&dlg);
    pctSpin->setRange(0.0, 100.0);
    pctSpin->setDecimals(2);
    pctSpin->setSuffix(QStringLiteral(" %"));
    if (doc && doc->isPaged() && doc->totalBytes() > 0)
        pctSpin->setValue(100.0 * double(doc->pageStart()) / double(doc->totalBytes()));
    auto* pctBtn = new QPushButton(QStringLiteral("跳转百分比"), &dlg);
    auto* pctRow = new QHBoxLayout();
    pctRow->addWidget(pctSpin, 1);
    pctRow->addWidget(pctBtn);
    jumpForm->addRow(QStringLiteral("文件进度："), pctRow);

    auto* lineEdit = new QLineEdit(QStringLiteral("1"), &dlg);
    lineEdit->setPlaceholderText(QStringLiteral("1 开始的目标行号"));
    auto* lineBtn = new QPushButton(QStringLiteral("跳转行号"), &dlg);
    auto* lineRow = new QHBoxLayout();
    lineRow->addWidget(lineEdit, 1);
    lineRow->addWidget(lineBtn);
    jumpForm->addRow(QStringLiteral("目标行号："), lineRow);
    root->addWidget(jumpBox);

    QObject::connect(offsetBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!doc || !doc->isPaged()) return;
        qint64 off = 0;
        if (!parseByteAmount(offsetEdit->text(), off)) {
            QMessageBox::warning(&dlg, QStringLiteral("字节定位"), QStringLiteral("请输入有效的字节偏移（如 1048576 或 50 MB）。"));
            return;
        }
        off = std::clamp<qint64>(off, 0, doc->totalBytes());
        doc->navigate(ScintillaDocument::PageAction::Jump, off);
        dlg.accept();
    });
    QObject::connect(pctBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!doc || !doc->isPaged()) return;
        const qint64 off = std::clamp<qint64>(
            static_cast<qint64>(std::llround(pctSpin->value() / 100.0 * double(doc->totalBytes()))),
            0, doc->totalBytes());
        doc->navigate(ScintillaDocument::PageAction::Jump, off);
        dlg.accept();
    });
    QObject::connect(lineBtn, &QPushButton::clicked, &dlg, [&]() {
        if (!doc || !doc->isPaged()) return;
        bool ok = false;
        const qint64 targetLine = lineEdit->text().trimmed().toLongLong(&ok);
        if (!ok || targetLine < 1) {
            QMessageBox::warning(&dlg, QStringLiteral("行号定位"), QStringLiteral("请输入大于等于 1 的行号。"));
            return;
        }
        doc->navigate(ScintillaDocument::PageAction::Line, targetLine);
        dlg.accept();
    });

    // 3. 按字节区间切片打开新标签（安全只读来源，绝不覆盖原文件）
    auto* sliceBox = new QGroupBox(QStringLiteral("按字节区间切片打开（加载到新标签，不覆盖原文件）"), &dlg);
    auto* sliceForm = new QFormLayout(sliceBox);
    auto* sliceFileEdit = new QLineEdit(doc && !doc->isUntitled() ? doc->filePath() : QString(), &dlg);
    auto* sliceFileBtn = new QPushButton(QStringLiteral("浏览…"), &dlg);
    auto* sliceFileRow = new QHBoxLayout();
    sliceFileRow->addWidget(sliceFileEdit, 1);
    sliceFileRow->addWidget(sliceFileBtn);
    sliceForm->addRow(QStringLiteral("目标文件："), sliceFileRow);

    auto* sliceStartEdit = new QLineEdit(doc && doc->isPaged() ? QString::number(doc->pageStart()) : QStringLiteral("0"), &dlg);
    auto* sliceLenCombo = new QComboBox(&dlg);
    sliceLenCombo->setEditable(true);
    sliceLenCombo->addItems({QStringLiteral("1 MB"), QStringLiteral("4 MB"), QStringLiteral("10 MB"),
                             QStringLiteral("20 MB"), QStringLiteral("32 MB")});
    sliceLenCombo->setCurrentText(QStringLiteral("4 MB"));
    auto* sliceOpenBtn = new QPushButton(QStringLiteral("切片打开到新标签"), &dlg);
    sliceOpenBtn->setObjectName(QStringLiteral("openSliceButton"));
    auto* sliceRangeRow = new QHBoxLayout();
    sliceRangeRow->addWidget(new QLabel(QStringLiteral("起点"), &dlg));
    sliceRangeRow->addWidget(sliceStartEdit, 1);
    sliceRangeRow->addWidget(new QLabel(QStringLiteral("长度"), &dlg));
    sliceRangeRow->addWidget(sliceLenCombo);
    sliceRangeRow->addWidget(sliceOpenBtn);
    sliceForm->addRow(QStringLiteral("区间："), sliceRangeRow);
    root->addWidget(sliceBox);

    QObject::connect(sliceFileBtn, &QPushButton::clicked, &dlg, [&]() {
        const auto p = QFileDialog::getOpenFileName(&dlg, QStringLiteral("选择要切片打开的文件"));
        if (!p.isEmpty()) sliceFileEdit->setText(p);
    });
    QObject::connect(sliceOpenBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString path = sliceFileEdit->text().trimmed();
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"), QStringLiteral("请选择存在的本地文件。"));
            return;
        }
        qint64 sStart = 0, sLen = 0;
        if (!parseByteAmount(sliceStartEdit->text(), sStart) ||
            !parseByteAmount(sliceLenCombo->currentText(), sLen) || sLen <= 0) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"), QStringLiteral("请输入有效的起始偏移和切片长度。"));
            return;
        }
        sLen = std::min<qint64>(sLen, FileLimits::regularBytes);
        const auto opened = PagedFile::open(path);
        if (!opened.valid()) {
            QMessageBox::warning(&dlg, QStringLiteral("切片读取失败"), QStringLiteral("无法打开目标文件。"));
            return;
        }
        if (opened.size > 0 && sStart >= opened.size) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"),
                                 QStringLiteral("起始偏移（%1）已超过文件正文长度（%2）。")
                                     .arg(formatBytes(sStart), formatBytes(opened.size)));
            return;
        }
        const auto slice = PagedFile::readSlice(path, sStart, sLen);
        if (!slice.error.isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("切片读取失败"), slice.error);
            return;
        }
        const QString tabTitle = QStringLiteral("%1 [%2 - %3]")
                                     .arg(QFileInfo(path).fileName())
                                     .arg(formatBytes(slice.start))
                                     .arg(formatBytes(slice.start + slice.bytes.size()));
        w->createNewTab(tabTitle, slice.bytes, true);
        w->statusBar()->showMessage(
            QStringLiteral("已切片打开 %1（共 %2 字节，新标签不会覆盖原文件）")
                .arg(tabTitle)
                .arg(slice.bytes.size()),
            5000);
        dlg.accept();
    });

    // 4. 快捷操作入口
    auto* toolsRow = new QHBoxLayout();
    auto* sortBtn = new QPushButton(QStringLiteral("外部排序 / 去重…"), &dlg);
    auto* splitBtn = new QPushButton(QStringLiteral("拆分文件…"), &dlg);
    auto* mergeBtn = new QPushButton(QStringLiteral("合并文件…"), &dlg);
    auto* searchBtn = new QPushButton(QStringLiteral("正则 / 筛选 / 提取…"), &dlg);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), &dlg);
    toolsRow->addWidget(sortBtn);
    toolsRow->addWidget(splitBtn);
    toolsRow->addWidget(mergeBtn);
    toolsRow->addWidget(searchBtn);
    toolsRow->addStretch();
    toolsRow->addWidget(closeBtn);
    root->addLayout(toolsRow);

    QObject::connect(sortBtn, &QPushButton::clicked, &dlg, [&]() { dlg.accept(); showExternalSortDedupeDialog(w); });
    QObject::connect(splitBtn, &QPushButton::clicked, &dlg, [&]() { dlg.accept(); showSplitFileDialog(w); });
    QObject::connect(mergeBtn, &QPushButton::clicked, &dlg, [&]() { dlg.accept(); showMergeFilesDialog(w); });
    QObject::connect(searchBtn, &QPushButton::clicked, &dlg, [&]() { dlg.accept(); openSearch(w, 0, false); });
    QObject::connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    dlg.exec();
}

void installLargeFileTools(MainWindow* w) {
    if (!w) return;
    auto* fileMenu = w->menuBar()->findChild<QMenu*>(QStringLiteral("fileMenu"));
    if (!fileMenu) return;
    auto* largeMenu = fileMenu->addMenu(QStringLiteral("大文件工具"));
    largeMenu->setObjectName(QStringLiteral("largeFileMenu"));

    auto* ctrl = largeMenu->addAction(QStringLiteral("大文件控制器（跳转 / 切片 / 切换模式）…"), w,
                                      [w] { showLargeFileController(w); });
    ctrl->setObjectName(QStringLiteral("largeFile.controller"));

    auto* sortAct = largeMenu->addAction(QStringLiteral("外部排序与保序去重…"), w,
                                         [w] { showExternalSortDedupeDialog(w); });
    sortAct->setObjectName(QStringLiteral("largeFile.sortDedupe"));

    auto* splitAct = largeMenu->addAction(QStringLiteral("拆分大文件…"), w,
                                          [w] { showSplitFileDialog(w); });
    splitAct->setObjectName(QStringLiteral("largeFile.split"));

    auto* mergeAct = largeMenu->addAction(QStringLiteral("合并多个文件…"), w,
                                          [w] { showMergeFilesDialog(w); });
    mergeAct->setObjectName(QStringLiteral("largeFile.merge"));

    largeMenu->addSeparator();
    auto* regexAct = largeMenu->addAction(QStringLiteral("大文件流式正则 / 筛选 / 提取…"), w,
                                          [w] { openSearch(w, 0, false); });
    regexAct->setObjectName(QStringLiteral("largeFile.search"));
}

} // namespace litetext::data
