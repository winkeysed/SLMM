#pragma once

// Геометрия интерфейса: как делить окно на панели, из каких глифов складывается
// рамка на пересечениях, как выглядят полосы прогресса и громкости, какое окно
// строк показывать в списке. Всё считается в клетках терминала; ни про Win32, ни
// про отрисовку здесь не сказано — поэтому это проверяется юнит-тестами.

#include <algorithm>
#include <string>
#include <vector>

#include "core/appearance.h"
#include "core/text.h"

namespace slmm {

// Ниже этого размера компоновка с рамками не помещается.
constexpr int kMinLayoutWidth = 72;
constexpr int kMinLayoutHeight = 22;

// Минимальная ширина колонки текста: на уже строки рвутся на каждом втором
// слове, и текст становится нечитаемым.
constexpr int kLyricsMinWidth = 30;
// Левая колонка уже этой ширины не берёт обложку и список: подписи не помещаются.
constexpr int kLeftMinWidth = 33;

// Область в клетках: координаты 1-based и включительно, как у Canvas::put.
struct Area {
    int top = 0;
    int bottom = -1;
    int left = 0;
    int right = -1;

    int width() const { return right - left + 1; }
    int height() const { return bottom - top + 1; }
    bool empty() const { return bottom < top || right < left; }
};

// Попадание клетки в область: по этому мышь узнаёт, в какую панель кликнули.
inline bool inside(const Area& area, int row, int column) {
    return !area.empty() && row >= area.top && row <= area.bottom && column >= area.left &&
           column <= area.right;
}

// ---------------------------------------------------------------------------
// Линии рамки
// ---------------------------------------------------------------------------

// Клетки, занятые линиями рамки. Пересечение двух линий — это одна клетка, а не
// две, поэтому панель, примыкающая к разделителю, не даёт двойную черту. По наличию
// соседей клетка получает уголок, крест или T-образный стык.
class LineGrid {
public:
    void resize(int width, int height) {
        width_ = std::max(0, width);
        height_ = std::max(0, height);
        marks_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), 0);
    }

    void clear() { std::fill(marks_.begin(), marks_.end(), static_cast<unsigned char>(0)); }

    void horizontal(int row, int fromColumn, int toColumn) {
        for (int column = fromColumn; column <= toColumn; ++column) mark(row, column, kHorizontal);
    }

    void vertical(int column, int fromRow, int toRow) {
        for (int row = fromRow; row <= toRow; ++row) mark(row, column, kVertical);
    }

    // Прямоугольник целиком: четыре стороны, углы помечены обеими осями, поэтому
    // стык с другой линией получится правильным.
    void box(const Area& outer) {
        if (outer.empty()) return;
        horizontal(outer.top, outer.left, outer.right);
        horizontal(outer.bottom, outer.left, outer.right);
        vertical(outer.left, outer.top, outer.bottom);
        vertical(outer.right, outer.top, outer.bottom);
    }

    int width() const { return width_; }
    int height() const { return height_; }

    // Глиф клетки рамки; пустая строка — линии в ней нет.
    std::string glyphAt(int row, int column) const {
        const unsigned char self = cell(row, column);
        if (self == 0) return {};
        // Сосед считается только по своей оси: горизонтальная линия над клеткой
        // вертикали не соединяет.
        const bool up = (cell(row - 1, column) & kVertical) != 0;
        const bool down = (cell(row + 1, column) & kVertical) != 0;
        const bool left = (cell(row, column - 1) & kHorizontal) != 0;
        const bool right = (cell(row, column + 1) & kHorizontal) != 0;
        const int lines = (up ? 1 : 0) + (down ? 1 : 0) + (left ? 1 : 0) + (right ? 1 : 0);

        if (lines >= 4) return encodeRune(0x253C);  // ┼
        if (lines == 3) {
            if (up && left && right) return encodeRune(0x2534);  // ┴
            if (down && left && right) return encodeRune(0x252C);  // ┬
            if (up && down && right) return encodeRune(0x251C);  // ├
            return encodeRune(0x2524);  // ┤ — up && down && left
        }
        if (lines == 2) {
            if (up && down) return encodeRune(0x2502);  // │
            if (left && right) return encodeRune(0x2500);  // ─
            if (down && right) return encodeRune(0x250C);  // ┌
            if (down && left) return encodeRune(0x2510);  // ┐
            if (up && right) return encodeRune(0x2514);  // └
            return encodeRune(0x2518);  // ┘ — up && left
        }
        if (lines == 1) return (up || down) ? encodeRune(0x2502) : encodeRune(0x2500);
        return (self & kVertical) ? encodeRune(0x2502) : encodeRune(0x2500);
    }

