#include "DocumentManager.h"
#include "core/io/FileIO.h"

#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>

namespace litetext {

DocumentManager::DocumentManager(IEditorHost* host,
                                 IUserInteraction* ui,
                                 QObject* parent)
    : QObject(parent),
      m_host(host),
      m_ui(ui),
      m_fileWatcher(this) {
    connect(&m_fileWatcher, &QFileSystemWatcher::fileChanged,
            this, &DocumentManager::onWatchedFileChanged);
}

IUserInteraction* DocumentManager::interaction(bool interactive) const {
    return (interactive && m_ui) ? m_ui : const_cast<NullUserInteraction*>(&m_nullUi);
}

void DocumentManager::setAppSettings(const AppSettings& settings) {
    m_appSettings = settings;
    if (!m_host) return;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* v = m_host->viewAt(i)) {
            v->applyEditorPreferences(m_appSettings);
        }
    }
}

void DocumentManager::updateUntitledCounterFromTitle(const QString& title) {
    static const QRegularExpression re(QStringLiteral("^无标题\\s+(\\d+)$"));
    const auto m = re.match(title.trimmed());
    if (m.hasMatch()) {
        const int num = m.captured(1).toInt();
        if (num >= m_untitledCounter) {
            m_untitledCounter = num + 1;
        }
    }
}

IEditorView* DocumentManager::findViewByDocId(uint64_t docId) const {
    if (!m_host) return nullptr;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* v = m_host->viewAt(i); v && v->document() && v->document()->docId() == docId) {
            return v;
        }
    }
    return nullptr;
}

IEditorView* DocumentManager::createNewTab(const QString& title,
                                           const QByteArray& initialUtf8,
                                           bool markClean) {
    if (!m_host) return nullptr;
    IEditorView* view = m_host->createEditorView();
    view->applyEditorPreferences(m_appSettings);
    view->setDefaultEolStyle(m_appSettings.defaultNewFileEol);
    view->setWordWrap(m_appSettings.defaultWordWrap);

    if (!title.isEmpty()) {
        view->setUntitledName(title);
    } else {
        view->setUntitledName(QStringLiteral("无标题 %1").arg(m_untitledCounter++));
    }
    if (!initialUtf8.isEmpty()) {
        view->setInitialContent(initialUtf8, markClean);
    }

    const int idx = m_host->addViewTab(view, view->document()->displayName());
    m_host->setCurrentTabIndex(idx);
    emit uiSyncRequested();
    view->focusEditor();
    return view;
}

IEditorView* DocumentManager::activateIfOpen(const QString& path) {
    if (!m_host || path.isEmpty()) return nullptr;
    const QString key = FileIO::canonicalPathKey(path);
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* v = m_host->viewAt(i); v && v->document()) {
            const QString fp = v->document()->filePath();
            if (!fp.isEmpty() && FileIO::canonicalPathKey(fp) == key) {
                m_host->setCurrentTabIndex(i);
                v->focusEditor();
                return v;
            }
        }
    }

    return nullptr;
}

IEditorView* DocumentManager::openFile(const QString& path,
                                       bool interactive,
                                       const FileLimits& limits,
                                       const PreparedLoad& prepared) {
    if (!m_host || path.isEmpty()) return nullptr;
    if (auto* opened = activateIfOpen(path)) return opened;

    // 后台载入时用户仍可编辑或切换标签，只在提交时决定是否复用空白页。
    IEditorView* target = nullptr;
    bool reusedExisting = false;
    if (m_host->tabCount() == 1) {
        if (auto* only = m_host->viewAt(0); only && only->document()) {
            auto* doc = only->document();
            if (doc->isUntitled() && !doc->isModified() && doc->byteLength() == 0) {
                target = only;
                reusedExisting = true;
            }
        }
    }

    if (!target) {
        target = m_host->createEditorView();
        target->applyEditorPreferences(m_appSettings);
    }

    const PreflightResult pre = prepared ? prepared(target) : target->loadFromFile(path, limits);
    if (pre.error != OpenError::None) {
        if (!reusedExisting) {
            delete target;
        }
        interaction(interactive)->showWarning(QStringLiteral("无法打开文件"), pre.errorMessage);
        return nullptr;
    }

    if (!reusedExisting) {
        const int idx = m_host->addViewTab(target, target->document()->displayName());
        m_host->setCurrentTabIndex(idx);
    }

    watchFilePath(path);
    emit documentOpened(target);
    emit uiSyncRequested();
    target->focusEditor();
    return target;
}

