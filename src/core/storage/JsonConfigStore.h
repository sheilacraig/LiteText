#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <optional>

namespace litetext {

// Crash-safe JSON persistence built on AtomicFileWriter.
class JsonConfigStore {
public:
    static std::optional<QJsonObject> readObject(const QString& path, bool* fullyRead = nullptr);
    static bool writeObject(const QString& path, const QJsonObject& obj);

    static std::optional<QJsonArray> readArray(const QString& path, bool* fullyRead = nullptr);
    static bool writeArray(const QString& path, const QJsonArray& arr);
};

} // namespace litetext
