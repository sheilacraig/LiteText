#include "EditorTools.h"
#include "ScintillaEditorView.h"
#include "ui/MainWindow.h"
#include "app/DocumentManager.h"
#include "core/io/TextCodec.h"
#include "core/io/Utf8Validator.h"
#include <QApplication>
#include <QFileDialog>
#include <QDir>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>
#include <QProgressDialog>
#include <QElapsedTimer>
#include <QTimer>
#include <QStringDecoder>
#include "ui/data/TaskProgress.h"

namespace litetext {
using A = TextAction;

void EditorTools::installText(QMenu* file, QMenu* menu) {
    auto* diff = file->addMenu(tr("大文件差异"));
    connect(file, &QMenu::aboutToShow, this, [this,diff] {
        diff->setEnabled(current() && current()->document()->isPaged());
    });
    for (bool load : {false,true}) {
        diff->addAction(load ? tr("应用差异…") : tr("保存差异…"), this, [this,load] {
            if (!current()) return;
            const auto doc = current()->scintillaDocument();
            const auto version = doc->viewVersion();
            const auto path = load ? QFileDialog::getOpenFileName(m_window,tr("应用差异"),{},"*.ltdiff")
                : QFileDialog::getSaveFileName(m_window,tr("保存差异"),doc->filePath()+".ltdiff","*.ltdiff");
            if (path.isEmpty()) return;
            if (!current() || current()->scintillaDocument() != doc || doc->viewVersion() != version) {
                message(tr("文档已切换或发生变化，差异操作已取消。"));
                return;
            }
            const bool ok = load ? doc->loadDiff(path) : doc->saveDiff(path);
            message(ok ? tr("差异操作完成") : tr("差异操作失败，请确认原件未发生变化、无未保存编辑，且路径正确。"));
        });
    }
    auto* reopen = file->addMenu(tr("指定编码重新打开"));
    auto* encoding = file->addMenu(tr("转换保存编码"));
    const QStringList names{"UTF-8","UTF-8 BOM","UTF-16LE","UTF-16BE","GB18030"};
    for (const auto& title : names) {
        const auto name = title.section(' ',0,0);
        if (title != "UTF-8 BOM") reopen->addAction(title,this,[this,name] {
            if (!current() || m_window->documentManager()->isSaving()) return;
            auto doc = current()->scintillaDocument();
            if (doc->isUntitled() || doc->isApplyingReplacement()) { message(tr("请先保存文档。")); return; }
            const auto version = doc->viewVersion();
            const auto path = doc->filePath();
            if (doc->isModified() && QMessageBox::question(m_window,tr("重新打开"),
                tr("重新打开会丢弃当前未保存的修改。是否继续？"), QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) return;
            if (!current() || current()->scintillaDocument() != doc || doc->viewVersion() != version ||
                doc->filePath() != path || doc->isApplyingReplacement() || m_window->documentManager()->isSaving()) {
                message(tr("文档已变化，重新打开已取消。"));
                return;
            }
            m_window->requestModeChange(doc->docId(),doc->contentVersion(),doc->isPaged() && name=="UTF-8",name);
        });
        encoding->addAction(title,this,[this,title,name] {
            if (!current()) return;
            auto d = current()->scintillaDocument();
            if (d->isPaged() || d->isReadOnly()) { message(tr("请在常规可写文档中转换编码。")); return; }
            auto format = d->encoding();
            format.name = name;
            format.hasBom = name.startsWith("UTF-16") || title.endsWith(" BOM");
            if (name == "GB18030") {
                const auto version = d->viewVersion();
                const auto length = d->byteLength();
                std::atomic<bool> stop{false};
                data::TaskProgress progress(tr("正在校验 GB18030 编码…"), 0, m_window, stop);
                QTimer timer;
                QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
                Utf8StreamValidator validator;
                int64_t pos = 0;
                bool valid = true;
                auto unchanged = [&] {
                    return current() && current()->scintillaDocument() == d && d->viewVersion() == version &&
                           !d->isApplyingReplacement() && !d->isReadOnly();
                };
                connect(&timer, &QTimer::timeout, &progress, [&] {
                    if (stop || !unchanged()) {
                        stop = true;
                        timer.stop();
                        return progress.complete();
                    }
                    try {
                        const auto n = std::min<int64_t>(256 * 1024, length - pos);
                        const auto part = d->readRange(pos, n);
                        valid = part.size() == n &&
                            validator.feed(reinterpret_cast<const uint8_t*>(part.constData()), int(n), pos);
                        pos += n;
                        if (valid && pos == length) valid = validator.finish(pos);
                        if (valid) {
                            const QString text = decoder.decode(part);
                            valid = !decoder.hasError();
                            if (valid && !text.isEmpty()) TextCodec::encode(text, name, &valid);
                        }
                    } catch (const std::bad_alloc&) {
                        stop = true;
                        timer.stop();
                        progress.complete();
                        message(tr("校验编码时内存不足，未更改。"));
                        return;
                    }
                    if (!valid || pos == length) {
                        timer.stop();
                        progress.complete();
                    }
                });
                timer.start(0);
                if (!progress.waitForTask() || !unchanged()) return;
                if (!valid) { message(tr("GB18030 无法无损表示这些字符，未更改。")); return; }
            }
            if (d->changeFormat(format)) message(tr("保存或另存为时将使用 %1").arg(title));
        });
    }
    auto* scope = menu->addAction(tr("操作范围"));
    scope->setEnabled(false);
    auto* eol = menu->addMenu(tr("换行符（整个文件）"));
    connect(menu, &QMenu::aboutToShow, this, [this,scope,eol] {
        if (!current()) return;
        auto* d = current()->document();
        scope->setText(!d->selection().isEmpty() ? tr("范围 · 选中文本") : d->isPaged() ? tr("范围 · 当前片段") : tr("范围 · 全文"));
        eol->setEnabled(!d->isPaged());
    });
    auto add = [this](QMenu* parent, QString label, A op) {
        auto* action = parent->addAction(label,this,[this,op] { run(op); });
        action->setData(int(op));
    };
    add(eol,"Windows (CRLF)",A::CrLf);
    add(eol,"Unix (LF)",A::Lf);
    add(eol,"Mac (CR)",A::Cr);
    auto* clean = menu->addMenu(tr("行清洗"));
    add(clean,tr("去行首空白"),A::TrimStart);
    add(clean,tr("去行尾空白"),A::TrimEnd);
    add(clean,tr("去首尾空白"),A::Trim);
    add(clean,tr("删除空白行"),A::Empty);
    add(clean,tr("去重，保留首次出现"),A::Dedupe);
    add(clean,tr("仅保留出现一次的行"),A::Unique);
    add(clean,tr("仅保留重复出现的行"),A::Duplicate);
    add(clean,tr("按码位升序排列"),A::Asc);
    add(clean,tr("按码位降序排列"),A::Desc);
    clean->addAction(tr("仅保留包含指定文本的行…"),this,[this] {
        auto value = QInputDialog::getText(m_window,tr("行筛选"),tr("包含以下文字（区分大小写）"));
        if (!value.isEmpty()) run(A::Filter,value);
    });
    clean->addAction(tr("排除包含指定文本的行…"),this,[this] {
        const auto value=QInputDialog::getText(m_window,tr("反向筛选"),tr("排除包含以下文字的行（区分大小写）"));
        if (!value.isEmpty()) run(A::Exclude,value);
    });
    auto* convert = menu->addMenu(tr("字符转换"));
    add(convert,tr("大写"),A::Upper); add(convert,tr("小写"),A::Lower);
    add(convert,tr("转全角"),A::Wide); add(convert,tr("转半角"),A::Narrow);
    convert->addSeparator();
    add(convert,"Unicode NFC",A::NFC); add(convert,"Unicode NFD",A::NFD);
    add(convert,"Unicode NFKC",A::NFKC); add(convert,"Unicode NFKD",A::NFKD);
    auto* encode = menu->addMenu(tr("编解码"));
    add(encode,tr("HTML/XML 实体编码"),A::Entities); add(encode,tr("HTML/XML 实体解码"),A::Unentities);
    add(encode,tr("Unicode 转义"),A::Escape); add(encode,tr("Unicode 反转义"),A::Unescape);
    add(encode,tr("URL 编码"),A::Url); add(encode,tr("URL 解码"),A::Unurl);
    add(encode,tr("Base64 编码"),A::Base64); add(encode,tr("Base64 解码"),A::Unbase64);
    menu->addSeparator();
    menu->addAction(tr("字符码位与符号插入…"),this,&EditorTools::insertCharacter);
    add(menu,tr("字符有效性检查"),A::Validate);
    add(menu,tr("字数与字符统计"),A::Statistics);
    menu->addAction(tr("英语拼写检查…"),this,&EditorTools::spellCheck);
}

void EditorTools::spellCheck() {
    auto folder = QCoreApplication::applicationDirPath();
    if (!QFileInfo::exists(folder+"/libhunspell.dll")) folder = "C:/Program Files/EmEditor";
    if (!QFileInfo::exists(folder+"/libhunspell.dll")) {
        folder = QFileDialog::getExistingDirectory(m_window,tr("选择可信的 Hunspell 安装目录（将加载其中的 DLL）"));
        if (folder.isEmpty()) return;
    }
    run(A::Spell,folder);
}

void EditorTools::cancelTextJob() {
    if (m_stop) *m_stop=true;
    if (auto doc=m_applying.lock()) doc->finishReplacement(false,{});
    m_applying.reset();
}

void EditorTools::applyChunks(QProgressDialog* progress, const std::shared_ptr<QByteArray>& input,
                              const std::shared_ptr<TextResult>& result, qint64 start, bool selected,
                              TextAction action, const QString& summary) {
    const QPointer<ScintillaEditorView> startView = current();
    auto d = startView ? startView->scintillaDocument() : std::shared_ptr<ScintillaDocument>{};
    const auto stop=m_stop;
    if (!d || !d->beginReplacement(d->contentVersion())) {
        progress->hide();
        progress->deleteLater();
        m_stop.reset();
        return message(tr("文档忙或只读。"));
    }
    m_applying=d;
    auto* timer=new QTimer(progress);
    const bool eol=action==A::CrLf || action==A::Cr || action==A::Lf;
    auto format=d->encoding();
    if (eol) format.eol=action==A::CrLf ? EolStyle::CRLF : action==A::Cr ? EolStyle::CR : EolStyle::LF;
    constexpr qsizetype block=256*1024;
    const auto blocks=(std::max(input->size(),result->bytes.size())+block-1)/block;
    // 从离 Scintilla 当前间隙最近的一端写回，避免首块先挪动整份文档。
    const bool reverse=startView->send(SCI_GETGAPPOSITION)>start+input->size()/2;
    progress->setLabelText(tr("正在分批写回，可取消并还原…"));
    connect(timer,&QTimer::timeout,this,[=,this,step=qsizetype(0),
        a=reverse?input->size():qsizetype(0),b=reverse?result->bytes.size():qsizetype(0)]() mutable {
        if (!startView || current()!=startView || current()->document()!=d.get() || !d->isApplyingReplacement()) *stop=true;
        if (!*stop) {
            // 两侧按比例推进，避免反复移动整份正文。边界不能拆开 UTF-8 码位。
            auto boundary=[blocks](const QByteArray& bytes, qsizetype part) {
                auto pos=bytes.size()*part/blocks;
                while (pos<bytes.size() && (bytes[pos]&0xc0)==0x80) ++pos;
                return pos;
            };
            QElapsedTimer slice;
            slice.start();
            do {
                ++step;
                const auto part=reverse?blocks-step:step;
                const auto nextA=boundary(*input,part), nextB=boundary(result->bytes,part);
                const auto from=reverse?start+nextA:start+b;
                const auto to=reverse?start+a:from+nextA-a;
                const auto replacement=QByteArray::fromRawData(result->bytes.constData()+std::min(b,nextB),
                                                               std::abs(b-nextB));
                if (!d->applyReplacementBlock(from,to,replacement)) {
                    *stop=true;
                    return;
                }
                a=nextA;
                b=nextB;
            } while (step<blocks && slice.elapsed()<3);
            if (step<blocks) return;
            d->finishTextChange(true,{selected,start,start+result->bytes.size()},eol?&format:nullptr);
            if (!selected) d->setByteSelection(0,0);
            message(summary);
        } else {
            if (!d->rollbackReplacementSlice()) return;
            d->finishReplacement(false,{});
            message(tr("操作已取消，原文未修改。"));
        }
        timer->stop();
        progress->hide();
        progress->deleteLater();
        m_applying.reset();
        m_stop.reset();
    });
    timer->start(0);
}

void EditorTools::run(A action, const QString& argument) {
    if (!current() || m_stop) { message(tr("请等待当前处理完成。")); return; }
    auto d = current()->scintillaDocument();
    const bool eol = action == A::CrLf || action == A::Cr || action == A::Lf;
    if (d->isApplyingReplacement() || (action < A::Validate && d->isReadOnly()) || (eol && d->isPaged())) {
        message(tr("当前文档不支持此操作。")); return;
    }
    if (current()->send(SCI_GETSELECTIONS)>1 || current()->send(SCI_SELECTIONISRECTANGLE)) {
        message(tr("批处理需要单个连续选区。")); return;
    }
    const auto sel = d->selection();
    const bool selected = !sel.isEmpty() && !eol;
    const auto start = selected ? sel.startByte : 0;
    const auto end = selected ? sel.endByte : d->byteLength();
    auto version = d->viewVersion();
    auto input = std::make_shared<QByteArray>();
    try {
        input->reserve(end-start);
    } catch (const std::bad_alloc&) {
        return message(tr("内存不足，无法读取完整正文。"));
    }
    auto stop = m_stop = std::make_shared<std::atomic<bool>>(false);
    auto* progress = new QProgressDialog(selected ? tr("正在处理选区…") :
        d->isPaged() ? tr("正在处理当前片段…") : tr("正在处理全文…"), tr("取消"),0,0,m_window);
    progress->setMinimumDuration(300);
    progress->setValue(0);
    connect(progress,&QProgressDialog::canceled,this,[stop] { *stop = true; });
    auto* timer = new QTimer(progress);
    const auto finish = [this,progress] { progress->hide(); progress->deleteLater(); m_stop.reset(); };
    connect(timer,&QTimer::timeout,this,[=,this] {
        if (*stop || !current() || current()->document() != d.get() || d->viewVersion()!=version) {
            timer->stop(); finish(); message(tr("操作已取消或目标文档已变化。")); return;
        }
        QElapsedTimer slice;
        slice.start();
        try {
            while (start+input->size() < end && slice.elapsed()<3) {
                const auto part = d->readRange(start+input->size(),std::min<int64_t>(262144,end-start-input->size()));
                if (part.isEmpty()) { timer->stop(); finish(); message(tr("读取选区失败。")); return; }
                *input += part;
            }
        } catch (const std::bad_alloc&) {
            timer->stop();
            finish();
            return message(tr("内存不足，未写入文档。"));
        }
        if (start+input->size()<end) return;
        timer->stop();
        auto result = std::make_shared<TextResult>();
        auto differs = std::make_shared<bool>(false);
        m_tasks.submit([input,action,argument,stop,result,differs] {
            *result = transformText(*input,action,argument,*stop);
            *differs = !*stop && *input != result->bytes;
        },
            [=,this](bool ok) {
                if (!*stop && ok && result->error.isEmpty() && result->report.isEmpty() &&
                    current() && current()->document()==d.get() && version==d->viewVersion() &&
                    !d->isPaged() && *differs && result->bytes.size()>FileLimits::regularBytes-(d->byteLength()-input->size())) {
                    finish();
                    return message(tr("处理后文档超过 100 MB，未写入。"));
                }
                const auto summary=tr("%1处理完成，%2 字节 → %3 字节").arg(selected ? tr("选区") : d->isPaged() ? tr("当前片段") : tr("全文"))
                    .arg(input->size()).arg(result->bytes.size());
                if (!*stop && ok && result->error.isEmpty() && result->report.isEmpty() && current() &&
                    current()->document()==d.get() && version==d->viewVersion() &&
                    std::max(input->size(),result->bytes.size())>256*1024 && *differs) {
                    applyChunks(progress,input,result,start,selected,action,summary);
                    return;
                }
                finish();
                if (*stop || !current() || current()->document()!=d.get() || version!=d->viewVersion()) {
                    message(tr("操作已取消或目标文档已变化，未写入。")); return;
                }
                if (!ok || !result->error.isEmpty()) { message(ok ? result->error : tr("处理失败。")); return; }
                if (!result->report.isEmpty()) {
                    QMessageBox box(QMessageBox::Information,selected ? tr("选区结果") :
                        d->isPaged() ? tr("当前片段结果") : tr("全文结果"),result->report,QMessageBox::Ok,m_window);
                    box.setTextFormat(Qt::PlainText);
                    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
                    box.exec();
                    return;
                }
                if (d->isReadOnly() || d->isApplyingReplacement()) return;
                d->beginUndoAction();
                if (*differs && !d->replaceRange(start,end,result->bytes,d->contentVersion())) {
                    d->endUndoAction(); message(tr("写入失败。")); return;
                }
                if (eol) {
                    auto format = d->encoding();
                    format.eol = action == A::CrLf ? EolStyle::CRLF : action == A::Cr ? EolStyle::CR : EolStyle::LF;
                    d->changeFormat(format);
                }
                d->endUndoAction();
                if (!selected && *differs) d->setByteSelection(0,0);
                message(summary);
            });
    });
    timer->start(0);
}
} // namespace litetext