void DocumentManager::watchFilePath(const QString& path) {
    if (path.isEmpty()) return;
    if (!m_fileWatcher.files().contains(path)) {
        m_fileWatcher.addPath(path);
    }
}

void DocumentManager::unwatchFilePathIfUnused(const QString& path) {
    if (path.isEmpty() || !m_host) return;
    const QString key = FileIO::canonicalPathKey(path);
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* v = m_host->viewAt(i); v && v->document()) {
            const QString fp = v->document()->filePath();
            if (!fp.isEmpty() && FileIO::canonicalPathKey(fp) == key) {
                return;
            }
        }
    }
    m_fileWatcher.removePath(path);
}

void DocumentManager::onWatchedFileChanged(const QString& path) {
    if (QFileInfo::exists(path)) {
        watchFilePath(path); // Re-watch after atomic replace by external editors
    }
    emit externalFileModified(path);
}

QString DocumentManager::resolveInitialSavePath(const IEditorView* view) const {
    if (!view || !view->document()) return m_appSettings.effectiveDefaultSaveDir();
    if (!view->document()->filePath().isEmpty()) {
        return view->document()->filePath();
    }
    const QString baseDir = m_appSettings.effectiveDefaultSaveDir();
    QDir().mkpath(baseDir);
    return QDir(baseDir).filePath(view->document()->displayName() + QStringLiteral(".txt"));
}

bool DocumentManager::saveCurrentDocument(bool interactive) {
    if (!m_host) return false;
    IEditorView* view = m_host->currentView();
    if (!view || !view->document()) return false;
    if (view->document()->isUntitled()) {
        return saveDocumentAs(view, {}, interactive);
    }

    const QString path = view->document()->filePath();
    m_fileWatcher.removePath(path);

    SaveResult res = view->saveToFile(path, true);
    if (res.error == SaveError::ExternallyModified) {
        watchFilePath(path);
        if (!interactive) return false;

        const auto choice = interaction(true)->askExternalConflict(view->document()->displayName());
        if (choice == ExternalConflictChoice::Reload) {
            reloadCurrentFromDisk(true);
            return false;
        }
        if (choice == ExternalConflictChoice::SaveAs) {
            return saveDocumentAs(view, {}, true);
        }
        if (choice == ExternalConflictChoice::Overwrite) {
            m_fileWatcher.removePath(path);
            res = view->saveToFile(path, false);
            watchFilePath(path);
            if (res.error == SaveError::None) {
                emit documentSaved(view, {});
                emit uiSyncRequested();
                return true;
            }
        } else {
            return false;
        }
    }

    watchFilePath(path);

    if (res.error != SaveError::None) {
        if (interactive && interaction(true)->askSaveAfterFailure(QStringLiteral("保存失败"), res.errorMessage)) {
            return saveDocumentAs(view, {}, true);
        }
        return false;
    }

    emit documentSaved(view, {});
    emit uiSyncRequested();
    return true;
}

