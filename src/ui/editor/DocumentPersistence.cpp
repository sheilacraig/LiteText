#include "ScintillaDocument.h"
#include "ScintillaEditBase.h"
#include "ScintillaQt.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include <QFileInfo>
#include <algorithm>

namespace litetext {

PreflightResult ScintillaDocument::loadFromFile(const QString& path, const FileLimits& limits) try {
    PreflightResult pre = TextCodec::inspect(path, limits, nullptr);
    if (pre.error != OpenError::None || !m_view) {
        return pre;
    }

    if (m_pages && m_pages->saving) {
        pre.error = OpenError::CannotOpen;
        pre.errorMessage = tr("保存期间无法重开。");
        return pre;
    }
    auto loader = createLoader(pre.payloadBytes + 64);
    int64_t received=0;
    const auto feed = [&](const char* data, int len) {
        received+=len;
        return received<=pre.payloadBytes && loader->AddData(data, len)==SC_STATUS_OK;
    };
    const bool ok = pre.prepared ? (pre.initialUtf8.isEmpty() || feed(pre.initialUtf8.constData(), int(pre.initialUtf8.size())))
        : FileIO::streamReadPayload(path, pre.encoding.hasBom, feed, &pre.errorMessage);
    if (!pre.paged) pre.initialUtf8=QByteArray();
    if (!ok || received!=pre.payloadBytes || FileIO::queryDiskMeta(path) != pre.diskMeta) {
        pre.error = OpenError::CannotOpen;
        if (pre.errorMessage.isEmpty()) pre.errorMessage = tr("文件已变化，未替换当前文档。");
        return pre;
    }
    return attachLoadedFile(path, pre, reinterpret_cast<intptr_t>(loader->ConvertToDocument()));
} catch (const std::bad_alloc&) {
    PreflightResult failed;
    failed.error=OpenError::CannotOpen;
    failed.errorMessage=tr("打开文件时内存不足。");
    return failed;
}

PreflightResult ScintillaDocument::attachLoadedFile(const QString& path, const PreflightResult& pre,
                                                   intptr_t docPointer) {
    if (pre.error != OpenError::None || !m_view) return pre;
    // 首屏和 BOM 已在预检时读取，界面线程只核对版本，不再次打开大文件读取头部。
    auto source = pre.paged ? PagedFile::fromInspected(path, pre.diskMeta, pre.encoding.hasBom) : PagedFile{};
    if (!docPointer || (pre.paged && !source.unchanged())) {
        auto failed=pre;
        failed.error=OpenError::CannotOpen;
        failed.errorMessage=tr("文件在加载期间发生变化，已取消打开。");
        return failed;
    }
    std::unique_ptr<Pages> pages;
    if (pre.paged) {
        pages=std::make_unique<Pages>();
        pages->file=std::move(source);
        pages->loaded=pre.initialUtf8;
    }
    const bool wasLong=m_longLineMode;
    const bool sameReload = !pre.isSlice && !m_filePath.isEmpty() &&
        FileIO::canonicalPathKey(m_filePath) == FileIO::canonicalPathKey(path);
    const bool wasReadOnly = sameReload && isReadOnly();
    emit beforeContentMutated();
    m_batchEditing = true;
    m_pages=std::move(pages);
    m_formats.clear();
    m_longLineMode=pre.paged || pre.maxLineBytes>kLongLineThreshold;
    m_encoding = pre.encoding;
    m_view = m_primaryView;
    if (m_longLineMode) m_view->send(SCI_SETWRAPMODE, SC_WRAP_NONE);
    m_view->send(SCI_SETDOCPOINTER, 0, docPointer);
    m_view->send(SCI_SETCODEPAGE, SC_CP_UTF8);
    if (m_pages) m_pages->loadedLines=lineCount();
    m_view->send(SCI_SETENDATLASTLINE,!m_pages || byteLength()==totalBytes());
    applyEolModeToView(pre.encoding.eol);
    m_view->send(SCI_EMPTYUNDOBUFFER);
    m_view->send(SCI_SETUNDOCOLLECTION, 1);
    m_view->send(SCI_SETSAVEPOINT);
    m_view->send(SCI_GOTOPOS, 0);
    m_view->send(SCI_SETREADONLY, wasReadOnly ? 1 : 0);

    if (pre.isSlice) {
        m_languageSelection = TextLanguage::Automatic;
        m_detectedLanguage = TextLanguage::PlainText;
        m_detectionVersion = 0;
        m_filePath.clear();
        m_diskEncoding.clear();
        m_untitledName = tr("%1 [切片 %2]").arg(QFileInfo(path).fileName()).arg(pre.sliceStart);
        clearDraftIdentity();
        m_diskMeta = {};
    } else {
        if (m_filePath != path) {
            m_languageSelection = TextLanguage::Automatic;
            m_detectedLanguage = TextLanguage::PlainText;
            m_detectionVersion = 0;
        }
        m_filePath = path;
        clearDraftIdentity();
        m_diskMeta = pre.diskMeta;
        m_diskEncoding = pre.encoding.name;
    }
    ++m_contentVersion;
    loadMarks();
    m_batchEditing = false;

    // 文档身份、磁盘元数据、页面与正文全部就绪后再通知分屏和状态栏。
    emit backingDocumentReset();
    if (m_longLineMode!=wasLong) emit longLineModeChanged();
    emit languageChanged();
    if (m_pages) buildIndex();
    emit stateChanged();
    emit selectionChanged();
    return pre;
}

SaveResult ScintillaDocument::saveToFile(const QString& targetPath, bool checkExternalModification) {
    if (m_replacing || isImeComposing()) {
        SaveResult r;
        r.error = SaveError::WriteFailed;
        r.errorMessage = QStringLiteral("请先完成或取消替换、输入法组词，再保存。");
        return r;
    }
    if (!m_view) {
        SaveResult r;
        r.error = SaveError::WriteFailed;
        r.errorMessage = QStringLiteral("文档未绑定视图。");
        return r;
    }

    // 启用冲突保护时，没有已确认版本的新路径只能新建，不能覆盖现存文件。
    const FileDiskMeta missing;
    const FileDiskMeta* expectedMeta = nullptr;
    if (checkExternalModification) {
        const bool sameFile = !m_filePath.isEmpty() &&
            FileIO::canonicalPathKey(targetPath) == FileIO::canonicalPathKey(m_filePath);
        expectedMeta = sameFile ? &m_diskMeta : &missing;
    }

    const auto snapshot = pagedSnapshot();
    if (isPaged() && (!snapshot || !snapshot->valid() || m_encoding.name != "UTF-8"))
        return {SaveError::WriteFailed, tr("分页快照无效或编码不受支持，已取消保存。"), {}};
    SaveResult res = m_encoding.name != "UTF-8"
        ? TextCodec::save(targetPath, m_encoding.name, m_encoding.hasBom, expectedMeta, {allBytes()})
        : FileIO::atomicSave(
        targetPath,
        m_encoding.hasBom,
        expectedMeta,
        [this, snapshot](const std::function<bool(const char*, int)>& writeChunk) -> bool {
            if (snapshot) return snapshot->stream(0, snapshot->size, writeChunk);
            return streamAllBytes(writeChunk);
        });

    if (res.error == SaveError::None && !acceptSavedSnapshot(targetPath, res.newDiskMeta, m_contentVersion)) {
        res.error = SaveError::ExternallyModified;
        res.errorMessage = tr("保存后原件发生变化，请重新打开。");
    }
    return res;
}

bool ScintillaDocument::acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion) {
    if (!m_view) return false;
    if (m_pages) {
        // 文件头的 U+FEFF 可能是正文，沿用本次写入的 BOM 约定，不再猜测。
        auto saved = PagedFile::fromInspected(path, FileIO::queryDiskMeta(path), m_encoding.hasBom);
        if (!saved.valid() || saved.source != meta) {
            m_savingMarks.clear();
            emit pageStatus(tr("保存后原件发生变化，请重新打开。"));
            return false;
        }
        m_pages->file = std::move(saved);
    }
    if (path != m_filePath) m_markDirty = true;
    m_filePath = path;
    m_diskEncoding = savedVersion != m_contentVersion && !m_savingEncoding.isEmpty()
        ? m_savingEncoding : m_encoding.name;
    m_savingEncoding.clear();
    clearDraftIdentity();
    m_diskMeta = meta;
    if (m_pages) {
        m_pages->loaded = allBytes();
        m_pages->loadedLines=lineCount();
        m_pages->dirty = false;
        m_pages->capturedMarks=false;
        m_pages->previousMarks.clear();
        m_pages->undo.clear();
        m_pages->redo.clear();
        buildIndex();
    }
    if (savedVersion == m_contentVersion && m_markBatch) {
        // 写盘期间开始的临时替换还未推进版本，磁盘对应的仍是批次开始时的正文和标注。
        m_view->send(SCI_SETUNDOSAVEPOINT,static_cast<uptr_t>(m_markBatch->first));
        writeMarks(m_markBatch->original.spans(),false);
    } else if (savedVersion == m_contentVersion) {
        m_view->send(SCI_SETSAVEPOINT);
        writeMarks(m_marks.spans(), true);
    } else {
        writeMarks(m_savingMarks, false);
        // 旧保存点已不代表磁盘内容，撤销回原保存点也不能伪装成已保存。
        m_view->send(SCI_SETUNDOSAVEPOINT, static_cast<uptr_t>(-1));
    }
    m_savingMarks.clear();
    emit stateChanged();
    return true;
}

