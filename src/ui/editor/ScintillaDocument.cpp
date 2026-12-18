#include "ScintillaDocument.h"
#include "core/io/FileIO.h"
#include "core/text/GraphemeUtils.h"

#include "ScintillaEditBase.h"
#include "ScintillaQt.h"

#include <QFileInfo>
#include <algorithm>
#include <atomic>

namespace litetext {

namespace {
std::atomic<uint64_t> g_nextDocId{1};
constexpr int64_t kMaxLineForPageCache = 8 * 1024;
} // namespace

ScintillaDocument::ScintillaDocument(QObject* parent)
    : QObject(parent),
      m_docId(g_nextDocId.fetch_add(1)),
      m_untitledName(QStringLiteral("无标题")) {
    m_encoding.name = QStringLiteral("UTF-8");
    m_encoding.hasBom = false;
    m_encoding.eol = EolStyle::CRLF;
    m_encoding.trailingNewline = false;
}

void ScintillaDocument::attachPrimaryView(ScintillaEditBase* view) {
    m_view = view;
    if (m_view) {
        resetBackingDocument(0);
    }
}

void ScintillaDocument::detachView(ScintillaEditBase* view) {
    if (m_view == view) {
        m_view.clear();
    }
}

intptr_t ScintillaDocument::nativeDocPointer() const {
    if (!m_view) return 0;
    return static_cast<intptr_t>(m_view->send(SCI_GETDOCPOINTER));
}

std::shared_ptr<Scintilla::ILoader> ScintillaDocument::createLoader(int64_t reserve) {
    // 与 SCI_CREATELOADER 相同的独立文档。在工作线程预分配，避免大块清零占用界面线程。
    const auto options = static_cast<Scintilla::DocumentOption>(
        SC_DOCUMENTOPTION_STYLES_NONE | SC_DOCUMENTOPTION_TEXT_LARGE);
    auto* doc = new Scintilla::Internal::Document(options);
    doc->AddRef();
    std::shared_ptr<Scintilla::ILoader> loader(doc, [](Scintilla::ILoader* ptr) { ptr->Release(); });
    doc->Allocate(reserve);
    doc->SetUndoCollection(false);
    return loader;
}

void ScintillaDocument::resetBackingDocument(int64_t preallocateBytes) {
    if (!m_view) return;
    const uptr_t allocBytes = static_cast<uptr_t>(std::max<int64_t>(0, preallocateBytes));
    const sptr_t docPtr = m_view->send(SCI_CREATEDOCUMENT, allocBytes,
                                       SC_DOCUMENTOPTION_STYLES_NONE | SC_DOCUMENTOPTION_TEXT_LARGE);
    if (docPtr != 0) {
        m_view->send(SCI_SETDOCPOINTER, 0, docPtr);
        m_view->send(SCI_RELEASEDOCUMENT, 0, docPtr); // View owns refcount = 1 cleanly
    }
    m_view->send(SCI_SETCODEPAGE, SC_CP_UTF8);
    applyEolModeToView(m_encoding.eol);
    emit backingDocumentReset();
}

void ScintillaDocument::applyEolModeToView(EolStyle eol) {
    if (!m_view) return;
    switch (eol) {
    case EolStyle::LF:    m_view->send(SCI_SETEOLMODE, SC_EOL_LF); break;
    case EolStyle::CR:    m_view->send(SCI_SETEOLMODE, SC_EOL_CR); break;
    case EolStyle::CRLF:
    case EolStyle::Mixed:
    case EolStyle::None:
    default:              m_view->send(SCI_SETEOLMODE, SC_EOL_CRLF); break;
    }
}

QString ScintillaDocument::displayName() const {
    if (!m_filePath.isEmpty()) {
        return QFileInfo(m_filePath).fileName();
    }
    return m_untitledName;
}

void ScintillaDocument::setUntitledName(const QString& name) {
    m_untitledName = name;
    emit stateChanged();
}

void ScintillaDocument::setDefaultEolStyle(EolStyle eol) {
    m_encoding.eol = eol;
    applyEolModeToView(eol);
    emit stateChanged();
}

bool ScintillaDocument::isModified() const {
    return m_view && m_view->send(SCI_GETMODIFY) != 0;
}

bool ScintillaDocument::isReadOnly() const {
    return m_view && m_view->send(SCI_GETREADONLY) != 0;
}

void ScintillaDocument::setReadOnlyMode(bool readOnly) {
    if (m_replacing) return;
    if (!m_view) return;
    m_view->send(SCI_SETREADONLY, readOnly ? 1 : 0);
    emit stateChanged();
}

int64_t ScintillaDocument::byteLength() const {
    return m_view ? static_cast<int64_t>(m_view->send(SCI_GETLENGTH)) : 0;
}

int64_t ScintillaDocument::lineCount() const {
    return m_view ? static_cast<int64_t>(m_view->send(SCI_GETLINECOUNT)) : 1;
}

QByteArray ScintillaDocument::readRange(int64_t startByte, int64_t lengthBytes) const {
    if (!m_view) return {};
    const int64_t total = byteLength();
    if (startByte < 0) startByte = 0;
    if (startByte >= total || lengthBytes <= 0) return {};
    const int64_t clampedLen = std::min<int64_t>(lengthBytes, total - startByte);

    const char* ptr = reinterpret_cast<const char*>(
        m_view->send(SCI_GETRANGEPOINTER, static_cast<uptr_t>(startByte), static_cast<sptr_t>(clampedLen)));
    if (ptr) {
        return QByteArray(ptr, static_cast<int>(clampedLen));
    }

    QByteArray buf(static_cast<int>(clampedLen), Qt::Uninitialized);
    Sci_TextRangeFull tr{};
    tr.chrg.cpMin = static_cast<Sci_PositionCR>(startByte);
    tr.chrg.cpMax = static_cast<Sci_PositionCR>(startByte + clampedLen);
    tr.lpstrText = buf.data();
    m_view->send(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<sptr_t>(&tr));
    return buf;
}

QByteArray ScintillaDocument::lineBytes(int64_t lineIndex) const {
    if (!m_view) return {};
    const int64_t totalLines = lineCount();
    if (lineIndex < 0 || lineIndex >= totalLines) return {};
    const int64_t lineStart = static_cast<int64_t>(m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(lineIndex)));
    const int64_t lineEnd = static_cast<int64_t>(m_view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(lineIndex)));
    if (lineEnd <= lineStart) return {};
    return readRange(lineStart, lineEnd - lineStart);
}

