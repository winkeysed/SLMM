#pragma once

// ASCII-арт: загрузка из текста, обрезка пустых полей и уменьшение усреднением
// яркости по блоку клеток. Знаки хранятся кодами, а не байтами: лесенка «░▒▓█»
// и кириллица в файле пользователя иначе разбивались бы на куски.
//
// Файл может содержать несколько кадров: строка, состоящая из `@FRAME@`, делит
// его на кадры. Один кадр — обычная неподвижная обложка, несколько — анимация
// (крутящийся арбуз по умолчанию). Кадры могут быть разного размера: каждый
// обрезается и растягивается сам по себе.

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

#include "core/text.h"

namespace slmm {

// ---------------------------------------------------------------------------
// ASCII-арт
// ---------------------------------------------------------------------------

// Яркость знака лесенки в долях от самого светлого: нужна и для усреднения при
// уменьшении, и для подбора тона при отрисовке. Редкий знак считается серым,
// чтобы лесенка не рвалась на символах, которых здесь нет.
inline double artLuminance(char32_t code) {
    struct Entry {
        char32_t code;
        double level;
    };
    constexpr Entry table[] = {
        {'.', 0.12}, {0x00B7, 0.16}, {':', 0.26}, {0x2591, 0.30}, {'-', 0.34}, {'_', 0.34},
        {'=', 0.46}, {0x2592, 0.52}, {'+', 0.56}, {'^', 0.58},     {'*', 0.62}, {'&', 0.68},
        {0x2593, 0.74}, {'#', 0.80}, {'%', 0.86}, {'@', 0.92},     {0x2588, 1.00},
    };
    for (const Entry& entry : table) {
        if (entry.code == code) return entry.level;
    }
    if (code == ' ' || code == 0x00A0 || code == 0x3000) return 0.0;
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return 0.78;
    if (code >= 'a' && code <= 'z') return 0.60;
    if (code < 32) return 0.0;
    return 0.55;
}

// Тон клетки для отрисовки обложки: -1 — пусто, 0..2 — затемнённый, обычный,
// яркий. Три уровня держат объём, не требуя настроенной темы.
inline int artShade(char32_t code) {
    const double level = artLuminance(code);
    if (level <= 0.0) return -1;
    return level < 0.40 ? 0 : (level < 0.70 ? 1 : 2);
}

class AsciiArt {
public:
    // Строка-разделитель кадров. В самом арте её не встретить случайно.
    static constexpr std::string_view kFrameMark = "@FRAME@";

    // Обрезает пустые поля сверху, снизу и по краям в каждом кадре.
    bool loadFromText(std::string_view text) {
        frames_.clear();

        std::string block;
        std::size_t start = 0;
        while (start <= text.size()) {
            std::size_t end = text.find('\n', start);
            if (end == std::string_view::npos) end = text.size();
            std::string_view line = text.substr(start, end - start);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (isFrameMark(line)) {
                addFrame(block);
                block.clear();
            } else {
                block.append(line.data(), line.size());
                block.push_back('\n');
            }
            if (end == text.size()) break;
            start = end + 1;
        }
        addFrame(block);
        return !frames_.empty();
    }

    bool empty() const { return frames_.empty(); }
    // Размер первого кадра: по нему экран решает, влезает ли обложка.
    int width() const { return frames_.empty() ? 0 : frames_.front().width; }
    int height() const { return frames_.empty() ? 0 : static_cast<int>(frames_.front().rows.size()); }
    int frameCount() const { return static_cast<int>(frames_.size()); }

    // Уменьшение усреднением яркости: каждой клетке результата соответствует блок
    // исходных, из него берётся средний тон и ближайший к нему знак лесенки.
    // Арт, который влезает целиком, копируется знак в знак — только так обложка
    // остаётся резкой. Увеличения нет: оно размывает картинку.
    std::vector<std::string> scaled(int maxWidth, int maxHeight) const {
        return scaledFrame(0, maxWidth, maxHeight);
    }

