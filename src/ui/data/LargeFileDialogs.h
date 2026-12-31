#pragma once

#include "DataTools.h"
#include "core/io/LargeFileOps.h"
#include <memory>

class QWidget;

namespace litetext::data::largefileui {

QString formatBytes(qint64 bytes);
bool parseByteAmount(const QString& raw, qint64& out);
std::shared_ptr<const PagedFile> resolveSourceFile(MainWindow* w, const QString& path, QString& err);
bool confirmOutput(MainWindow* w, QWidget* dialog, const QString& path);
bool runWithProgress(QWidget* parent,
                     const QString& title,
                     const QString& label,
                     std::function<ExternalOpResult(const std::atomic<bool>&, const LargeFileOps::Progress&)> work,
                     ExternalOpResult& outResult);

void showExternalSortDedupeDialog(MainWindow* w);
void showSplitFileDialog(MainWindow* w);
void showMergeFilesDialog(MainWindow* w);

} // namespace litetext::data::largefileui
