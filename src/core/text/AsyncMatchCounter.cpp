#include "AsyncMatchCounter.h"
#include "core/document/FileMetadata.h"

#include <QMetaObject>
#include <algorithm>
#include <cstring>

namespace litetext {

namespace {

bool isAllAscii(const char* data, int64_t len) {
    for (int64_t i = 0; i < len; ++i) {
        if (static_cast<uint8_t>(data[i]) >= 0x80) return false;
    }
    return true;
}

inline uint8_t asciiLower(uint8_t c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<uint8_t>(c + 32) : c;
}

// 密集命中按块合并，稀疏命中只保留改动区间。所有偏移均基于同一份 UTF-8 快照。
bool appendReplacement(const MatchCountRequest& req, MatchCountResult& out, int64_t start, int64_t end) {
    if (!req.replacement) return true;
    constexpr int64_t maxGap = 256;
    constexpr int64_t blockSize = 128 * 1024;
    out.growth += req.replacement->size() - (end - start);
    if (out.growth > FileLimits{}.maxFileBytes) {
        out.error = QStringLiteral("单次替换增加的内容超过 100 MB，请缩小替换范围。");
        out.blocks.clear();
        return false;
    }
    if (out.blocks.isEmpty() || start - out.blocks.back().end > maxGap ||
        end - out.blocks.back().start > blockSize || out.blocks.back().bytes.size() >= blockSize) {
        if (!out.blocks.isEmpty()) out.blocks.back().bytes.squeeze();
        out.blocks.push_back({start, start, {}});
    }
    auto& block = out.blocks.back();
    block.bytes.append(req.haystack.constData() + (block.end - req.scopeStartOffset), start - block.end);
    block.bytes.append(*req.replacement);
    block.end = end;
    return true;
}

MatchCountResult countCaseSensitive(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag) {
    MatchCountResult out;
    out.jobId = req.jobId;
    out.docId = req.docId;
    out.docVersion = req.docVersion;

    const QByteArray needle = req.query.toUtf8();
    if (needle.isEmpty() || req.haystack.size() < needle.size()) return out;

    const char* hay = req.haystack.constData();
    const int64_t hayLen = req.haystack.size();
    const char* ndl = needle.constData();
    const int64_t ndlLen = needle.size();
    const char firstChar = ndl[0];

    int64_t pos = 0;
    int64_t nextCancelCheck = 65536;
    while (pos <= hayLen - ndlLen) {
        if (pos >= nextCancelCheck) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                out.cancelled = true;
                return out;
            }
            nextCancelCheck = pos + 65536;
        }
        const void* found = std::memchr(hay + pos, static_cast<unsigned char>(firstChar),
                                        static_cast<size_t>(hayLen - ndlLen - pos + 1));
        if (!found) break;
        const int64_t hit = static_cast<const char*>(found) - hay;
        if (ndlLen == 1 || std::memcmp(hay + hit + 1, ndl + 1, static_cast<size_t>(ndlLen - 1)) == 0) {
            ++out.totalMatches;
            const int64_t absStart = req.scopeStartOffset + hit;
            const int64_t absEnd = absStart + ndlLen;
            if (!appendReplacement(req, out, absStart, absEnd)) return out;
            if (absStart == req.currentSelStart && absEnd == req.currentSelEnd) {
                out.currentIndex = out.totalMatches;
            }
            pos = hit + ndlLen;
        } else {
            pos = hit + 1;
        }
    }
    return out;
}

MatchCountResult countAsciiCaseInsensitive(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag) {
    MatchCountResult out;
    out.jobId = req.jobId;
    out.docId = req.docId;
    out.docVersion = req.docVersion;

    QByteArray needleLower = req.query.toUtf8();
    const int64_t ndlLen = needleLower.size();
    if (ndlLen == 0 || req.haystack.size() < ndlLen) return out;
    for (int64_t i = 0; i < ndlLen; ++i) {
        needleLower[static_cast<int>(i)] = static_cast<char>(asciiLower(static_cast<uint8_t>(needleLower[static_cast<int>(i)])));
    }

    const auto* hay = reinterpret_cast<const uint8_t*>(req.haystack.constData());
    const int64_t hayLen = req.haystack.size();
    const auto* ndl = reinterpret_cast<const uint8_t*>(needleLower.constData());
    const uint8_t firstLower = ndl[0];

    int64_t pos = 0;
    int64_t nextCancelCheck = 65536;
    while (pos <= hayLen - ndlLen) {
        if (pos >= nextCancelCheck) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                out.cancelled = true;
                return out;
            }
            nextCancelCheck = pos + 65536;
        }
        if (asciiLower(hay[pos]) == firstLower) {
            bool match = true;
            for (int64_t k = 1; k < ndlLen; ++k) {
                if (asciiLower(hay[pos + k]) != ndl[k]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                ++out.totalMatches;
                const int64_t absStart = req.scopeStartOffset + pos;
                const int64_t absEnd = absStart + ndlLen;
                if (!appendReplacement(req, out, absStart, absEnd)) return out;
                if (absStart == req.currentSelStart && absEnd == req.currentSelEnd) {
                    out.currentIndex = out.totalMatches;
                }
                pos += ndlLen;
                continue;
            }
        }
        ++pos;
    }
    return out;
}