void ScintillaDocument::loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) {
    if (!m_view) return;
    emit beforeContentMutated();
    m_batchEditing = true;

    m_encoding.name = QStringLiteral("UTF-8");
    m_encoding.hasBom = entry.hasBom;
    m_encoding.eol = entry.eol;
    m_languageSelection = languageFromKey(entry.language);
    m_detectedLanguage = TextLanguage::PlainText;
    m_detectionVersion = 0;

    resetBackingDocument(utf8.size() + 64);
    m_view->send(SCI_SETREADONLY, 0);
    m_view->send(SCI_SETUNDOCOLLECTION, 0);
    if (!utf8.isEmpty()) {
        m_view->send(SCI_APPENDTEXT, static_cast<uptr_t>(utf8.size()), reinterpret_cast<sptr_t>(utf8.constData()));
    }

    refreshLongLineMode();
    applyEolModeToView(entry.eol);
    m_view->send(SCI_EMPTYUNDOBUFFER);
    m_view->send(SCI_SETUNDOCOLLECTION, 1);
    m_view->send(SCI_SETSAVEPOINT);

    m_filePath.clear();
    m_untitledName = entry.title.isEmpty() ? QStringLiteral("无标题 1") : entry.title;
    m_draftId = entry.draftId;
    m_diskMeta = FileDiskMeta{};
    ++m_contentVersion;
    m_lastSavedDraftVersion = m_contentVersion;

    const int64_t total = byteLength();
    const int64_t selStart = std::clamp<int64_t>(entry.selStartByte, 0, total);
    const int64_t selEnd = std::clamp<int64_t>(entry.selEndByte, selStart, total);
    if (selEnd > selStart) {
        // 草稿按字节位置升序保存选区，光标所在的一端决定选区方向。
        const bool reversed = entry.caretByte == selStart;
        m_view->send(SCI_SETSEL, static_cast<uptr_t>(reversed ? selEnd : selStart),
                     static_cast<sptr_t>(reversed ? selStart : selEnd));
    } else {
        const int64_t caret = std::clamp<int64_t>(entry.caretByte, 0, total);
        m_view->send(SCI_GOTOPOS, static_cast<uptr_t>(caret));
    }
    m_view->send(SCI_SCROLLCARET);

    // 先恢复标注，再允许编辑，确保第一次输入就能同步调整旧标注的字节范围。
    loadMarks();
    m_batchEditing = false;
    emit languageChanged();
    emit stateChanged();
    emit selectionChanged();
}

