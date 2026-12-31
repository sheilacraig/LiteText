#include "ScintillaEditorView.h"

#include <QScopedValueRollback>
#include <QScrollBar>
#include <algorithm>
#include <climits>

namespace litetext {

void ScintillaEditorView::hideLineScroll(bool preserveWidth) {
    if (m_lineStop) *m_lineStop=true;
    m_lineDelay.stop();
    m_lineProbe=m_lineStart=m_lineEnd=-1;
    if (!m_lineScroll || m_lineScroll->isHidden()) return;
    m_lineScroll->hide();
    m_horizontalRemainder = 0;
    setViewportMargins(0,0,viewportMargins().right(),0);
    send(SCI_SETHSCROLLBAR,1);
    updateFileScroll();
    if (!preserveWidth) send(SCI_SETSCROLLWIDTH,200);
}

void ScintillaEditorView::updateLineScroll() {
    if (m_adjustingLine || m_doc->isBatchEditing() || m_doc->pageMoving()) return;
    QScopedValueRollback<bool> updating(m_adjustingLine,true);
    if (!m_doc->isPaged()) return hideLineScroll();
    const auto first=send(SCI_GETFIRSTVISIBLELINE);
    const auto rows=std::max<qint64>(1,send(SCI_LINESONSCREEN));
    const auto count=m_doc->lineCount();
    const bool tail=first+rows>=count && m_doc->endsMidLine();
    const bool head=first==0 && m_doc->startsMidLine() &&
        (!tail || count==1 || send(SCI_LINEFROMPOSITION,send(SCI_GETCURRENTPOS))!=count-1);
    if (!head && !tail) {
        // 离开超长行后恢复行首，避免普通行整体落在可见区域左侧。
        if (m_lineScroll && !m_lineScroll->isHidden() && m_doc->selection().isEmpty())
            send(SCI_SETXOFFSET,0);
        return hideLineScroll();
    }

    // 只查询当前可见的跨窗口行，拖动期间复用同一行的边界。
    const auto local=head?0:send(SCI_POSITIONFROMLINE,count-1);
    const auto probe=m_doc->pageStart()+local;
    const auto version=m_doc->viewVersion();
    if (m_lineVersion!=version || probe<m_lineStart || probe>m_lineEnd) {
        if (m_lineProbe==probe && m_lineVersion==version) return;
        hideLineScroll();
        m_lineVersion=version;
        m_lineProbe=probe;
        auto stop=m_lineStop=std::make_shared<std::atomic<bool>>(false);
        auto bounds=std::make_shared<QPair<qint64,qint64>>();
        const auto file=m_doc->pagedSnapshot();
        m_lineTasks.submit([file,bounds,probe,stop] {
            if (file && !*stop) *bounds=file->lineBounds(probe,*stop);
        },[this,stop,bounds,version](bool ok) {
            if (!ok || *stop || m_doc->viewVersion()!=version || bounds->second<=bounds->first) return;
            m_lineStart=bounds->first;
            m_lineEnd=bounds->second;
            updateLineScroll();
        });
        return;
    }
    if (!m_lineScroll) {
        m_lineScroll=new QScrollBar(Qt::Horizontal,this);
        m_lineScroll->setObjectName("lineScroll");
        m_lineScroll->setAccessibleName(tr("水平滚动"));
        m_lineScroll->setFocusPolicy(Qt::NoFocus);
        m_lineDelay.setSingleShot(true);
        connect(&m_lineDelay,&QTimer::timeout,this,&ScintillaEditorView::scrollLongLine);
        connect(m_lineScroll,&QScrollBar::valueChanged,this,[this] {
            if (!m_lineScroll->isSliderDown()) scrollLongLine();
            else if (!m_lineDelay.isActive()) m_lineDelay.start(16);
        });
        connect(m_lineScroll,&QScrollBar::sliderReleased,this,[this] {
            if (m_lineDelay.isActive()) scrollLongLine();
        });
    }
    const auto heightBar=m_lineScroll->sizeHint().height();
    if (m_lineScroll->isHidden()) {
        send(SCI_SETHSCROLLBAR,0);
        setViewportMargins(0,0,viewportMargins().right(),heightBar);
        m_lineScroll->show();
        updateFileScroll();
    }
    m_lineScroll->setGeometry(viewport()->x(),height()-frameWidth()-heightBar,viewport()->width(),heightBar);
    if (m_lineScroll->isSliderDown() || m_lineDelay.isActive()) return;
    const auto span=m_lineEnd-m_lineStart;
    const int h=int(send(SCI_TEXTHEIGHT,0));
    const int y=int((head?0:count-1-first)*h+h/2);
    const auto left=send(SCI_POINTXFROMPOSITION,0,local)+send(SCI_GETXOFFSET);
    const auto pos=std::max<qint64>(local,send(SCI_POSITIONFROMPOINT,left+1,y));
    const auto right=send(SCI_POSITIONFROMPOINT,viewport()->width()-1,y);
    const auto visible=std::max<qint64>(1,right-pos);
    m_lineScrollSpan=std::max<qint64>(0,span-visible);
    const int limit=int(std::min<qint64>(m_lineScrollSpan,INT_MAX));
    const auto offset=std::clamp<qint64>(m_doc->pageStart()+pos-m_lineStart,0,m_lineScrollSpan);
    const QSignalBlocker block(m_lineScroll);
    m_lineScroll->setRange(0,limit);
    m_lineScroll->setPageStep(limit ? std::max(1,qRound(double(visible)*limit/m_lineScrollSpan)) : 1);
    m_lineScroll->setSingleStep(std::max(1,m_lineScroll->pageStep()/40));
    m_lineScroll->setValue(limit?qRound(double(offset)*limit/m_lineScrollSpan):0);
}

void ScintillaEditorView::scrollLongLine() {
    m_lineDelay.stop();
    if (!m_doc->isPaged() || m_doc->isBatchEditing() || m_lineStart<0 || !m_lineScroll->maximum()) return;
    if (!hasFocus()) setFocus(Qt::MouseFocusReason);
    m_doc->setActiveView(this);
    const auto target=m_lineStart+qRound64(double(m_lineScroll->value())*m_lineScrollSpan/m_lineScroll->maximum());
    const auto start=m_doc->pageStart(), end=start+m_doc->byteLength();
    if (target>=start && (target+4096<end || end>=m_lineEnd)) {
        m_doc->cancelPageTask();
        alignLongLine(target);
    } else {
        m_doc->navigate(ScintillaDocument::PageAction::Horizontal,target,{},true,m_lineStart);
    }
}

void ScintillaEditorView::alignLongLine(qint64 position) {
    if (m_lineStart<0 || position<m_lineStart || position>m_lineEnd) return;
    m_lineVersion=m_doc->viewVersion();
    const auto base=m_doc->pageStart();
    const auto begin=std::max<qint64>(0,m_lineStart-base);
    const auto end=std::min<qint64>(m_doc->byteLength(),m_lineEnd-base);
    if (begin>=end) return;
    auto pos=std::clamp<qint64>(position-base,begin,end);
    while (pos>begin && pos<end && (send(SCI_GETCHARAT,pos)&0xc0)==0x80) --pos;
    const auto x0=send(SCI_POINTXFROMPOSITION,0,begin);
    const auto x=send(SCI_POINTXFROMPOSITION,0,pos)-x0;
    const auto width=send(SCI_POINTXFROMPOSITION,0,end)-x0;
    const auto textWidth=std::max<qint64>(1,viewport()->width()-x0-send(SCI_GETXOFFSET)-8);
    send(SCI_SETSCROLLWIDTH,std::max<qint64>(200,width+8));
    send(SCI_SETXOFFSET,std::min<qint64>(x,std::max<qint64>(0,width-textWidth)));
    // 同一行已完整装入新页。改回原生滚动条，但保留刚刚定位的横向位置。
    if (m_lineStart>=base && m_lineEnd<=base+m_doc->byteLength()) hideLineScroll(true);
    viewport()->update();
}
} // namespace litetext
