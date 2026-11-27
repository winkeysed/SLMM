#pragma once

// Сравнение двух кадров: минимальный прямоугольник, который реально изменился.
// На нём построена частичная перерисовка консоли.

#include <algorithm>
#include <cstddef>
#include <vector>

namespace slmm {

// ---------------------------------------------------------------------------
// Сравнение кадров: прямоугольник, который реально изменился
// ---------------------------------------------------------------------------

struct Rect {
    int x0 = 0;
    int y0 = 0;
    int x1 = -1;
    int y1 = -1;

    bool empty() const { return x1 < x0 || y1 < y0; }
    int width() const { return empty() ? 0 : x1 - x0 + 1; }
    int height() const { return empty() ? 0 : y1 - y0 + 1; }
};

template <typename T, typename Equal>
Rect diffRect(const std::vector<T>& front, const std::vector<T>& back, int width, int height, Equal equal) {
    Rect rect;
    for (int y = 0; y < height; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            const std::size_t index = row + static_cast<std::size_t>(x);
            if (index >= front.size() || index >= back.size()) continue;
            if (equal(front[index], back[index])) continue;
            if (rect.empty()) {
                rect.x0 = rect.x1 = x;
                rect.y0 = rect.y1 = y;
            } else {
                rect.x0 = std::min(rect.x0, x);
                rect.x1 = std::max(rect.x1, x);
                rect.y0 = std::min(rect.y0, y);
                rect.y1 = std::max(rect.y1, y);
            }
        }
    }
    return rect;
}

}  // namespace slmm
