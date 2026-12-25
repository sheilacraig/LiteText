#pragma once

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <cstdint>
#include <vector>

namespace litetext {
class IDocument;
class IEditorView;
class MainWindow;

namespace bench {

template <typename Pred>
bool waitUntil(Pred&& pred, int timeoutMs) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        if (pred()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return pred();
}

double medianOf(std::vector<double> vals);
double percentileOf(std::vector<double> vals, double p);
IEditorView* openThroughWindow(MainWindow& window, const QString& path);
QByteArray computeDocumentSha256(const IDocument* doc);

bool generateChineseDictFile(const QString& path, int64_t targetBytes);
bool generateSearchSample(const QString& path, int64_t totalBytes, int64_t markerOffset, const QByteArray& marker);
bool generateReplaceSample(const QString& path, int64_t totalBytes, int markerCount, const QByteArray& marker);
bool generateHighHitSample(const QString& path, int lineCount);

} // namespace bench
} // namespace litetext
