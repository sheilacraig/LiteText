#include "ScintillaDocument.h"
#include "ScintillaEditBase.h"
#include "ScintillaQt.h"
#include "core/io/FileIO.h"
#include "core/text/LiteralMatcher.h"
#include "core/text/LanguageDetector.h"
#include <QFileInfo>
#include <algorithm>
#include <atomic>
#include <limits>
#include <utility>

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
    connect(&m_markTasks, &SerialTaskQueue::taskFinished, this, [this] {
        if (m_markTasks.isBusy()) return;
        if (std::exchange(m_markWritePending, false)) persistMarks();
        if (!m_markTasks.isBusy()) emit draftMarksSettled(!m_markDirty);
    });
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
    // 正文已持久化时，已提交的独立标注快照在视图销毁后仍然有效。
    if (!isDraftSynced()) m_markWriteGen->fetch_add(1, std::memory_order_acq_rel);
    if (m_metricsCancel) m_metricsCancel->store(true, std::memory_order_relaxed);
}

void ScintillaDocument::attachPrimaryView(ScintillaEditBase* view) {
    m_primaryView = view;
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

void ScintillaDocument::setActiveView(ScintillaEditBase* view) {
    // 两个视图共享正文和撤销记录，但各有自己的选区、光标和滚动位置。
    if (view && view->send(SCI_GETDOCPOINTER) == nativeDocPointer()) m_view = view;
}

void ScintillaDocument::detachView(ScintillaEditBase* view) {
    if (m_primaryView == view) {
        persistMarks(/*detaching=*/true);
        m_primaryView.clear();
        m_view.clear();
    } else if (m_view == view) {
        m_view = m_primaryView;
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
    emit pageLineOffsetChanged();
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
    m_view = m_primaryView;
    if (!m_view) return;
    const uptr_t allocBytes = static_cast<uptr_t>(std::max<int64_t>(0, preallocateBytes));
    const sptr_t docPtr = m_view->send(SCI_CREATEDOCUMENT, allocBytes, documentOptionsFor(preallocateBytes));
    if (docPtr != 0) {
        m_formats.clear();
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

bool ScintillaDocument::isImeComposing() const {
    if (m_replacing || !m_view) return false;
    auto* native=static_cast<Scintilla::Internal::Document*>(
        reinterpret_cast<Scintilla::IDocumentEditable*>(nativeDocPointer()));
    return m_processingImeEvent || (native && native->TentativeActive());
}

bool ScintillaDocument::hasSingleLinearSelection() const {
    if (!m_view) return false;
    return m_view->send(SCI_GETSELECTIONS) == 1 && m_view->send(SCI_SELECTIONISRECTANGLE) == 0;
}

void ScintillaDocument::setReadOnlyMode(bool readOnly) {
    if (m_replacing || (m_pages && m_pages->saving)) return;
    if (!m_view) return;
    if (readOnly && isImeComposing()) {
        emit pageStatus(tr("请先完成输入法组词，再切换只读模式。"));
        return;
    }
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
        return QByteArray(ptr, static_cast<qsizetype>(clampedLen));
    }

    QByteArray buf(static_cast<qsizetype>(clampedLen), Qt::Uninitialized);
    Sci_TextRangeFull tr{};
    tr.chrg.cpMin = static_cast<Sci_Position>(startByte);
    tr.chrg.cpMax = static_cast<Sci_Position>(startByte + clampedLen);
    tr.lpstrText = buf.data();
    if (m_view->send(SCI_GETTEXTRANGEFULL, 0, reinterpret_cast<sptr_t>(&tr)) != clampedLen) return {};
    return buf;
}

QByteArray ScintillaDocument::lineBytes(int64_t lineIndex) const {
    return boundedLineBytes(lineIndex, byteLength()).value_or(QByteArray{});
}

std::optional<QByteArray> ScintillaDocument::boundedLineBytes(int64_t lineIndex, int64_t maxBytes) const {
    if (!m_view) return {};
    const int64_t totalLines = lineCount();
    if (lineIndex < 0 || lineIndex >= totalLines) return {};
    const int64_t lineStart = static_cast<int64_t>(m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(lineIndex)));
    const int64_t lineEnd = static_cast<int64_t>(m_view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(lineIndex)));
    if (lineStart < 0 || lineEnd < lineStart || lineEnd - lineStart > maxBytes) return std::nullopt;
    auto result = readRange(lineStart, lineEnd - lineStart);
    if (result.size() != lineEnd - lineStart) return std::nullopt;
    return result;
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
            if (copy.size() != chunkLen || !writeChunk(copy.constData(), static_cast<int>(copy.size()))) return false;
        }
        pos += chunkLen;
    }
    return true;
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
    if (m_replacing) return false;
    if (m_marks.canStep(undoStep(),false)) return true;
    if (isReadOnly()) return false;
    return (m_pages && !m_pages->undo.isEmpty()) || (m_view && m_view->send(SCI_CANUNDO) != 0);
}

bool ScintillaDocument::canRedo() const {
    if (m_replacing) return false;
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
    // 在光标处使用空目标区间，保留已有选区的内容，并显式传递字节数。
    m_view->send(SCI_SETTARGETRANGE, static_cast<uptr_t>(caretPos), static_cast<sptr_t>(caretPos));
    const auto written = m_view->send(SCI_REPLACETARGET, static_cast<uptr_t>(utf8Text.size()),
                                      reinterpret_cast<sptr_t>(utf8Text.constData()));
    if (written > 0) m_view->send(SCI_GOTOPOS, static_cast<uptr_t>(caretPos + written));
    endUndoAction();
}

void ScintillaDocument::notifyExternalTextModified(int64_t position, int64_t inserted) {
    if (m_pages) m_pages->redo.clear();
    refreshLongLineMode(position, inserted);
    ++m_contentVersion;
    emit stateChanged();
}

void ScintillaDocument::setLongLineMode(bool enabled) {
    if (m_longLineMode == enabled) return;
    m_longLineMode = enabled;
    emit longLineModeChanged();
}

void ScintillaDocument::refreshLongLineMode(int64_t position, int64_t inserted) {
    if (!m_view || m_pages) return;
    // 按阈值取样行索引：任何超过阈值的行至少命中一次，无需逐字节或逐行扫描。
    // 原来没有长行时，仅插删触及的行可能跨过阈值。批处理和退出长行模式仍核对全文。
    const bool local = position >= 0 && !m_longLineMode;
    const auto total = local ? std::min(byteLength(), position + inserted + 1) : byteLength();
    position = local ? std::max<int64_t>(0, position - 1) : 0;
    for (;;) {
        const auto line = m_view->send(SCI_LINEFROMPOSITION, static_cast<uptr_t>(position));
        const auto start = m_view->send(SCI_POSITIONFROMLINE, static_cast<uptr_t>(line));
        const auto end = m_view->send(SCI_GETLINEENDPOSITION, static_cast<uptr_t>(line));
        if (end - start > kLongLineThreshold) {
            setLongLineMode(true);
            return;
        }
        if (position == total) {
            if (!local) setLongLineMode(false);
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
