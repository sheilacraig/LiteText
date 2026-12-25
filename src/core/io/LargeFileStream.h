#pragma once

#include "LargeFileOps.h"
#include "FileIO.h"
#include "Utf8Validator.h"
#include <QFile>
#include <cstring>

namespace litetext::largefile {

inline constexpr qint64 kMaxLineBytes = 64 * 1024 * 1024;

QString decodeBody(QByteArrayView bytes);
QString resolveTempBase(const QString& preferred, const QString& fallbackFile);

// 记录写端的逻辑长度，防止临时文件恰在记录边界截断后被当作正常 EOF。
struct TempChunk {
    QString path;
    qint64 bytes = 0;

    bool finish(QFile& file, QString& error) {
        bytes = file.pos();
        if (bytes < 0 || file.error() != QFileDevice::NoError || !file.flush() ||
            file.error() != QFileDevice::NoError || file.size() != bytes) {
            error = QStringLiteral("临时文件写入不完整：%1（%2）").arg(file.fileName(), file.errorString());
            return false;
        }
        path = file.fileName();
        file.close();
        return true;
    }
};

class TempInput final : public QFile {
public:
    explicit TempInput(const TempChunk& chunk) : QFile(chunk.path), expectedBytes(chunk.bytes) {}
    bool openChecked() { return open(QIODevice::ReadOnly) && size() == expectedBytes; }
    bool complete() const { return error() == NoError && pos() == expectedBytes && atEnd(); }

private:
    qint64 expectedBytes;
};

// 开始处理时锁定目标版本。写临时文件前、提交前都验证取消信号和输入版本。
class GuardedOutput {
public:
    GuardedOutput(const QString& path, const std::atomic<bool>& stop)
        : path_(path), expected_(FileIO::queryDiskMeta(path)), stop_(stop) {}

    template<class Provider, class Check>
    SaveResult save(bool bom, Provider&& provide, Check&& unchanged) const {
        return FileIO::atomicSave(path_, bom, &expected_, provide, [&](SaveResult& err) {
            if (!stop_ && unchanged() && !stop_) return true;
            err.error = stop_ ? SaveError::Aborted : SaveError::ExternallyModified;
            err.errorMessage = stop_ ? QStringLiteral("已取消") : QStringLiteral("源文件发生变化，未提交输出。");
            return false;
        });
    }

    template<class Provider>
    SaveResult save(const PagedFile& file, Provider&& provide) const {
        return save(file.bom, provide, [&] { return file.unchanged(); });
    }
private:
    QString path_;
    FileDiskMeta expected_;
    const std::atomic<bool>& stop_;
};

struct LineView {
    qint64 byteStart = 0;
    qint64 lineNumber = 1; // 1-based
    QByteArrayView body;
    QByteArrayView eol;
};

// 流式按行读取 PagedFile，正确处理跨 2 MiB 块的 CRLF、单独 CR 与无尾换行。
template <typename OnLine>
bool streamLines(const PagedFile& file,
                 const std::atomic<bool>& stop,
                 QString& errorOut,
                 const LargeFileOps::Progress& onProgress,
                 OnLine&& onLine) {
    QByteArray carry;
    qint64 carryStart = 0;
    qint64 lineNo = 1;
    qint64 processed = 0;
    bool pendingCr = false;
    bool aborted = false;
    Utf8StreamValidator utf8;

    auto emitLine = [&](qint64 startByte, QByteArrayView body, QByteArrayView eol) -> bool {
        LineView lv{startByte, lineNo++, body, eol};
        if (!onLine(lv)) {
            aborted = true;
            return false;
        }
        return true;
    };

    const bool ok = file.stream(0, file.size, [&](const char* data, int n) {
        if (stop) return false;
        // 严格校验全文件 UTF-8 与二进制 NUL，绝不在中途静默替换损字。
        if (n > 0) {
            if (std::memchr(data, '\0', size_t(n)) != nullptr) {
                errorOut = QStringLiteral("偏移 %1 附近检测到二进制 NUL 字节，已中止操作以防静默损字。").arg(processed);
                aborted = true;
                return false;
            }
            if (!utf8.feed(reinterpret_cast<const uint8_t*>(data), size_t(n), processed)) {
                errorOut = QStringLiteral("偏移 %1 检测到无效 UTF-8 字节序列，已中止操作以防静默损字。").arg(utf8.errorOffset());
                aborted = true;
                return false;
            }
        }
        int i = 0;
        if (pendingCr) {
            pendingCr = false;
            if (n > 0 && data[0] == '\n') {
                if (!emitLine(carryStart, carry, "\r\n")) return false;
                carry.clear();
                carryStart = processed + 1;
                i = 1;
            } else {
                if (!emitLine(carryStart, carry, "\r")) return false;
                carry.clear();
                carryStart = processed;
            }
        }
        while (i < n) {
            if (stop) return false;
            const char* segStart = data + i;
            const int rem = n - i;
            // 寻找下一个 \r 或 \n
            int rel = -1;
            for (int k = 0; k < rem; ++k) {
                if (segStart[k] == '\n' || segStart[k] == '\r') {
                    rel = k;
                    break;
                }
            }
            if (rel < 0) {
                if (carry.size() + rem > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                if (carry.isEmpty()) carryStart = processed + i;
                carry.append(segStart, rem);
                i = n;
                break;
            }
            const char eolChar = segStart[rel];
            const qint64 lineStart = carry.isEmpty() ? (processed + i) : carryStart;
            if (eolChar == '\r' && i + rel + 1 == n) {
                if (carry.size() + rel > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                if (carry.isEmpty()) carryStart = processed + i;
                carry.append(segStart, rel);
                pendingCr = true;
                i = n;
                break;
            }
            const bool isCrLf = (eolChar == '\r' && segStart[rel + 1] == '\n');
            const QByteArrayView eolView = isCrLf ? QByteArrayView("\r\n", 2)
                                                  : (eolChar == '\r' ? QByteArrayView("\r", 1) : QByteArrayView("\n", 1));
            if (carry.isEmpty()) {
                if (!emitLine(lineStart, QByteArrayView(segStart, rel), eolView)) return false;
            } else {
                if (carry.size() + rel > kMaxLineBytes) {
                    errorOut = QStringLiteral("检测到超过 64 MiB 的超长单行，请先拆分文件或使用字面量查找。");
                    aborted = true;
                    return false;
                }
                carry.append(segStart, rel);
                if (!emitLine(lineStart, carry, eolView)) return false;
                carry.clear();
            }
            i += rel + (isCrLf ? 2 : 1);
            carryStart = processed + i;
        }
        processed += n;
        if (onProgress) onProgress(processed, file.size);
        return true;
    });

    if (stop) {
        errorOut = QStringLiteral("已取消");
        return false;
    }
    if (aborted) return false;
    if (!ok) {
        if (errorOut.isEmpty()) errorOut = QStringLiteral("源文件已变化或读取失败。");
        return false;
    }
    if (!utf8.finish(processed)) {
        errorOut = QStringLiteral("文件末尾（偏移 %1）存在不完整的 UTF-8 字节序列，已中止操作以防静默损字。").arg(utf8.errorOffset());
        return false;
    }
    if (pendingCr) {
        if (!emitLine(carryStart, carry, "\r")) return false;
        carry.clear();
    } else if (!carry.isEmpty()) {
        if (!emitLine(carryStart, carry, {})) return false;
        carry.clear();
    }
    return true;
}

} // namespace litetext::largefile