bool ScintillaDocument::streamAllBytes(const std::function<bool(const char* data, int len)>& writeChunk) const {
    if (!m_view) return false;
    const int64_t totalLen = byteLength();
    int64_t pos = 0;
    while (pos < totalLen) {
        const int chunkLen = static_cast<int>(std::min<int64_t>(FileIO::kStreamChunkSize, totalLen - pos));
        const char* ptr = reinterpret_cast<const char*>(
            m_view->send(SCI_GETRANGEPOINTER, static_cast<uptr_t>(pos), static_cast<sptr_t>(chunkLen)));
        if (ptr) {
            if (!writeChunk(ptr, chunkLen)) return false;
        } else {
            const QByteArray copy = readRange(pos, chunkLen);
            if (!writeChunk(copy.constData(), static_cast<int>(copy.size()))) return false;
        }
        pos += chunkLen;
    }
    return true;
}

SelectionRange ScintillaDocument::selection() const {
    SelectionRange sel;
    if (!m_view) return sel;

    sel.startByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    sel.endByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
    sel.caretByte = static_cast<int64_t>(m_view->send(SCI_GETCURRENTPOS));
    sel.line = static_cast<int64_t>(m_view->send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(sel.caretByte)));

    const int64_t lineStart = static_cast<int64_t>(m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(sel.line)));
    const int64_t byteOffsetInLine = std::max<int64_t>(0, sel.caretByte - lineStart);
    if (byteOffsetInLine > 0) {
        const QByteArray prefix = readRange(lineStart, byteOffsetInLine);
        sel.graphemeColumn = GraphemeUtils::utf8OffsetToGraphemeColumn(prefix, prefix.size());
    }

    if (sel.endByte > sel.startByte) {
        const int64_t selBytes = sel.endByte - sel.startByte;
        if (selBytes <= 2 * 1024 * 1024) {
            sel.selectedGraphemes = GraphemeUtils::countGraphemes(readRange(sel.startByte, selBytes));
        } else {
            sel.selectedGraphemes = selBytes;
        }
    }
    return sel;
}

