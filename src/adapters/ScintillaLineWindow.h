#pragma once

#include <algorithm>
#include <cmath>
#include <memory>

namespace Scintilla::Internal {

// 排版时从零开始填充，绘制时仍按整行字节下标访问。首尾样式查询可能落在窗口之外。
template<class T>
class LineWindowBuffer {
    std::unique_ptr<T[]> data;
    static constexpr T outside{};
public:
    int offset = 0;
    int size = 0;

    void allocate(int count) {
        data = std::make_unique<T[]>(count);
        size = count;
        offset = 0;
    }
    explicit operator bool() const noexcept { return bool(data); }
    T* get() const noexcept { return data.get(); }
    const T& operator[](Sci::Position i) const noexcept {
        return i >= offset && i - offset < size ? data[i - offset] : outside;
    }
    // 括号高亮按整行坐标写入，窗口外的样式不能共用可写的占位值。
    void set(Sci::Position i, T value) noexcept {
        if (i >= offset && i - offset < size) data[i - offset] = value;
    }
};

// 保留整行的逻辑坐标。窗口内复用 Scintilla 的字形测量，窗口外只估算滚动位置。
// 跨窗口时用旧坐标固定锚点，避免拖动、键入或定位光标时发生横向跳变。
struct LineWindow {
    static constexpr int threshold = 1024 * 1024;
    static constexpr int capacity = 32 * 1024;
    static constexpr int margin = 4096;

    int first = 0, last = 0, length = 0;
    double left = 0, right = 0, extent = 0;

    bool active() const noexcept { return length > 0; }
    static int allocation(int length) noexcept {
        return length > threshold ? capacity : length;
    }

    struct Plan {
        int first = 0, last = 0, length = 0, anchor = 0;
        double anchorX = 0, extent = 0;
    };

    template<class Layout, class Model>
    bool prepare(Plan& plan, Layout& ll, const Model& model, Sci::Position start, int count,
                 int hint, double average) const {
        const double scroll = model.xOffset;
        const bool measured = active() && ll.validity != Layout::ValidLevel::invalid;
        const bool known = measured && length == count;
        if (known && ll.validity == Layout::ValidLevel::lines) {
            const double span = right - left;
            const double pad = std::min<double>(margin, span / 6.0);
            if (hint >= 0) {
                if (hint >= first && hint <= last) return true;
            } else if ((first == 0 || scroll >= left + pad) &&
                       (last == length || scroll + 4.0 * pad <= right)) {
                return true;
            }
        }
        // 只有未换行的单向 UTF-8 行进入这里，不改变文档、选区和撤销坐标。
        const double step = measured ? extent / length : std::max(1.0, average);
        int anchor = hint;
        if (anchor < 0) {
            if (measured) {
                anchor = ll.FindBefore(scroll, ll.SubLineRange(0, Layout::Scope::visibleOnly));
                const auto caret = model.sel.MainCaret() - start;
                if (caret >= 0 && caret <= length && std::abs(ll.GetPosition(caret) - scroll) < margin)
                    anchor = static_cast<int>(caret);
            } else {
                anchor = static_cast<int>(std::min<double>(count, scroll / step));
            }
        }
        anchor = std::clamp(anchor, 0, count);
        const int begin = std::clamp(anchor - capacity / 3, 0, count - capacity);
        const int end = begin + capacity;
        plan.first = static_cast<int>(model.pdoc->MovePositionOutsideChar(start + begin, 1) - start);
        plan.last = static_cast<int>(model.pdoc->MovePositionOutsideChar(start + end, -1) - start);
        plan.length = count;
        plan.anchor = anchor;
        plan.anchorX = measured && anchor <= length ? ll.GetPosition(anchor) : anchor * step;
        plan.extent = measured ? count * step : 0;
        return false;
    }

    template<class Layout>
    void commit(const Plan& plan, Layout& ll) {
        const double measured = ll.GetPosition(plan.last - plan.first);
        const double prefix = ll.GetPosition(plan.anchor - plan.first);
        const double estimate = plan.extent > 0 ? plan.extent :
            std::max(1.0, measured / (plan.last - plan.first)) * plan.length;
        first = plan.first;
        last = plan.last;
        length = plan.length;
        // 新窗口可能比原估算的整行还宽。为未测量的两侧留出空间，避免外推坐标倒退或重合。
        constexpr double maxExtent = 2140000000.0;
        const double before = first > 0 ? 1.0 : 0.0;
        const double after = last < length ? 1.0 : 0.0;
        extent = std::min(estimate, maxExtent);
        if (extent < measured + before + after) {
            const int unmeasured = length - (last - first);
            extent = std::min(maxExtent, measured + unmeasured * (estimate / length));
            extent = std::max(extent, measured + before + after);
        }
        left = std::clamp(plan.anchorX - prefix, before, extent - measured - after);
        if (first == 0) left = 0;
        else if (last == length) left = extent - measured;
        right = left + measured;
        ll.chars.offset = ll.styles.offset = first;
        ll.numCharsInLine = ll.numCharsBeforeEOL = length;
        // 只有覆盖真实行首的等宽窗口能确定缩进，不能把窗口偏移当作缩进累加。
        if (first != 0 || !ll.HasUniformPositions()) ll.uniformIndentEnd = 0;
    }
};

} // namespace Scintilla::Internal