private:
    static constexpr unsigned char kHorizontal = 1;
    static constexpr unsigned char kVertical = 2;

    void mark(int row, int column, unsigned char axis) {
        const std::size_t index = offset(row, column);
        if (index == kOutOfRange) return;
        marks_[index] = static_cast<unsigned char>(marks_[index] | axis);
    }

    unsigned char cell(int row, int column) const {
        const std::size_t index = offset(row, column);
        return index == kOutOfRange ? 0 : marks_[index];
    }

    // Клетки вне сетки; 0 — то же самое, что самая левая верхняя клетка, поэтому
    // значение с заведомо недопустимым индексом.
    static constexpr std::size_t kOutOfRange = static_cast<std::size_t>(-1);

    std::size_t offset(int row, int column) const {
        if (row < 1 || row > height_ || column < 1 || column > width_) return kOutOfRange;
        return static_cast<std::size_t>(row - 1) * static_cast<std::size_t>(width_) +
               static_cast<std::size_t>(column - 1);
    }

    int width_ = 0;
    int height_ = 0;
    std::vector<unsigned char> marks_;
};

// ---------------------------------------------------------------------------
// Компоновка окна
// ---------------------------------------------------------------------------

// Что нужно знать о содержимом, чтобы разложить окно: режимы показа, режим
// компоновки и длина списка. Панели прячутся сами, если для них не осталось места.
struct LayoutInput {
    int width = 0;
    int height = 0;
    bool showArt = true;
    bool showLyrics = true;
    int trackCount = 0;
    LayoutMode mode = LayoutMode::Normal;
};

struct Layout {
    Area frame;         // внешняя рамка: от первой строки до предпоследней
    Area body;          // колонки между верхней рамкой и транспортом
    Area left;          // обложка и список
    Area right;         // текст; при одной колонке совпадает с body
    Area art;
    Area playlist;
    Area transport;     // название трека и полосы
    Area titleLine;     // строка названия; в компактном режиме её нет
    Area footer;        // подсказки клавиш
    int split = 0;         // колонка вертикальной линии, 0 — колонок нет
    int dividerRow = 0;    // линия над транспортной частью
    int footerRow = 0;     // линия над подсказками
    int playlistRow = 0;   // линия между обложкой и списком
    int statusRow = 0;     // строка сообщений под рамкой
    bool showPlaylist = false;
};

// Окно списка: первое видимое положение и число строк. Курсор удерживается в
// видимой области минимальным сдвигом, поэтому список не запрыгивает на каждом
// шаге стрелками.
struct ListWindow {
    int first = 0;
    int rows = 0;
};

inline ListWindow listWindow(int index, int count, int rows, int previousFirst = 0) {
    ListWindow window;
    if (count <= 0 || rows <= 0) return window;
    window.rows = std::min(rows, count);
    const int limit = std::max(0, count - window.rows);
    int first = std::clamp(previousFirst, 0, limit);
    const int position = std::clamp(index, 0, count - 1);
    if (position < first) first = position;
    else if (position >= first + window.rows) first = position - window.rows + 1;
    window.first = std::clamp(first, 0, limit);
    return window;
}

// Полоса из двух частей: заполнение и остаток. Раздельные строки нужны, чтобы
// экранировать их разными цветами, а не одним.
struct Bar {
    std::string filled;
    std::string empty;

    int cells() const { return textWidth(filled) + textWidth(empty); }
};

// Полоса прогресса: сыгранное — плотным знаком набора, остаток — светлым. У
// наборов с восьмушками граничная клетка добирается долями, чтобы полоса шла
// непрерывно, а не прыгала раз в несколько секунд: доли есть только у блоков,
// остальные наборы ставят границу целой клеткой.
inline Bar progressBar(int position, int duration, int cells, BarStyle style = BarStyle::Blocks) {
    Bar bar;
    if (cells <= 0) return bar;
    const std::string fill = encodeRune(barFillGlyph(style));
    const std::string rest = encodeRune(barEmptyGlyph(style));
    if (duration <= 0) {
        bar.empty = glyphRun(rest, cells);
        return bar;
    }

    static const char32_t kEighths[] = {U' ', U'▏', U'▎', U'▍', U'▌', U'▋', U'▊', U'▉', U'█'};
    const long long parts = static_cast<long long>(cells) * 8;
    const long long played = std::clamp(static_cast<long long>(position), 0LL,
                                        static_cast<long long>(duration)) *
                             parts / duration;
    const int full = std::min(static_cast<int>(played / 8), cells);
    const int fraction = static_cast<int>(played % 8);

    bar.filled = glyphRun(fill, full);
    if (fraction > 0 && full < cells) {
        bar.filled += style == BarStyle::Blocks ? encodeRune(kEighths[fraction]) : fill;
    }
    bar.empty = glyphRun(rest, cells - textWidth(bar.filled));
    return bar;
}