bool ScintillaDocument::replaceRange(int64_t startByte,
                                     int64_t endByte,
                                     const QByteArray& utf8Text,
                                     uint64_t expectedVersion) {
    if (!m_view || isReadOnly()) return false;
    if (expectedVersion != m_contentVersion) return false;
    const int64_t total = byteLength();
    if (startByte < 0 || endByte < startByte || endByte > total) return false;

    emit beforeContentMutated();
    beginUndoAction();
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(startByte));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(endByte));
    m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(utf8Text.size()),
                 reinterpret_cast<sptr_t>(utf8Text.constData()));
    m_view->send(SCI_SETSEL, static_cast<uptr_t>(startByte),
                 static_cast<sptr_t>(startByte + utf8Text.size()));
    endUndoAction();
    return true;
}

void ScintillaDocument::beginUndoAction() {
    if (m_view) m_view->send(SCI_BEGINUNDOACTION);
}

void ScintillaDocument::endUndoAction() {
    if (m_view) m_view->send(SCI_ENDUNDOACTION);
}

bool ScintillaDocument::canUndo() const {
    return m_view && m_view->send(SCI_CANUNDO) != 0;
}

bool ScintillaDocument::canRedo() const {
    return m_view && m_view->send(SCI_CANREDO) != 0;
}

void ScintillaDocument::undo() {
    if (!m_view || m_replacing) return;
    emit beforeContentMutated();
    m_view->send(SCI_UNDO);
}

void ScintillaDocument::redo() {
    if (!m_view || m_replacing) return;
    emit beforeContentMutated();
    m_view->send(SCI_REDO);
}

PreflightResult ScintillaDocument::loadFromFile(const QString& path, const FileLimits& limits) {
    PreflightResult pre = FileIO::preflightCheck(path, limits);
    if (pre.error != OpenError::None || !m_view) {
        return pre;
    }

    emit beforeContentMutated();
    m_batchEditing = true;
    const bool wasReadOnly = isReadOnly();

    m_encoding = pre.encoding;
    resetBackingDocument(pre.payloadBytes + 64);
    m_view->send(SCI_SETREADONLY, 0);
    m_view->send(SCI_SETUNDOCOLLECTION, 0);

    QString streamErr;
    const bool ok = FileIO::streamReadPayload(
        path,
        pre.encoding.hasBom,
        [this](const char* chunkData, int len) -> bool {
            m_view->send(SCI_APPENDTEXT, static_cast<uptr_t>(len), reinterpret_cast<sptr_t>(chunkData));
            return true;
        },
        &streamErr);

    if (!ok) {
        m_view->send(SCI_CLEARALL);
        m_view->send(SCI_SETUNDOCOLLECTION, 1);
        m_view->send(SCI_SETREADONLY, wasReadOnly ? 1 : 0);
        m_batchEditing = false;
        pre.error = OpenError::CannotOpen;
        pre.errorMessage = QStringLiteral("流式读取文件失败：%1").arg(streamErr);
        return pre;
    }

    m_view->send(SCI_SETREADONLY, wasReadOnly ? 1 : 0);
    return attachLoadedFile(path, pre, 0);
}

