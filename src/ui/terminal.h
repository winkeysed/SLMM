#pragma once

// Консоль Windows: кодировка, режимы ввода и вывода, альтернативный экран.
// Класс по RAII возвращает курсор, экран и режимы, поэтому в main ничего
// не восстанавливается вручную.

#include <chrono>
#include <utility>

#include <windows.h>

namespace slmm {

class Terminal {
public:
    Terminal();
    ~Terminal();

    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    std::pair<int, int> size() const;
    // Терминал обрабатывает управляющие последовательности: от этого зависит,
    // можно ли выводить RGB-темы.
    bool vt() const { return ansi_; }
    // Миллисекунды от запуска: по ним двигаются анимации, часы кадра от них не
    // зависят, поэтому кадр не нужно перерисовывать ради времени.
    std::chrono::milliseconds uptime() const;

private:
    void fillScreen() const;
    void hideCursor() const;
    void showCursor() const;

    HANDLE input_ = nullptr;
    HANDLE output_ = nullptr;
    DWORD oldInput_ = 0;
    DWORD oldOutput_ = 0;
    bool restoreInput_ = false;
    bool restoreOutput_ = false;
    bool ansi_ = false;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

}  // namespace slmm
