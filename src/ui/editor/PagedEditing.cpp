#include "ScintillaDocument.h"
#include "ScintillaEditBase.h"
#include "core/io/FileIO.h"

namespace litetext {

bool ScintillaDocument::changeFormat(const EncodingInfo& encoding) {
    if (!m_view || isReadOnly() || m_pages || m_batchEditing) return false;
    if (m_encoding.name == encoding.name && m_encoding.hasBom == encoding.hasBom &&
        m_encoding.eol == encoding.eol && m_encoding.trailingNewline == encoding.trailingNewline) return true;
    recordFormat(encoding);
    ++m_contentVersion;
    emit stateChanged();
    return true;
}

void ScintillaDocument::recordFormat(const EncodingInfo& encoding) {
    m_formats.append({m_encoding, encoding});
    m_view->send(SCI_ADDUNDOACTION, m_formats.size(), UNDO_NONE);
    // 格式变更会截断 Scintilla 的重做分支，同步清空已废弃的标注重做栈。
    m_marks.clearRedo();
    m_encoding = encoding;
    applyEolModeToView(m_encoding.eol);
}

void ScintillaDocument::lockPagedSave(bool lock) {
    if (!m_view || !m_pages || m_pages->saving == lock) return;
    cancelPageTask();
    if (lock) m_pages->readOnly = isReadOnly();
    m_pages->saving = lock;
    m_view->send(SCI_SETREADONLY, lock || m_pages->readOnly);
    emit stateChanged();
}

qint64 ScintillaDocument::totalBytes() const {
    return m_pages ? m_pages->file.size + byteLength() - m_pages->loaded.size() : byteLength();
}

bool ScintillaDocument::endsMidLine() const {
    if (!m_pages || !m_view || !byteLength() || pageStart()+byteLength()>=totalBytes()) return false;
    const auto ch=m_view->send(SCI_GETCHARAT,byteLength()-1);
    return ch!='\r' && ch!='\n';
}

qint64 ScintillaDocument::indexedLines() const {
    if (!m_pages) return lineCount();
    if (!m_pages->index.complete) return 0;
    return m_pages->index.lines + lineCount() - m_pages->loadedLines;
}

std::shared_ptr<const PagedFile> ScintillaDocument::pagedSnapshot() const {
    bool changed=false;
    return snapshotPage(changed);
}

std::shared_ptr<const PagedFile> ScintillaDocument::snapshotPage(bool& changed) const {
    changed=false;
    if (!m_view || !m_pages) return {};
    auto snapshot = std::make_shared<PagedFile>(m_pages->file);
    if (m_view->send(SCI_GETMODIFY)) {
        const auto& a = m_pages->loaded;
        const auto b = allBytes();
        // 剔除未变化的前后缀，仅把用户实际修改的区域放入内存段。
        qsizetype first = 0, tail = 0;
        const auto limit = std::min(a.size(), b.size());
        while (first < limit && a[first] == b[first]) ++first;
        while (tail < limit - first && a[a.size()-1-tail] == b[b.size()-1-tail]) ++tail;
        // 共同前后缀可能恰好停在多字节字符内部，差异段本身也必须是完整 UTF-8。
        while (first>0 && first<a.size() && (a.at(first)&0xc0)==0x80) --first;
        while (tail>0 && (a.at(a.size()-tail)&0xc0)==0x80) --tail;
        changed = first != a.size() || first != b.size();
        if (changed)
            snapshot->replace(m_pages->start + first, a.size()-first-tail, b.mid(first, b.size()-first-tail));
    }
    return snapshot;
}

void ScintillaDocument::buildIndex() {
    if (m_pages->stopIndex) *m_pages->stopIndex = true;
    m_pages->index = {};
    auto stop = m_pages->stopIndex = std::make_shared<std::atomic<bool>>(false);
    auto result = std::make_shared<PagedFile::Index>();
    m_indexTasks.submit([file = m_pages->file, stop, result]() {
        if (!file.loadIndexCache(*result)) {
            *result = file.index(*stop);
            if (result->complete && !*stop) file.saveIndexCache(*result);
        }
    }, [this, stop, result](bool ok) {
        if (!m_pages || *stop) return;
        if (ok && result->complete) {
            m_pages->index = std::move(*result);
            updatePageLineOffset();
        }
        else emit pageStatus(tr("索引未完成，请检查源文件是否变化。"));
        emit stateChanged();
    });
}

// 在索引尚未建好时允许直接到文件末尾。索引就绪后只对仍在显示的窗口填入行号。
void ScintillaDocument::updatePageLineOffset() {
    if (!m_pages || !m_pages->index.complete || lineOffset()>=0) return;
    const auto stop=m_pages->stopIndex;
    const auto start=pageStart();
    auto offset=std::make_shared<qint64>(-1);
    m_indexTasks.submit([file=m_pages->file,idx=m_pages->index,start,stop,offset] {
        *offset=file.lineOffsetAt(idx,start,*stop);
    },[this,start,stop,offset](bool ok) {
        if (!ok || *stop || !m_view || !m_pages || pageStart()!=start || *offset<0) return;
        setPageLineOffset(*offset);
        emit stateChanged();
    });
}

void ScintillaDocument::cancelFileSearch() {
    if (m_pages && m_pages->searching) {
        cancelPageTask();
        emit pageStatus({});
    }
}

void ScintillaDocument::cancelPageTask() {
    if (!m_pages) return;
    if (m_pages->stopTask) *m_pages->stopTask=true;
    const bool moving = m_pages->moving;
    m_pages->moving=false;
    m_pages->searching=false;
    if (moving) emit pageNavigationCancelled();
}

void ScintillaDocument::showPage(const PagedFile::Page& page, bool navigation) {
    const bool ro = isReadOnly();
    m_pages->capturedMarks=false;
    m_pages->previousMarks.clear();
    m_pages->start = page.start;
    m_pages->loaded = page.bytes;
    m_pages->startsMidLine=page.startsMidLine;
    setPageLineOffset(page.start==0?0:page.lineOffset);
    m_view->send(SCI_SETREADONLY, 0);
    resetVisibleText(page.bytes, true);
    if (navigation) ++m_pageVersion;
    else ++m_contentVersion;
    m_pages->loadedLines=lineCount();
    updatePageLineOffset();
    m_view->send(SCI_SETREADONLY, ro);
    // 超长行占满剩余窗口时，不能把当前窗口误作文件末尾，强制向前回滚一屏。
    emit pageLayoutChanged();
    if (!navigation) {
        emit stateChanged();
        emit selectionChanged();
    }
}

void ScintillaDocument::navigate(PageAction action, qint64 target, const QByteArray& needle,
                                  bool matchCase, qint64 lineStart, PagedFile::Match knownMatch) {
    if (!m_pages || m_pages->saving || m_batchEditing || !m_view || isImeComposing()) return;
    cancelPageTask();
    bool changed=false;
    const auto snapshot = snapshotPage(changed);
    const auto idx = changed ? PagedFile::Index{} : m_pages->index;
    const auto version = contentVersion();
    auto page = std::make_shared<PagedFile::Page>();
    auto stop = m_pages->stopTask = std::make_shared<std::atomic<bool>>(false);
    m_pages->moving=true;
    const bool searching=action==PageAction::NextMatch || action==PageAction::PreviousMatch;
    m_pages->searching=searching;
    auto match=std::make_shared<PagedFile::Match>(knownMatch);
    // 横向滚动始终在同一物理行，直接沿用行号，避免每次拖动都从索引点扫描到目标位置。
    const qint64 horizontalLine=action==PageAction::Horizontal && lineOffset()>=0
        ?lineOffset()+m_view->send(SCI_LINEFROMPOSITION,std::max<qint64>(0,lineStart-pageStart())):-1;
    if (searching) emit pageStatus(tr("正在查找全文，Esc 取消"));
    else if (action==PageAction::Line) emit pageStatus(tr("正在定位…"));
    m_pageTasks.submit([snapshot, action, target, needle, idx, page, stop, match, matchCase, searching, lineStart, horizontalLine]() {
        qint64 at = target;
        const bool byLine=action==PageAction::Line || action==PageAction::Scroll;
        if (byLine) at=snapshot->positionOfLine(idx,target,*stop);
        if (searching) {
            if (match->start < 0)
                *match=snapshot->search(needle,target,action==PageAction::NextMatch,matchCase,false,*stop);
            at=match->start;
        }
        if (*stop) return;
        if (!snapshot->unchanged()) page->error = tr("原件已变化，请重新加载。");
        else if (at < 0 || at > snapshot->size) page->error = searching?tr("未找到匹配文本"):tr("行号越界。");
        else {
            // 滚动窗口在目标行前保留上下文，向上滚动时无需逐行重新装载。
            qint64 from=at;
            if (action==PageAction::Horizontal) from=std::max(lineStart,at-PagedFile::windowSize/2);
            if (searching) {
                from=std::max<qint64>(0,at-8192);
                // 搜索落在普通行时从完整行开始显示，避免把半行当作超长行。
                if (from>0) {
                    const auto context=snapshot->read(from,at-from);
                    const auto newline=context.indexOf('\n');
                    if (newline>=0) from+=newline+1;
                }
            }
            qint64 first=target;
            if (action==PageAction::Scroll && idx.complete && target>1) {
                const auto before=std::max<qint64>(1,target-256);
                const auto pos=snapshot->positionOfLine(idx,before,*stop);
                if (pos>=0 && at-pos<PagedFile::windowSize/3) {
                    first=before;
                    from=pos;
                }
            }
            if (*stop) return;
            // 尾换行之后还有空行，必须从文件末尾向前取一页，保留上文。
            const bool finalLine=byLine && from==snapshot->size && from>0;
            *page=snapshot->page(from,finalLine || action==PageAction::Previous);
            if (page->error.isEmpty()) {
                if (finalLine) {
                    const auto& bytes=page->bytes;
                    const auto endings=bytes.count('\n')+bytes.count('\r')-bytes.count("\r\n");
                    page->lineOffset=target-1-endings;
                } else if (byLine) page->lineOffset=first-1;
                else if (horizontalLine>=0) page->lineOffset=horizontalLine;
                else page->lineOffset=snapshot->lineOffsetAt(idx,page->start,*stop);
            }
        }
    }, [this, version, page, stop, changed, snapshot, action, target, match, searching](bool ok) {
        if (*stop || !m_pages || !m_view) return;
        m_pages->moving=false;
        m_pages->searching=false;
        if (!ok || !page->error.isEmpty()) { emit stateChanged(); emit pageStatus(ok ? page->error : tr("无法读取该区间。")); return; }
        if (version != contentVersion() || m_batchEditing || isImeComposing() || m_pages->saving || !snapshot->unchanged()) {
            emit stateChanged();
            emit pageStatus(tr("正文发生变化，已取消跳转。"));
            return;
        }
        if (searching && match->start>=pageStart() && match->end<=pageStart()+byteLength()) {
            const auto a=match->start-pageStart(), b=match->end-pageStart();
            setByteSelection(a,b);
            emit fileMatchReady(a,b);
            emit pageStatus({});
            return;
        }
        if (changed) {
            m_pages->undo.append({m_pages->file,m_pages->capturedMarks?m_pages->previousMarks:m_marks.spans()});
            m_pages->redo.clear();
            m_pages->file = *snapshot;
            m_pages->dirty = true;
            buildIndex();
        }
        const auto x=m_view->send(SCI_GETXOFFSET);
        m_pages->moving=true;
        showPage(*page, true);
        if (action==PageAction::Scroll) {
            const auto row=target-1-page->lineOffset;
            emit pageScrollRequested(row,x);
        } else if (searching) {
            setByteSelection(match->start-page->start,match->end-page->start);
        } else if (action==PageAction::Horizontal) {
            emit horizontalReady(target);
        } else if (action==PageAction::Previous || (action==PageAction::Line && page->lineOffset<target-1)) {
            auto pos = page->bytes.size();
            if (page->start + pos < totalBytes() && lineCount() > 1 &&
                m_view->send(SCI_POSITIONFROMLINE, lineCount() - 1) == pos)
                pos = m_view->send(SCI_GETLINEENDPOSITION, lineCount() - 2);
            emit pageEndRequested(pos);
        }
        m_pages->moving=false;
        emit stateChanged();
        emit selectionChanged();
        if (searching) emit fileMatchReady(match->start-page->start,match->end-page->start);
        if (searching || action==PageAction::Line) emit pageStatus({});
    });
}

void ScintillaDocument::pageUndo(bool redo) {
    if (!m_pages || !m_view || m_batchEditing || m_pages->saving || isReadOnly() || isImeComposing() || m_view->send(SCI_GETMODIFY)) return;
    auto& from = redo ? m_pages->redo : m_pages->undo;
    auto& to = redo ? m_pages->undo : m_pages->redo;
    if (from.isEmpty()) return;
    cancelPageTask();
    const auto& next = from.constLast().file;
    qint64 at = 0;
    for (int i = 0; i < std::min(next.pieces.size(), m_pages->file.pieces.size()); ++i) {
        const auto& a = next.pieces[i];
        const auto& b = m_pages->file.pieces[i];
        if (a.offset != b.offset || a.added != b.added || a.length != b.length) {
            if (a.offset == b.offset && a.added == b.added) at += std::min(a.length, b.length);
            break;
        }
        at += a.length;
    }
    auto page = next.page(std::max<qint64>(0, at - 256));
    if (!page.error.isEmpty()) { emit pageStatus(page.error); return; }
    to.append({m_pages->file,m_marks.spans()});
    auto snapshot=from.takeLast();
    m_pages->file=std::move(snapshot.file);
    m_marks.reset(std::move(snapshot.marks));
    m_markDirty=true;
    m_pages->dirty = !m_pages->file.matchesOriginalDisk();
    buildIndex();
    showPage(page);
    persistMarks();
    setByteSelection(at - page.start, at - page.start);
}

bool ScintillaDocument::restorePage(qint64 offset) {
    if (!m_pages || !m_view || isImeComposing() || offset < 0 || offset > totalBytes() || m_view->send(SCI_GETMODIFY)) return false;
    if (pageStart() == offset) return true;
    const bool atEnd = offset >= m_pages->file.size && m_pages->file.size > 0;
    const auto page = m_pages->file.page(offset, atEnd);
    if (!page.error.isEmpty()) return false;
    showPage(page, true);
    emit stateChanged();
    return true;
}

bool ScintillaDocument::saveDiff(const QString& path) {
    return m_view && m_pages && !m_pages->saving && !m_batchEditing && !isImeComposing() && pagedSnapshot()->writeDiff(path);
}

bool ScintillaDocument::loadDiff(const QString& path) {
    if (!m_view || !m_pages || m_pages->saving || m_batchEditing || isImeComposing() || isModified() || isReadOnly()) return false;
    auto next = m_pages->file;
    if (!next.readDiff(path)) return false;
    if (next.matchesOriginalDisk()) return true;
    cancelPageTask();
    const auto first = next.page(0);
    if (!first.error.isEmpty()) return false;
    m_pages->undo.append({m_pages->file,m_marks.spans()});
    m_marks.reset();
    m_markDirty=true;
    m_pages->redo.clear();
    m_pages->file = next;
    m_pages->dirty = !m_pages->file.matchesOriginalDisk();
    buildIndex();
    showPage(first);
    return true;
}

bool ScintillaDocument::applyPagedFileEdit(PagedFile next) {
    if (!m_pages || m_pages->saving || m_batchEditing || isReadOnly() || isImeComposing() || !m_view) return false;
    cancelPageTask();
    const qint64 targetStart = std::min<qint64>(pageStart(), next.size);
    const bool atEnd = targetStart >= next.size && next.size > 0;
    const auto page = next.page(targetStart, atEnd);
    if (!page.error.isEmpty()) {
        emit pageStatus(page.error);
        return false;
    }
    bool changed=false;
    const auto before = snapshotPage(changed);
    if (!before) return false;
    // 切换页面将清空控件的撤销栈。先把尚未换页的手工编辑作为一组，再记录全文操作。
    if (changed) {
        m_pages->undo.append({m_pages->file, m_pages->capturedMarks ? m_pages->previousMarks : m_marks.spans()});
    }
    m_pages->undo.append({*before, m_marks.spans()});
    m_marks.reset();
    m_markDirty = true;
    m_pages->redo.clear();
    m_pages->file = std::move(next);
    m_pages->dirty = !m_pages->file.matchesOriginalDisk();
    buildIndex();
    showPage(page);
    return true;
}
} // namespace litetext
