#include "JsonConfigStore.h"
#include "core/io/AtomicFileWriter.h"

#include <QFile>
#include <QJsonDocument>

namespace litetext {

static constexpr qint64 kMaxConfigBytes = 16 * 1024 * 1024;
static QJsonDocument readConfig(const QString& path, bool* fullyRead = nullptr) {
    if (fullyRead) *fullyRead = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxConfigBytes) return {};
    auto bytes = file.read(kMaxConfigBytes + 1);
    if (bytes.size() > kMaxConfigBytes || file.error() != QFileDevice::NoError ||
        !file.atEnd() || bytes.size() != file.size()) return {};
    if (fullyRead) *fullyRead = true;
    if (bytes.startsWith("\xef\xbb\xbf")) bytes.remove(0, 3);
    return QJsonDocument::fromJson(bytes);
}

std::optional<QJsonObject> JsonConfigStore::readObject(const QString& path, bool* fullyRead) {
    const auto doc = readConfig(path, fullyRead);
    if (!doc.isObject()) return std::nullopt;
    return doc.object();
}

bool JsonConfigStore::writeObject(const QString& path, const QJsonObject& obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return bytes.size() <= kMaxConfigBytes && AtomicFileWriter::writeBytes(path, bytes, /*createParentDirs=*/true).error == SaveError::None;
}

std::optional<QJsonArray> JsonConfigStore::readArray(const QString& path, bool* fullyRead) {
    const auto doc = readConfig(path, fullyRead);
    if (!doc.isArray()) return std::nullopt;
    return doc.array();
}

bool JsonConfigStore::writeArray(const QString& path, const QJsonArray& arr) {
    const QByteArray bytes = QJsonDocument(arr).toJson(QJsonDocument::Indented);
    return bytes.size() <= kMaxConfigBytes && AtomicFileWriter::writeBytes(path, bytes, /*createParentDirs=*/true).error == SaveError::None;
}

} // namespace litetext