PreflightResult ScintillaDocument::attachLoadedFile(const QString& path, const PreflightResult& pre,
                                                   intptr_t docPointer) {
    if (pre.error != OpenError::None || !m_view) return pre;
    const bool wasReadOnly = isReadOnly();
    if (docPointer) {
        emit beforeContentMutated();
        m_batchEditing = true;
        m_encoding = pre.encoding;
        m_view->send(SCI_SETDOCPOINTER, 0, docPointer);
        m_view->send(SCI_SETCODEPAGE, SC_CP_UTF8);
        emit backingDocumentReset();
    }
    // 普通文件复用一屏的行布局，包含长行时只缓存光标行，避免按整屏保留长行缓冲区。
    m_view->send(SCI_SETLAYOUTCACHE, pre.maxLineBytes <= kMaxLineForPageCache ? SC_CACHE_PAGE : SC_CACHE_CARET);
    applyEolModeToView(pre.encoding.eol);
    m_view->send(SCI_EMPTYUNDOBUFFER);
    m_view->send(SCI_SETUNDOCOLLECTION, 1);
    m_view->send(SCI_SETSAVEPOINT);
    m_view->send(SCI_GOTOPOS, 0);
    m_view->send(SCI_SETREADONLY, wasReadOnly ? 1 : 0);

    m_filePath = path;
    clearDraftIdentity();
    m_diskMeta = pre.diskMeta;
    ++m_contentVersion;
    m_batchEditing = false;

    emit stateChanged();
    emit selectionChanged();
    return pre;
}

SaveResult ScintillaDocument::saveToFile(const QString& targetPath, bool checkExternalModification) {
    if (m_replacing) {
        SaveResult r;
        r.error = SaveError::WriteFailed;
        r.errorMessage = QStringLiteral("正在应用替换，请等待完成或取消后再保存。");
        return r;
    }
    if (!m_view) {
        SaveResult r;
        r.error = SaveError::WriteFailed;
        r.errorMessage = QStringLiteral("文档未绑定视图。");
        return r;
    }

    const FileDiskMeta* expectedMeta =
        (checkExternalModification && !m_filePath.isEmpty() &&
         FileIO::canonicalPathKey(targetPath) == FileIO::canonicalPathKey(m_filePath))
            ? &m_diskMeta
            : nullptr;

    SaveResult res = FileIO::atomicSave(
        targetPath,
        m_encoding.hasBom,
        expectedMeta,
        [this](const std::function<bool(const char*, int)>& writeChunk) -> bool {
            return streamAllBytes(writeChunk);
        });

    if (res.error == SaveError::None) {
        m_filePath = targetPath;
        clearDraftIdentity();
        m_diskMeta = res.newDiskMeta;
        m_view->send(SCI_SETSAVEPOINT);
        emit stateChanged();
    }
    return res;
}

void ScintillaDocument::loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) {
    if (!m_view) return;
    emit beforeContentMutated();
    m_batchEditing = true;

    m_encoding.name = QStringLiteral("UTF-8");
    m_encoding.hasBom = entry.hasBom;
    m_encoding.eol = entry.eol;

    resetBackingDocument(utf8.size() + 64);
    m_view->send(SCI_SETREADONLY, 0);
    m_view->send(SCI_SETUNDOCOLLECTION, 0);
    if (!utf8.isEmpty()) {
        m_view->send(SCI_APPENDTEXT, static_cast<uptr_t>(utf8.size()), reinterpret_cast<sptr_t>(utf8.constData()));
    }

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
        m_view->send(SCI_SETSEL, static_cast<uptr_t>(selStart), static_cast<sptr_t>(selEnd));
    } else {
        const int64_t caret = std::clamp<int64_t>(entry.caretByte, 0, total);
        m_view->send(SCI_GOTOPOS, static_cast<uptr_t>(caret));
    }
    m_view->send(SCI_SCROLLCARET);

    m_batchEditing = false;
    emit stateChanged();
    emit selectionChanged();
}

