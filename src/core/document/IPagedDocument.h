#pragma once

#include <QtGlobal>
#include <cstdint>
#include <memory>

namespace litetext {

class PagedFile;

// 分页快照、保存锁和全文件坐标只由支持分页的文档实现。
class IPagedDocument {
public:
    virtual ~IPagedDocument() = default;
    virtual void lockPagedSave(bool locked) = 0;
    virtual std::shared_ptr<const PagedFile> pagedSnapshot() const = 0;
    virtual int64_t lineOffset() const = 0;
    virtual qint64 totalBytes() const = 0;
    virtual qint64 indexedLines() const = 0;
};

} // namespace litetext
