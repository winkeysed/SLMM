#pragma once

// Синхронный текст в формате LRC: метки [mm:ss], доли секунды, повторные метки,
// общий сдвиг [offset:N] и стабильная сортировка строк по времени. Плюс
// пользовательский сдвиг, окно видимых строк, запись LRC и правка меток.

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

#include "core/text.h"

namespace slmm {

// ---------------------------------------------------------------------------
// Синхронный текст (LRC)
// ---------------------------------------------------------------------------

struct LyricLine {
    int time = 0;
    std::string text;
};

struct Lyrics {
    std::vector<LyricLine> lines;
    int offset = 0;
    bool hasOffset = false;
};

namespace detail {

// [mm:ss], [mm:ss.f], [mm:ss.ff], [mm:ss.fff]; минуты 1–3 цифры, секунды 1–2.
inline bool parseTimestamp(std::string_view line, std::size_t start, int& milliseconds, std::size_t& end) {
    if (start >= line.size() || line[start] != '[') return false;
    std::size_t index = start + 1;

    int minutes = 0;
    int digits = 0;
    while (index < line.size() && isDigit(line[index]) && digits < 4) {
        minutes = minutes * 10 + digitValue(line[index]);
        ++index;
        ++digits;
    }
    if (digits < 1 || digits > 3) return false;
    if (index >= line.size() || line[index] != ':') return false;
    ++index;

    int seconds = 0;
    digits = 0;
    while (index < line.size() && isDigit(line[index]) && digits < 3) {
        seconds = seconds * 10 + digitValue(line[index]);
        ++index;
        ++digits;
    }
    if (digits < 1 || digits > 2 || seconds > 59) return false;

    int fraction = 0;
    if (index < line.size() && (line[index] == '.' || line[index] == ':')) {
        ++index;
        digits = 0;
        while (index < line.size() && isDigit(line[index]) && digits < 4) {
            fraction = fraction * 10 + digitValue(line[index]);
            ++index;
            ++digits;
        }
        if (digits < 1 || digits > 3) return false;
        if (digits == 1) fraction *= 100;
        else if (digits == 2) fraction *= 10;
    }
    if (index >= line.size() || line[index] != ']') return false;

    milliseconds = minutes * 60000 + seconds * 1000 + fraction;
    end = index + 1;
    return true;
}

// [offset:N] — сдвиг в миллисекундах, знак необязателен.
inline bool parseOffset(std::string_view line, std::size_t start, int& value, std::size_t& end) {
    if (start >= line.size() || line[start] != '[') return false;
    std::size_t index = start + 1;
    if (!equalAsciiFold(line, index, "offset")) return false;
    index += 6;
    if (index >= line.size() || line[index] != ':') return false;
    ++index;
    while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) ++index;

    bool negative = false;
    if (index < line.size() && (line[index] == '+' || line[index] == '-')) {
        negative = line[index] == '-';
        ++index;
    }
    int number = 0;
    int digits = 0;
    while (index < line.size() && isDigit(line[index])) {
        number = number * 10 + digitValue(line[index]);
        ++index;
        ++digits;
    }
    if (digits == 0) return false;
    while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) ++index;
    if (index >= line.size() || line[index] != ']') return false;

    value = negative ? -number : number;
    end = index + 1;
    return true;
}

}  // namespace detail

