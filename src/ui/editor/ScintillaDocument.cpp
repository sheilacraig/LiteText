#include "ScintillaDocument.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include "core/text/GraphemeUtils.h"
#include "core/text/LiteralMatcher.h"
#include "core/text/LanguageDetector.h"

#include "ScintillaEditBase.h"
#include "ScintillaQt.h"

#include <QFileInfo>
#include <QElapsedTimer>
#include <algorithm>
#include <atomic>
#include <limits>

namespace litetext {

namespace {
std::atomic<uint64_t> g_nextDocId{1};
int documentOptionsFor(int64_t bytes) {
    // 普通文件使用标准索引，超过 2 GiB 时才启用宽索引。
    return bytes >= std::numeric_limits<int32_t>::max() ? SC_DOCUMENTOPTION_TEXT_LARGE : SC_DOCUMENTOPTION_DEFAULT;
}
} // namespace

ScintillaDocument::ScintillaDocument(QObject* parent)
    : QObject(parent),
      m_docId(g_nextDocId.fetch_add(1)),
      m_untitledName(QStringLiteral("无标题")) {
    initializeLiteralMatching();
    m_markTimer.setSingleShot(true);
    connect(&m_markTimer,&QTimer::timeout,this,[this] {
        if (!m_batchEditing && m_view) {
            renderMarks();
            persistMarks();
        }
    });
    m_metricsTimer.setSingleShot(true);
    connect(&m_metricsTimer, &QTimer::timeout, this, &ScintillaDocument::advanceMetricsSnapshot);
    m_languageTimer.setSingleShot(true);
    m_languageTimer.setInterval(300);
    connect(&m_languageTimer, &QTimer::timeout, this, &ScintillaDocument::detectLanguage);
    connect(this, &ScintillaDocument::stateChanged, this, &ScintillaDocument::scheduleLanguageDetection);
    m_encoding.name = QStringLiteral("UTF-8");
    m_encoding.hasBom = false;
    m_encoding.eol = EolStyle::CRLF;
    m_encoding.trailingNewline = false;
}

ScintillaDocument::~ScintillaDocument() {
    m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
    if (m_metricsCancel) m_metricsCancel->store(true, std::memory_order_relaxed);
}

void ScintillaDocument::attachPrimaryView(ScintillaEditBase* view) {
    m_view = view;
    if (m_view) {
        resetBackingDocument(0);
        connect(view, &ScintillaEditBase::notify, this, [this](Scintilla::NotificationData* n) {
            if (n->nmhdr.code!=Scintilla::Notification::Modified) return;
            const int type=int(n->modificationType);
            if ((type & (SC_MOD_INSERTTEXT|SC_MOD_DELETETEXT)) &&
                (m_pages || !m_marks.spans().isEmpty() || m_markDirty || m_marks.hasHistory()))
                trackSplice(type,n->position,n->length);
            if (!(type & SC_MOD_CONTAINER) || n->token < 1 || n->token > m_formats.size()) return;
            const auto& change = m_formats[n->token-1];
            m_encoding = int(n->modificationType) & SC_PERFORMED_UNDO ? change.first : change.second;
            applyEolModeToView(m_encoding.eol);
            ++m_contentVersion;
            emit stateChanged();
        });
    }
}

void ScintillaDocument::detachView(ScintillaEditBase* view) {
    if (m_view == view) {
        persistMarks();
        m_view.clear();
    }
}

intptr_t ScintillaDocument::nativeDocPointer() const {
    if (!m_view) return 0;
    return static_cast<intptr_t>(m_view->send(SCI_GETDOCPOINTER));
}

void ScintillaDocument::setPageLineOffset(qint64 offset) {
    if (!m_pages || !m_view) return;
    m_pages->lineOffset=offset;
    auto* native=static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    if (native) native->displayLineOffset=offset;
    m_view->viewport()->update();
}

bool ScintillaDocument::ensureStyleStorage() {
    auto* native=static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    if (!native) return false;
    try {
        native->EnableStyles();
        return true;
    } catch (const std::bad_alloc&) {
        emit pageStatus(tr("内存不足，保留纯文本显示。"));
        return false;
    }
}

std::shared_ptr<Scintilla::ILoader> ScintillaDocument::createLoader(int64_t reserve) {
    // 与 SCI_CREATELOADER 相同的独立文档。在工作线程预分配，避免大块清零占用界面线程。
    const auto options = static_cast<Scintilla::DocumentOption>(documentOptionsFor(reserve) | SC_DOCUMENTOPTION_STYLES_NONE);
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
    const sptr_t docPtr = m_view->send(SCI_CREATEDOCUMENT, allocBytes, documentOptionsFor(preallocateBytes));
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
    return (m_pages && m_pages->dirty) || (m_view && m_view->send(SCI_GETMODIFY) != 0);
}

bool ScintillaDocument::isReadOnly() const {
    return m_view && m_view->send(SCI_GETREADONLY) != 0;
}

void ScintillaDocument::setReadOnlyMode(bool readOnly) {
    if (m_replacing || (m_pages && m_pages->saving)) return;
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

SelectionRange ScintillaDocument::selectionGeometry() const {
    SelectionRange sel;
    if (!m_view) return sel;
    sel.startByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONSTART));
    sel.endByte = static_cast<int64_t>(m_view->send(SCI_GETSELECTIONEND));
    sel.caretByte = static_cast<int64_t>(m_view->send(SCI_GETCURRENTPOS));
    sel.line = static_cast<int64_t>(m_view->send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(sel.caretByte)));
    return sel;
}

