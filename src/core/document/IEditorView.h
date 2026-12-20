#pragma once

#include "FileMetadata.h"
#include "IDocument.h"
#include "ISearchableDocument.h"

#include <QByteArray>
#include <QString>
#include <cstdint>

namespace litetext {

struct AppSettings;
struct DraftEntry;

// Widget-agnostic editor view abstraction so controllers, FindReplaceBar, and AI modules
// never depend on Scintilla or concrete QWidget subclasses (enables Phase 2 Split View,
// Phase 3 CSV Table View, and Phase 4 Large-File Fast View).
class IEditorView {
public:
    virtual ~IEditorView() = default;

    virtual IDocument* document() const = 0;
    virtual ISearchableDocument* searchableDocument() const = 0;

    // Document lifecycle & disk sync
    virtual void setUntitledName(const QString& name) = 0;
    virtual PreflightResult loadFromFile(const QString& path, const FileLimits& limits = FileLimits{}) = 0;
    // 同步底层入口；界面命令通过 DocumentManager 异步保存。
    virtual SaveResult saveToFile(const QString& targetPath, bool checkExternalModification) = 0;
    virtual void acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion) = 0;
    virtual void loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) = 0;
    virtual void setInitialContent(const QByteArray& utf8, bool markClean) = 0;
    virtual void setDefaultEolStyle(EolStyle eol) = 0;
    virtual void setReadOnlyMode(bool readOnly) = 0;
    virtual const FileDiskMeta& diskMeta() const = 0;
    virtual void refreshDiskMeta() = 0;
    virtual bool hasExternalModification() const = 0;

    // Draft identity tracking (for unnamed documents)
    virtual const QString& draftId() const = 0;
    virtual void setDraftId(const QString& id) = 0;
    virtual uint64_t lastSavedDraftVersion() const = 0;
    virtual void markDraftPersisted(uint64_t version) = 0;
    virtual bool isDraftSynced() const = 0;
    virtual void clearDraftIdentity() = 0;

    // Editing & view state
    virtual void focusEditor() = 0;
    virtual void cut() = 0;
    virtual void copy() = 0;
    virtual void paste() = 0;
    virtual void selectAll() = 0;
    virtual void setByteSelection(int64_t startByte, int64_t endByte) = 0;
    virtual void insertUtf8AtCaret(const QByteArray& utf8Text) = 0;
    virtual bool wordWrap() const = 0;
    virtual void setWordWrap(bool enabled) = 0;
    virtual void applyEditorPreferences(const AppSettings& settings) = 0;
    virtual void setSearchHighlights(const QString& query, const SearchOptions& options) = 0;
    virtual void setCurrentSearchMatch(int64_t startByte, int64_t endByte) = 0;

    // Inline ghost completion & IME
    virtual void setGhostSuggestion(const QString& text, uint64_t expectedVersion, int64_t expectedCaret) = 0;
    virtual void clearGhostSuggestion() = 0;
    virtual bool hasGhostSuggestion() const = 0;
    virtual QString ghostSuggestion() const = 0;
    virtual bool acceptGhostSuggestion() = 0;
    virtual bool isImeComposing() const = 0;
};

} // namespace litetext