// Разбор LRC. Смещение применяется ко всему файлу независимо от места тега,
// строки сортируются стабильно, поэтому повторы сохраняют исходный порядок.
inline Lyrics parseLyrics(std::string_view source) {
    Lyrics lyrics;
    if (source.size() >= 3 && static_cast<unsigned char>(source[0]) == 0xEF &&
        static_cast<unsigned char>(source[1]) == 0xBB && static_cast<unsigned char>(source[2]) == 0xBF) {
        source.remove_prefix(3);
    }

    struct RawLine {
        std::vector<int> times;
        std::string text;
    };
    std::vector<RawLine> raw;

    std::size_t start = 0;
    while (start <= source.size()) {
        std::size_t end = source.find('\n', start);
        if (end == std::string_view::npos) end = source.size();
        std::string_view line = source.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        // Смещение ищется по всей строке: тег может стоять в любом месте файла.
        for (std::size_t index = 0; index < line.size(); ++index) {
            int value = 0;
            std::size_t tagEnd = 0;
            if (line[index] == '[' && detail::parseOffset(line, index, value, tagEnd)) {
                lyrics.offset = value;
                lyrics.hasOffset = true;
            }
        }

        RawLine current;
        std::size_t index = 0;
        std::size_t textStart = 0;
        while (index < line.size()) {
            int time = 0;
            std::size_t tagEnd = 0;
            if (line[index] == '[' && detail::parseTimestamp(line, index, time, tagEnd)) {
                current.times.push_back(time);
                index = tagEnd;
                textStart = tagEnd;
            } else {
                ++index;
            }
        }
        if (!current.times.empty()) {
            current.text = std::string(line.substr(textStart));
            raw.push_back(std::move(current));
        }

        if (end == source.size()) break;
        start = end + 1;
    }

    for (const RawLine& line : raw) {
        for (const int time : line.times) {
            lyrics.lines.push_back({std::max(0, time + lyrics.offset), line.text});
        }
    }
    std::stable_sort(lyrics.lines.begin(), lyrics.lines.end(),
                     [](const LyricLine& a, const LyricLine& b) { return a.time < b.time; });
    return lyrics;
}

// ---------------------------------------------------------------------------
// Пользовательский сдвиг, окно видимых строк и режим показа
// ---------------------------------------------------------------------------

// Смещение из настроек пользователя хранится отдельно от [offset:N] файла:
// файл уже применён при разборе, а этот сдвиг накладывается при показе.
inline constexpr int kLyricOffsetStepMs = 100;
inline constexpr int kLyricOffsetFastStepMs = 1000;
inline constexpr int kLyricOffsetLimitMs = 60000;

// Минимум и максимум видимых строк: две строки контекста и весь экран.
inline constexpr int kMinVisibleLyricLines = 3;
inline constexpr int kMaxVisibleLyricLines = 15;

inline int clampLyricOffset(int milliseconds) {
    return std::clamp(milliseconds, -kLyricOffsetLimitMs, kLyricOffsetLimitMs);
}

inline int shiftLyricOffset(int currentMs, int deltaMs) { return clampLyricOffset(currentMs + deltaMs); }

inline int clampVisibleLyricLines(int count) {
    return std::clamp(count, kMinVisibleLyricLines, kMaxVisibleLyricLines);
}

enum class LyricsMode { Normal, OnlyLyrics, Hidden };

inline LyricsMode nextLyricsMode(LyricsMode mode) {
    switch (mode) {
        case LyricsMode::Normal: return LyricsMode::OnlyLyrics;
        case LyricsMode::OnlyLyrics: return LyricsMode::Hidden;
        case LyricsMode::Hidden: return LyricsMode::Normal;
    }
    return LyricsMode::Normal;
}

inline const char* lyricsModeName(LyricsMode mode) {
    switch (mode) {
        case LyricsMode::OnlyLyrics: return "lyrics";
        case LyricsMode::Hidden: return "hidden";
        case LyricsMode::Normal: break;
    }
    return "normal";
}

inline const char* lyricsModeLabel(LyricsMode mode) {
    switch (mode) {
        case LyricsMode::OnlyLyrics: return "TEXT ONLY";
        case LyricsMode::Hidden: return "TEXT HIDDEN";
        case LyricsMode::Normal: break;
    }
    return "TEXT NORMAL";
}

// Строгие имена: файл настроек пишет сама программа, свободные варианты не нужны.
inline bool parseLyricsMode(std::string_view text, LyricsMode& mode) {
    if (text == "normal") {
        mode = LyricsMode::Normal;
        return true;
    }
    if (text == "lyrics") {
        mode = LyricsMode::OnlyLyrics;
        return true;
    }
    if (text == "hidden") {
        mode = LyricsMode::Hidden;
        return true;
    }
    return false;
}

// Время строки с учётом пользовательского сдвига. Ниже нуля не опускается:
// иначе строки до начала трека начнут перекрывать друг друга.
inline int effectiveLyricTime(const LyricLine& line, int offsetMs) {
    return std::max(0, line.time + offsetMs);
}

