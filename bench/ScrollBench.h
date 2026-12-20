#pragma once

#include <QStringList>

// 实测指定本地文件的滚动条拖动，只输出结构、耗时和内存指标，不输出正文。
int runScrollBenchmark(const QStringList& arguments);
