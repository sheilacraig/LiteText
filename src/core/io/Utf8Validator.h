#pragma once

#include <cstdint>

namespace litetext {

// Strict RFC 3629 UTF-8 streaming validator that works across arbitrary chunk boundaries.
class Utf8StreamValidator {
public:
    bool feed(const uint8_t* data, int len, int64_t baseOffset);
    bool finish(int64_t totalBytes);
    int64_t errorOffset() const { return m_errorOffset; }

    static bool isSuspiciousControlByte(uint8_t b);

private:
    int m_remaining = 0;
    uint32_t m_codePoint = 0;
    uint32_t m_minCodePoint = 0;
    int64_t m_errorOffset = -1;
};

} // namespace litetext
