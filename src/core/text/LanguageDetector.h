#pragma once

#include "TextLanguage.h"
#include <QByteArrayView>

namespace litetext {

struct LanguageDetection {
    TextLanguage language = TextLanguage::PlainText;
    int confidence = 0;
};

// 识别只使用有界样本；扩展名优先，未知扩展名和纯文本文件再分析内容。
class LanguageDetector {
public:
    static constexpr qsizetype kSampleBytes = 64 * 1024;
    static LanguageDetection detect(const QString& fileName, QByteArrayView sample, bool complete = true);
};

} // namespace litetext
