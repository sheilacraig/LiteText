#pragma once

#include "IDocument.h"
#include "IDraftTrackable.h"
#include "IFileEditor.h"
#include "IInlineCompletionView.h"
#include "ISearchableDocument.h"

namespace litetext {

struct AppSettings;

// 主窗口组合各项能力，具体控制器可只依赖所需的接口。
class IEditorView : public IFileEditor, public IDraftTrackable, public IInlineCompletionView {
public:
    ~IEditorView() override = default;
    virtual IDocument* document() const = 0;
    virtual ISearchableDocument* searchableDocument() const = 0;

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
};

} // namespace litetext
