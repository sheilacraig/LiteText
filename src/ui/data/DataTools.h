#pragma once
#include <QString>
namespace litetext {
class MainWindow;
namespace data {
void install(MainWindow* w);
void showTable(MainWindow* w, const QString& path, bool current = false);
void showAssistant(MainWindow* w);
} // namespace data
} // namespace litetext
