#pragma once

#include <QWidget>

class QLabel;

namespace litetext {

// Non-intrusive notification banner displayed when an open file changes externally on disk.
class ExternalChangeBanner : public QWidget {
    Q_OBJECT
public:
    explicit ExternalChangeBanner(QWidget* parent = nullptr);

    void showForDocument(const QString& displayName);

signals:
    void reloadRequested();
    void ignoreRequested();

private:
    void applyTheme();

    QLabel* m_label = nullptr;
};

} // namespace litetext