void ScintillaDocument::setInitialContent(const QByteArray& utf8, bool markClean) {
    if (!m_view) return;
    emit beforeContentMutated();
    m_batchEditing = true;
    m_view->send(SCI_SETUNDOCOLLECTION, 0);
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

    m_view->send(SCI_GOTOPOS, 0);
    ++m_contentVersion;
    m_batchEditing = false;

    emit stateChanged();
    emit selectionChanged();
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

bool ScintillaDocument::resolveSearchRange(const SearchScope& scope, int64_t& outStart, int64_t& outEnd) const {
    const int64_t totalLen = byteLength();
    outStart = 0;
    outEnd = totalLen;
    if (scope.selectionOnly) {
        outStart = (scope.startByte >= 0) ? scope.startByte : static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
        outEnd = (scope.endByte >= 0) ? scope.endByte : static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
        outStart = std::clamp<int64_t>(outStart, 0, totalLen);
        outEnd = std::clamp<int64_t>(outEnd, outStart, totalLen);
    }
    return outEnd > outStart;
}

FindResult ScintillaDocument::countMatches(const QString& query, const SearchOptions& options) const {
    FindResult res;
    if (!m_view || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;

    const QByteArray needle = query.toUtf8();
    const int64_t curSelStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t curSelEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));

    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);
    int64_t pos = rangeStart;
    while (pos < rangeEnd) {
        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(pos));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(rangeEnd));
        const int64_t hit = static_cast<int64_t>(
            m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                         reinterpret_cast<sptr_t>(needle.constData())));
        if (hit < 0) break;
        const int64_t hitEnd = static_cast<int64_t>(m_view->send(SCI_GETTARGETEND));
        ++res.totalMatches;
        if (!res.found) {
            res.found = true;
            res.matchStart = hit;
            res.matchEnd = hitEnd;
        }
        if (hit == curSelStart && hitEnd == curSelEnd) {
            res.currentIndex = res.totalMatches;
        }
        pos = std::max(hitEnd, hit + 1);
    }
    return res;
}

FindResult ScintillaDocument::findNext(const QString& query, bool forward, const SearchOptions& options) {
    FindResult res;
    if (!m_view || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;

    const QByteArray needle = query.toUtf8();
    const int64_t selStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t selEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));

    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);

    auto searchIn = [&](int64_t s, int64_t e) -> int64_t {
        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(s));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(e));
        return static_cast<int64_t>(
            m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                         reinterpret_cast<sptr_t>(needle.constData())));
    };

    int64_t hit = -1;
    if (forward) {
        const int64_t startFrom = (selEnd >= rangeStart && selEnd <= rangeEnd) ? selEnd : rangeStart;
        hit = searchIn(startFrom, rangeEnd);
        if (hit < 0 && startFrom > rangeStart) {
            hit = searchIn(rangeStart, rangeEnd);
        }
    } else {
        const int64_t startFrom = (selStart >= rangeStart && selStart <= rangeEnd) ? selStart : rangeEnd;
        hit = searchIn(startFrom, rangeStart);
        if (hit < 0 && startFrom < rangeEnd) {
            hit = searchIn(rangeEnd, rangeStart);
        }
    }

    if (hit >= 0) {
        const int64_t hitEnd = static_cast<int64_t>(m_view->send(SCI_GETTARGETEND));
        res.found = true;
        res.matchStart = hit;
        res.matchEnd = hitEnd;
        m_view->send(SCI_SETSEL, static_cast<uptr_t>(hit), static_cast<sptr_t>(hitEnd));
        m_view->send(SCI_SCROLLCARET);
    }
    return res;
}

ReplaceOneResult ScintillaDocument::replaceCurrentSelection(const QString& query,
                                                            const QString& replacement,
                                                            const SearchOptions& options) {
    ReplaceOneResult res;
    if (!m_view || isReadOnly() || query.isEmpty()) return res;

    const int64_t selStart = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    const int64_t selEnd = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
    if (selEnd <= selStart) return res;

    // Enforce locked selection-only boundary so moving caret outside scope can NEVER replace outside text!
    if (options.scope.selectionOnly) {
        int64_t rangeStart = 0;
        int64_t rangeEnd = 0;
        if (!resolveSearchRange(options.scope, rangeStart, rangeEnd)) return res;
        if (selStart < rangeStart || selEnd > rangeEnd) return res;
    }

    // Match via Scintilla's own Unicode case-folding engine so K (3 bytes) matches k (1 byte) identically to findNext!
    const QByteArray needle = query.toUtf8();
    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(selStart));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(selEnd));
    const int64_t hit = static_cast<int64_t>(
        m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                     reinterpret_cast<sptr_t>(needle.constData())));
    const int64_t hitEnd = (hit >= 0) ? static_cast<int64_t>(m_view->send(SCI_GETTARGETEND)) : -1;
    if (hit != selStart || hitEnd != selEnd) {
        return res;
    }

    const QByteArray replUtf8 = replacement.toUtf8();
    emit beforeContentMutated();
    beginUndoAction();
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(selStart));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(selEnd));
    m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(replUtf8.size()),
                 reinterpret_cast<sptr_t>(replUtf8.constData()));
    m_view->send(SCI_SETSEL, static_cast<uptr_t>(selStart),
                 static_cast<sptr_t>(selStart + replUtf8.size()));
    endUndoAction();

    res.replaced = true;
    res.matchedBytes = selEnd - selStart;
    res.insertedBytes = replUtf8.size();
    return res;
}