bool ScintillaDocument::restoreEdits(intptr_t docPointer, const EncodingInfo& encoding) {
    if (!docPointer || !m_primaryView || m_pages || isReadOnly() || isModified()) return false;
    emit beforeContentMutated();
    m_batchEditing = true;
    m_view = m_primaryView;
    m_encoding = encoding;
    const auto previousWrap = m_view->send(SCI_GETWRAPMODE);
    if (previousWrap != SC_WRAP_NONE) m_view->send(SCI_SETWRAPMODE, SC_WRAP_NONE);
    m_view->send(SCI_SETDOCPOINTER, 0, docPointer);
    m_view->send(SCI_SETCODEPAGE, SC_CP_UTF8);
    m_view->send(SCI_SETUNDOCOLLECTION, 1);
    m_marks.reset();
    m_lastFontSpans.clear();
    m_markFonts = false;
    m_marksRendered = false;
    m_formats.clear();
    refreshLongLineMode();
    if (!m_longLineMode && previousWrap != SC_WRAP_NONE) m_view->send(SCI_SETWRAPMODE, previousWrap);
    emit backingDocumentReset();
    applyEolModeToView(encoding.eol);
    // 恢复后没有旧撤销栈，不能将空正文或仅编码变更误认为磁盘保存点。
    m_view->send(SCI_SETUNDOSAVEPOINT, static_cast<uptr_t>(-1));
    ++m_contentVersion;
    m_batchEditing = false;
    scheduleLanguageDetection();
    emit stateChanged();
    emit selectionChanged();
    return true;
}

