#include "DocumentManager.h"
#include "core/document/IPagedDocument.h"
#include "core/io/FileIO.h"

#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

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
    connect(&m_saver, &SaveController::finished, this, &DocumentManager::completeSave);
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
    const bool slice = limits.sliceLength > 0;
    if (!slice) {
        if (auto* opened = activateIfOpen(path)) return opened;
    }

    // 后台载入时用户仍可编辑或切换标签，只在提交时决定是否复用空白页。
    IEditorView* target = nullptr;
    bool reusedExisting = false;
    if (!slice && m_host->tabCount() == 1 && !m_host->isTabPinned(0)) {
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

    if (!slice) watchFilePath(path);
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
    return saveView(m_host ? m_host->currentView() : nullptr, interactive);
}

bool DocumentManager::saveView(IEditorView* view, bool interactive) {
    if (!view || !view->document()) return false;
    if (view->document()->isUntitled()) return saveDocumentAs(view, {}, interactive);
    return requestSave(view, view->document()->filePath(), interactive, false, view->diskMeta());
}

bool DocumentManager::requestSave(IEditorView* view, const QString& path, bool interactive, bool saveAs,
                                  std::optional<FileDiskMeta> expectedMeta) {
    if (!view || !view->document() || isSaving() || view->document()->isApplyingReplacement()) {
        emit saveStatusChanged(tr("已有保存或替换任务正在进行，请完成后再保存。"));
        return false;
    }
    auto* doc = view->document();
    SaveRequest request;
    request.docId = doc->docId();
    request.version = doc->contentVersion();
    request.targetPath = path;
    request.oldPath = doc->filePath();
    request.interactive = interactive;
    request.saveAs = saveAs;
    request.writeBom = doc->encoding().hasBom;
    request.expectedDiskMeta = expectedMeta;
    const auto docId = request.docId;
    m_savingDocId = docId;
    auto* paged = dynamic_cast<IPagedDocument*>(doc);
    if (paged) paged->lockPagedSave(true);
    // 另存到其他标签的文件时，保留该标签的监视，成功替换也应触发外部修改通知。
    const bool unwatch = path == request.oldPath && m_fileWatcher.removePath(path);
    const bool accepted = m_saver.start(std::move(request), [this, docId]() -> IDocument* {
        const auto* target = findViewByDocId(docId);
        return target ? target->document() : nullptr;
    });
    if (!accepted) {
        if (unwatch) watchFilePath(path);
        m_savingDocId = 0;
        if (paged) paged->lockPagedSave(false);
    }
    if (accepted) emit saveStatusChanged(tr("正在保存 %1…").arg(doc->displayName()));
    return accepted;
}

bool DocumentManager::saveDocumentAs(IEditorView* view, const QString& explicitPath, bool interactive) {
    if (!view || !view->document() || isSaving()) return false;
    const auto docId = view->document()->docId();
    QString targetPath = explicitPath;
    if (targetPath.isEmpty()) {
        if (!interactive) return false;
        const auto version = view->document()->contentVersion();
        targetPath = interaction(true)->askSaveFilePath(resolveInitialSavePath(view));
        view = unchangedView(docId, version);
        if (targetPath.isEmpty() || !view || isSaving()) return false;
    }
    if (!view->draftId().isEmpty() && m_draftSaveDeferrer) {
        QPointer<DocumentManager> self(this);
        m_deferredSaveDocId = docId;
        if (m_draftSaveDeferrer([self, docId, targetPath, interactive]() {
            if (!self) return;
            self->m_deferredSaveDocId = 0;
            auto* target = self->findViewByDocId(docId);
            if (!target || !self->saveDocumentAs(target, targetPath, interactive)) {
                if (!self->isSaving()) self->finishSave(docId, false);
            }
        })) {
            emit saveDeferred();
            return false;
        }
        m_deferredSaveDocId = 0;
    }
    return requestSave(view, targetPath, interactive, true, FileIO::queryDiskMeta(targetPath));
}

