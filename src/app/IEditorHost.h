#pragma once

#include "core/document/IEditorView.h"

#include <QString>

namespace litetext {

// Abstract tab/view container contract implemented by MainWindow (or mock host in unit tests).
class IEditorHost {
public:
    virtual ~IEditorHost() = default;

    virtual IEditorView* createEditorView() = 0;
    virtual int addViewTab(IEditorView* view, const QString& label) = 0;
    virtual bool closeTab(int index, bool interactive) = 0;
    virtual void removeAndDestroyTab(int index) = 0;
    virtual int tabCount() const = 0;
    virtual int currentTabIndex() const = 0;
    virtual void setCurrentTabIndex(int index) = 0;
    virtual IEditorView* viewAt(int index) const = 0;
    virtual IEditorView* currentView() const = 0;
    virtual bool isTabPinned(int) const { return false; }
    virtual int indexOfView(const IEditorView* view) const = 0;
    virtual void setTabTitleAndTooltip(int index, const QString& title, const QString& tooltip) = 0;
};

} // namespace litetext