SelectionRange ScintillaDocument::selection() const {
    auto sel = selectionGeometry();
    if (!m_view) return sel;
    const bool sameGeometry = sel.startByte == m_metricsCache.startByte &&
        sel.endByte == m_metricsCache.endByte && sel.caretByte == m_metricsCache.caretByte;
    if (m_metricsCacheVersion == m_contentVersion && sameGeometry) return m_metricsCache;

    constexpr int64_t syncLimit = 64 * 1024;
    const auto lineStart = static_cast<int64_t>(m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(sel.line)));
    const auto prefixBytes = std::max<int64_t>(0, sel.caretByte - lineStart);
    sel.graphemeColumn = prefixBytes <= syncLimit
        ? GraphemeUtils::countGraphemes(readRange(lineStart, prefixBytes)) : -1;
    sel.selectedGraphemes = sel.selectedBytes() <= syncLimit
        ? GraphemeUtils::countGraphemes(readRange(sel.startByte, sel.selectedBytes())) : -1;
    m_metricsCacheVersion = m_contentVersion;
    m_metricsCache = sel;

    auto* self = const_cast<ScintillaDocument*>(this);
    if (m_metricsCancel) m_metricsCancel->store(true, std::memory_order_relaxed);
    self->m_metricsWanted.reset();
    self->m_metricsTimer.stop();
    if (sel.graphemeColumn < 0 || sel.selectedGraphemes < 0) {
        auto request = std::make_shared<MetricsRequest>();
        request->version = m_contentVersion;
        request->selection = sel;
        request->lineStart = lineStart;
        self->m_metricsWanted = std::move(request);
        if (!m_metricsRunning) self->m_metricsTimer.start(0);
    }
    return sel;
}

bool ScintillaDocument::metricsAreCurrent(const MetricsRequest& request) const {
    if (!m_view || request.version != m_contentVersion) return false;
    const auto current = selectionGeometry();
    return current.startByte == request.selection.startByte && current.endByte == request.selection.endByte &&
        current.caretByte == request.selection.caretByte;
}

void ScintillaDocument::advanceMetricsSnapshot() {
    if (m_metricsRunning || !m_metricsWanted) return;
    auto request = m_metricsWanted;
    if (!metricsAreCurrent(*request)) {
        m_metricsWanted.reset();
        return;
    }
    QElapsedTimer slice;
    slice.start();
    const auto copyRange = [&](QByteArray& bytes, int64_t start, int64_t end) {
        while (start + bytes.size() < end && slice.elapsed() < 3) {
            const auto length = std::min<int64_t>(256 * 1024, end - start - bytes.size());
            const auto chunk = readRange(start + bytes.size(), length);
            if (chunk.size() != length) return false;
            bytes.append(chunk);
        }
        return true;
    };
    const auto& sel = request->selection;
    if ((sel.selectedGraphemes < 0 && !copyRange(request->selectedBytes, sel.startByte, sel.endByte)) ||
        (sel.graphemeColumn < 0 && !copyRange(request->columnBytes, request->lineStart, sel.caretByte))) {
        m_metricsWanted.reset();
        return;
    }
    if ((sel.selectedGraphemes < 0 && request->selectedBytes.size() < sel.selectedBytes()) ||
        (sel.graphemeColumn < 0 && request->columnBytes.size() < sel.caretByte - request->lineStart)) {
        m_metricsTimer.start(0);
        return;
    }
    m_metricsWanted.reset();
    m_metricsRunning = true;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_metricsCancel = cancelled;
    auto result = std::make_shared<SelectionRange>(sel);
    m_metricsTasks.submit([request, cancelled, result]() {
        if (result->selectedGraphemes < 0) result->selectedGraphemes = GraphemeUtils::countGraphemes(request->selectedBytes, *cancelled);
        if (result->graphemeColumn < 0) result->graphemeColumn = GraphemeUtils::countGraphemes(request->columnBytes, *cancelled);
    }, [this, request, cancelled, result](bool ok) {
        m_metricsRunning = false;
        if (ok && !cancelled->load(std::memory_order_relaxed) && metricsAreCurrent(*request)) {
            m_metricsCacheVersion = request->version;
            m_metricsCache = *result;
            emit selectionChanged();
        }
        if (m_metricsWanted) m_metricsTimer.start(0);
    });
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
    if (m_marks.canStep(undoStep(),false)) return true;
    if (isReadOnly()) return false;
    return (m_pages && !m_pages->undo.isEmpty()) || (m_view && m_view->send(SCI_CANUNDO) != 0);
}

