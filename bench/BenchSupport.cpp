#include "BenchSupport.h"
#include "core/document/IEditorView.h"
#include "ui/MainWindow.h"
#include <QCryptographicHash>
#include <QFile>
#include <algorithm>

namespace litetext::bench {

double medianOf(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const size_t n = vals.size();
    return (n % 2 == 1) ? vals[n / 2] : (vals[n / 2 - 1] + vals[n / 2]) * 0.5;
}

double percentileOf(std::vector<double> vals, double p) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const size_t idx = std::min(vals.size() - 1, static_cast<size_t>((vals.size() - 1) * p));
    return vals[idx];
}

// 走与文件菜单、拖放相同的异步路径，计时覆盖实际挂接和可编辑状态。
IEditorView* openThroughWindow(MainWindow& window, const QString& path) {
    window.requestOpenFile(path, false);
    if (!waitUntil([&]() { return !window.isOpeningFile(); }, 10000)) {
        window.cancelFileOpen();
        return nullptr;
    }
    auto* view = window.currentView();
    return view && view->document()->filePath() == path && !view->document()->isReadOnly() ? view : nullptr;
}

QByteArray computeDocumentSha256(const IDocument* doc) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!doc) return {};
    doc->streamAllBytes([&hash](const char* data, int len) -> bool {
        hash.addData(QByteArrayView(data, len));
        return true;
    });
    return hash.result();
}

bool generateChineseDictFile(const QString& path, int64_t targetBytes) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const QByteArray baseLine = QStringLiteral("词条释义：今日天气晴朗，微风和煦，适合校对字词典与语料清洗。\r\n").toUtf8();
    QByteArray block;
    block.reserve(1024 * 1024);
    while (block.size() + baseLine.size() <= 1024 * 1024) {
        block.append(baseLine);
    }

    int64_t written = 0;
    while (written + block.size() <= targetBytes) {
        if (f.write(block) != block.size()) return false;
        written += block.size();
    }
    while (written + baseLine.size() <= targetBytes) {
        if (f.write(baseLine) != baseLine.size()) return false;
        written += baseLine.size();
    }
    const int64_t rem = targetBytes - written;
    if (rem > 0) {
        QByteArray tail(static_cast<int>(rem), 'a');
        if (rem >= 2) {
            tail[static_cast<int>(rem) - 2] = '\r';
            tail[static_cast<int>(rem) - 1] = '\n';
        }
        f.write(tail);
    }
    return f.flush();
}

bool generateSearchSample(const QString& path, int64_t totalBytes, int64_t markerOffset, const QByteArray& marker) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const QByteArray line(98, 'x');
    const QByteArray fullLine = line + "\r\n";
    QByteArray chunk;
    chunk.reserve(1000 * 1000);
    for (int i = 0; i < 10000; ++i) chunk.append(fullLine);

    int64_t written = 0;
    while (written < totalBytes) {
        const int64_t toWrite = std::min<int64_t>(chunk.size(), totalBytes - written);
        if (markerOffset >= written && markerOffset + marker.size() <= written + toWrite) {
            QByteArray mod = chunk.left(static_cast<int>(toWrite));
            const int rel = static_cast<int>(markerOffset - written);
            for (int k = 0; k < marker.size(); ++k) mod[rel + k] = marker[k];
            f.write(mod);
        } else {
            f.write(chunk.constData(), toWrite);
        }
        written += toWrite;
    }
    return f.flush();
}

bool generateReplaceSample(const QString& path, int64_t totalBytes, int markerCount, const QByteArray& marker) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;

    const int64_t stride = totalBytes / markerCount;
    QByteArray block(static_cast<int>(stride), 'a');
    for (int pos = 98; pos + 1 < block.size(); pos += 100) {
        block[pos] = '\r';
        block[pos + 1] = '\n';
    }
    for (int k = 0; k < marker.size() && k < 90; ++k) {
        block[k] = marker[k];
    }
    for (int i = 0; i < markerCount; ++i) {
        if (f.write(block) != block.size()) return false;
    }
    return f.flush();
}

// 21 MB file with exactly 1,000,000 occurrences of "KWD" (21 bytes per line)
bool generateHighHitSample(const QString& path, int lineCount) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray line("0123456789_KWD_1234\r\n"); // 21 bytes
    QByteArray batch;
    batch.reserve(line.size() * 10000);
    for (int i = 0; i < 10000; ++i) batch.append(line);

    int remaining = lineCount;
    while (remaining >= 10000) {
        if (f.write(batch) != batch.size()) return false;
        remaining -= 10000;
    }
    while (remaining-- > 0) {
        if (f.write(line) != line.size()) return false;
    }
    return f.flush();
}

} // namespace litetext::bench
