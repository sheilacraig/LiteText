#pragma once
#include "core/io/PagedFile.h"
#include <QHash>
#include <QStringList>
#include <QRegularExpression>
#include <memory>

namespace litetext::data {
using Stop = std::atomic<bool>;
using Row = QStringList;
enum class Sort { Text, Numeric, Date, IP, Length, Frequency, Random };
enum class Transform { Plain, Split, Merge, Combine, Join, Transpose, Pivot, Unpivot };
struct Export {
    char separator = ',';
    QVector<int> columns;
    Transform transform = Transform::Plain;
    int key = 0, other = 1, value = 2;
    QString argument;
    bool escapeFormulas = false;
};
class Table {
  public:
    static constexpr int maxFields = 65536;
    static constexpr qint64 maxRecordBytes = 64 * 1024 * 1024;
    // 首行作为表头，order 始终保存原始记录号。排序、筛选不改变单元格的身份。
    QVector<int> order;
    Row header;
    QString error;
    char separator = ',';
    bool bom = false;
    int inconsistent = 0;
    int lastSortInvalid = 0;
    bool open(const QString& path, char sep, const Stop& stop, std::function<void(Table)> preview = {});
    bool parse(QByteArray data, char sep, const Stop& stop, int chunkSize = 256 * 1024);
    int rows() const { return offsets.size(); }
    void resetRows();
    Row row(int id) const;
    QString cell(int id, int col) const;
    bool edit(int id, int col, const QString& text);
    bool filter(int col, const QRegularExpression& re, bool exclude, const Stop& stop);
    bool sort(int col, Sort mode, bool descending, const QString& format, const Stop& stop);
    bool fill(int col, int first, int count, const QString& pattern, qint64 start, qint64 step, const Stop& stop);
    bool write(const Export& spec, const PagedFile::Sink& sink, const Stop& stop, const Table* right = nullptr) const;
    static QByteArray encode(const Row& row, char sep, bool escapeFormulas = false);
    static QByteArray encodeField(const QString& value, char sep, bool escapeFormulas = false);
    static QString infer(const QString& source, const QString& sample);
    bool unchanged() const { return disk.path.isEmpty() || disk.unchanged(); }
    QString path() const { return disk.path; }
    qint64 indexBytes() const { return bases.size() * 8 + offsets.size() * 4; }
    bool hasEdits() const { return !changes.isEmpty(); }
    bool isOriginalOrder() const {
        for (int i = 0; i < order.size(); ++i)
            if (order.at(i) != i + 1) return false;
        return true;
    }

  private:
    enum RowEnding : quint8 { EndingNone = 0, EndingLf, EndingCr, EndingCrLf };
    bool scan(const Stop& stop, int chunkSize, const std::function<void(Table)>& preview);
    QByteArrayView record(int id) const;
    QByteArray rowEnding(int id) const;
    static QByteArray field(QByteArrayView raw, char sep, int target, Row* all);
    qint64 position(int i) const { return bases[i / 256] + offsets[i]; }
    PagedFile disk;
    QByteArray memory;
    QVector<qint64> bases;
    QVector<quint32> offsets;
    QVector<quint8> rowEndings;
    qint64 length = 0;
    mutable qint64 cacheStart = -1;
    mutable QByteArray cache;
    QHash<int, QHash<int, QString>> changes;
    QByteArray eol = "\r\n";
    bool trailing = false;
};
} // namespace litetext::data
