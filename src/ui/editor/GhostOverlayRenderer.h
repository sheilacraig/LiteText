#pragma once

#include "ui/theme/ThemePalette.h"

#include <QString>
#include <cstdint>

class QPainter;

namespace litetext {

// Encapsulates inline ghost completion state & overlay painting (never touches document text or undo history).
class GhostOverlayRenderer {
public:
    void set(const QString& text, uint64_t version, int64_t caretPos);
    bool clear();

    bool isActive() const { return !m_text.isEmpty(); }
    const QString& text() const { return m_text; }
    uint64_t expectedVersion() const { return m_version; }
    int64_t expectedCaretPos() const { return m_caretPos; }

    bool matches(uint64_t currentVersion, int64_t currentCaretPos) const {
        return !m_text.isEmpty() && m_version == currentVersion && m_caretPos == currentCaretPos;
    }

    void paint(QPainter& painter,
               int viewportWidth,
               int caretX,
               int caretY,
               int lineHeight,
               bool atLineEnd,
               const QString& fontFamily,
               int fontSizePt,
               const ThemePalette& palette) const;

private:
    QString m_text;
    uint64_t m_version = 0;
    int64_t m_caretPos = -1;
};

} // namespace litetext