bool DocumentManager::saveDocumentAs(IEditorView* view,
                                     const QString& explicitPath,
                                     bool interactive) {
    if (!view || !view->document()) return false;

    QString targetPath = explicitPath;
    if (targetPath.isEmpty()) {
        if (!interactive) return false;
        targetPath = interaction(true)->askSaveFilePath(resolveInitialSavePath(view));
        if (targetPath.isEmpty()) return false;
    }

    const QString oldPath = view->document()->filePath();
    const QString oldDraftId = view->draftId();
    // 另存目标可能就是原草稿路径，必须先等旧快照写完。
    if (!oldDraftId.isEmpty()) emit aboutToSaveDraft();
    m_fileWatcher.removePath(targetPath);

    const SaveResult res = view->saveToFile(targetPath, false);
    if (res.error != SaveError::None) {
        if (!oldPath.isEmpty()) watchFilePath(oldPath);
        interaction(interactive)->showWarning(QStringLiteral("另存为失败"), res.errorMessage);
        return false;
    }

    if (!oldPath.isEmpty() && FileIO::canonicalPathKey(oldPath) != FileIO::canonicalPathKey(targetPath)) {
        unwatchFilePathIfUnused(oldPath);
    }
    watchFilePath(targetPath);
    emit documentSaved(view, oldDraftId);
    emit uiSyncRequested();
    return true;
}

bool DocumentManager::confirmSaveBeforeClose(IEditorView* view, bool interactive) {
    if (!view || !view->document() || !view->document()->isModified()) return true;
    if (!interactive) return true;

    const auto ans = interaction(true)->askSaveBeforeClose(view->document()->displayName(), false);
    if (ans == SavePromptChoice::Cancel) return false;
    if (ans == SavePromptChoice::Discard) return true;

    const int idx = m_host->indexOfView(view);
    if (idx >= 0) m_host->setCurrentTabIndex(idx);
    return saveCurrentDocument(true);
}

bool DocumentManager::closeTab(int index, bool interactive, bool draftAutoSaveActive) {
    if (!m_host) return false;
    IEditorView* view = m_host->viewAt(index);
    if (!view || !view->document()) return false;

    if (interactive) {
        if (view->document()->isUntitled() && draftAutoSaveActive) {
            if (view->document()->byteLength() > 0) {
                const auto ans = interaction(true)->askSaveBeforeClose(view->document()->displayName(), true);
                if (ans == SavePromptChoice::Cancel) return false;
                if (ans == SavePromptChoice::Save) {
                    if (!saveDocumentAs(view, {}, true)) return false;
                }
            }
        } else if (!confirmSaveBeforeClose(view, true)) {
            return false;
        }
    }

    const uint64_t closedDocId = view->document()->docId();
    const QString closedPath = view->document()->filePath();
    const QString closedDraftId = view->draftId();

    m_host->removeAndDestroyTab(index);
    unwatchFilePathIfUnused(closedPath);
    emit documentClosed(closedDocId, closedDraftId);

    if (m_host->tabCount() == 0) {
        createNewTab();
    } else {
        emit uiSyncRequested();
    }
    return true;
}

bool DocumentManager::confirmCloseAllDocuments(bool draftAutoSaveActive, bool draftsFlushedOk) {
    if (!m_host) return true;
    bool warnedDraftFailure = false;

    for (int i = 0; i < m_host->tabCount(); ++i) {
        IEditorView* v = m_host->viewAt(i);
        if (!v || !v->document()) continue;
        const IDocument* doc = v->document();

        if (doc->isUntitled()) {
            if (doc->byteLength() <= 0) {
                continue; // Empty untitled tab never loses data
            }
            if (draftAutoSaveActive && draftsFlushedOk && v->isDraftSynced()) {
                continue; // Verified persisted to temp draft store & session manifest
            }

            // Draft auto-save is off OR failed to flush -> NEVER exit silently and lose user text!
            m_host->setCurrentTabIndex(i);
            if (draftAutoSaveActive && (!draftsFlushedOk || !v->isDraftSynced()) && !warnedDraftFailure) {
                warnedDraftFailure = true;
                interaction(true)->showWarning(
                    QStringLiteral("临时草稿保存失败"),
                    QStringLiteral("无法将未命名草稿「%1」写入临时目录（目录可能只读、不可访问或磁盘空间不足）。\n请先另存为正式文件，或确认放弃后再退出。")
                        .arg(doc->displayName()));
            }
            const auto ans = interaction(true)->askSaveBeforeClose(doc->displayName(), draftAutoSaveActive);
            if (ans == SavePromptChoice::Cancel) {
                return false;
            }
            if (ans == SavePromptChoice::Save) {
                if (!saveDocumentAs(v, {}, true)) {
                    return false;
                }
            }
            continue;
        }

        if (doc->isModified()) {
            m_host->setCurrentTabIndex(i);
            if (!confirmSaveBeforeClose(v, true)) {
                return false;
            }
        }
    }
    return true;
}

