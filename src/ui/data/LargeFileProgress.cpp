#include "LargeFileDialogs.h"
#include "core/async/SerialTaskQueue.h"
#include "core/io/FileIO.h"
#include "core/io/TextCodec.h"
#include "ui/MainWindow.h"
#include "ui/editor/ScintillaEditorView.h"
#include <QFileInfo>
#include <QLocale>
#include <QMessageBox>
#include <QPointer>
#include "TaskProgress.h"
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <limits>

namespace litetext::data::largefileui {

QString formatBytes(qint64 bytes) {
    const QLocale locale(QLocale::Chinese, QLocale::China);
    return locale.formattedDataSize(bytes, 2, QLocale::DataSizeIecFormat);
}

// 支持 "1048576" / "10 MB" / "2.5 GB" / "512 KB" 等人类可读字节输入
bool parseByteAmount(const QString& raw, qint64& out) {
    QString s = raw.trimmed().toUpper();
    if (s.isEmpty()) return false;
    s.remove(QLatin1Char(','));
    s.remove(QLatin1Char('_'));
    double mult = 1.0;
    auto strip = [&](const QString& suffix, double factor) {
        if (s.endsWith(suffix)) {
            s.chop(suffix.size());
            mult = factor;
            return true;
        }
        return false;
    };
    if (!strip("GIB", 1024.0 * 1024.0 * 1024.0) && !strip("GB", 1024.0 * 1024.0 * 1024.0) &&
        !strip("MIB", 1024.0 * 1024.0) && !strip("MB", 1024.0 * 1024.0) &&
        !strip("KIB", 1024.0) && !strip("KB", 1024.0) &&
        !strip("B", 1.0) && !strip("G", 1024.0 * 1024.0 * 1024.0) &&
        !strip("M", 1024.0 * 1024.0) && !strip("K", 1024.0)) {
        mult = 1.0;
    }
    bool ok = false;
    const double val = s.trimmed().toDouble(&ok);
    if (!ok || !std::isfinite(val) || val < 0.0) return false;
    const double scaled = val * mult;
    if (scaled > double(std::numeric_limits<qint64>::max() / 2)) return false;
    out = static_cast<qint64>(std::llround(scaled));
    return true;
}

std::shared_ptr<const PagedFile> resolveSourceFile(MainWindow* w, const QString& path, QString& err) {
    if (path.isEmpty() || !QFileInfo(path).isFile()) {
        err = QStringLiteral("请选择存在的源文件。");
        return {};
    }
    const auto key = FileIO::canonicalPathKey(path);
    for (int i = 0; i < w->tabCount(); ++i) {
        auto* view = w->scintillaViewAt(i);
        if (!view) continue;
        auto doc = view->scintillaDocument();
        if (!doc || doc->isUntitled() || FileIO::canonicalPathKey(doc->filePath()) != key) continue;
        if (doc->isApplyingReplacement() || doc->isPagedSaving() || view->isImeComposing()) {
            err = QStringLiteral("源文档正在编辑或保存，请完成操作后重试。");
            return {};
        }
        if (doc->isPaged()) {
            auto snapshot = doc->pagedSnapshot();
            if (!snapshot) err = QStringLiteral("无法取得源文档快照。");
            return snapshot;
        }
        if (doc->isModified()) {
            err = QStringLiteral("源文档存在未保存修改，请先保存文件。");
            return {};
        }
    }
    FileLimits limits;
    limits.forcePaged = true;
    const auto pre = TextCodec::inspect(path, limits, nullptr);
    if (pre.error != OpenError::None) {
        err = pre.errorMessage.isEmpty()
                  ? QStringLiteral("仅支持有效 UTF-8 文本文件，非 UTF-8 文件请先转码后再操作。")
                  : pre.errorMessage;
        return {};
    }
    auto opened = std::make_shared<PagedFile>(PagedFile::open(path));
    if (!opened->valid()) {
        err = QStringLiteral("无法打开源文件（仅支持存在的 UTF-8 本地文件）。");
        return {};
    }
    // 除首段外，额外抽检中段与尾段 UTF-8 有效性以尽早拒绝头部 ASCII、后部 GBK/二进制的文件
    // （实际流式处理期间 streamLines 仍会对全文件每个字节做严格 UTF-8 校验）。
    if (opened->size > 512 * 1024) {
        const qint64 midOff = opened->size / 2;
        const qint64 tailOff = std::max<qint64>(0, opened->size - 64 * 1024);
        for (qint64 probeOff : {midOff, tailOff}) {
            const auto sample = PagedFile::readSlice(path, probeOff, 64 * 1024);
            if (!sample.error.isEmpty()) {
                err = QStringLiteral("源文件非有效 UTF-8 文本（偏移 %1 校验失败），请先转码后再操作。").arg(probeOff);
                return {};
            }
        }
    }
    return opened;
}

bool confirmOutput(MainWindow* w, QWidget* dialog, const QString& path) {
    const auto key = FileIO::canonicalPathKey(path);
    for (int i = 0; i < w->tabCount(); ++i) {
        auto* view = w->viewAt(i);
        auto* doc = view ? view->document() : nullptr;
        if (!doc) {
            QMessageBox::warning(dialog, QStringLiteral("输出文件"), QStringLiteral("无法核对已打开的文件，已取消输出。"));
            return false;
        }
        const auto open = doc->filePath();
        if (!open.isEmpty() && FileIO::canonicalPathKey(open) == key) {
            QMessageBox::warning(dialog, QStringLiteral("输出文件"), QStringLiteral("目标已在编辑器中打开，请另选路径。"));
            return false;
        }
    }
    return !QFileInfo::exists(path) ||
           QMessageBox::question(dialog, QStringLiteral("确认覆盖"), QStringLiteral("覆盖已有文件 %1？").arg(path),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

bool runWithProgress(QWidget* parent,
                     const QString& title,
                     const QString& label,
                     std::function<ExternalOpResult(const std::atomic<bool>&, const LargeFileOps::Progress&)> work,
                     ExternalOpResult& outResult) {
    auto stop = std::make_shared<std::atomic<bool>>(false);
    auto pctAtomic = std::make_shared<std::atomic<int>>(0);
    auto res = std::make_shared<ExternalOpResult>();
    TaskProgress progress(label, 100, parent, *stop);
    progress.setWindowTitle(title);
    progress.setValue(0);
    QTimer poll(&progress);
    poll.setInterval(40);
    QObject::connect(&poll, &QTimer::timeout, &progress, [&progress, pctAtomic] {
        progress.setValue(pctAtomic->load(std::memory_order_relaxed));
    });
    poll.start();

    SerialTaskQueue queue;
    struct WriteGuard {
        WriteGuard() { beginBackgroundDiskWrite(); }
        ~WriteGuard() { endBackgroundDiskWrite(); }
    };
    queue.submit(
        [work = std::move(work), stop, pctAtomic, res, guard = std::make_shared<WriteGuard>()]() {
            (void)guard;
            *res = work(*stop, [stop, pctAtomic](qint64 done, qint64 total) {
                if (*stop || total <= 0) return;
                const int pct = int(std::min<qint64>(99, done * 100 / total));
                pctAtomic->store(pct, std::memory_order_relaxed);
            });
            if (!*stop && res->ok) pctAtomic->store(100, std::memory_order_relaxed);
        },
        [&progress, res](bool ok) {
            if (!ok && res->error.isEmpty()) res->error = QStringLiteral("后台任务执行异常。");
            progress.complete();
        });

    // 取消与原子提交可能交错。任务确实完成且已经提交，或取消时存在未能回收的部分输出时，仍需向用户展示结果/警告。
    const bool waited = progress.waitForTask();
    const bool hasPartialWarning = progress.isFinished() && !res->outputFiles.isEmpty() && !res->error.isEmpty();
    if (!waited && !hasPartialWarning && (!progress.isFinished() || !res->ok)) return false;
    outResult = std::move(*res);
    return true;
}

} // namespace litetext::data::largefileui