void ScintillaDocument::setInitialContent(const QByteArray& utf8, bool markClean) {
    if (!m_view) return;
    resetVisibleText(utf8, markClean);
    ++m_contentVersion;
    emit stateChanged();
    emit selectionChanged();
}

void ScintillaDocument::resetVisibleText(const QByteArray& utf8, bool markClean) {
    emit beforeContentMutated();
    const bool keepMarkHistory = m_pages && !m_view->send(SCI_GETMODIFY) && undoStep() == 0;
    m_batchEditing = true;
    m_view->send(SCI_SETUNDOCOLLECTION, 0);
    m_resettingText=true;
    m_view->send(SCI_CLEARALL);
    m_view->send(SCI_EMPTYUNDOBUFFER);
    m_view->send(SCI_SETSAVEPOINT);

    if (markClean) {
        if (!utf8.isEmpty()) {
            m_view->send(SCI_ALLOCATE, static_cast<uptr_t>(utf8.size() + 16));
            m_view->send(SCI_APPENDTEXT, static_cast<uptr_t>(utf8.size()), reinterpret_cast<sptr_t>(utf8.constData()));
        }
        m_view->send(SCI_EMPTYUNDOBUFFER);
        m_view->send(SCI_SETUNDOCOLLECTION, 1);
        m_view->send(SCI_SETSAVEPOINT);
    } else {
        m_view->send(SCI_SETUNDOCOLLECTION, 1);
        if (!utf8.isEmpty()) {
            m_view->send(SCI_ALLOCATE, static_cast<uptr_t>(utf8.size() + 16));
            m_view->send(SCI_APPENDTEXT, static_cast<uptr_t>(utf8.size()), reinterpret_cast<sptr_t>(utf8.constData()));
        }
    }

    m_resettingText=false;
    if (m_pages) {
        if (!keepMarkHistory) m_marks.resetHistory();
    } else {
        m_marks.reset();
        m_markDirty=false;
    }
    renderMarks();
    refreshLongLineMode();
    m_view->send(SCI_GOTOPOS, 0);
    m_batchEditing = false;
}

void ScintillaDocument::refreshDiskMeta() {
    if (!m_filePath.isEmpty()) {
        m_diskMeta = FileIO::queryDiskMeta(m_filePath);
    }
}

bool ScintillaDocument::hasExternalModification() const {
    if (m_filePath.isEmpty() || !m_diskMeta.exists) return false;
    return FileIO::queryDiskMeta(m_filePath) != m_diskMeta;
}

} // namespace litetext
