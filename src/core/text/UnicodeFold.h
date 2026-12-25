#pragma once

#include <QByteArrayView>

namespace litetext::unicode {

void initializeFold();
// 返回折叠后的字节视图，width 始终记录原文的 UTF-8 字节数。
QByteArrayView foldNonAscii(QByteArrayView text, qsizetype pos, qsizetype& width);

} // namespace litetext::unicode
