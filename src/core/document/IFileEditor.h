#pragma once

#include "FileMetadata.h"
#include "EolStyle.h"
#include <QByteArray>
#include <cstdint>

namespace litetext {

class IFileEditor {
public:
    virtual ~IFileEditor() = default;
    virtual void setUntitledName(const QString& name) = 0;
    virtual PreflightResult loadFromFile(const QString& path, const FileLimits& limits = FileLimits{}) = 0;
    // 同步底层入口；界面命令通过 DocumentManager 异步保存。
    virtual SaveResult saveToFile(const QString& targetPath, bool checkExternalModification) = 0;
    virtual bool acceptSavedSnapshot(const QString& path, const FileDiskMeta& meta, uint64_t savedVersion) = 0;
    virtual void setInitialContent(const QByteArray& utf8, bool markClean) = 0;
    virtual void setDefaultEolStyle(EolStyle eol) = 0;
    virtual void setReadOnlyMode(bool readOnly) = 0;
    virtual const FileDiskMeta& diskMeta() const = 0;
    virtual void refreshDiskMeta() = 0;
    virtual bool hasExternalModification() const = 0;
};

} // namespace litetext
