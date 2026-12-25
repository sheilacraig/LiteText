#pragma once
#include "core/document/FileMetadata.h"
#include <QVector>
#include <atomic>
#include <functional>

namespace litetext {

class TextCodec {
public:
    static PreflightResult inspect(const QString& path, const FileLimits& limits, const std::atomic<bool>* cancel);
    static SaveResult save(const QString& path, const QString& name, bool bom,
                           const FileDiskMeta* expected, const QVector<QByteArray>& chunks,
                           const std::function<bool(SaveResult&)>& validateInputs = {});
    static QByteArray encode(const QString& text, const QString& name, bool* valid);
};

} // namespace litetext