    // Арт ровно на width×height клеток, без сохранения пропорций: обложка
    // занимает всю панель, а не оставляет поля по краям. Уменьшение берёт
    // средний тон блока, увеличение повторяет ближайшую клетку — знак в знак,
    // поэтому растянутая лесенка остаётся резкой, а не размытой.
    std::vector<std::string> stretched(int width, int height) const {
        return stretchedFrame(0, width, height);
    }

    // То же для кадра анимации; индекс вне диапазона даёт пустой результат.
    std::vector<std::string> scaledFrame(int index, int maxWidth, int maxHeight) const {
        std::vector<std::string> result;
        const Frame* frame = frameAt(index);
        if (!frame || frame->rows.empty() || maxWidth <= 0 || maxHeight <= 0) return result;

        const int sourceWidth = frame->width;
        const int sourceHeight = static_cast<int>(frame->rows.size());
        const double scale = std::min({1.0, static_cast<double>(maxWidth) / sourceWidth,
                                       static_cast<double>(maxHeight) / sourceHeight});
        const int width = std::clamp(static_cast<int>(std::lround(sourceWidth * scale)), 1, sourceWidth);
        const int height = std::clamp(static_cast<int>(std::lround(sourceHeight * scale)), 1, sourceHeight);

        result.reserve(static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y) {
            const int y0 = static_cast<int>(static_cast<long long>(y) * sourceHeight / height);
            const int y1 = blockEnd(y, y0, sourceHeight, height);
            std::string row;
            for (int x = 0; x < width; ++x) {
                const int x0 = static_cast<int>(static_cast<long long>(x) * sourceWidth / width);
                const int x1 = blockEnd(x, x0, sourceWidth, width);
                if (width == sourceWidth && height == sourceHeight) {
                    row += encodeRune(rowCell(*frame, y, x));
                    continue;
                }
                row += encodeRune(blockCell(*frame, y0, y1, x0, x1));
            }
            result.push_back(std::move(row));
        }
        return result;
    }

    std::vector<std::string> stretchedFrame(int index, int width, int height) const {
        std::vector<std::string> result;
        const Frame* frame = frameAt(index);
        if (!frame || frame->rows.empty() || width <= 0 || height <= 0) return result;

        const int sourceWidth = frame->width;
        const int sourceHeight = static_cast<int>(frame->rows.size());
        result.reserve(static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y) {
            const int y0 = static_cast<int>(static_cast<long long>(y) * sourceHeight / height);
            const int y1 = blockEnd(y, y0, sourceHeight, height);
            std::string row;
            for (int x = 0; x < width; ++x) {
                const int x0 = static_cast<int>(static_cast<long long>(x) * sourceWidth / width);
                const int x1 = blockEnd(x, x0, sourceWidth, width);
                row += encodeRune(x1 - x0 <= 1 && y1 - y0 <= 1 ? rowCell(*frame, y0, x0)
                                                               : blockCell(*frame, y0, y1, x0, x1));
            }
            result.push_back(std::move(row));
        }
        return result;
    }

private:
    struct Frame {
        std::vector<std::vector<char32_t>> rows;
        std::vector<char32_t> ramp;  // знаки кадра в порядке яркости
        int width = 0;
    };

    static bool isFrameMark(std::string_view line) {
        const std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string_view::npos) return false;
        const std::size_t last = line.find_last_not_of(" \t");
        return line.substr(first, last - first + 1) == kFrameMark;
    }

    const Frame* frameAt(int index) const {
        if (index < 0 || index >= static_cast<int>(frames_.size())) return nullptr;
        return &frames_[static_cast<std::size_t>(index)];
    }

    void addFrame(std::string_view text) {
        Frame frame;
        if (parseFrame(text, frame)) frames_.push_back(std::move(frame));
    }

