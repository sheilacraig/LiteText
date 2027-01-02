#include "WorkspaceController.h"
#include "MainWindow.h"
#include "app/DocumentManager.h"
#include "core/io/AtomicFileWriter.h"
#include "core/io/FileIO.h"
#include "ILoader.h"
#include "ui/editor/FileOpenQueue.h"
#include "ui/editor/ScintillaEditorView.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTabBar>
#include <QTabWidget>
#include <algorithm>
#include <optional>

namespace litetext {

namespace {
QString diskStamp(const FileDiskMeta& meta) {
    QString stamp = QString::number(meta.fileSize) + "/" + QString::number(meta.mtime100ns) + "/" +
        QString::number(meta.mtimeMsUtc);
    if (meta.volumeSerial || meta.fileIndex) {
        stamp += "/" + QString::number(meta.volumeSerial) + "/" + QString::number(meta.fileIndex);
    }
    return stamp;
}

QString digest(const QByteArray& text) {
    return QString::fromLatin1(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
}

void copyBackupFields(QJsonObject& dst, const QJsonObject& src) {
    for (const auto key : {"copy", "sha256", "size", "marked"}) {
        if (src.contains(key)) dst.insert(key, src.value(key));
    }
}

QString validEncodingName(const QString& name) {
    if (name == "UTF-8" || name == "UTF-16LE" || name == "UTF-16BE" || name == "GB18030") return name;
    return QStringLiteral("UTF-8");
}

QString handoffDraftId(const QString& copyName) {
    if (!copyName.endsWith(QLatin1String(".utf8")) || copyName.size() != 37) return {};
    const auto stem = copyName.left(32);
    for (const QChar ch : stem) {
        if (!((ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f'))) return {};
    }
    return QStringLiteral("draft_recovery_") + stem;
}
} // namespace

QJsonObject WorkspaceController::describe(int index) const {
    auto* view = m_window->scintillaViewAt(index);
    if (index == m_window->currentTabIndex()) view = m_window->currentScintillaView();
    const auto doc = view->scintillaDocument();
    const auto format = doc->encoding();
    const bool active = m_closing && m_closeActive ? doc->docId() == m_closeActive
                                                   : index == m_window->currentTabIndex();
    QJsonObject state{
        {"index", index}, {"active", active}, {"pinned", m_window->isTabPinned(index)},
        {"language", languageKey(doc->languageSelection())}, {"wrap", view->wordWrap()},
        {"readOnly", doc->isUserReadOnly()}, {"paged", doc->isPaged()}, {"page", doc->pageStart()},
        {"anchor", qint64(view->send(SCI_GETANCHOR))}, {"caret", qint64(view->send(SCI_GETCURRENTPOS))},
        {"top", qint64(view->send(SCI_GETFIRSTVISIBLELINE))}, {"left", qint64(view->send(SCI_GETXOFFSET))},
        {"encoding", format.name}, {"bom", format.hasBom}, {"eol", eolToKey(format.eol)},
        {"trailing", format.trailingNewline}
    };
    if (doc->isUntitled()) {
        if (doc->byteLength()) state.insert("draft", view->draftId());
        else state.insert("empty", doc->displayName());
    } else {
        state.insert("path", QFileInfo(doc->filePath()).absoluteFilePath());
        state.insert("diskEncoding", doc->diskEncoding());
        state.insert("stamp", diskStamp(doc->diskMeta()));
    }
    return state;
}

void WorkspaceController::applyView(ScintillaEditorView* view, const QJsonObject& state) {
    auto doc = view->scintillaDocument();
    doc->setLanguage(languageFromKey(state.value("language").toString()));
    view->setWordWrap(state.value("wrap").toBool());
    view->setProperty("pinned", state.value("pinned").toBool());
    const auto page = state.value("page").toInteger();
    if (doc->isPaged() && !doc->restorePage(page)) {
        const auto msg = tr("部分文件的位置已变化，已从文件开头打开。");
        if (m_restoring) m_notice = msg;
        else warn(msg);
    }
    const auto bounded = [&](const char* key) {
        const qint64 pos = std::clamp<qint64>(state.value(key).toInteger(), 0, doc->byteLength());
        // 文件可能已在外部改写，不能将光标放在 UTF-8 字符中间。
        if (!pos || pos == doc->byteLength()) return pos;
        return qint64(view->send(SCI_POSITIONAFTER, view->send(SCI_POSITIONBEFORE, pos)));
    };
    doc->setByteSelection(bounded("anchor"), bounded("caret"));
    view->send(SCI_SETFIRSTVISIBLELINE, std::clamp<qint64>(state.value("top").toInteger(), 0, INT_MAX));
    view->send(SCI_SETXOFFSET, std::clamp<qint64>(state.value("left").toInteger(), 0, INT_MAX));
    view->setReadOnlyMode(state.value("readOnly").toBool());
}

// 与文件预读在同一工作线程执行。校验副本后再把已经装载好的文档交给界面。
struct WorkspaceController::Recovery {
    std::shared_ptr<Scintilla::ILoader> loader;
    std::optional<PagedFile> paged;
    TextMarks::Spans marks;
    bool marksValid = true;

    void prepare(const QJsonObject& state, const QString& file, FileLimits& limits, const std::atomic<bool>& stop) {
        const auto path = state.value("path").toString();
        const auto disk = FileIO::queryDiskMeta(path);
        if (diskStamp(disk) != state.value("stamp").toString()) {
            limits.requestedEncoding.clear();
            limits.forcePaged = false;
        }
        if (file.isEmpty() || stop) return;
        if (state.value("marked").toBool()) {
            const auto name = state.value("copy").toString();
            marksValid = TextMarks::read("workspace:" + name, name, state.value("size").toInteger(), marks)
                && !marks.isEmpty();
        }
        if (state.value("paged").toBool()) {
            if (!limits.forcePaged || !file.endsWith(".ltdiff")) return;
            auto source = PagedFile::open(path);
            if (source.readDiff(file)) paged = std::move(source);
            return;
        }
        QFile input(file);
        if (!file.endsWith(".utf8") || !input.open(QIODevice::ReadOnly) ||
            input.size() != state.value("size").toInteger(-1)) return;
        const auto text = input.readAll();
        if (stop || input.error() != QFileDevice::NoError || text.size() != input.size() ||
            !text.isValidUtf8() || digest(text) != state.value("sha256").toString()) return;
        auto prepared = ScintillaDocument::createLoader(text.size() + 64);
        for (qsizetype offset = 0; offset < text.size();) {
            const auto count = std::min<qsizetype>(text.size() - offset, FileIO::kStreamChunkSize);
            if (stop || prepared->AddData(text.constData() + offset, count) != SC_STATUS_OK) return;
            offset += count;
        }
        loader = std::move(prepared);
    }
};

ScintillaEditorView* WorkspaceController::restoreFile(ScintillaEditorView* view, const QJsonObject& state,
                                                      bool existing, Recovery& copy) {
    const auto original = state.value("path").toString();
    if (!state.contains("copy")) {
        if (!view) {
            if (m_notice.isEmpty()) m_notice = tr("无法打开工作区文件 %1，已跳过。").arg(original);
            return nullptr;
        }
        if (!existing) applyView(view, state);
        return view;
    }
    const bool matching = view && !existing && !view->document()->isModified() &&
        diskStamp(view->diskMeta()) == state.value("stamp").toString();
    bool restored = false;
    if (copy.paged && matching && copy.paged->unchanged()) {
        restored = view->scintillaDocument()->applyPagedFileEdit(std::move(*copy.paged));
    } else if (copy.loader) {
        std::unique_ptr<ScintillaEditorView> detached;
        QString title;
        if (!matching || view->document()->isPaged()) {
            title = tr("%1（恢复副本）").arg(QFileInfo(original).fileName());
            auto* only = m_window->scintillaViewAt(0);
            if (m_window->tabCount() == 1 && only && !pinned(only) && only->document()->isUntitled() &&
                !only->document()->isModified() && !only->document()->byteLength() && !only->document()->isReadOnly()) {
                view = only;
            } else {
                // 副本应用成功后再登记标签，失败时不改变标签顺序和当前页。
                detached.reset(static_cast<ScintillaEditorView*>(m_window->createEditorView()));
                view = detached.get();
                view->applyEditorPreferences(m_window->appSettings());
            }
        }
        EncodingInfo format;
        format.name = validEncodingName(state.value("encoding").toString());
        format.hasBom = state.value("bom").toBool();
        format.eol = eolFromKey(state.value("eol").toString());
        format.trailingNewline = state.value("trailing").toBool();
        restored = view->scintillaDocument()->restoreEdits(
            reinterpret_cast<intptr_t>(copy.loader->ConvertToDocument()), format);
        if (restored && !title.isEmpty()) {
            view->setUntitledName(title);
            if (detached) m_window->addViewTab(detached.release(), title);
        }
    }
    if (!restored) {
        m_quarantined.append(state);
        listIsolatedCopy(state);
        m_notice = tr("部分恢复副本无法应用，已保留在 %1").arg(m_store->directory());
        return nullptr;
    }
    auto doc = view->scintillaDocument();
    if (doc->isUntitled() && doc->byteLength() > 0) {
        // 用与副本绑定的确定性草稿 ID 完成跨仓库交接，避免交接窗口崩溃后重复恢复同一副本。
        if (const auto id = handoffDraftId(state.value("copy").toString()); !id.isEmpty()) {
            bool inUse = false;
            for (int j = 0; j < m_window->tabCount(); ++j) {
                auto* other = m_window->scintillaViewAt(j);
                if (other && other != view && other->draftId() == id) {
                    inUse = true;
                    break;
                }
            }
            if (!inUse) view->setDraftId(id);
        }
    }
    const bool hadMarks = state.value("marked").toBool();
    if (hadMarks && copy.marksValid) doc->restoreMarks(std::move(copy.marks));
    QJsonObject backupState = state;
    if (hadMarks && !copy.marksValid) backupState.remove("marked");
    m_backups.insert(doc->docId(), {doc->contentVersion(), doc->markVersion(), backupState});
    applyView(view, state);
    if (m_unresolved.isEmpty() && m_quarantined.isEmpty()) m_notice = matching
        ? tr("已恢复异常退出前的修改，原文件未写入。请核对后保存。")
        : tr("原文件已变化、不可用或已打开，未保存的修改已放入独立恢复标签。");
    if (!copy.marksValid) m_notice = tr("已恢复正文，但无法恢复副本中的部分文字标注。");
    return view;
}

void WorkspaceController::restore() {
    if (!m_store) {
        m_restoring = false;
        return;
    }
    QJsonArray tabs;
    QJsonArray isolated;
    m_ready = m_store->claim(tabs, m_window->appSettings().restoreWorkspace, &isolated);
    for (const auto& entry : std::as_const(isolated)) listIsolatedCopy(entry.toObject());
    if (!m_ready) {
        m_restoring = false;
        warn(tr("工作区清单无法访问或格式无效，本次不写入恢复记录。原记录保留在 %1").arg(m_store->directory()));
        return;
    }
    m_last = tabs;
    m_order.resize(tabs.size());
    QHash<QString, ScintillaEditorView*> openDrafts;
    for (int j = 0; j < m_window->tabCount(); ++j) {
        auto* view = m_window->scintillaViewAt(j);
        if (view && !view->draftId().isEmpty()) openDrafts.insert(view->draftId(), view);
    }
    QSet<QString> explicitDrafts;
    for (const auto& entry : std::as_const(tabs)) {
        const auto draft = entry.toObject().value("draft").toString();
        if (!draft.isEmpty()) explicitDrafts.insert(draft);
    }
    for (qsizetype i = 0; i < tabs.size(); ++i) {
        auto state = tabs.at(i).toObject();
        const auto draft = state.value("draft").toString();
        const auto path = state.value("path").toString();
        if (!path.isEmpty() && QDir::isAbsolutePath(path)) {
            const auto handoffId = handoffDraftId(state.value("copy").toString());
            if (!handoffId.isEmpty() && openDrafts.contains(handoffId)) {
                // 草稿仓库已成功接管该恢复副本，跳过再次套用或新建第二份恢复标签。
                if (!explicitDrafts.contains(handoffId)) {
                    auto* view = openDrafts.value(handoffId);
                    view->setProperty("pinned", state.value("pinned").toBool());
                    m_order[i] = view;
                    if (state.value("active").toBool()) m_active = view;
                }
                continue;
            }
            state.insert("index", i);
            m_pending.append(state);
        } else if (!draft.isEmpty()) {
            if (auto* view = openDrafts.value(draft)) {
                // 草稿仓库已恢复较新的语言、换行与选区，仅补充工作区独有的固定/滚动/只读状态。
                view->setProperty("pinned", state.value("pinned").toBool());
                view->send(SCI_SETFIRSTVISIBLELINE, std::clamp<qint64>(state.value("top").toInteger(), 0, INT_MAX));
                view->send(SCI_SETXOFFSET, std::clamp<qint64>(state.value("left").toInteger(), 0, INT_MAX));
                view->setReadOnlyMode(state.value("readOnly").toBool());
                m_order[i] = view;
                if (state.value("active").toBool()) m_active = view;
            }
        }
    }
    if (m_pending.isEmpty()) return finishRestore();
    const auto requests = m_pending;
    for (const auto& request : requests) {
        const auto state = request.toObject();
        FileLimits limits;
        limits.requestedEncoding = state.value("diskEncoding").toString();
        limits.forcePaged = state.value("paged").toBool();
        auto copy = std::make_shared<Recovery>();
        const auto file = m_store->recoveryPath(state.value("copy").toString());
        m_window->m_fileOpen->enqueue(state.value("path").toString(), false, limits, 0, 0,
            [this, state, copy](IEditorView* target, bool existing) {
                if (!m_restoring) return;
                auto* view = restoreFile(static_cast<ScintillaEditorView*>(target), state, existing, *copy);
                const int idx = state.value("index").toInt(-1);
                if (idx >= 0 && idx < m_order.size()) m_order[idx] = view;
                if (view && state.value("active").toBool()) m_active = view;
                if (!m_pending.isEmpty()) m_pending.removeFirst();
                if (m_pending.isEmpty()) finishRestore();
            }, [copy, state, file](FileLimits& options, const std::atomic<bool>& stop) {
                copy->prepare(state, file, options, stop);
            });
    }
}

void WorkspaceController::cancelRestore(bool silent) {
    if (!m_restoring) return;
    if (silent) {
        m_restoring = false;
        m_pending = {};
        m_order.clear();
        m_timer.stop();
        m_slice.stop();
        m_snapshot.reset();
        return;
    }
    for (const auto& entry : std::as_const(m_pending)) {
        if (entry.toObject().contains("copy")) m_unresolved.append(entry);
        else if (m_closing) m_closeDeferred.append(entry);
    }
    if (!m_closing && !m_unresolved.isEmpty())
        m_notice = tr("已暂停恢复部分未保存的副本，下次启动将重新尝试。手动保存对应文件后会单独保留旧副本。");
    m_pending = {};
    finishRestore();
}

void WorkspaceController::finishRestore() {
    auto* bar = m_window->m_tabs->tabBar();
    int position = 0;
    for (qsizetype i = 0; i < m_order.size(); ++i) {
        auto* view = m_order.at(i).data();
        const auto state = m_last.at(i).toObject();
        if (!view && state.contains("empty")) {
            auto* only = m_window->scintillaViewAt(0);
            const auto title = state.value("empty").toString().trimmed();
            if (!position && bar->count() == 1 && only && !pinned(only) && only->draftId().isEmpty() &&
                only->document()->isUntitled() && !only->document()->isReadOnly() &&
                !only->document()->byteLength() && !only->document()->isModified()) {
                view = only;
                if (!title.isEmpty()) view->setUntitledName(title);
            } else {
                view = static_cast<ScintillaEditorView*>(m_window->createNewTab(title));
            }
            if (!title.isEmpty()) m_window->m_docs->updateUntitledCounterFromTitle(title);
            applyView(view, state);
            if (state.value("active").toBool()) m_active = view;
        }
        const int from = m_window->indexOfView(view);
        if (from >= position) bar->moveTab(from, position++);
    }
    m_order.clear();
    arrangePins();
    if (m_active) {
        m_window->setCurrentTabIndex(m_window->indexOfView(m_active));
        m_active->focusEditor();
        if (m_closing && !m_closeActive && m_active->document()) m_closeActive = m_active->document()->docId();
    }
    m_window->syncAllUiState();
    m_restoring = false;
    if (!m_notice.isEmpty()) warn(m_notice);
    schedule();
}

// 每轮最多对一份已命名文档取正文快照。移动光标、换页或切标签复用同一版本的副本。
struct WorkspaceController::Snapshot {
    QJsonArray tabs;
    QJsonArray quarantined;
    QPointer<ScintillaEditorView> view;
    uint64_t id = 0;
    uint64_t version = 0;
    uint64_t markVersion = 0;
    TextMarks::Spans marks;
    qsizetype index = -1;
    qint64 length = 0;
    QByteArray bytes;
    std::shared_ptr<const PagedFile> paged;
    bool committed = false;
    bool copyFailed = false;
};

bool WorkspaceController::enabled() const {
    return m_ready && m_window->appSettings().restoreWorkspace;
}

void WorkspaceController::schedule() {
    if (!m_ready || m_closing || m_restoring) return;
    if (m_snapshot) m_again = true;
    else if (!m_timer.isActive()) m_timer.start(600);
}

void WorkspaceController::beginClose() {
    m_closing = true;
    m_timer.stop();
    if (auto* view = m_window->currentView()) m_closeActive = view->document()->docId();
    if (m_slice.isActive()) {
        m_slice.stop();
        m_snapshot.reset();
    }
}

void WorkspaceController::cancelClose() {
    m_closing = false;
    m_closeActive = 0;
    for (const auto& entry : std::as_const(m_closeDeferred))
        m_unresolved.append(entry);
    m_closeDeferred = {};
    schedule();
}

bool WorkspaceController::hasSyncedHandoff() const {
    for (int i = 0; i < m_window->tabCount(); ++i) {
        auto* view = m_window->scintillaViewAt(i);
        if (view && view->document()->isUntitled() && view->isDraftSynced() &&
            m_backups.contains(view->document()->docId()))
            return true;
    }
    return false;
}

QJsonArray WorkspaceController::collect(bool closing, Snapshot* pending) {
    QJsonArray tabs;
    if (!enabled()) return m_unresolved;
    for (int i = 0; i < m_window->tabCount(); ++i) {
        auto* view = m_window->scintillaViewAt(i);
        auto doc = view->scintillaDocument();
        auto state = describe(i);
        const auto previous = m_backups.constFind(doc->docId());
        if (doc->isUntitled()) {
            // 草稿正文只归草稿仓库管理。独立的冲突副本需等草稿成功暂存才可释放，
            // 未同步前不把旧 copy 条目与尚未落盘的新 draft 条目同时写入清单。
            if (doc->byteLength() && (!m_window->m_drafts->isEnabled() || !view->isDraftSynced())) {
                if (!closing && previous != m_backups.cend()) tabs.append(previous->state);
                continue;
            }
            if (!doc->byteLength() && m_window->tabCount() == 1 && !pinned(view)) continue;
        } else if (!closing && doc->isModified()) {
            const bool cached = previous != m_backups.cend() &&
                previous->state.value("path") == state.value("path") &&
                previous->state.value("stamp") == state.value("stamp");
            const auto failed = m_failedCopies.constFind(doc->docId());
            if (cached && previous->version == doc->contentVersion() && previous->markVersion == doc->markVersion()) {
                copyBackupFields(state, previous->state);
            } else if (failed != m_failedCopies.cend() &&
                       failed->first == doc->contentVersion() && failed->second == doc->markVersion()) {
                // 单份差异无法写入时保留该文档上一次的副本引用，实时视图状态照常更新。
                if (cached) copyBackupFields(state, previous->state);
            } else if (!pending->view && !doc->isApplyingReplacement() && !doc->isBatchEditing() && !view->isImeComposing()) {
                pending->view = view;
                pending->id = doc->docId();
                pending->version = doc->contentVersion();
                pending->markVersion = doc->markVersion();
                pending->marks = doc->marks();
                pending->index = tabs.size();
                pending->length = doc->byteLength();
                if (doc->isPaged()) pending->paged = doc->pagedSnapshot();
                state.insert("size", doc->totalBytes());
                state.insert("marked", !pending->marks.isEmpty());
                state.insert("copy", WorkspaceStore::newName(doc->isPaged()));
            } else {
                if (cached) copyBackupFields(state, previous->state);
                m_again = true;
            }
        }
        tabs.append(state);
    }
    bool hasActive = false;
    for (const auto& entry : std::as_const(tabs)) {
        if (entry.toObject().value("active").toBool()) {
            hasActive = true;
            break;
        }
    }
    auto appendDeferred = [&](const QJsonArray& list) {
        for (const auto& entry : list) {
            auto obj = entry.toObject();
            if (hasActive && obj.value("active").toBool()) obj.remove("active");
            else if (obj.value("active").toBool()) hasActive = true;
            tabs.append(obj);
        }
    };
    appendDeferred(m_unresolved);
    if (closing) appendDeferred(m_closeDeferred);
    return tabs;
}

void WorkspaceController::checkpoint() {
    if (!m_ready || m_restoring || m_closing || m_snapshot) return;
    m_again = false;
    auto job = std::make_shared<Snapshot>();
    job->tabs = collect(false, job.get());
    job->quarantined = m_quarantined;
    if (job->tabs == m_last && job->quarantined.isEmpty()) {
        if (m_again) schedule();
        return;
    }
    m_snapshot = job;
    advanceSnapshot();
}

void WorkspaceController::advanceSnapshot() {
    auto job = m_snapshot;
    if (!job || m_closing) return;
    if (job->index >= 0 && !job->paged) {
        auto* doc = job->view ? job->view->document() : nullptr;
        if (!doc || job->view->isImeComposing() || doc->contentVersion() != job->version || doc->isApplyingReplacement() || doc->isPaged()) {
            m_snapshot.reset();
            return schedule();
        }
        try {
            if (job->bytes.isEmpty()) job->bytes.reserve(job->length);
            QElapsedTimer timer;
            timer.start();
            while (job->bytes.size() < job->length) {
                const auto size = std::min<qint64>(1024 * 1024, job->length - job->bytes.size());
                const auto part = doc->readRange(job->bytes.size(), size);
                if (part.size() != size) {
                    m_snapshot.reset();
                    warn(tr("工作区正文快照读取失败。"));
                    if (m_again) schedule();
                    return;
                }
                job->bytes.append(part);
                if (timer.elapsed() >= 3) return m_slice.start(1);
            }
        } catch (const std::bad_alloc&) {
            m_snapshot.reset();
            if (job->view) m_failedCopies.insert(job->id, {job->version, job->markVersion});
            warn(tr("内存不足，未能暂存当前文档的工作区副本。请及时手动保存。"));
            if (m_again) schedule();
            return;
        }
    }
    m_tasks.submit([job, store = m_store] {
        QString path;
        if (job->index >= 0) {
            auto state = job->tabs.at(job->index).toObject();
            const auto name = state.value("copy").toString();
            path = store->recoveryPath(name);
            job->copyFailed = true;
            if (job->paged) {
                if (!job->paged->writeDiff(path)) return;
            } else {
                state.insert("sha256", digest(job->bytes));
                if (AtomicFileWriter::writeBytes(path, job->bytes).error != SaveError::None) return;
                job->tabs[job->index] = state;
            }
            if (!job->marks.isEmpty() && !TextMarks::write("workspace:" + name, name, job->marks)) {
                QFile::remove(path);
                return;
            }
            job->copyFailed = false;
        }
        job->committed = store->commit(job->tabs, job->quarantined);
        if (!job->committed && !path.isEmpty()) {
            QFile::remove(path);
            TextMarks::remove("workspace:" + QFileInfo(path).fileName());
        }
    }, [this, job](bool ok) {
        m_snapshot.reset();
        if (ok && job->committed) {
            m_last = job->tabs;
            if (!job->quarantined.isEmpty() && m_quarantined == job->quarantined) m_quarantined = {};
            QSet<QString> retained;
            for (const auto& tab : m_last) retained.insert(tab.toObject().value("copy").toString());
            m_backups.removeIf([&](auto it) { return !retained.contains(it.value().state.value("copy").toString()); });
            if (job->index >= 0 && job->view)
                m_backups.insert(job->id, {job->version, job->markVersion, job->tabs.at(job->index).toObject()});
            emit checkpointSaved();
        } else {
            if (job->copyFailed && job->view) m_failedCopies.insert(job->id, {job->version, job->markVersion});
            warn(tr("工作区暂存失败，请检查原件是否变化及本机可用空间。请及时手动保存。"));
        }
        if (m_again) schedule();
    });
}

void WorkspaceController::finishClose(std::function<void(bool)> done) {
    if (!m_ready) return done(true);
    // 此时所有保存和丢弃确认均已结束，清单只记录要重开的文件，不带已丢弃的修改。
    const auto tabs = collect(true);
    const auto quarantined = m_quarantined;
    auto success = std::make_shared<bool>(false);
    m_tasks.submit([store = m_store, tabs, quarantined, success] { *success = store->commit(tabs, quarantined); },
        [done = std::move(done), success](bool ok) { done(ok && *success); });
}

} // namespace litetext