void DocumentManager::completeSave(const SaveRequest& request, const SaveResult& result) {
    m_savingDocId = 0;
    auto* view = findViewByDocId(request.docId);
    if (!view || !view->document()) {
        unwatchFilePathIfUnused(request.oldPath);
        unwatchFilePathIfUnused(request.targetPath);
        finishSave(request.docId, false);
        return;
    }
    watchFilePath(request.oldPath);
    if (auto* paged = dynamic_cast<IPagedDocument*>(view->document())) paged->lockPagedSave(false);
    if (result.error == SaveError::None) {
        const auto clearedDraftId = view->draftId();
        if (!view->acceptSavedSnapshot(request.targetPath, result.newDiskMeta, request.version)) {
            unwatchFilePathIfUnused(request.targetPath);
            emit saveStatusChanged(tr("保存后原件发生变化，请重新打开。"));
            finishSave(request.docId, false);
            return;
        }
        if (FileIO::canonicalPathKey(request.oldPath) != FileIO::canonicalPathKey(request.targetPath)) {
            unwatchFilePathIfUnused(request.oldPath);
        }
        watchFilePath(request.targetPath);
        emit documentSaved(view, clearedDraftId);
        emit uiSyncRequested();
        emit saveStatusChanged(view->document()->isModified()
            ? tr("快照已保存，后续编辑尚未保存。") : tr("保存完成"));
        finishSave(request.docId, true);
        return;
    }
    const auto version = view->document()->contentVersion();
    if (request.interactive && result.error == SaveError::ExternallyModified) {
        const bool sameFile = FileIO::canonicalPathKey(request.oldPath) == FileIO::canonicalPathKey(request.targetPath);
        const auto choice = interaction(true)->askExternalConflict(request.targetPath, sameFile);
        view = unchangedView(request.docId, version);
        if (!view || isSaving()) {
            finishSave(request.docId, false);
            return;
        }
        if (choice == ExternalConflictChoice::Overwrite) {
            if (requestSave(view, request.targetPath, true, request.saveAs, FileIO::queryDiskMeta(request.targetPath))) return;
        } else if (choice == ExternalConflictChoice::SaveAs) {
            if (saveDocumentAs(view, {}, true) || savingDocument(request.docId)) return;
        } else if (choice == ExternalConflictChoice::Reload && sameFile) {
            const int index = m_host->indexOfView(view);
            if (index >= 0) m_host->setCurrentTabIndex(index);
            const bool reloaded = index >= 0 && unchangedView(request.docId, version) == view &&
                m_host->currentView() == view && reloadFromDisk(true, false);
            emit saveStatusChanged(reloaded ? tr("已重新加载磁盘内容。") : tr("未能重新加载，已保留当前内容。"));
            finishSave(request.docId, reloaded);
            return;
        }
    } else if (request.interactive) {
        if (!request.saveAs && interaction(true)->askSaveAfterFailure(tr("保存失败"), result.errorMessage)) {
            view = unchangedView(request.docId, version);
            if (view && (saveDocumentAs(view, {}, true) || savingDocument(request.docId))) return;
        } else if (request.saveAs) {
            interaction(true)->showWarning(tr("另存为失败"), result.errorMessage);
        }
    }
    emit uiSyncRequested();
    emit saveStatusChanged(result.errorMessage);
    finishSave(request.docId, false);
}

void DocumentManager::finishSave(uint64_t docId, bool ok) {
    std::optional<PendingClose> pendingClose;
    if (m_closeAfterSave && m_closeAfterSave->docId == docId)
        pendingClose = std::exchange(m_closeAfterSave, std::nullopt);
    emit saveFinished(docId, ok);
    if (pendingClose && (ok || (pendingClose->interactive && pendingClose->waitingForExistingSave))) {
        QTimer::singleShot(0, this, [this, pendingClose, ok]() {
            if (auto* view = findViewByDocId(pendingClose->docId)) {
                // 只有在已进行的保存期间才可能尚未问过用户；失败后不自动丢弃内容。
                if (!ok && (!view->document()->isModified() || savingDocument(pendingClose->docId))) return;
                // 等待期间标签可能已固定或开始替换，重新走窗口的关闭检查。
                m_host->closeTab(m_host->indexOfView(view), pendingClose->interactive);
            }
        });
    }
}

IEditorView* DocumentManager::unchangedView(uint64_t id, uint64_t version) const {
    auto* view = findViewByDocId(id);
    return view && view->document()->contentVersion() == version ? view : nullptr;
}

bool DocumentManager::reloadPrepared(const QString& path, uint64_t id, uint64_t version,
                                     const PreparedLoad& prepared) {
    auto* view = unchangedView(id, version);
    if (!view || m_host->currentView() != view || savingDocument(id) ||
        view->document()->filePath() != path || view->document()->isApplyingReplacement()) {
        emit saveStatusChanged(tr("文档已变化，已取消模式切换。"));
        return false;
    }
    const auto result = prepared(view);
    if (result.error != OpenError::None) {
        interaction(true)->showWarning(tr("切换失败"), result.errorMessage);
        return false;
    }
    watchFilePath(path);
    emit documentReloaded(view);
    emit uiSyncRequested();
    return true;
}

bool DocumentManager::reloadCurrentFromDisk(bool interactive) {
    return reloadFromDisk(interactive, interactive);
}

bool DocumentManager::reloadFromDisk(bool interactive, bool confirmDiscard) {
    if (!m_host) return false;
    IEditorView* view = m_host->currentView();
    if (!view || !view->document() || view->document()->isUntitled()) return false;
    if (view->document()->docId() == m_savingDocId || view->document()->docId() == m_deferredSaveDocId) {
        emit saveStatusChanged(tr("正在保存当前文档，请完成后再重新加载。"));
        return false;
    }

    if (view->document()->isApplyingReplacement()) return false;
    if (confirmDiscard && view->document()->isModified()) {
        const auto id = view->document()->docId();
        const auto version = view->document()->contentVersion();
        const bool ok = interaction(true)->askConfirm(
            QStringLiteral("确认重新加载"),
            QStringLiteral("当前标签有未保存修改，重新加载将丢弃这些修改。是否继续？"),
            false);
        view = unchangedView(id, version);
        if (!ok || !view || savingDocument(id) || m_host->currentView() != view) return false;
    }

    const QString path = view->document()->filePath();
    if (view->document()->isApplyingReplacement()) return false;
    FileLimits limits;
    limits.requestedEncoding = view->document()->encoding().name;
    limits.forcePaged = view->document()->isPaged();
    // 更换底层文档会关闭分屏，后续通知必须持有标签的主视图。
    view = m_host->viewAt(m_host->indexOfView(view));
    if (!view) return false;
    const PreflightResult res = view->loadFromFile(path, limits);
    if (res.error != OpenError::None) {
        interaction(interactive)->showWarning(QStringLiteral("重新加载失败"), res.errorMessage);
        return false;
    }

    watchFilePath(path);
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
