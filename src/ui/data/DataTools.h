#pragma once
#include <QString>
namespace litetext {
class MainWindow;
namespace data {
void install(MainWindow* w);
void openSearch(MainWindow* w, int mode, bool directory);
void installLargeFileTools(MainWindow* w);
void showLargeFileController(MainWindow* w);
void showTable(MainWindow* w, const QString& path, bool current = false);
void showAssistant(MainWindow* w);
bool hasActiveDiskWrite(MainWindow* w);
void beginBackgroundDiskWrite();
void endBackgroundDiskWrite();
void cancelBackgroundTasks(MainWindow* w);
} // namespace data
} // namespace litetext
