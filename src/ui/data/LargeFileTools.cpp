#include "LargeFileDialogs.h"
#include "app/DocumentManager.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace litetext::data {

using namespace largefileui;

namespace {

void addDocumentMode(QDialog& dlg, QVBoxLayout* root, MainWindow* w,
                     const std::shared_ptr<ScintillaDocument>& doc) {
    auto* infoBox = new QGroupBox(QStringLiteral("当前文档与浏览模式"), &dlg);
    auto* infoLayout = new QVBoxLayout(infoBox);
    auto* statusLbl = new QLabel(&dlg);
    statusLbl->setTextFormat(Qt::PlainText);
    statusLbl->setWordWrap(true);
    infoLayout->addWidget(statusLbl);

    auto* modeRow = new QHBoxLayout();
    auto* switchModeBtn = new QPushButton(&dlg);
    switchModeBtn->setObjectName(QStringLiteral("switchBrowseModeButton"));
    modeRow->addWidget(switchModeBtn);
    modeRow->addStretch();
    infoLayout->addLayout(modeRow);
    root->addWidget(infoBox);

    auto refreshInfo = [=, &dlg]() {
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
            const bool isUtf8 = doc->encoding().name == QStringLiteral("UTF-8");
            switchModeBtn->setText(isUtf8
                                       ? QStringLiteral("切换为快速浏览模式")
                                       : QStringLiteral("快速浏览模式仅支持 UTF-8"));
            switchModeBtn->setEnabled(isUtf8);
        }
    };
    refreshInfo();

    QObject::connect(switchModeBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
        if (!doc || doc->isUntitled() || w->documentManager()->isSaving() || doc->isApplyingReplacement()) {
            statusLbl->setText(QStringLiteral("文档已变化或正在写入，请稍后重试。"));
            return;
        }
        const auto id = doc->docId();
        const auto version = doc->contentVersion();
        if (doc->isModified() &&
            QMessageBox::question(&dlg, QStringLiteral("切换浏览模式"),
                                  QStringLiteral("切换浏览模式会重新加载磁盘文件并丢弃未保存修改，是否继续？"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        if (doc && w->requestModeChange(id, version, !doc->isPaged())) dlg.accept();
        else statusLbl->setText(QStringLiteral("文档已变化或正在写入，未切换模式。"));
    });
}

void addJumpControls(QDialog& dlg, QVBoxLayout* root,
                     const std::shared_ptr<ScintillaDocument>& doc) {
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

    QObject::connect(offsetBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
        if (!doc || !doc->isPaged()) return;
        qint64 off = 0;
        if (!parseByteAmount(offsetEdit->text(), off)) {
            QMessageBox::warning(&dlg, QStringLiteral("字节定位"), QStringLiteral("请输入有效的字节偏移（如 1048576 或 50 MB）。"));
            return;
        }
        off = std::clamp<qint64>(off, 0, doc->totalBytes());
        const bool atEnd = off >= doc->totalBytes() && off > 0;
        doc->navigate(atEnd ? ScintillaDocument::PageAction::Previous : ScintillaDocument::PageAction::Jump, off);
        dlg.accept();
    });
    QObject::connect(pctBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
        if (!doc || !doc->isPaged()) return;
        const qint64 off = std::clamp<qint64>(
            static_cast<qint64>(std::llround(pctSpin->value() / 100.0 * double(doc->totalBytes()))),
            0, doc->totalBytes());
        const bool atEnd = off >= doc->totalBytes() && off > 0;
        doc->navigate(atEnd ? ScintillaDocument::PageAction::Previous : ScintillaDocument::PageAction::Jump, off);
        dlg.accept();
    });
    QObject::connect(lineBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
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
}

void addSliceControls(QDialog& dlg, QVBoxLayout* root, MainWindow* w,
                      const std::shared_ptr<ScintillaDocument>& doc) {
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

    QObject::connect(sliceFileBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
        const auto p = QFileDialog::getOpenFileName(&dlg, QStringLiteral("选择要切片打开的文件"));
        if (!p.isEmpty()) sliceFileEdit->setText(p);
    });
    QObject::connect(sliceOpenBtn, &QPushButton::clicked, &dlg, [=, &dlg]() {
        const QString path = sliceFileEdit->text().trimmed();
        if (path.isEmpty() || !QFileInfo(path).isFile()) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"), QStringLiteral("请选择存在的本地文件。"));
            return;
        }
        qint64 sStart = 0, sLen = 0;
        if (!parseByteAmount(sliceStartEdit->text(), sStart) ||
            !parseByteAmount(sliceLenCombo->currentText(), sLen) || sLen <= 0) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"), QStringLiteral("请输入有效的起始偏移和切片长度。"));
            return;
        }
        if (sLen > FileLimits::regularBytes) {
            QMessageBox::warning(&dlg, QStringLiteral("字节切片"),
                                 QStringLiteral("切片长度不能超过 %1，请缩小长度后重试。")
                                     .arg(formatBytes(FileLimits::regularBytes)));
            return;
        }
        FileLimits limits;
        limits.sliceStart = sStart;
        limits.sliceLength = sLen;
        w->requestOpenFile(path, true, limits);
        dlg.accept();
    });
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
    addDocumentMode(dlg, root, w, doc);
    addJumpControls(dlg, root, doc);
    addSliceControls(dlg, root, w, doc);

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
