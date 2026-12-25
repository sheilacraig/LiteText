#include "core/text/UnicodeFold.h"
#include "CaseConvert.h"
#include "UniConversion.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string_view>

namespace litetext::unicode {

void initializeFold() {
    static std::once_flag initialized;
    std::call_once(initialized, [] { Scintilla::Internal::ConverterFor(Scintilla::Internal::CaseConversion::fold); });
}

QByteArrayView foldNonAscii(QByteArrayView text, qsizetype pos, qsizetype& width) {
    const auto lead = static_cast<unsigned char>(text[pos]);
    using namespace Scintilla::Internal;
    const auto available = std::min<qsizetype>(UTF8BytesOfLead[lead], text.size() - pos);
    const int classification = UTF8Classify(reinterpret_cast<const unsigned char*>(text.data() + pos), static_cast<int>(available));
    if (classification & UTF8MaskInvalid) {
        width = 1;
        return text.sliced(pos, width);
    }
    width = classification & UTF8MaskWidth;
    if (width <= 0) width = 1;
    const auto original = text.sliced(pos, width);
    const auto cp = UnicodeFromUTF8(std::string_view(original.data(), static_cast<size_t>(width)));
    if (const char* fold = CaseConvert(cp, CaseConversion::fold)) return {fold, static_cast<qsizetype>(std::strlen(fold))};
    return original;
}

} // namespace litetext::unicode
