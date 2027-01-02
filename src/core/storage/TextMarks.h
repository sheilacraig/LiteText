#pragma once

#include <QMap>
#include <QString>
#include <QVector>
#include <functional>

namespace litetext {

// 坐标以解码后的全文 UTF-8 字节为单位，左闭右开。颜色采用 Scintilla 的 BGR 整数。
class TextMarks {
public:
    enum Attribute { Foreground, Background, Bold=2, Italic=4, Underline=8, Strike=16, Clear=32 };
    struct Style {
        int fore=-1, back=-1, flags=0;
        bool operator==(const Style&) const = default;
    };
    struct Span {
        qint64 start, end;
        Style style;
        bool operator==(const Span&) const = default;
    };
    using Spans=QVector<Span>;
    using Range=QPair<qint64,qint64>;

    const Spans& spans() const { return m_spans; }
    bool covers(const QVector<Range>& ranges, Attribute flag) const;
    bool apply(QVector<Range> ranges, Attribute attribute, int color, int step);
    void splice(qint64 start, qint64 length, bool insertion, int step, bool undo, bool redo, bool grouped=false);
    void recordBatch(int first, int end, const Spans& before);
    bool hasHistory() const { return !m_batches.isEmpty() || !m_deleted.isEmpty() || !m_undoneInserts.isEmpty() || !m_undo.isEmpty() || !m_redo.isEmpty(); }
    bool canStep(int step, bool redo) const;
    void move(int step, bool redo);
    void clearRedo() { m_redo.clear(); }
    void resetHistory();
    void reset(Spans spans={});
    static QString draftKey(const QString& draftId) { return QStringLiteral("draft:") + draftId; }
    static QString storagePath(const QString& key);
    static bool remove(const QString& key);
    static bool write(const QString& key, const QString& revision, const Spans& spans,
                      const std::function<bool()>& shouldWrite = {});
    static bool read(const QString& key, const QString& revision, qint64 length, Spans& spans);
private:
    struct Change { int step; Spans before, after; };
    Spans m_spans;
    QVector<Change> m_undo,m_redo;
    QMap<int,Change> m_batches;
    struct Deleted { qint64 start, length; Spans spans; };
    struct Deletions {
        QVector<Deleted> entries;
        qsizetype cost = 0;
    };
    QMap<int,Deletions> m_deleted, m_undoneInserts;
};

} // namespace litetext
