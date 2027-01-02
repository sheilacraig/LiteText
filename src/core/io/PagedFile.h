#pragma once

#include "core/document/FileMetadata.h"
#include <QByteArray>
#include <QVector>
#include <atomic>
#include <functional>

namespace litetext {

// 按逻辑字节寻址。原文段只保存磁盘区间，新增段共享用户实际修改的字节。
class PagedFile {
public:
    static constexpr qint64 windowSize = 256 * 1024;
    struct Piece {
        qint64 offset;
        qint64 length;
        QByteArray added;
    };
    struct Index {
        QVector<qint64> checkpoints;
        qint64 stride = 256;
        qint64 lines = 1;
        bool complete = false;
    };
    struct Page {
        qint64 start = 0;
        qint64 lineOffset = -1;
        bool startsMidLine = false;
        QByteArray bytes;
        QString error;
    };
    using Sink = std::function<bool(const char*, int)>;
    QString path;
    FileDiskMeta source;
    bool bom = false;
    QVector<Piece> pieces;
    QVector<qint64> pieceEnds;
    qint64 size = 0;

    static PagedFile open(const QString& path);
    static PagedFile fromInspected(const QString& path, const FileDiskMeta& source, bool bom);
    static Page firstPage(const QByteArray& prefix, qint64 payloadSize);
    static Page readSlice(const QString& path, qint64 offset, qint64 length);
    static QString indexCachePath(const QString& path);
    QString indexCachePath() const { return indexCachePath(path); }
    bool valid() const { return source.exists && !path.isEmpty(); }
    bool unchanged() const;
    bool matchesOriginalDisk() const;
    bool isUnmodifiedDisk() const { return matchesOriginalDisk() && unchanged(); }
    void rebuildPieceIndex();
    bool loadIndexCache(Index& out) const;
    bool saveIndexCache(const Index& idx) const;
    bool stream(qint64 start, qint64 length, const Sink& sink) const;
    QByteArray read(qint64 start, qint64 length) const;
    Page page(qint64 offset, bool backward = false) const;
    void replace(qint64 start, qint64 length, const QByteArray& text);
    Index index(const std::atomic<bool>& stop) const;
    qint64 lineOffsetAt(const Index& idx, qint64 position, const std::atomic<bool>& stop) const;
    qint64 positionOfLine(const Index& idx, qint64 line, const std::atomic<bool>& stop) const;
    struct Match {
        qint64 start = -1, end = -1, count = 0;
    };
    Match search(const QByteArray& needle, qint64 origin, bool forward, bool matchCase,
                 bool countOnly, const std::atomic<bool>& stop, bool wrap = true) const;
    QPair<qint64,qint64> lineBounds(qint64 position, const std::atomic<bool>& stop) const;
    qint64 find(const QByteArray& needle, qint64 start, bool forward, const std::atomic<bool>& stop) const;
    bool writeDiff(const QString& target) const;
    bool readDiff(const QString& diff);

private:
    qint64 findChecked(const QByteArray& needle, qint64 start, bool forward, const std::atomic<bool>& stop,
                       bool* ioErrorOut) const;
};

} // namespace litetext
