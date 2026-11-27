#pragma once

// Часы воспроизведения без аудиоустройства и плавная громкость. У обоих классов
// часы подменяются, поэтому поведение проверяется без ожидания и без звука.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <utility>

namespace slmm {

// ---------------------------------------------------------------------------
// Демо-таймер с подменяемыми часами
// ---------------------------------------------------------------------------

using TimePoint = std::chrono::steady_clock::time_point;

class DemoTimer {
public:
    using Clock = std::function<TimePoint()>;

    explicit DemoTimer(int durationMs = 275000, Clock clock = nullptr)
        : duration_(durationMs), clock_(std::move(clock)) {
        if (!clock_) clock_ = [] { return std::chrono::steady_clock::now(); };
        anchor_ = clock_();
    }

    void start() {
        base_ = 0;
        paused_ = false;
        anchor_ = clock_();
    }

    void seek(int milliseconds) {
        base_ = std::clamp(milliseconds, 0, duration_);
        anchor_ = clock_();
    }

    // Конец записи: повторное нажатие паузы перезапускает трек.
    void togglePause() {
        if (finished()) {
            seek(0);
            paused_ = false;
            return;
        }
        if (paused_) {
            anchor_ = clock_();
            paused_ = false;
        } else {
            base_ = position();
            paused_ = true;
        }
    }

    // Вызывается после сна или приостановки ОС: позиция не прыгает.
    void rebase() {
        if (paused_) return;
        base_ = position();
        anchor_ = clock_();
    }

    int position() const {
        if (paused_) return base_;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - anchor_).count();
        return std::clamp(base_ + static_cast<int>(elapsed), 0, duration_);
    }

    int duration() const { return duration_; }
    bool paused() const { return paused_; }
    bool finished() const { return position() >= duration_; }

private:
    int duration_;
    int base_ = 0;
    bool paused_ = false;
    TimePoint anchor_{};
    Clock clock_;
};

// ---------------------------------------------------------------------------
// Шаги перемотки и переход к проценту трека
// ---------------------------------------------------------------------------

// Набор шагов задан в порядке обхода клавишами [ и ]: 1 → 5 → 10 → 30 → 1 с.
inline constexpr int kSeekStepsMs[] = {1000, 5000, 10000, 30000};

// Следующий шаг по кругу. Неизвестное текущее значение начинает с первого.
inline int nextSeekStep(int currentMs, int direction) {
    constexpr int count = static_cast<int>(std::size(kSeekStepsMs));
    int index = 0;
    for (int i = 0; i < count; ++i) {
        if (kSeekStepsMs[i] == currentMs) index = i;
    }
    const int offset = direction >= 0 ? 1 : -1;
    return kSeekStepsMs[(index + offset + count) % count];
}

// Клавиши 1–9: 1 — 10 %, 9 — 90 % трека (0 занят экраном источников).
// Неизвестная длительность — только старт.
inline int percentPosition(int durationMs, int digit) {
    if (durationMs <= 0) return 0;
    const int clamped = std::clamp(digit, 0, 9);
    return static_cast<int>(static_cast<long long>(durationMs) * clamped / 10);
}

// ---------------------------------------------------------------------------
// Плавное изменение громкости
// ---------------------------------------------------------------------------

// Линейный переход 0–1000. Часы подменяются в тестах, значение считается от времени,
// поэтому кадр не обязан приходить с фиксированным шагом.
class Fader {
public:
    using Clock = std::function<TimePoint()>;

    explicit Fader(int value = 0, Clock clock = nullptr) : clock_(std::move(clock)) {
        if (!clock_) clock_ = [] { return std::chrono::steady_clock::now(); };
        start_ = clock_();
        from_ = clampValue(value);
        target_ = from_;
    }

    // Мгновенная установка: тишина при открытии и на паузе.
    void jump(int value) {
        from_ = clampValue(value);
        target_ = from_;
        duration_ = 0;
        start_ = clock_();
    }

    // Плавный переход от текущего значения к цели.
    void rampTo(int target, int durationMs) {
        from_ = value();
        target_ = clampValue(target);
        start_ = clock_();
        duration_ = std::max(0, durationMs);
        if (duration_ == 0) from_ = target_;
    }

    int value() const {
        if (duration_ <= 0) return target_;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - start_).count();
        if (elapsed >= duration_) return target_;
        if (elapsed <= 0) return from_;
        const double ratio = static_cast<double>(elapsed) / static_cast<double>(duration_);
        return from_ + static_cast<int>(std::lround((target_ - from_) * ratio));
    }

    int target() const { return target_; }
    bool finished() const { return value() == target_; }

    static int clampValue(int value) { return std::clamp(value, 0, 1000); }

private:
    Clock clock_;
    TimePoint start_{};
    int from_ = 0;
    int target_ = 0;
    int duration_ = 0;
};

}  // namespace slmm
