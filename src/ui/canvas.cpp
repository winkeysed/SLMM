#include "ui/canvas.h"

#include <algorithm>
#include <string>

#include "core/text.h"

namespace slmm {

namespace {

// Роль клетки, которую ещё не рисовали: заведомо не совпадает ни с одной живой,
// поэтому первый кадр отличается от пустого буфера и уходит целиком.
constexpr unsigned char kSentinelRole = 255;

}  // namespace

void Canvas::begin(int width, int height) {
    width_ = std::max(0, width);
    height_ = std::max(0, height);
    const std::size_t count = cells();
    if (back_.size() != count) {
        back_.assign(count, blank());
        backRole_.assign(count, kSentinelRole);
        front_.assign(count, blank());
        frontRole_.assign(count, kSentinelRole);
        full_ = true;
    } else {
        std::fill(back_.begin(), back_.end(), blank());
        std::fill(backRole_.begin(), backRole_.end(), static_cast<unsigned char>(Color::Normal));
    }
}

void Canvas::invalidate() { full_ = true; }

void Canvas::setPalette(const Palette& palette) {
    palette_ = palette;
    // Атрибуты в буфере собраны по прежней палитре: их надо пересчитать, а кадр
    // отправить целиком. Содержимое при этом не пересобирается.
    for (std::size_t index = 0; index < back_.size() && index < backRole_.size(); ++index) {
        back_[index].Attributes = attribute(backRole_[index]);
    }
    full_ = true;
}

void Canvas::put(int row, int column, std::string_view text, WORD role) {
    if (row < 1 || row > height_ || column < 1 || column > width_) return;
    const unsigned char cellRole =
        role < kColorRoleCount ? static_cast<unsigned char>(role) : static_cast<unsigned char>(Color::Normal);
    const WORD color = attribute(cellRole);
    int x = column - 1;
    for (std::size_t index = 0; index < text.size();) {
        const Rune rune = decodeRune(text, index);
        index += rune.bytes;
        if (!rune.valid) continue;
        const int cellsWide = runeWidth(rune.code);
        if (cellsWide <= 0) continue;  // комбинирующие знаки не занимают ячейку
        if (x + cellsWide > width_) break;

        const std::size_t offset = static_cast<std::size_t>(row - 1) * width_ + static_cast<std::size_t>(x);
        backRole_[offset] = cellRole;
        if (rune.code > 0xFFFF) {
            const char32_t value = rune.code - 0x10000;
            back_[offset].Char.UnicodeChar = static_cast<WCHAR>(0xD800 + (value >> 10));
            back_[offset].Attributes = color;
            backRole_[offset + 1] = cellRole;
            back_[offset + 1].Char.UnicodeChar = static_cast<WCHAR>(0xDC00 + (value & 0x3FF));
            back_[offset + 1].Attributes = color;
        } else {
            back_[offset].Char.UnicodeChar = static_cast<WCHAR>(rune.code);
            back_[offset].Attributes = color;
            if (cellsWide == 2) {
                backRole_[offset + 1] = cellRole;
                back_[offset + 1].Char.UnicodeChar = L' ';
                back_[offset + 1].Attributes = color;
            }
        }
        x += cellsWide;
    }
}

void Canvas::present() {
    if (width_ <= 0 || height_ <= 0) return;

    const Rect dirty = full_ ? Rect{0, 0, width_ - 1, height_ - 1} : dirtyRect();
    if (dirty.empty()) return;

    const bool written = vt_ && palette_.rgb ? presentRgb(dirty) : presentCells(dirty);
    if (!written) return;
    front_.swap(back_);
    frontRole_.swap(backRole_);
    full_ = false;
}

// Минимальный прямоугольник, где кадры различаются по знаку или по роли.
Rect Canvas::dirtyRect() const {
    int x0 = width_;
    int y0 = height_;
    int x1 = -1;
    int y1 = -1;
    for (int row = 0; row < height_; ++row) {
        const std::size_t start = static_cast<std::size_t>(row) * static_cast<std::size_t>(width_);
        for (int column = 0; column < width_; ++column) {
            const std::size_t index = start + static_cast<std::size_t>(column);
            if (back_[index].Char.UnicodeChar == front_[index].Char.UnicodeChar &&
                backRole_[index] == frontRole_[index]) {
                continue;
            }
            x0 = std::min(x0, column);
            y0 = std::min(y0, row);
            x1 = std::max(x1, column);
            y1 = std::max(y1, row);
        }
    }
    if (x1 < 0) return {};
    return {x0, y0, x1, y1};
}

// Обычный путь: атрибуты по палитре и один WriteConsoleOutputW на прямоугольник.
bool Canvas::presentCells(const Rect& dirty) {
    for (int row = dirty.y0; row <= dirty.y1; ++row) {
        const std::size_t start = static_cast<std::size_t>(row) * static_cast<std::size_t>(width_);
        for (int column = dirty.x0; column <= dirty.x1; ++column) {
            const std::size_t index = start + static_cast<std::size_t>(column);
            back_[index].Attributes = attribute(backRole_[index]);
        }
    }

    const COORD bufferSize{static_cast<SHORT>(width_), static_cast<SHORT>(height_)};
    const COORD origin{static_cast<SHORT>(dirty.x0), static_cast<SHORT>(dirty.y0)};
    SMALL_RECT region{static_cast<SHORT>(dirty.x0), static_cast<SHORT>(dirty.y0), static_cast<SHORT>(dirty.x1),
                      static_cast<SHORT>(dirty.y1)};
    return WriteConsoleOutputW(GetStdHandle(STD_OUTPUT_HANDLE), back_.data(), bufferSize, origin, &region) != FALSE;
}

// RGB-путь: тот же прямоугольник, но цвет каждой клетки — тройкой байт. Порядок
// вывода прежний: сначала позиция, затем знаки с переключением цвета, поэтому
// кадр тоже уходит одним куском и ничего не перерисовывает дважды.
bool Canvas::presentRgb(const Rect& dirty) {
    std::string out;
    out.reserve(static_cast<std::size_t>(dirty.width()) * static_cast<std::size_t>(dirty.height()) * 12 + 64);

    for (int row = dirty.y0; row <= dirty.y1; ++row) {
        out += "\x1b[0m\x1b[" + std::to_string(row + 1) + ";" + std::to_string(dirty.x0 + 1) + "H";
        int currentFg = -1;
        int currentBg = -1;
        const int lastColumn = std::min(dirty.x1, width_ - 1);

        for (int column = dirty.x0; column <= lastColumn; ++column) {
            const std::size_t index = static_cast<std::size_t>(row) * static_cast<std::size_t>(width_) +
                                      static_cast<std::size_t>(column);
            const unsigned char role =
                backRole_[index] < kColorRoleCount ? backRole_[index] : static_cast<unsigned char>(Color::Normal);
            const RoleColor& color = palette_.roles[role];

            if (color.fg != currentFg || color.bg != currentBg) {
                out += "\x1b[38;2;" + std::to_string(color.fgRgb[0]) + ";" + std::to_string(color.fgRgb[1]) + ";" +
                       std::to_string(color.fgRgb[2]) + "m";
                out += "\x1b[48;2;" + std::to_string(color.bgRgb[0]) + ";" + std::to_string(color.bgRgb[1]) + ";" +
                       std::to_string(color.bgRgb[2]) + "m";
                currentFg = color.fg;
                currentBg = color.bg;
            }

            const char32_t code = back_[index].Char.UnicodeChar;
            // Суррогатная пара занимает две клетки: знак собирается один раз.
            if (code >= 0xD800 && code <= 0xDBFF && column + 1 <= lastColumn) {
                const char32_t low = back_[static_cast<std::size_t>(index) + 1].Char.UnicodeChar;
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    appendRune(out, 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00));
                    ++column;
                    continue;
                }
            }
            appendRune(out, code >= 0xDC00 && code <= 0xDFFF ? 0xFFFD : code);
        }
    }
    out += "\x1b[0m";

    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    std::size_t done = 0;
    while (done < out.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 8192));
        DWORD written = 0;
        if (!WriteFile(output, out.data() + done, chunk, &written, nullptr) || written == 0) return false;
        done += written;
    }
    return true;
}