    // Разбирает один кадр: режет на строки, отбрасывает пустые поля и собирает
    // лесенку знаков. Пустой кадр (например, между двумя разделителями) не
    // добавляется вовсе, поэтому анимация не мигает пустотой.
    static bool parseFrame(std::string_view text, Frame& frame) {
        std::vector<std::vector<char32_t>> source;
        std::size_t start = 0;
        while (start <= text.size()) {
            std::size_t end = text.find('\n', start);
            if (end == std::string_view::npos) end = text.size();
            std::string_view line = text.substr(start, end - start);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            std::vector<char32_t> cells;
            for (std::size_t index = 0; index < line.size();) {
                const Rune rune = decodeRune(line, index);
                index += rune.bytes;
                // Комбинирующие знаки и управляющие клетку не занимают.
                if (runeWidth(rune.code) <= 0) continue;
                cells.push_back(rune.code);
            }
            source.push_back(std::move(cells));
            if (end == text.size()) break;
            start = end + 1;
        }

        const auto blank = [](const std::vector<char32_t>& cells) {
            return std::all_of(cells.begin(), cells.end(),
                               [](char32_t code) { return artLuminance(code) <= 0.0; });
        };

        int top = 0;
        int bottom = static_cast<int>(source.size()) - 1;
        while (top <= bottom && blank(source[static_cast<std::size_t>(top)])) ++top;
        while (bottom >= top && blank(source[static_cast<std::size_t>(bottom)])) --bottom;
        if (top > bottom) return false;

        std::size_t left = std::string::npos;
        std::size_t right = 0;
        for (int y = top; y <= bottom; ++y) {
            const std::vector<char32_t>& cells = source[static_cast<std::size_t>(y)];
            for (std::size_t x = 0; x < cells.size(); ++x) {
                if (artLuminance(cells[x]) <= 0.0) continue;
                left = std::min(left, x);
                right = std::max(right, x);
            }
        }
        if (left == std::string::npos) return false;

        for (int y = top; y <= bottom; ++y) {
            const std::vector<char32_t>& cells = source[static_cast<std::size_t>(y)];
            std::vector<char32_t> row(cells.begin() + std::min(left, cells.size()),
                                      cells.begin() + std::min(right + 1, cells.size()));
            row.resize(right - left + 1, U' ');
            for (char32_t code : row) {
                if (artLuminance(code) <= 0.0) continue;
                if (std::find(frame.ramp.begin(), frame.ramp.end(), code) == frame.ramp.end()) {
                    frame.ramp.push_back(code);
                }
            }
            frame.rows.push_back(std::move(row));
        }

        // Лесенка из знаков самого кадра: уменьшение возвращает знак ближайшей
        // яркости именно из неё, поэтому чужой набор символов не подменяется своим.
        std::sort(frame.ramp.begin(), frame.ramp.end(), [](char32_t a, char32_t b) {
            const double la = artLuminance(a), lb = artLuminance(b);
            return la != lb ? la < lb : a < b;
        });

        frame.width = 0;
        for (const auto& row : frame.rows) frame.width = std::max(frame.width, static_cast<int>(row.size()));
        return frame.width > 0;
    }

    static int blockEnd(int index, int start, int source, int target) {
        const int end = static_cast<int>((static_cast<long long>(index) + 1) * source / target);
        return std::max(start + 1, end);
    }

    static char32_t rowCell(const Frame& frame, int y, int x) {
        const std::vector<char32_t>& row = frame.rows[static_cast<std::size_t>(y)];
        return x < static_cast<int>(row.size()) ? row[static_cast<std::size_t>(x)] : U' ';
    }

    static char32_t blockCell(const Frame& frame, int y0, int y1, int x0, int x1) {
        double sum = 0.0;
        int count = 0;
        for (int y = y0; y < y1 && y < static_cast<int>(frame.rows.size()); ++y) {
            for (int x = x0; x < x1; ++x) {
                sum += artLuminance(rowCell(frame, y, x));
                ++count;
            }
        }
        if (count == 0) return U' ';
        return quantize(frame, sum / count);
    }

    static char32_t quantize(const Frame& frame, double level) {
        if (frame.ramp.empty()) return level <= 0.0 ? U' ' : U'#';
        // Вдвое темнее самого светлого знака лесенки — уже пустая клетка.
        if (level < artLuminance(frame.ramp.front()) * 0.5) return U' ';
        char32_t best = frame.ramp.front();
        double bestGap = std::fabs(artLuminance(best) - level);
        for (char32_t code : frame.ramp) {
            const double gap = std::fabs(artLuminance(code) - level);
            if (gap < bestGap) {
                bestGap = gap;
                best = code;
            }
        }
        return best;
    }

    std::vector<Frame> frames_;
};

}  // namespace slmm
