#include "ScintillaEditorView.h"
#include <QApplication>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QWheelEvent>
#include <algorithm>
#include <climits>

namespace litetext {

// Scintilla 只知道当前窗口，保留其内部滚动位置，另用一个覆盖全文件的滚动条。
void ScintillaEditorView::updateFileScroll() {
    if (m_doc->isBatchEditing()) return;
    if (!m_doc->isPaged()) {
        if (m_fileScroll && !m_fileScroll->isHidden()) {
            m_fileScroll->hide();
            setViewportMargins(0,0,0,0);
            send(SCI_SETVSCROLLBAR,1);
        }
        return;
    }
    if (!m_fileScroll) {
        m_fileScroll=new QScrollBar(Qt::Vertical,this);
        m_fileScroll->setObjectName("fileScroll");
        m_fileScroll->setAccessibleName(tr("全文件滚动条"));
        m_fileScroll->setFocusPolicy(Qt::NoFocus);
        m_scrollDelay.setSingleShot(true);
        connect(&m_scrollDelay,&QTimer::timeout,this,&ScintillaEditorView::scrollFile);
        connect(m_fileScroll,&QScrollBar::valueChanged,this,[this] {
            if (m_fileScroll->isSliderDown()) {
                if (!m_scrollDelay.isActive()) m_scrollDelay.start(16);
            } else scrollFile();
        });
        connect(m_fileScroll,&QScrollBar::sliderReleased,this,[this] {
            if (m_scrollDelay.isActive()) scrollFile();
            else updateFileScroll();
        });
    }
    if (m_fileScroll->isHidden()) {
        m_fileScroll->show();
        send(SCI_SETVSCROLLBAR,0);
    }
    const int widthBar=m_fileScroll->sizeHint().width();
    if (viewportMargins().right()!=widthBar) setViewportMargins(0,0,widthBar,viewportMargins().bottom());
    m_fileScroll->setGeometry(width()-frameWidth()-widthBar,viewport()->y(),widthBar,viewport()->height());
    if (m_doc->pageMoving() || m_fileScroll->isSliderDown() || m_scrollDelay.isActive()) return;
    const auto rows=std::max<qint64>(1,send(SCI_LINESONSCREEN));
    const auto total=m_doc->indexedLines();
    const auto first=send(SCI_GETFIRSTVISIBLELINE);
    const auto bytes=m_doc->totalBytes();
    const bool byLine=total>rows && m_doc->lineOffset()>=0;
    const auto maxPos=byLine?total-rows:std::max<qint64>(0,bytes-1);
    const auto visible=m_doc->pageStart()+send(SCI_POSITIONFROMLINE,first);
    const bool last=m_doc->pageStart()+m_doc->byteLength()==bytes && first+rows>=m_doc->lineCount();
    const qint64 position=last?maxPos:byLine?m_doc->lineOffset()+first:visible;
    const QSignalBlocker blocked(m_fileScroll);
    m_scrollLines=byLine;
    m_scrollLimit=maxPos;
    const int limit=int(std::min<qint64>(maxPos,INT_MAX));
    const auto scale=[=](qint64 n) { return maxPos>INT_MAX?qRound(double(n)*limit/maxPos):int(n); };
    m_fileScroll->setRange(0,limit);
    m_fileScroll->setPageStep(std::max(1,scale(byLine?rows:PagedFile::windowSize)));
    m_fileScroll->setSingleStep(byLine?1:std::max(1,m_fileScroll->pageStep()/4));
    m_fileScroll->setValue(scale(std::clamp<qint64>(position,0,maxPos)));
    m_fileScroll->setToolTip(byLine?tr("按全文件行号滚动"):tr("按全文件字节位置滚动"));
}

void ScintillaEditorView::scrollFile() {
    m_scrollDelay.stop();
    if (!m_doc->isPaged() || m_doc->isBatchEditing()) return;
    if (!hasFocus()) setFocus(Qt::MouseFocusReason);
    m_doc->setActiveView(this);
    using Action=ScintillaDocument::PageAction;
    const auto value=m_fileScroll->value();
    const auto max=m_fileScroll->maximum();
    const qint64 target=m_scrollLimit>INT_MAX?qRound64(double(value)*m_scrollLimit/max):value;
    if (value==0) {
        if (m_doc->pageStart()==0) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,0);
        } else m_doc->navigate(Action::Jump,0);
    } else if (value==max) {
        if (m_doc->pageStart()+m_doc->byteLength()==m_doc->totalBytes()) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,m_doc->lineCount()-1);
        } else m_doc->navigate(Action::Previous,m_doc->totalBytes());
    } else if (m_scrollLines) {
        const auto local=target-m_doc->lineOffset();
        const auto rows=std::max<qint64>(1,send(SCI_LINESONSCREEN));
        if (m_doc->lineOffset()>=0 && local>=0 && local+rows<m_doc->lineCount()) {
            m_doc->cancelPageTask();
            send(SCI_SETFIRSTVISIBLELINE,local);
        } else m_doc->navigate(Action::Scroll,target+1);
    } else {
        m_doc->navigate(Action::Jump,target);
    }
}

void ScintillaEditorView::wheelEvent(QWheelEvent* event) {
    if (m_lineScroll && !m_lineScroll->isHidden() &&
        (event->modifiers()==Qt::ShiftModifier || event->angleDelta().x()!=0 || event->pixelDelta().x()!=0)) {
        const auto delta=event->angleDelta().x()?event->angleDelta().x():event->angleDelta().y();
        const auto pixels = event->pixelDelta().x() ? event->pixelDelta().x() : event->pixelDelta().y();
        if (event->phase() == Qt::ScrollBegin) m_horizontalRemainder = 0;
        m_horizontalRemainder += pixels ? qint64(pixels) * 40 : qint64(delta) * m_lineScroll->singleStep();
        m_lineScroll->setValue(int(std::clamp<qint64>(m_lineScroll->value() - m_horizontalRemainder / 40,
                                                    0, m_lineScroll->maximum())));
        m_horizontalRemainder %= 40;
        event->accept();
        return;
    }
    if (m_doc->isPaged() && event->modifiers()==Qt::NoModifier && !m_doc->isBatchEditing()
        && m_fileScroll && event->angleDelta().y()!=0) {
        if (!hasFocus()) setFocus(Qt::MouseFocusReason);
        m_doc->setActiveView(this);
        if (m_scrollLines) {
            // Qt 原生滚动条处理系统滚轮行数、触控板小步增量及方向设置。
            QApplication::sendEvent(m_fileScroll,event);
            event->accept();
            return;
        }
        // 索引生成期间仍允许在当前窗口逐行滚动。
        const auto direction=event->angleDelta().y();
        const auto first=send(SCI_GETFIRSTVISIBLELINE);
        const auto start=m_doc->pageStart();
        const auto end=start+m_doc->byteLength();
        if (direction<0 && first+send(SCI_LINESONSCREEN)>=m_doc->lineCount() && end<m_doc->totalBytes())
            m_doc->navigate(ScintillaDocument::PageAction::Jump,end);
        else if (direction>0 && first==0 && start>0)
            m_doc->navigate(ScintillaDocument::PageAction::Previous,start);
        else send(SCI_LINESCROLL,0,direction<0?3:-3);
        event->accept();
        return;
    }
    ScintillaEditBase::wheelEvent(event);
    if (event->modifiers() & Qt::ControlModifier) updateLineNumberMargin();
}

} // namespace litetext