bool ScintillaDocument::beginReplacement(uint64_t expectedVersion) {
    if (!m_view || m_batchEditing || isReadOnly() || m_contentVersion != expectedVersion) return false;
    // 与输入法共用 Scintilla 的临时编辑机制，不能嵌套尚未结束的组词。
    auto* native = static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    if (!native || native->TentativeActive()) return false;
    emit beforeContentMutated();
    m_replacing = m_batchEditing = true;
    m_hasReplacement = false;
    m_previousAnchor = m_view->send(SCI_GETANCHOR);
    m_previousCaret = m_view->send(SCI_GETCURRENTPOS);
    m_view->send(SCI_SETREADONLY, 1);
    return true;
}

bool ScintillaDocument::applyReplacementBlock(int64_t start, int64_t end, const QByteArray& text) {
    if (!m_replacing || !m_view || start < 0 || start >= end || end > byteLength()) return false;
    if (!m_hasReplacement) {
        // 到首次写入才开始临时编辑，避免零写入取消时截断已有的重做记录。
        auto* native = static_cast<Scintilla::Internal::Document*>(
            reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
        if (!native || native->TentativeActive()) return false;
        native->TentativeStart();
        beginUndoAction();
    }
    m_view->send(SCI_SETREADONLY, 0);
    m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(start));
    m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(end));
    const auto size = m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(text.size()),
                                   reinterpret_cast<sptr_t>(text.constData()));
    m_view->send(SCI_SETREADONLY, 1);
    m_hasReplacement = true;
    return size == text.size();
}

bool ScintillaDocument::rollbackReplacementSlice() {
    if (!m_replacing || !m_hasReplacement || !m_view) return true;
    auto* native = static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    const int first = native->UndoTentative();
    const int current = native->UndoCurrent();
    // 每块通常包含一次删除和一次插入。最后一小段交给 finishReplacement 统一恢复选区。
    constexpr int actionsPerSlice = 8;
    if (first < 0 || current - first <= actionsPerSlice) return true;
    m_view->send(SCI_SETREADONLY, 0);
    native->SetUndoTentative(current - actionsPerSlice);
    native->TentativeUndo();
    // 每个时间片结束前恢复原边界，切换标签或退出仍可直接完成剩余回滚。
    native->SetUndoTentative(first);
    m_view->send(SCI_SETREADONLY, 1);
    return false;
}

