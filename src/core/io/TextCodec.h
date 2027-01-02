#pragma once
#include "core/document/FileMetadata.h"
#include <QByteArrayView>
#include <QVector>
#include <atomic>
#include <functional>

namespace litetext {

class TextCodec {
public:
    static PreflightResult inspect(const QString& path, const FileLimits& limits, const std::atomic<bool>* cancel);
    // 按块交付解码后的 UTF-8 字节，不在内存保留整份文件。
    static bool streamDecoded(const QString& path, const std::atomic<bool>& stop,
                              const std::function<bool(QByteArrayView)>& consume, QString& error);
    static SaveResult save(const QString& path, const QString& name, bool bom,
                           const FileDiskMeta* expected, const QVector<QByteArray>& chunks,
                           const std::function<bool(SaveResult&)>& validateInputs = {},
                           bool allowHardLinkBreak = false);
    static QByteArray encode(const QString& text, const QString& name, bool* valid);
};

} // namespace litetext
