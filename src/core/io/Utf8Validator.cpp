#include "Utf8Validator.h"

namespace litetext {

bool Utf8StreamValidator::feed(const uint8_t* data, int len, int64_t baseOffset) {
    for (int i = 0; i < len; ++i) {
        const uint8_t b = data[i];
        if (m_remaining == 0) {
            if (b <= 0x7F) {
                continue;
            } else if ((b & 0xE0) == 0xC0) {
                m_remaining = 1;
                m_codePoint = b & 0x1F;
                m_minCodePoint = 0x80;
            } else if ((b & 0xF0) == 0xE0) {
                m_remaining = 2;
                m_codePoint = b & 0x0F;
                m_minCodePoint = 0x800;
            } else if ((b & 0xF8) == 0xF0 && b <= 0xF4) {
                m_remaining = 3;
                m_codePoint = b & 0x07;
                m_minCodePoint = 0x10000;
            } else {
                m_errorOffset = baseOffset + i;
                return false;
            }
        } else {
            if ((b & 0xC0) != 0x80) {
                m_errorOffset = baseOffset + i;
                return false;
            }
            m_codePoint = (m_codePoint << 6) | (b & 0x3F);
            --m_remaining;
            if (m_remaining == 0) {
                if (m_codePoint < m_minCodePoint || m_codePoint > 0x10FFFF ||
                    (m_codePoint >= 0xD800 && m_codePoint <= 0xDFFF)) {
                    m_errorOffset = baseOffset + i;
                    return false;
                }
            }
        }
    }
    return true;
}

bool Utf8StreamValidator::finish(int64_t totalBytes) {
    if (m_remaining != 0) {
        m_errorOffset = totalBytes;
        return false;
    }
    return true;
}

bool Utf8StreamValidator::isSuspiciousControlByte(uint8_t b) {
    // Allow \t (0x09), \n (0x0A), \v (0x0B), \f (0x0C), \r (0x0D)
    if (b == 0x00) return true;
    if (b < 0x20 && (b < 0x09 || b > 0x0D)) return true;
    return false;
}

} // namespace litetext