std::size_t Canvas::cells() const {
    return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
}

std::string Canvas::rowText(int row) const {
    std::string out;
    if (row < 1 || row > height_ || width_ <= 0) return out;
    const std::size_t start = static_cast<std::size_t>(row - 1) * static_cast<std::size_t>(width_);
    for (int column = 0; column < width_; ++column) {
        const WCHAR symbol = back_[start + static_cast<std::size_t>(column)].Char.UnicodeChar;
        if (symbol >= 0xDC00 && symbol <= 0xDFFF) continue;  // вторая клетка суррогатной пары
        if (symbol >= 0xD800 && symbol <= 0xDBFF && column + 1 < width_) {
            const WCHAR low = back_[start + static_cast<std::size_t>(column) + 1].Char.UnicodeChar;
            if (low >= 0xDC00 && low <= 0xDFFF) {
                appendRune(out, 0x10000 + ((symbol - 0xD800) << 10) + (low - 0xDC00));
                ++column;
                continue;
            }
        }
        appendRune(out, symbol == 0 ? U' ' : symbol);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

WORD Canvas::roleAt(int row, int column) const {
    if (row < 1 || row > height_ || column < 1 || column > width_) return Color::Normal;
    return backRole_[static_cast<std::size_t>(row - 1) * static_cast<std::size_t>(width_) +
                     static_cast<std::size_t>(column - 1)];
}

WORD Canvas::attributeAt(int row, int column) const {
    if (row < 1 || row > height_ || column < 1 || column > width_) return 0;
    return back_[static_cast<std::size_t>(row - 1) * static_cast<std::size_t>(width_) +
                 static_cast<std::size_t>(column - 1)].Attributes;
}

WORD Canvas::attribute(unsigned char role) const {
    if (role >= kColorRoleCount) return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    const RoleColor& color = palette_.roles[role];
    const WORD fg = color.fg <= 15 ? color.fg : 7;
    // Фон 0 обнуляется в ноль, поэтому готовая пара собирается сдвигом индекса.
    const WORD bg = color.bg <= 15 ? color.bg : 0;
    return static_cast<WORD>(fg | (bg << 4));
}

CHAR_INFO Canvas::blank() {
    CHAR_INFO cell{};
    cell.Char.UnicodeChar = L' ';
    cell.Attributes = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    return cell;
}

}  // namespace slmm