void ScintillaDocument::finishReplacement(bool commit, const SearchScope& scope) {
    if (!m_view || !m_replacing) return;
    m_view->send(SCI_SETREADONLY, 0);
    if (m_hasReplacement) {
        endUndoAction();
        auto* native = static_cast<Scintilla::Internal::Document*>(
            reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
        if (!commit) {
            // 普通撤销会把已取消的半批修改留在重做栈中。
            native->TentativeUndo();
            m_view->send(SCI_SETSEL, static_cast<uptr_t>(m_previousAnchor), m_previousCaret);
        } else {
            native->TentativeCommit();
            ++m_contentVersion;
            if (scope.selectionOnly) {
                m_view->send(SCI_SETSEL, static_cast<uptr_t>(scope.startByte), scope.endByte);
            }
        }
    }
    m_replacing = m_batchEditing = false;
    emit stateChanged();
    emit selectionChanged();
}

ReplaceAllResult ScintillaDocument::replaceAll(const QString& query, const QString& replacement,
                                               const SearchOptions& options) {
    ReplaceAllResult res;
    if (!m_view || isReadOnly() || query.isEmpty()) return res;

    int64_t rangeStart = 0;
    int64_t rangeEnd = 0;
    const bool validRange = resolveSearchRange(options.scope, rangeStart, rangeEnd);
    res.finalSelectionStart = rangeStart;
    res.finalSelectionEnd = rangeEnd;
    if (!validRange) return res;

    const QByteArray needle = query.toUtf8();
    const QByteArray repl = replacement.toUtf8();

    emit beforeContentMutated();
    m_view->send(SCI_SETSEARCHFLAGS, options.matchCase ? SCFIND_MATCHCASE : 0);

    m_batchEditing = true;
    bool undoStarted = false;
    int64_t pos = rangeStart;

    while (pos < rangeEnd) {
        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(pos));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(rangeEnd));
        const int64_t hit = static_cast<int64_t>(
            m_view->send(SCI_SEARCHINTARGET, static_cast<uptr_t>(needle.size()),
                         reinterpret_cast<sptr_t>(needle.constData())));
        if (hit < 0) break;

        const int64_t hitEnd = static_cast<int64_t>(m_view->send(SCI_GETTARGETEND));
        // Guard against any match crossing past rangeEnd
        if (hitEnd > rangeEnd) break;

        if (!undoStarted) {
            beginUndoAction();
            undoStarted = true;
        }

        const int64_t actualMatchBytes = hitEnd - hit;
        const int64_t actualDelta = static_cast<int64_t>(repl.size()) - actualMatchBytes;

        m_view->send(SCI_SETTARGETSTART, static_cast<uptr_t>(hit));
        m_view->send(SCI_SETTARGETEND, static_cast<uptr_t>(hitEnd));
        m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(repl.size()),
                     reinterpret_cast<sptr_t>(repl.constData()));

        ++res.replacedCount;
        // CRITICAL: adjust rangeEnd by actual replaced byte delta (e.g., K [3B] -> x [1B] shrinks scope by -2B!)
        rangeEnd += actualDelta;
        pos = hit + repl.size();
        if (repl.isEmpty() && actualMatchBytes == 0) ++pos;
    }

    if (undoStarted) {
        endUndoAction();
        ++m_contentVersion;
    }

    res.finalSelectionStart = rangeStart;
    res.finalSelectionEnd = rangeEnd;

    if (options.scope.selectionOnly && undoStarted) {
        m_view->send(SCI_SETSEL, static_cast<uptr_t>(rangeStart), static_cast<sptr_t>(rangeEnd));
    }

    m_batchEditing = false;
    if (undoStarted) {
        emit stateChanged();
        emit selectionChanged();
    }
    return res;
}

void ScintillaDocument::setByteSelection(int64_t startByte, int64_t endByte) {
    if (!m_view) return;
    const int64_t total = byteLength();
    startByte = std::clamp<int64_t>(startByte, 0, total);
    endByte = std::clamp<int64_t>(endByte, 0, total);
    m_view->send(SCI_SETSEL, static_cast<uptr_t>(startByte), static_cast<sptr_t>(endByte));
    m_view->send(SCI_SCROLLCARET);
    emit selectionChanged();
}

void ScintillaDocument::insertUtf8AtCaret(const QByteArray& utf8Text) {
    if (!m_view || isReadOnly() || utf8Text.isEmpty()) return;
    emit beforeContentMutated();
    const int64_t caretPos = static_cast<int64_t>(m_view->send(SCI_GETCURRENTPOS));
    beginUndoAction();
    // Insert strictly at caret position WITHOUT destroying any existing selection!
    m_view->send(SCI_INSERTTEXT, static_cast<uptr_t>(caretPos), reinterpret_cast<sptr_t>(utf8Text.constData()));
    m_view->send(SCI_GOTOPOS, static_cast<uptr_t>(caretPos + utf8Text.size()));
    endUndoAction();
}

void ScintillaDocument::notifyExternalTextModified() {
    ++m_contentVersion;
    emit stateChanged();
}

} // namespace litetext