bool DocumentManager::reloadCurrentFromDisk(bool interactive) {
    if (!m_host) return false;
    IEditorView* view = m_host->currentView();
    if (!view || !view->document() || view->document()->isUntitled()) return false;

    if (interactive && view->document()->isModified()) {
        const bool ok = interaction(true)->askConfirm(
            QStringLiteral("确认重新加载"),
            QStringLiteral("当前标签有未保存修改，重新加载将丢弃这些修改。是否继续？"),
            false);
        if (!ok) return false;
    }

    const QString path = view->document()->filePath();
    const PreflightResult res = view->loadFromFile(path);
    if (res.error != OpenError::None) {
        interaction(interactive)->showWarning(QStringLiteral("重新加载失败"), res.errorMessage);
        return false;
    }

    emit documentReloaded(view);
    emit uiSyncRequested();
    return true;
}

void DocumentManager::refreshAllTabTitles(bool draftAutoSaveActive,
                                          const DraftTooltipProvider& draftTooltipFn) {
    if (!m_host) return;

    QMap<QString, int> baseCounts;
    for (int i = 0; i < m_host->tabCount(); ++i) {
        if (auto* v = m_host->viewAt(i); v && v->document() && !v->document()->isUntitled()) {
            baseCounts[QFileInfo(v->document()->filePath()).fileName()]++;
        }
    }

    for (int i = 0; i < m_host->tabCount(); ++i) {
        auto* v = m_host->viewAt(i);
        if (!v || !v->document()) continue;
        const IDocument* doc = v->document();

        QString label = doc->displayName();
        if (!doc->isUntitled() && baseCounts.value(label) > 1) {
            const QString parentName = QFileInfo(doc->filePath()).dir().dirName();
            if (!parentName.isEmpty()) {
                label = parentName + QLatin1Char('/') + label;
            }
        }

        const bool showDirtyStar = doc->isModified() && !(doc->isUntitled() && draftAutoSaveActive && v->isDraftSynced());
        if (showDirtyStar) {
            label.prepend(QLatin1String("* "));
        }

        QString tooltip;
        if (!doc->isUntitled()) {
            tooltip = QDir::toNativeSeparators(doc->filePath());
        } else if (draftAutoSaveActive && !v->draftId().isEmpty() && draftTooltipFn) {
            tooltip = draftTooltipFn(v);
        } else {
            tooltip = doc->displayName();
        }
        m_host->setTabTitleAndTooltip(i, label, tooltip);
    }
}

QString DocumentManager::formatWindowTitle(const IEditorView* view, bool draftAutoSaveActive) const {
    if (!view || !view->document()) return QStringLiteral("LiteText");
    const IDocument* doc = view->document();
    const QString name = doc->isUntitled() ? doc->displayName() : QDir::toNativeSeparators(doc->filePath());
    const bool showDirtyStar = doc->isModified() && !(doc->isUntitled() && draftAutoSaveActive && view->isDraftSynced());
    return QStringLiteral("%1%2 - LiteText")
        .arg(showDirtyStar ? QStringLiteral("* ") : QString(), name);
}

} // namespace litetext
