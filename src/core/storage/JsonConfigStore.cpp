#include "JsonConfigStore.h"
#include "core/io/AtomicFileWriter.h"

#include <QFile>
#include <QJsonDocument>

namespace litetext {

std::optional<QJsonObject> JsonConfigStore::readObject(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return std::nullopt;
    return doc.object();
}

bool JsonConfigStore::writeObject(const QString& path, const QJsonObject& obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return AtomicFileWriter::writeBytes(path, bytes, /*createParentDirs=*/true).error == SaveError::None;
}

std::optional<QJsonArray> JsonConfigStore::readArray(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isArray()) return std::nullopt;
    return doc.array();
}

bool JsonConfigStore::writeArray(const QString& path, const QJsonArray& arr) {
    const QByteArray bytes = QJsonDocument(arr).toJson(QJsonDocument::Indented);
    return AtomicFileWriter::writeBytes(path, bytes, /*createParentDirs=*/true).error == SaveError::None;
}

} // namespace litetext