bool ScintillaDocument::canRedo() const {
    if (m_marks.canStep(undoStep(),true)) return true;
    if (isReadOnly()) return false;
    return (m_pages && !m_pages->redo.isEmpty()) || (m_view && m_view->send(SCI_CANREDO) != 0);
}

void ScintillaDocument::undo() {
    if (!m_view || m_replacing) return;
    if (m_marks.canStep(undoStep(),false)) {
        m_marks.move(undoStep(),false);
        return marksEdited();
    }
    if (isReadOnly()) return;
    emit beforeContentMutated();
    if (m_pages && !m_view->send(SCI_CANUNDO)) return pageUndo(false);
    m_view->send(SCI_UNDO);
}

void ScintillaDocument::redo() {
    if (!m_view || m_replacing) return;
    if (m_marks.canStep(undoStep(),true)) {
        m_marks.move(undoStep(),true);
        return marksEdited();
    }
    if (isReadOnly()) return;
    emit beforeContentMutated();
    if (m_pages && !m_view->send(SCI_CANREDO)) return pageUndo(true);
    m_view->send(SCI_REDO);
}

PreflightResult ScintillaDocument::loadFromFile(const QString& path, const FileLimits& limits) {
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
    const auto feed = [&](const char* data, int len) { return loader->AddData(data, len) == SC_STATUS_OK; };
    const bool ok = pre.prepared ? (pre.initialUtf8.isEmpty() || feed(pre.initialUtf8.constData(), int(pre.initialUtf8.size())))
        : FileIO::streamReadPayload(path, pre.encoding.hasBom, feed, &pre.errorMessage);
    if (!ok || FileIO::queryDiskMeta(path) != pre.diskMeta) {
        pre.error = OpenError::CannotOpen;
        if (pre.errorMessage.isEmpty()) pre.errorMessage = tr("文件已变化，未替换当前文档。");
        return pre;
    }
    return attachLoadedFile(path, pre, reinterpret_cast<intptr_t>(loader->ConvertToDocument()));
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
    m_pages.reset();
    m_formats.clear();
    if (pre.paged) {
        m_pages = std::make_unique<Pages>();
        m_pages->file = std::move(source);
        m_pages->loaded = pre.initialUtf8;
        buildIndex();
    }
    setLongLineMode(pre.paged || pre.maxLineBytes > kLongLineThreshold);
    const bool wasReadOnly = isReadOnly();
    if (docPointer) {
        emit beforeContentMutated();
        m_batchEditing = true;
        m_encoding = pre.encoding;
        m_view->send(SCI_SETDOCPOINTER, 0, docPointer);
        m_view->send(SCI_SETCODEPAGE, SC_CP_UTF8);
        emit backingDocumentReset();
    }
    if (m_pages) m_pages->loadedLines=lineCount();
    m_view->send(SCI_SETENDATLASTLINE,!m_pages);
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
    }
    ++m_contentVersion;
    m_batchEditing = false;

    emit languageChanged();
    loadMarks();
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

    const auto snapshot = pagedSnapshot();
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

    if (res.error == SaveError::None) {
        acceptSavedSnapshot(targetPath, res.newDiskMeta, m_contentVersion);
    }
    return res;
}

