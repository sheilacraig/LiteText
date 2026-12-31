#pragma once

#include <QObject>
#include <QCryptographicHash>
#include <QFile>

namespace litetext {

class PhaseTwoTests : public QObject {
    Q_OBJECT
    static QByteArray digest(const QString& path) {
        QFile f(path);
        QCryptographicHash h(QCryptographicHash::Sha256);
        if (!f.open(QIODevice::ReadOnly) || !h.addData(&f)) return {};
        return h.result();
    }

private slots:
    void textStylesToolBar();
    void localStyles();
    void styleEditing();
    void preserveBatchMarks();
    void splitImeAndMarkers();
    void pagedNoOpAndSharedScroll();
    void horizontalScrollToWholeLine();
    void styleRendering();
    void pageBoundaries();
    void pagedLifecycle();
    void transformations();
    void editingCommands();
    void inlineConfidence();
    void completionAndHistory();
    void applyChunksAndRollback();
    void largeDisk();
    void cleaningSpeed();
    void cleaningInterface();
    void plainTextActivatesStylesOnDemand();
    void legacyEncoding();
    void gb18030ConversionChecksUtf8Tail();
    void styleReviewFixes();
};

} // namespace litetext