// Decodes one UTF-8 scalar value starting at data[idx], returning byte length (1..4) and Unicode scalar cp.
inline int decodeUtf8Scalar(const uint8_t* data, int64_t len, int64_t idx, uint32_t& cp) {
    const uint8_t b0 = data[idx];
    if (b0 < 0x80) {
        cp = b0;
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0 && idx + 1 < len) {
        cp = ((b0 & 0x1Fu) << 6) | (data[idx + 1] & 0x3Fu);
        return 2;
    }
    if ((b0 & 0xF0) == 0xE0 && idx + 2 < len) {
        cp = ((b0 & 0x0Fu) << 12) | ((data[idx + 1] & 0x3Fu) << 6) | (data[idx + 2] & 0x3Fu);
        return 3;
    }
    if ((b0 & 0xF8) == 0xF0 && idx + 3 < len) {
        cp = ((b0 & 0x07u) << 18) | ((data[idx + 1] & 0x3Fu) << 12) |
             ((data[idx + 2] & 0x3Fu) << 6) | (data[idx + 3] & 0x3Fu);
        return 4;
    }
    cp = b0;
    return 1;
}

MatchCountResult countUnicodeCaseInsensitive(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag) {
    MatchCountResult out;
    out.jobId = req.jobId;
    out.docId = req.docId;
    out.docVersion = req.docVersion;

    const QVector<uint> queryUcs4 = req.query.toUcs4();
    if (queryUcs4.isEmpty() || req.haystack.isEmpty()) return out;

    QVector<uint32_t> needleFolded;
    needleFolded.reserve(queryUcs4.size());
    for (uint cp : queryUcs4) {
        needleFolded.push_back(QChar::toCaseFolded(static_cast<char32_t>(cp)));
    }
    const int ndlCount = static_cast<int>(needleFolded.size());

    const auto* hay = reinterpret_cast<const uint8_t*>(req.haystack.constData());
    const int64_t hayLen = req.haystack.size();

    int64_t pos = 0;
    int64_t nextCancelCheck = 16384;
    while (pos < hayLen) {
        if (pos >= nextCancelCheck) {
            if (cancelFlag.load(std::memory_order_relaxed)) {
                out.cancelled = true;
                return out;
            }
            nextCancelCheck = pos + 16384;
        }

        uint32_t cp0 = 0;
        const int step0 = decodeUtf8Scalar(hay, hayLen, pos, cp0);
        if (QChar::toCaseFolded(static_cast<char32_t>(cp0)) == needleFolded[0]) {
            int64_t scan = pos + step0;
            bool matched = true;
            for (int k = 1; k < ndlCount; ++k) {
                if (scan >= hayLen) {
                    matched = false;
                    break;
                }
                uint32_t cpk = 0;
                const int stepk = decodeUtf8Scalar(hay, hayLen, scan, cpk);
                if (QChar::toCaseFolded(static_cast<char32_t>(cpk)) != needleFolded[k]) {
                    matched = false;
                    break;
                }
                scan += stepk;
            }
            if (matched) {
                ++out.totalMatches;
                const int64_t absStart = req.scopeStartOffset + pos;
                const int64_t absEnd = req.scopeStartOffset + scan;
                if (!appendReplacement(req, out, absStart, absEnd)) return out;
                if (absStart == req.currentSelStart && absEnd == req.currentSelEnd) {
                    out.currentIndex = out.totalMatches;
                }
                pos = scan;
                continue;
            }
        }
        pos += step0;
    }
    return out;
}

} // namespace

AsyncMatchCounter::AsyncMatchCounter(QObject* parent)
    : QObject(parent) {
    qRegisterMetaType<litetext::MatchCountResult>("litetext::MatchCountResult");
}

AsyncMatchCounter::~AsyncMatchCounter() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopWorker = true;
        m_pending.reset();
        m_cancelCurrent.store(true, std::memory_order_relaxed);
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void AsyncMatchCounter::ensureWorkerStarted() {
    if (!m_workerStarted) {
        m_workerStarted = true;
        m_worker = std::thread(&AsyncMatchCounter::workerLoop, this);
    }
}

uint64_t AsyncMatchCounter::startCount(MatchCountRequest request) {
    ensureWorkerStarted();
    const uint64_t id = m_nextJobId++;
    request.jobId = id;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cancelCurrent.store(true, std::memory_order_relaxed);
        m_pending = std::move(request);
    }
    m_cv.notify_one();
    return id;
}

void AsyncMatchCounter::cancel() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cancelCurrent.store(true, std::memory_order_relaxed);
    m_pending.reset();
}

void AsyncMatchCounter::workerLoop() {
    while (true) {
        MatchCountRequest job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stopWorker || m_pending.has_value(); });
            if (m_stopWorker) return;
            job = std::move(*m_pending);
            m_pending.reset();
            m_cancelCurrent.store(false, std::memory_order_relaxed);
        }

        MatchCountResult res;
        try {
            res = executeCount(job, m_cancelCurrent);
        } catch (const std::bad_alloc&) {
            res.jobId = job.jobId;
            res.docId = job.docId;
            res.docVersion = job.docVersion;
            res.error = QStringLiteral("内存不足，已取消操作，正文未更改。");
        }
        job.haystack.clear();
        if (!res.cancelled) {
            QMetaObject::invokeMethod(
                this,
                [this, res]() { emit countFinished(res); },
                Qt::QueuedConnection);
        }
    }
}

MatchCountResult AsyncMatchCounter::executeCount(const MatchCountRequest& req, const std::atomic<bool>& cancelFlag) {
    if (req.matchCase) {
        return countCaseSensitive(req, cancelFlag);
    }
    const QByteArray needleUtf8 = req.query.toUtf8();
    if (isAllAscii(needleUtf8.constData(), needleUtf8.size()) &&
        isAllAscii(req.haystack.constData(), req.haystack.size())) {
        return countAsciiCaseInsensitive(req, cancelFlag);
    }
    return countUnicodeCaseInsensitive(req, cancelFlag);
}

} // namespace litetext
