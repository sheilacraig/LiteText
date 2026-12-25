#pragma once

#include "DataTools.h"
#include "core/async/SerialTaskQueue.h"
#include "core/data/Query.h"
#include "core/text/ReplaceOrchestrator.h"
#include "core/io/LargeFileOps.h"
#include <QDockWidget>
#include <QTimer>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

namespace litetext::data {

class SearchPanel final : public QDockWidget {
public:
    explicit SearchPanel(MainWindow* host);
    ~SearchPanel() override;
    void select(int index, bool dir);
    bool isWriting() const { return writing && bool(stop); }
    void cancelReadOnlyTask();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    struct Inbox;
    struct Change;

    void buildControls();
    void updateOptions();
    void updateActions();
    void busy(bool active);
    void protectOutput(const QString& path);
    void invalidate();
    void drain();
    void run();
    void locate(QTreeWidgetItem* item);

    void applySelected();
    void applyToDocument(const QSet<int>& skip);
    void applyText(const QByteArray& bytes);
    void applyToFolder(std::shared_ptr<QVector<Change>> jobs);
    void applyToPagedFile();
    void exportReplacements(std::shared_ptr<const PagedFile> snap, const Query& q, const QString& outPath);
    void collect();
    void collectPaged();

    QObject* pathObserver = nullptr;
    MainWindow* w;
    QWidget* directoryRow;
    QWidget* conditions;
    QComboBox* mode;
    QComboBox* scope;
    QComboBox* encoding;
    QLineEdit* directory;
    QLineEdit* mask;
    QLineEdit* omit;
    QPlainTextEdit* pattern;
    QLineEdit* replace;
    QCheckBox* sensitive;
    QCheckBox* invert;
    QCheckBox* any;
    QSpinBox* distance;
    QTreeWidget* list;
    QLabel* status;
    QPushButton* preview;
    QPushButton* apply;
    QPushButton* extract;
    QPushButton* cancel;

    ReplaceOrchestrator replacement;
    SerialTaskQueue tasks;
    QTimer tick;
    std::shared_ptr<std::atomic<bool>> stop;
    std::shared_ptr<Inbox> inbox;
    QVector<FilePreview> files;
    Query plan;
    uint64_t docId = 0, version = 0, previewVersion = 0;
    qint64 start = 0, length = 0, hitCount = 0;
    QString source, output;
    QVector<Edit> edits;
    QVector<LargeHit> pagedHits;
    std::shared_ptr<const PagedFile> pagedFile;
    QMetaObject::Connection locateConn, cancelLocateConn;
    void stopLocating() {
        disconnect(locateConn);
        disconnect(cancelLocateConn);
    }
    bool pagedMode = false;
    bool pagedTruncated = false;
    bool folder = false;
    bool writing = false;
    int failures = 0;
};

} // namespace litetext::data
