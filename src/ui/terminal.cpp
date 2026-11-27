#include "ui/terminal.h"

#include <algorithm>
#include <iostream>

#include "ui/canvas.h"

namespace slmm {

namespace {

// Ниже этого плееру тесно: 72x22 он переживает, но колонки сжимаются в щели.
constexpr int kPreferredColumns = 100;
constexpr int kPreferredRows = 30;

// Окно консоли запускается мелким, а раскладка в нём не читается. Тянем окно до
// удобного размера, но не больше того, что влезает на экран с текущим шрифтом.
// В Windows Terminal размером владеет сам терминал, поэтому вызов там может
// ничего не изменить — это нормально, плеер просто остаётся как есть.
void expandWindow(HANDLE output) {
    if (GetConsoleWindow() == nullptr) return;
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output, &info)) return;

    const int width = info.srWindow.Right - info.srWindow.Left + 1;
    const int height = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (width >= kPreferredColumns && height >= kPreferredRows) return;

    const COORD largest = GetLargestConsoleWindowSize(output);
    if (largest.X <= 0 || largest.Y <= 0) return;
    // Только расширяем: широкое, но низкое окно не должно стать уже.
    const int targetWidth = std::max(width, std::min(kPreferredColumns, static_cast<int>(largest.X)));
    const int targetHeight = std::max(height, std::min(kPreferredRows, static_cast<int>(largest.Y)));
    if (targetWidth <= width && targetHeight <= height) return;
    const SHORT wantWidth = static_cast<SHORT>(targetWidth);
    const SHORT wantHeight = static_cast<SHORT>(targetHeight);

    // Буфер не бывает уже окна: сначала расширяем его, потом ставим окно.
    // Прокрутка вверх при этом сбрасывается — плеер всё равно рисует свой экран.
    if (info.dwSize.X < wantWidth || info.dwSize.Y < wantHeight) {
        const COORD buffer{static_cast<SHORT>(std::max<int>(info.dwSize.X, wantWidth)),
                           static_cast<SHORT>(std::max<int>(info.dwSize.Y, wantHeight))};
        SetConsoleScreenBufferSize(output, buffer);
    }
    SMALL_RECT rect{0, 0, static_cast<SHORT>(wantWidth - 1), static_cast<SHORT>(wantHeight - 1)};
    SetConsoleWindowInfo(output, TRUE, &rect);
}

}  // namespace

Terminal::Terminal() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    input_ = GetStdHandle(STD_INPUT_HANDLE);
    output_ = GetStdHandle(STD_OUTPUT_HANDLE);
    expandWindow(output_);

    DWORD mode = 0;
    if (GetConsoleMode(output_, &mode)) {
        oldOutput_ = mode;
        // Без VT-режима альтернативный экран недоступен: рисуем поверх обычного.
        if (SetConsoleMode(output_, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
            ansi_ = true;
            restoreOutput_ = true;
        }
    }
    if (GetConsoleMode(input_, &mode)) {
        oldInput_ = mode;
        const DWORD plain = (mode & ~ENABLE_ECHO_INPUT & ~ENABLE_LINE_INPUT & ~ENABLE_QUICK_EDIT_MODE) |
                            ENABLE_EXTENDED_FLAGS;
        // Мышь ставится только вместе с флагами: без ENABLE_EXTENDED_FLAGS левая
        // кнопка осталась бы выделением текста, а не событием. Терминал, который
        // мышь не отдаёт, просто возвращается к обычному вводу.
        restoreInput_ = SetConsoleMode(input_, plain | ENABLE_MOUSE_INPUT) != FALSE ||
                        SetConsoleMode(input_, plain) != FALSE;
    }

    if (ansi_) {
        // XTWINOPS 8 растягивает окно терминала (Windows Terminal это умеет,
        // conhost последовательность игнорирует — ему хватило SetConsoleWindowInfo).
        const auto dims = size();
        if (dims.first < kPreferredColumns || dims.second < kPreferredRows) {
            std::cout << "\x1b[8;" << kPreferredRows << ";" << kPreferredColumns << "t" << std::flush;
        }
        std::cout << "\x1b[?1049h\x1b[?25l" << std::flush;
    } else {
        fillScreen();
        hideCursor();
    }
}

Terminal::~Terminal() {
    if (ansi_) {
        std::cout << "\x1b[0m\x1b[?25h\x1b[?1049l" << std::flush;
    } else {
        fillScreen();
        showCursor();
    }
    if (restoreInput_) SetConsoleMode(input_, oldInput_);
    if (restoreOutput_) SetConsoleMode(output_, oldOutput_);
}

std::pair<int, int> Terminal::size() const {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output_, &info)) return {120, 36};
    return {info.srWindow.Right - info.srWindow.Left + 1, info.srWindow.Bottom - info.srWindow.Top + 1};
}

std::chrono::milliseconds Terminal::uptime() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_);
}

void Terminal::fillScreen() const {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(output_, &info)) return;
    const COORD home{0, 0};
    const DWORD cells = static_cast<DWORD>(info.dwSize.X) * static_cast<DWORD>(info.dwSize.Y);
    DWORD written = 0;
    FillConsoleOutputCharacterW(output_, L' ', cells, home, &written);
    FillConsoleOutputAttribute(output_, Color::Normal, cells, home, &written);
    SetConsoleCursorPosition(output_, home);
}

void Terminal::hideCursor() const {
    CONSOLE_CURSOR_INFO cursor{};
    if (GetConsoleCursorInfo(output_, &cursor)) {
        cursor.bVisible = FALSE;
        SetConsoleCursorInfo(output_, &cursor);
    }
}

void Terminal::showCursor() const {
    CONSOLE_CURSOR_INFO cursor{};
    if (GetConsoleCursorInfo(output_, &cursor)) {
        cursor.bVisible = TRUE;
        SetConsoleCursorInfo(output_, &cursor);
    }
}

}  // namespace slmm