// Индекс активной строки; до первой метки активна строка 0, пустой текст — -1.
inline int activeLyricIndex(const std::vector<LyricLine>& lines, int positionMs, int offsetMs = 0) {
    if (lines.empty()) return -1;
    int active = 0;
    for (std::size_t index = 0; index < lines.size(); ++index) {
        if (effectiveLyricTime(lines[index], offsetMs) <= positionMs) {
            active = static_cast<int>(index);
        } else {
            break;
        }
    }
    return active;
}

struct LyricRange {
    int first = 0;
    int last = -1;

    bool empty() const { return last < first; }
    int count() const { return last - first + 1; }
};

// Окно из visibleLines строк вокруг активной. Окно прижимается к краям, поэтому
// у первой и последней строки оно не уезжает за пределы вектора.
inline LyricRange visibleLyricRange(int active, int visibleLines, int totalLines) {
    if (totalLines <= 0 || active < 0) return {};
    const int count = std::clamp(visibleLines, 1, totalLines);
    const int before = (count - 1) / 2;
    const int first = std::clamp(active - before, 0, totalLines - count);
    return {first, first + count - 1};
}

// ---------------------------------------------------------------------------
// Запись LRC и редактор таймкодов
// ---------------------------------------------------------------------------

// Миллисекунды в метку [mm:ss.mmm]: точность сохраняется полностью, [offset:N]
// в файл не пишется — смещения уже входят в сами метки.
inline std::string formatLrcTimestamp(int milliseconds) {
    const int clamped = std::max(0, milliseconds);
    const int minutes = clamped / 60000;
    const int seconds = (clamped / 1000) % 60;
    const int millis = clamped % 1000;
    char buffer[24]{};
    std::snprintf(buffer, sizeof buffer, "[%02d:%02d.%03d]", minutes, seconds, millis);
    return buffer;
}

inline std::string writeLyrics(const Lyrics& lyrics) {
    std::string result;
    for (const LyricLine& line : lyrics.lines) {
        result += formatLrcTimestamp(line.time);
        result += line.text;
        result.push_back('\n');
    }
    return result;
}

// Ставит время строке и восстанавливает порядок. Возвращает новый индекс строки:
// после сортировки он может отличаться от исходного, и редактор обязан это учесть.
inline int setLyricTime(std::vector<LyricLine>& lines, int index, int timeMs) {
    if (index < 0 || index >= static_cast<int>(lines.size())) return index;
    lines[static_cast<std::size_t>(index)].time = std::max(0, timeMs);

    std::vector<int> order(lines.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [&lines](int left, int right) { return lines[left].time < lines[right].time; });

    std::vector<LyricLine> sorted;
    sorted.reserve(lines.size());
    int position = index;
    for (std::size_t step = 0; step < order.size(); ++step) {
        if (order[step] == index) position = static_cast<int>(step);
        sorted.push_back(lines[static_cast<std::size_t>(order[step])]);
    }
    lines = std::move(sorted);
    return position;
}

// Запекание пользовательского сдвига в метки: тот же сдвиг и то же ограничение
// нулём, что и при показе, поэтому порядок строк не меняется.
inline void bakeLyricOffset(std::vector<LyricLine>& lines, int offsetMs) {
    if (offsetMs == 0) return;
    for (LyricLine& line : lines) line.time = std::max(0, line.time + offsetMs);
}

// Сдвиг для экрана: `0.0s`, `+0.3s`, `-1.2s` — одна десятая секунды.
inline std::string formatLyricOffset(int milliseconds) {
    const int value = clampLyricOffset(milliseconds);
    // Доли меньше десятых не показываются: иначе ноль превращался бы в `-0.0s`.
    if (value > -100 && value < 100) return "0.0s";
    const bool negative = value < 0;
    const int absolute = negative ? -value : value;
    std::string result = negative ? "-" : "+";
    result += std::to_string(absolute / 1000);
    result += '.';
    result += static_cast<char>('0' + (absolute % 1000) / 100);
    result += 's';
    return result;
}

}  // namespace slmm
