#pragma once

// Кадр собирается в памяти и пишется одним WriteConsoleOutputW по изменившемуся
// прямоугольнику: статические области не перерисовываются, мерцания нет.
//
// Клетка помнит не атрибут, а роль цвета: тему можно менять на ходу, и уже
// нарисованное перекрашивается без пересборки кадра. Атрибут и RGB-тройка
// подставляются при выводе.

#include <cstddef>
#include <string_view>
#include <vector>

#include <windows.h>

#include "core/appearance.h"
#include "core/frame.h"

namespace slmm {

// Роли цвета: значения равны индексам `ColorRole` из core/appearance.h. Тон
// подбирается по роли, а не по вкусу: рамки холодные, содержимое — нейтральное,
// акцент только у выбранного и играющего. Какой цвет получит роль, решает тема.
namespace Color {
constexpr WORD Normal = 0;
constexpr WORD Dim = 1;
constexpr WORD Bright = 2;
constexpr WORD Frame = 3;
constexpr WORD Accent = 4;
constexpr WORD Good = 5;
constexpr WORD Alert = 6;
constexpr WORD Selected = 7;
constexpr WORD SelectedDim = 8;
}  // namespace Color

class Canvas {
public:
    void begin(int width, int height);
    void invalidate();
    void put(int row, int column, std::string_view text, WORD role);

    // Тема. Смена палитры перекрашивает уже нарисованное: следующий кадр уходит
    // целиком, но без пересборки содержимого.
    void setPalette(const Palette& palette);
    // Терминал умеет VT: только тогда возможен RGB-вывод, и только для RGB-темы.
    void setVt(bool supported) { vt_ = supported; }

    void present();

    int width() const { return width_; }
    int height() const { return height_; }

    // Содержимое заднего буфера: нужно снимкам кадра в тестах, консоль для этого
    // не требуется. Строка отдаётся без хвостовых пробелов.
    std::string rowText(int row) const;
    // Роль клетки: по ней проверяется, что тема действительно применилась.
    WORD roleAt(int row, int column) const;
    // Атрибут клетки по текущей палитре. Считается при выводе кадра, поэтому
    // читать его имеет смысл после `present`.
    WORD attributeAt(int row, int column) const;

private:
    std::size_t cells() const;
    WORD attribute(unsigned char role) const;
    Rect dirtyRect() const;
    bool presentRgb(const Rect& dirty);
    bool presentCells(const Rect& dirty);
    static CHAR_INFO blank();

    int width_ = 0;
    int height_ = 0;
    bool full_ = true;
    bool vt_ = false;
    Palette palette_ = makePalette(0);
    std::vector<CHAR_INFO> front_;
    std::vector<CHAR_INFO> back_;
    // Роль каждой клетки: по ней считается и атрибут, и RGB-тройка.
    std::vector<unsigned char> frontRole_;
    std::vector<unsigned char> backRole_;
};

}  // namespace slmm