void ScintillaDocument::acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion) {
    if (!m_view) return;
    m_filePath = path;
    clearDraftIdentity();
    m_diskMeta = meta;
    if (m_pages) {
        auto saved=PagedFile::open(path);
        if (saved.source!=meta) {
            m_savingMarks.clear();
            emit pageStatus(tr("保存后原件发生变化，请重新打开。"));
            return;
        }
        m_pages->file = std::move(saved);
        m_pages->loaded = allBytes();
        m_pages->loadedLines=lineCount();
        m_pages->dirty = false;
        m_pages->capturedMarks=false;
        m_pages->previousMarks.clear();
        m_pages->undo.clear();
        m_pages->redo.clear();
        buildIndex();
    }
    if (savedVersion == m_contentVersion) {
        m_view->send(SCI_SETSAVEPOINT);
        writeMarks(m_marks.spans(), true);
    } else {
        writeMarks(m_savingMarks, false);
        // 旧保存点已不代表磁盘内容，撤销回原保存点也不能伪装成已保存。
        m_view->send(SCI_SETUNDOSAVEPOINT, static_cast<uptr_t>(-1));
    }
    m_savingMarks.clear();
    emit stateChanged();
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
        m_view->send(SCI_SETSEL, static_cast<uptr_t>(selStart), static_cast<sptr_t>(selEnd));
    } else {
        const int64_t caret = std::clamp<int64_t>(entry.caretByte, 0, total);
        m_view->send(SCI_GOTOPOS, static_cast<uptr_t>(caret));
    }
    m_view->send(SCI_SCROLLCARET);

    m_batchEditing = false;
    emit languageChanged();
    loadMarks();
    emit stateChanged();
    emit selectionChanged();
}

void ScintillaDocument::setInitialContent(const QByteArray& utf8, bool markClean) {
    if (!m_view) return;
    emit beforeContentMutated();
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
    if (m_pages) m_marks.resetHistory();
    else {
        m_marks.reset();
        m_markDirty=false;
    }
    renderMarks();
    refreshLongLineMode();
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
    if (!m_longLineMode) refreshLongLineMode();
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
    finishTextChange(commit,scope,nullptr);
}

void ScintillaDocument::finishTextChange(bool commit, const SearchScope& scope, const EncodingInfo* format) {
    if (!m_view || !m_replacing) return;
    m_view->send(SCI_SETREADONLY, 0);
    if (m_hasReplacement) {
        if (commit && format) recordFormat(*format);
        if (commit && m_pages) m_pages->redo.clear();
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
    refreshLongLineMode();
    m_replacing = m_batchEditing = false;
    if (m_markDirty) m_markTimer.start(0);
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

    refreshLongLineMode();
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
    if (m_pages) m_pages->redo.clear();
    refreshLongLineMode();
    ++m_contentVersion;
    emit stateChanged();
}

void ScintillaDocument::setLongLineMode(bool enabled) {
    if (m_longLineMode == enabled) return;
    m_longLineMode = enabled;
    emit longLineModeChanged();
}

void ScintillaDocument::refreshLongLineMode() {
    if (!m_view || m_pages) return;
    // 按阈值取样行索引：任何超过阈值的行至少命中一次，无需逐字节或逐行扫描。
    const auto total = byteLength();
    int64_t position = 0;
    for (;;) {
        const auto line = m_view->send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(position));
        const auto start = m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line));
        const auto end = m_view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(line));
        if (end - start > kLongLineThreshold) {
            setLongLineMode(true);
            return;
        }
        if (position == total) {
            setLongLineMode(false);
            return;
        }
        position = std::min(position + kLongLineThreshold, total);
    }
}

void ScintillaDocument::setLanguage(TextLanguage language) {
    if (languageFromKey(languageKey(language)) != language) return;
    if (m_languageSelection == language) return;
    m_languageSelection = language;
    m_languageTimer.stop();
    if (language == TextLanguage::Automatic) {
        m_detectionVersion = 0;
        detectLanguage();
    }
    emit languageChanged();
}

void ScintillaDocument::scheduleLanguageDetection() {
    if (m_languageSelection != TextLanguage::Automatic) return;
    const auto name = m_filePath.isEmpty() ? m_untitledName : m_filePath;
    if (m_detectionVersion != m_contentVersion || m_detectionFileName != name) m_languageTimer.start();
}

void ScintillaDocument::detectLanguage() {
    if (!m_view || m_languageSelection != TextLanguage::Automatic) return;
    if (m_replacing || m_batchEditing) {
        m_languageTimer.start();
        return;
    }
    const auto name = m_filePath.isEmpty() ? m_untitledName : m_filePath;
    const auto length = byteLength();
    const auto sample = readRange(0, std::min<int64_t>(length, LanguageDetector::kSampleBytes));
    const auto result = LanguageDetector::detect(name, sample, length <= sample.size());
    m_detectionVersion = m_contentVersion;
    m_detectionFileName = name;
    if (m_detectedLanguage != result.language) {
        m_detectedLanguage = result.language;
        emit languageChanged();
    }
}

} // namespace litetext
