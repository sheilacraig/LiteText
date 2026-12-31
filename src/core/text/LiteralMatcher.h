#pragma once

#include <QByteArrayView>
#include <atomic>
#include <cstdint>
#include <functional>

namespace litetext {

// 提前初始化编辑器共用的 Unicode 表，后台扫描只读这些表。
void initializeLiteralMatching();

// 返回原始 UTF-8 的完整字符区间；默认非重叠，反向查找允许重叠以取最右命中。
bool scanLiteralMatches(QByteArrayView text, QByteArrayView query, bool matchCase,
                        const std::function<bool(int64_t, int64_t)>& visit,
                        const std::atomic<bool>* cancelled = nullptr, bool allowOverlap = false);

} // namespace litetext
