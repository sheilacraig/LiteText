#include "ScintillaEditorView.h"
#include "EditorTools.h"
#include "ui/MainWindow.h"
#include "ui/theme/ThemeManager.h"
#include "core/io/FileIO.h"

#include <QColorDialog>
#include <QCryptographicHash>
#include <QFile>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QToolBar>
#include <QToolButton>
#include <algorithm>

namespace litetext {
namespace {
// 标注与查找、多词着色使用不同的指示器。字形指示器只参与排版。
constexpr int foreground=10,background=11,strike=12,fontMask=13;
constexpr int firstVariant=160,variantStride=8;
constexpr int64_t kSyncDraftHashLimit=256*1024;

int bgr(const QColor& color) {
    return color.red() | (color.green()<<8) | (color.blue()<<16);
}

QIcon markIcon(TextMarks::Attribute attr, const QColor& color) {
    const auto& theme = ThemeManager::instance().palette();
    QPixmap pixmap(40, 40);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme.iconInk, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (attr == TextMarks::Clear) {
        p.setBrush(theme.accentTint);
        p.drawPolygon(QPolygonF{{2,12}, {12,2}, {18,8}, {8,18}, {6,18}});
        p.drawLine(6,8,12,14);
        p.drawLine(7,18,18,18);
    } else if (attr == TextMarks::Background) {
        p.drawPolygon(QPolygonF{{4,10}, {13,1}, {18,6}, {9,15}});
        p.fillRect(1,17,18,3,color);
        p.setBrush(theme.iconInk);
        p.drawPolygon(QPolygonF{{3,15}, {5,11}, {8,14}});
    } else {
        const bool fg = attr == TextMarks::Foreground;
        QString glyph;
        switch (attr) {
        case TextMarks::Bold: glyph = "B"; break;
        case TextMarks::Italic: glyph = "I"; break;
        case TextMarks::Underline: glyph = "U"; break;
        case TextMarks::Strike: glyph = "S"; break;
        default: glyph = "A"; break;
        }
        QFont font(QStringLiteral("Segoe UI"));
        font.setPixelSize(fg ? 17 : 19);
        font.setWeight(attr == TextMarks::Bold ? QFont::ExtraBold : QFont::DemiBold);
        font.setItalic(attr == TextMarks::Italic);
        p.setFont(font);
        p.drawText(QRect(0,0,20,fg ? 16 : 19),Qt::AlignCenter | Qt::TextDontClip,glyph);
        if (fg) p.fillRect(1,17,18,3,color);
        if (attr == TextMarks::Underline) p.drawLine(3,18,17,18);
        if (attr == TextMarks::Strike) p.drawLine(2,10,18,10);
    }
    p.end();
    return QIcon(pixmap);
}

void bindMarkIcon(QAction* action, TextMarks::Attribute attr) {
    auto refresh = [action,attr] { action->setIcon(markIcon(attr,action->data().value<QColor>())); };
    refresh();
    QObject::connect(&ThemeManager::instance(), &ThemeManager::themeChanged, action, refresh);
}

QString keyFor(const ScintillaDocument& doc) {
    if (!doc.filePath().isEmpty()) return "file:"+FileIO::canonicalPathKey(doc.filePath());
    return doc.draftId().isEmpty()?QString{}:TextMarks::draftKey(doc.draftId());
}

QString fileRevision(const ScintillaDocument& doc) {
    const auto& disk=doc.diskMeta();
    return QStringLiteral("%1/%2/%3/%4").arg(disk.fileSize).arg(disk.mtimeMsUtc)
        .arg(disk.mtime100ns).arg(doc.encoding().name);
}
}

QString ScintillaDocument::draftRevision() {
    if (m_draftHashVersion==m_contentVersion && !m_draftHash.isEmpty()) return m_draftHash;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    streamAllBytes([&](const char* data,int length) {
        hash.addData(QByteArrayView(data,length));
        return true;
    });
    m_draftHash=QString::fromLatin1(hash.result().toHex());
    m_draftHashVersion=m_contentVersion;
    return m_draftHash;
}

void ScintillaDocument::loadMarks() {
    m_markTimer.stop();
    const uint64_t myGen = m_markWriteGen->fetch_add(1, std::memory_order_acq_rel) + 1;
    m_markWritePending = false;
    m_markDirty=false;
    m_savingMarks.clear();
    m_lastFontSpans.clear();
    m_markFonts = false;
    m_marksRendered = false;
    TextMarks::Spans spans;
    const auto key=keyFor(*this);
    if (!key.isEmpty() && QFile::exists(TextMarks::storagePath(key))) {
        // 大型未命名草稿若尚未缓存 SHA-256，放到后台线程校验并加载侧车，避免卡住主线程。
        if (m_filePath.isEmpty() &&
            (m_draftHashVersion != m_contentVersion || m_draftHash.isEmpty()) &&
            byteLength() > kSyncDraftHashLimit) {
            m_marks.reset();
            ++m_markVersion;
            renderMarks();
            auto bytes = allBytes();
            const auto version = m_contentVersion;
            const auto expectedDraft = m_draftId;
            const auto total = totalBytes();
            auto genRef = m_markWriteGen;
            auto hashOut = std::make_shared<QString>();
            auto loadedSpans = std::make_shared<TextMarks::Spans>();
            auto readOk = std::make_shared<bool>(false);
            m_markTasks.submit(
                [key, bytes = std::move(bytes), total, myGen, genRef, hashOut, loadedSpans, readOk] {
                    if (genRef->load(std::memory_order_acquire) != myGen) return;
                    *hashOut = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
                    if (genRef->load(std::memory_order_acquire) != myGen) return;
                    *readOk = TextMarks::read(key, *hashOut, total, *loadedSpans);
                },
                [this, version, expectedDraft, myGen, hashOut, loadedSpans, readOk](bool ok) {
                    if (!m_filePath.isEmpty() || m_draftId != expectedDraft || m_contentVersion != version ||
                        m_markWriteGen->load(std::memory_order_acquire) != myGen)
                        return;
                    m_draftHash = *hashOut;
                    m_draftHashVersion = version;
                    if (!ok || !*readOk) {
                        emit pageStatus(tr("文件已变化或标注数据无效，未应用旧标注。"));
                        return;
                    }
                    m_marks.reset(std::move(*loadedSpans));
                    ++m_markVersion;
                    renderMarks();
                    emit stateChanged();
                });
            return;
        }
        if (!TextMarks::read(key,m_filePath.isEmpty()?draftRevision():fileRevision(*this),totalBytes(),spans))
            emit pageStatus(tr("文件已变化或标注数据无效，未应用旧标注。"));
    }
    m_marks.reset(std::move(spans));
    ++m_markVersion;
    renderMarks();
}

void ScintillaDocument::writeMarks(const TextMarks::Spans& spans, bool isCurrent) {
    // 普通文档保存不需要解析标注路径或访问本地数据目录。
    if (!m_markDirty && spans.isEmpty()) return;
    const auto key=keyFor(*this);
    if (key.isEmpty()) return;
    // 队列中尚有旧写入时，即便当前文件不存在，也要排队执行最终的清空操作。
    const bool queued = m_filePath.isEmpty() && m_markTasks.isBusy();
    if (!queued && spans.isEmpty() && !QFile::exists(TextMarks::storagePath(key))) {
        m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
        if (isCurrent) m_markDirty=false;
        return;
    }
    if (!m_filePath.isEmpty() && hasExternalModification()) {
        emit pageStatus(tr("原文件已变化，未覆盖本地标注。"));
        return;
    }
    // 大型未命名草稿若尚未缓存哈希，放到后台线程计算并写入，避免阻塞界面；
    // 通过代次号 + 队列忙节流，避免连续修改重复拷贝全文以及过期任务回写覆盖新状态。
    if (queued || (m_filePath.isEmpty() && !spans.isEmpty() &&
        (m_draftHashVersion!=m_contentVersion || m_draftHash.isEmpty()) &&
        byteLength()>kSyncDraftHashLimit)) {
        auto bytes=spans.isEmpty()?QByteArray{}:allBytes();
        const auto version=m_contentVersion;
        const auto expectedDraft=m_draftId;
        const uint64_t myGen = m_markWriteGen->fetch_add(1, std::memory_order_acq_rel) + 1;
        auto genRef = m_markWriteGen;
        auto hashOut=std::make_shared<QString>();
        auto written=std::make_shared<bool>(false);
        auto skipped=std::make_shared<bool>(false);
        m_markTasks.submit(
            [key,spans,bytes=std::move(bytes),myGen,genRef,hashOut,written,skipped] {
                if (genRef->load(std::memory_order_acquire) != myGen) { *skipped = true; return; }
                if (!spans.isEmpty())
                    *hashOut=QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
                if (genRef->load(std::memory_order_acquire) != myGen) { *skipped = true; return; }
                *written=TextMarks::write(key,*hashOut,spans);
            },
            [this,version,expectedDraft,spans,isCurrent,myGen,hashOut,written,skipped](bool ok) {
                if (!*skipped && !spans.isEmpty() && m_filePath.isEmpty() && m_draftId == expectedDraft && m_contentVersion==version) {
                    m_draftHash=*hashOut;
                    m_draftHashVersion=version;
                }
                if (!*skipped && (!ok || !*written)) {
                    emit pageStatus(tr("未能保存本地标注，请检查数据目录的权限和剩余空间。"));
                } else if (!*skipped && isCurrent && m_filePath.isEmpty() && m_draftId == expectedDraft &&
                           m_contentVersion==version && m_marks.spans()==spans &&
                           m_markWriteGen->load(std::memory_order_acquire) == myGen) {
                    m_markDirty=false;
                }
            });
        return;
    }
    m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
    const QString revision=spans.isEmpty()?QString{}:(m_filePath.isEmpty()?draftRevision():fileRevision(*this));
    if (!TextMarks::write(key,revision,spans)) {
        emit pageStatus(tr("未能保存本地标注，请检查数据目录的权限和剩余空间。"));
        return;
    }
    if (isCurrent) m_markDirty=false;
}

void ScintillaDocument::persistMarks(bool detaching) {
    if (!m_markDirty || !m_view || m_batchEditing) return;
    if (m_filePath.isEmpty()? !isDraftSynced() : isModified()) return;
    if (m_filePath.isEmpty() && m_markTasks.isBusy()) {
        // 编辑时合并连续变更。分离视图后不能再读取正文，需立即排入最后一次变更的快照。
        if (!detaching) {
            m_markWritePending = true;
            return;
        }
        if (!m_markWritePending) return;
        m_markWritePending = false;
    }
    writeMarks(m_marks.spans());
}

void ScintillaDocument::markDraftPersisted(uint64_t version) {
    m_lastSavedDraftVersion=version;
    persistMarks();
}

void ScintillaDocument::flushDraftMarks(std::function<void(bool)> done) {
    if (!isDraftSynced()) {
        done(true);
        return;
    }
    if (!m_markTasks.isBusy()) persistMarks();
    if (!m_markTasks.isBusy()) {
        done(!m_markDirty);
        return;
    }
    connect(this, &ScintillaDocument::draftMarksSettled, this, std::move(done), Qt::SingleShotConnection);
}

void ScintillaDocument::captureSaveMetadata() {
    m_savingMarks=m_marks.spans();
}

int ScintillaDocument::undoStep() const {
    return m_view?int(m_view->send(SCI_GETUNDOCURRENT)):0;
}

void ScintillaDocument::trackSplice(int type,qint64 pos,qint64 length) {
    if (m_resettingText || !m_view || length<=0) return;
    if (m_pages && !m_pages->capturedMarks) {
        m_pages->previousMarks=m_marks.spans();
        m_pages->capturedMarks=true;
    }
    if (m_marks.spans().isEmpty() && !m_markDirty && !m_marks.hasHistory()) return;
    const bool undo=type & SC_PERFORMED_UNDO;
    m_marks.splice(pageStart()+pos,length,type & SC_MOD_INSERTTEXT,undoStep()-(undo?0:1),
                   undo,type & SC_PERFORMED_REDO);
    ++m_markVersion;
    m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
    if (m_pages && !m_view->send(SCI_GETMODIFY)) {
        m_pages->capturedMarks=false;
        m_pages->previousMarks.clear();
    }
    m_markDirty=true;
    if (!m_markTimer.isActive()) m_markTimer.start(0);
}

QVector<TextMarks::Range> ScintillaDocument::markSelection() const {
    QVector<TextMarks::Range> ranges;
    if (!m_view) return ranges;
    const auto count=m_view->send(SCI_GETSELECTIONS);
    for (int i=0;i<count;++i) {
        const auto a=m_view->send(SCI_GETSELECTIONNSTART,i);
        const auto b=m_view->send(SCI_GETSELECTIONNEND,i);
        if (b>a) ranges.append({pageStart()+a,pageStart()+b});
    }
    return ranges;
}

bool ScintillaDocument::hasMark(TextMarks::Attribute attribute) const {
    return m_marks.covers(markSelection(),attribute);
}

void ScintillaDocument::applyMark(TextMarks::Attribute attribute,int color) {
    if (!m_view || m_batchEditing || pageMoving()) return;
    const auto ranges=markSelection();
    if (ranges.isEmpty()) {
        emit pageStatus(tr("请先选中要标注的文字。"));
        return;
    }
    if (!m_marks.apply(ranges,attribute,color,undoStep())) return;
    // 隔断连续输入的撤销合并，标注本身不向正文添加撤销动作，也不改变文本保存点。
    beginUndoAction();
    endUndoAction();
    marksEdited();
    if (m_markDirty) {
        if (isModified() && !m_filePath.isEmpty()) emit pageStatus(tr("正文保存后将同步保存本地标注。"));
        else if (m_filePath.isEmpty() && !isDraftSynced()) emit pageStatus(tr("保存文件或草稿后将保留本地标注。"));
    }
}

void ScintillaDocument::restoreMarks(TextMarks::Spans spans) {
    if (!isModified()) return;
    m_marks.reset(std::move(spans));
    marksEdited();
}

void ScintillaDocument::marksEdited() {
    if (m_pages && m_view && !m_view->send(SCI_GETMODIFY)) {
        m_pages->capturedMarks=false;
        m_pages->previousMarks.clear();
    }
    m_markDirty=true;
    ++m_markVersion;
    m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
    renderMarks();
    persistMarks();
    emit stateChanged();
}

void ScintillaDocument::renderMarks() {
    if (!m_view || (m_marks.spans().isEmpty() && !m_marksRendered)) return;
    m_marksRendered=!m_marks.spans().isEmpty();
    const auto size=byteLength(),base=pageStart();
    const auto previous=m_view->send(SCI_GETINDICATORCURRENT);
    const auto value=m_view->send(SCI_GETINDICATORVALUE);
    for (int id=foreground;id<=fontMask;++id) {
        m_view->send(SCI_SETINDICATORCURRENT,id);
        m_view->send(SCI_INDICATORCLEARRANGE,0,size);
    }
    bool fonts=false;
    TextMarks::Spans visibleFontSpans;
    const auto& spans=m_marks.spans();
    auto it=std::lower_bound(spans.cbegin(),spans.cend(),base,
        [](const TextMarks::Span& s,qint64 pos) {return s.end<=pos;});
    for (;it!=spans.cend() && it->start<base+size;++it) {
        const auto a=std::max<qint64>(0,it->start-base);
        const auto b=std::min<qint64>(size,it->end-base);
        auto fill=[&](int id,int v) {
            m_view->send(SCI_SETINDICATORCURRENT,id);
            m_view->send(SCI_SETINDICATORVALUE,v);
            m_view->send(SCI_INDICATORFILLRANGE,a,b-a);
        };
        const auto& style=it->style;
        if (style.fore>=0) fill(foreground,SC_INDICVALUEBIT|style.fore);
        if (style.back>=0) fill(background,SC_INDICVALUEBIT|style.back);
        if (style.flags & TextMarks::Strike) fill(strike,1);
        const auto flags=(style.flags>>1)&7;
        if (flags) {
            fonts=true;
            visibleFontSpans.append({a,b,{-1,-1,int(flags)}});
            fill(fontMask,flags);
        }
    }
    m_view->send(SCI_SETINDICATORCURRENT,previous);
    m_view->send(SCI_SETINDICATORVALUE,value);
    const bool fontLayoutChanged = (visibleFontSpans != m_lastFontSpans);
    // 字形改变会影响字宽和折行，通知视图重新排版，保留词法器原有字节。
    if (fonts && !m_markFonts) {
        if (auto* editor=qobject_cast<ScintillaEditorView*>(m_view.data()))
            editor->configureMarks(*editor);
    } else if (fontLayoutChanged) {
        m_view->send(SCI_STYLESETBOLD,firstVariant,1);
    }
    if (fontLayoutChanged) {
        m_lastFontSpans = std::move(visibleFontSpans);
        emit markLayoutChanged();
    }
    m_markFonts=fonts;
}

void ScintillaEditorView::configureMarks(ScintillaEditBase& view) const {
    view.send(SCI_INDICSETSTYLE,foreground,INDIC_TEXTFORE);
    view.send(SCI_INDICSETFLAGS,foreground,SC_INDICFLAG_VALUEFORE);
    view.send(SCI_INDICSETSTYLE,background,INDIC_FULLBOX);
    view.send(SCI_INDICSETFLAGS,background,SC_INDICFLAG_VALUEFORE);
    view.send(SCI_INDICSETUNDER,background,1);
    view.send(SCI_INDICSETALPHA,background,170);
    view.send(SCI_INDICSETOUTLINEALPHA,background,0);
    view.send(SCI_INDICSETSTYLE,strike,INDIC_STRIKE);
    view.send(SCI_INDICSETFORE,strike,bgr(m_palette.editorFg));
    view.send(SCI_INDICSETSTYLE,fontMask,INDIC_HIDDEN);
    // 未标注的普通视图无需设置全部字形变体。分屏共享文档，预先准备两侧字体。
    if (&view==this && m_doc->marks().isEmpty()) return;
    // 为每种字形组合预留语法配色，主题切换时一起更新。
    const QColor colors[]={m_palette.editorFg,m_palette.syntaxKeyword,m_palette.syntaxString,
        m_palette.syntaxComment,m_palette.syntaxNumber,m_palette.syntaxType,
        m_palette.syntaxProperty,m_palette.syntaxOperator};
    static_assert(std::size(colors)==variantStride);
    for (int flags=1;flags<=7;++flags) {
        for (int k=0;k<int(std::size(colors));++k) {
            const int id=firstVariant+(flags-1)*variantStride+k;
            view.send(SCI_STYLESETFORE,id,bgr(colors[k]));
            view.send(SCI_STYLESETBOLD,id,flags&1);
            view.send(SCI_STYLESETITALIC,id,flags&2);
            view.send(SCI_STYLESETUNDERLINE,id,flags&4);
        }
    }
}

void EditorTools::syncMarks() {
    auto* view = current();
    const bool selected = view && !view->send(SCI_GETSELECTIONEMPTY);
    const auto* doc = selected ? view->scintillaDocument().get() : nullptr;
    for (auto* action : m_styleToolBar->actions()) {
        if (action->isSeparator()) continue;
        action->setEnabled(selected);
        if (action->isCheckable()) {
            const auto attr = static_cast<TextMarks::Attribute>(action->data().toInt());
            action->setChecked(doc && !doc->marks().isEmpty() && doc->hasMark(attr));
        }
    }
}

void EditorTools::installMarks(QMenu* edit) {
    auto* menu=edit->addMenu(tr("文本样式"));
    menu->setObjectName("textStylesMenu");
    connect(menu,&QMenu::aboutToShow,this,&EditorTools::syncMarks);
    auto addColor=[this,menu](TextMarks::Attribute attr,const QString& title) {
        auto* colors=menu->addMenu(title);
        const bool fg=attr==TextMarks::Foreground;
        const QStringList names{tr("红色"),tr("橙色"),tr("黄色"),tr("绿色"),tr("蓝色"),tr("紫色")};
        const QColor palette[]={QColor("#ed4444"),QColor("#f18423"),QColor("#ffda47"),
            QColor("#22b573"),QColor("#388bfd"),QColor("#b174ec")};
        auto* action = new QAction(title,m_styleToolBar);
        action->setData(palette[fg ? 0 : 2]);
        action->setToolTip(tr("%1（点击应用，展开选择颜色）").arg(title));
        bindMarkIcon(action,attr);
        connect(action,&QAction::enabledChanged,colors,&QMenu::setEnabled);
        connect(action,&QAction::triggered,this,[this,attr,action] {
            if (auto* v=current()) v->scintillaDocument()->applyMark(attr,bgr(action->data().value<QColor>()));
        });
        auto choose = [attr,action](const QColor& color) {
            action->setData(color);
            action->setIcon(markIcon(attr,color));
            action->trigger();
        };
        for (int i=0;i<names.size();++i) {
            QPixmap sample(16,16);
            sample.fill(palette[i]);
            colors->addAction(QIcon(sample),names[i],this,[choose,color=palette[i]] { choose(color); });
        }
        colors->addSeparator();
        colors->addAction(tr("自定义颜色…"),this,[this,action,title,choose] {
            if (!current()) return;
            const auto doc=current()->scintillaDocument();
            const auto color=QColorDialog::getColor(action->data().value<QColor>(),m_window,title);
            if (color.isValid() && current() && current()->scintillaDocument()==doc) choose(color);
        });
        colors->addAction(fg?tr("恢复默认前景色"):tr("清除背景色"),this,[this,attr] {
            if (auto* v=current()) v->scintillaDocument()->applyMark(attr);
        });
        return qMakePair(action,colors);
    };
    const auto fore = addColor(TextMarks::Foreground,tr("前景色"));
    const auto back = addColor(TextMarks::Background,tr("背景色"));
    menu->addSeparator();
    auto toggle=[this,menu](TextMarks::Attribute attr,const QString& title,const QString& shortcut) {
        auto* action=menu->addAction(title,QKeySequence(shortcut),this,[this,attr] {
            if (auto* v=current()) v->scintillaDocument()->applyMark(attr);
        });
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        action->setCheckable(true);
        action->setData(int(attr));
        if (!shortcut.isEmpty()) action->setToolTip(tr("%1 (%2)").arg(title,shortcut));
        bindMarkIcon(action,attr);
        m_styleToolBar->addAction(action);
    };
    toggle(TextMarks::Bold,tr("加粗"),"Ctrl+B");
    toggle(TextMarks::Italic,tr("斜体"),"Ctrl+I");
    toggle(TextMarks::Underline,tr("下划线"),"Ctrl+U");
    toggle(TextMarks::Strike,tr("删除线"),{});
    m_styleToolBar->addSeparator();
    for (const auto& [action,colors] : {fore,back}) {
        m_styleToolBar->addAction(action);
        auto* button = qobject_cast<QToolButton*>(m_styleToolBar->widgetForAction(action));
        button->setMenu(colors);
        button->setPopupMode(QToolButton::MenuButtonPopup);
    }
    m_styleToolBar->addSeparator();
    menu->addSeparator();
    auto* clear = menu->addAction(tr("清除选区样式"),this,[this] {
        if (auto* v=current()) v->scintillaDocument()->applyMark(TextMarks::Clear);
    });
    clear->setIconText(tr("清除样式"));
    bindMarkIcon(clear,TextMarks::Clear);
    m_styleToolBar->addAction(clear);
}
} // namespace litetext