// Полоса громкости: заполнение мягким знаком набора, остаток светлым.
inline Bar volumeBar(int volume, int cells, BarStyle style = BarStyle::Blocks) {
    Bar bar;
    if (cells <= 0) return bar;
    const int filled =
        std::clamp(static_cast<int>(static_cast<long long>(volume) * cells / 1000), 0, cells);
    bar.filled = glyphRun(encodeRune(barVolumeFillGlyph(style)), filled);
    bar.empty = glyphRun(encodeRune(barEmptyGlyph(style)), cells - filled);
    return bar;
}

inline Layout makeLayout(const LayoutInput& input) {
    Layout layout;
    const int width = input.width;
    const int height = input.height;
    if (width < kMinLayoutWidth || height < kMinLayoutHeight) return layout;

    const bool compact = input.mode == LayoutMode::Compact;
    // Строки сверху вниз: рамка, колонки, разделитель, транспорт, разделитель,
    // подсказки, нижняя рамка и под ней — строка сообщений. В компактном режиме
    // строка названия уходит в рамку, поэтому транспорту хватает одной строки, а
    // телу достаётся ещё одна.
    layout.frame = {1, height - 1, 1, width};
    layout.statusRow = height;
    layout.footer = {height - 2, height - 2, 2, width - 1};
    layout.footerRow = height - 3;
    if (compact) {
        layout.transport = {height - 4, height - 4, 2, width - 1};
        layout.dividerRow = height - 5;
        layout.body = {2, height - 6, 2, width - 1};
    } else {
        layout.transport = {height - 5, height - 4, 2, width - 1};
        layout.titleLine = {height - 5, height - 5, 2, width - 1};
        layout.dividerRow = height - 6;
        layout.body = {2, height - 7, 2, width - 1};
    }

    // Обложка в компактном режиме не рисуется вовсе: место важнее картинки.
    const bool wantArt = input.showArt && !compact;
    // Левая колонка нужна, если есть что в неё положить: обложку или список.
    // Без текста колонки не нужны вовсе — панель растягивается на всё окно.
    const bool columns = (wantArt || input.trackCount > 0) && input.showLyrics;
    layout.left = layout.body;
    layout.right = layout.body;
    if (columns) {
        // Доля левой колонки зависит от режима: обычный — две пятых, широкий —
        // почти половина, компактный — узкая полоса под один список.
        const int widest = std::max(kLeftMinWidth, width - kLyricsMinWidth - 3);
        int share = 0;
        switch (input.mode) {
            case LayoutMode::Wide: share = std::clamp(width * 48 / 100, kLeftMinWidth, std::min(76, widest)); break;
            case LayoutMode::Compact: share = std::clamp(width / 3, 26, std::min(44, widest)); break;
            case LayoutMode::Normal: share = std::clamp(width * 2 / 5, kLeftMinWidth, widest); break;
        }
        layout.split = share;
        layout.left = {layout.body.top, layout.body.bottom, 2, layout.split - 1};
        layout.right = {layout.body.top, layout.body.bottom, layout.split + 1, width - 1};
    }

    // Список под обложкой требует места и для неё: шесть строк пластинку ещё
    // показывают, три строки списка — уже читаемый кусок очереди. Без обложки
    // список забирает колонку целиком.
    const int rows = layout.left.height();
    const int listRows = std::clamp(rows / 3, 3, 12);
    layout.showPlaylist = input.trackCount > 0 && layout.left.width() >= 24 &&
                          (!wantArt || rows >= listRows + 7);

    if (!layout.showPlaylist) {
        layout.art = wantArt ? layout.left : Area{};
    } else if (wantArt) {
        layout.playlistRow = layout.left.bottom - listRows;
        layout.playlist = {layout.playlistRow + 1, layout.left.bottom, layout.left.left, layout.left.right};
        layout.art = {layout.left.top, layout.playlistRow - 1, layout.left.left, layout.left.right};
    } else {
        layout.playlist = layout.left;
    }
    return layout;
}

// Линии компоновки. Вертикальная линия колонок доходит до разделителя транспорта,
// поэтому на стыках получаются «┬» и «┴», а не наложенные друг на друга черты.
inline void layoutLines(const Layout& layout, LineGrid& grid) {
    if (layout.frame.empty()) return;
    grid.box(layout.frame);
    grid.horizontal(layout.dividerRow, layout.frame.left, layout.frame.right);
    grid.horizontal(layout.footerRow, layout.frame.left, layout.frame.right);
    if (layout.split > 0) grid.vertical(layout.split, layout.frame.top, layout.dividerRow);
    if (layout.playlistRow > 0) grid.horizontal(layout.playlistRow, layout.frame.left, layout.split);
}

}  // namespace slmm
