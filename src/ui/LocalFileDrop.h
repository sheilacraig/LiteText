#pragma once

#include <QFileInfo>
#include <QMimeData>
#include <QUrl>

namespace litetext {

inline bool isLocalFileUrl(const QUrl& url) {
    return url.isLocalFile() && QFileInfo(url.toLocalFile()).isFile();
}

inline bool hasLocalFileUrls(const QMimeData* mime) {
    if (!mime || !mime->hasUrls()) return false;
    for (const QUrl& url : mime->urls()) {
        if (isLocalFileUrl(url)) return true;
    }
    return false;
}

} // namespace litetext
