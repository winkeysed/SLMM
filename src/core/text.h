#pragma once

// Текст в терминале: разбор UTF-8, ширина символов в ячейках, обрезка и перенос
// по ячейкам, а не по байтам. Плюс мелкие ASCII-помощники для разборщиков.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace slmm {

// ---------------------------------------------------------------------------
// UTF-8 и ширина в терминальных ячейках
// ---------------------------------------------------------------------------

struct Rune {
    char32_t code = 0xFFFD;
    std::size_t bytes = 1;
    bool valid = false;
};

inline Rune decodeRune(std::string_view text, std::size_t index) {
    if (index >= text.size()) return {0xFFFD, 0, false};
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80) return {lead, 1, true};

    int extra = 0;
    char32_t code = 0;
    char32_t minimum = 0;
    if ((lead & 0xE0) == 0xC0) {
        extra = 1;
        code = lead & 0x1F;
        minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        extra = 2;
        code = lead & 0x0F;
        minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        extra = 3;
        code = lead & 0x07;
        minimum = 0x10000;
    } else {
        return {0xFFFD, 1, false};
    }

    for (int step = 1; step <= extra; ++step) {
        if (index + step >= text.size()) return {0xFFFD, 1, false};
        const unsigned char next = static_cast<unsigned char>(text[index + step]);
        if ((next & 0xC0) != 0x80) return {0xFFFD, 1, false};
        code = (code << 6) | (next & 0x3F);
    }
    if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return {0xFFFD, 1, false};
    return {code, static_cast<std::size_t>(extra + 1), true};
}

namespace detail {

struct Range {
    char32_t first;
    char32_t last;
};

inline bool inRanges(char32_t code, const Range* table, std::size_t size) {
    std::size_t low = 0;
    std::size_t high = size;
    while (low < high) {
        const std::size_t mid = (low + high) / 2;
        if (code < table[mid].first) high = mid;
        else if (code > table[mid].last) low = mid + 1;
        else return true;
    }
    return false;
}

// Нулевая ширина: комбинирующие знаки, селекторы вариантов, форматирующие символы.
constexpr Range kZeroWidth[] = {
    {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD}, {0x05BF, 0x05BF}, {0x05C1, 0x05C2},
    {0x05C4, 0x05C5}, {0x05C7, 0x05C7}, {0x0610, 0x061A}, {0x064B, 0x065F}, {0x0670, 0x0670},
    {0x06D6, 0x06DC}, {0x06DF, 0x06E4}, {0x06E7, 0x06E8}, {0x06EA, 0x06ED}, {0x0711, 0x0711},
    {0x0730, 0x074A}, {0x07A6, 0x07B0}, {0x07EB, 0x07F3}, {0x0816, 0x0819}, {0x081B, 0x0823},
    {0x0825, 0x0827}, {0x0829, 0x082D}, {0x0859, 0x085B}, {0x08E3, 0x0903}, {0x093A, 0x094F},
    {0x0951, 0x0957}, {0x0962, 0x0963}, {0x0981, 0x0983}, {0x09BC, 0x09BC}, {0x09BE, 0x09C4},
    {0x09C7, 0x09C8}, {0x09CB, 0x09CD}, {0x09D7, 0x09D7}, {0x09E2, 0x09E3}, {0x0A01, 0x0A03},
    {0x0A3C, 0x0A3C}, {0x0A3E, 0x0A42}, {0x0A47, 0x0A48}, {0x0A4B, 0x0A4D}, {0x0A51, 0x0A51},
    {0x0A70, 0x0A71}, {0x0A75, 0x0A75}, {0x0A81, 0x0A83}, {0x0ABC, 0x0ABC}, {0x0ABE, 0x0AC5},
    {0x0AC7, 0x0AC9}, {0x0ACB, 0x0ACD}, {0x0AE2, 0x0AE3}, {0x0B01, 0x0B03}, {0x0B3C, 0x0B3C},
    {0x0B3E, 0x0B44}, {0x0B47, 0x0B48}, {0x0B4B, 0x0B4D}, {0x0B56, 0x0B57}, {0x0B62, 0x0B63},
    {0x0B82, 0x0B82}, {0x0BBE, 0x0BC2}, {0x0BC6, 0x0BC8}, {0x0BCA, 0x0BCD}, {0x0BD7, 0x0BD7},
    {0x0C00, 0x0C03}, {0x0C3E, 0x0C44}, {0x0C46, 0x0C48}, {0x0C4A, 0x0C4D}, {0x0C55, 0x0C56},
    {0x0C62, 0x0C63}, {0x0C81, 0x0C83}, {0x0CBC, 0x0CBC}, {0x0CBE, 0x0CC4}, {0x0CC6, 0x0CC8},
    {0x0CCA, 0x0CCD}, {0x0CD5, 0x0CD6}, {0x0CE2, 0x0CE3}, {0x0D01, 0x0D03}, {0x0D3E, 0x0D44},
    {0x0D46, 0x0D48}, {0x0D4A, 0x0D4D}, {0x0D57, 0x0D57}, {0x0D62, 0x0D63}, {0x0D82, 0x0D83},
    {0x0DCA, 0x0DCA}, {0x0DCF, 0x0DD4}, {0x0DD6, 0x0DD6}, {0x0DD8, 0x0DDF}, {0x0DF2, 0x0DF3},
    {0x0E31, 0x0E31}, {0x0E34, 0x0E3A}, {0x0E47, 0x0E4E}, {0x0EB1, 0x0EB1}, {0x0EB4, 0x0EB9},
    {0x0EBB, 0x0EBC}, {0x0EC8, 0x0ECD}, {0x0F18, 0x0F19}, {0x0F35, 0x0F35}, {0x0F37, 0x0F37},
    {0x0F39, 0x0F39}, {0x0F3E, 0x0F3F}, {0x0F71, 0x0F84}, {0x0F86, 0x0F87}, {0x0F8D, 0x0F97},
    {0x0F99, 0x0FBC}, {0x0FC6, 0x0FC6}, {0x200B, 0x200F}, {0x202A, 0x202E}, {0x2060, 0x2064},
    {0x206A, 0x206F}, {0x20D0, 0x20F0}, {0x302A, 0x302D}, {0x3099, 0x309A}, {0xFE00, 0xFE0F},
    {0xFE20, 0xFE2F}, {0xFEFF, 0xFEFF}, {0x1D167, 0x1D169}, {0x1D17B, 0x1D182}, {0x1D185, 0x1D18B},
    {0x1D1AA, 0x1D1AD}, {0xE0100, 0xE01EF},
};

// Двойная ширина: CJK, хангыль, кана, фуллвис и эмодзи.
constexpr Range kWide[] = {
    {0x1100, 0x115F}, {0x2329, 0x232A}, {0x2E80, 0x303E}, {0x3041, 0x33FF}, {0x3400, 0x4DBF},
    {0x4E00, 0x9FFF}, {0xA000, 0xA4CF}, {0xA960, 0xA97F}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF},
    {0xFE10, 0xFE19}, {0xFE30, 0xFE6F}, {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}, {0x1B000, 0x1B001},
    {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A},
    {0x1F200, 0x1F251}, {0x1F300, 0x1F64F}, {0x1F680, 0x1F6FF}, {0x1F900, 0x1F9FF},
    {0x1FA70, 0x1FAFF}, {0x20000, 0x3FFFD},
};

}  // namespace detail

// 0 — не занимает ячейку, 1 — обычный, 2 — широкий, -1 — управляющий.
inline int runeWidth(char32_t code) {
    if (code == 0) return 0;
    if (code < 32 || (code >= 0x7F && code < 0xA0)) return -1;
    if (code < 0x300) return 1;
    if (detail::inRanges(code, detail::kZeroWidth, std::size(detail::kZeroWidth))) return 0;
    if (detail::inRanges(code, detail::kWide, std::size(detail::kWide))) return 2;
    return 1;
}

// Ширина в ячейках терминала. Управляющие символы не занимают места.
inline int textWidth(std::string_view text) {
    int width = 0;
    for (std::size_t index = 0; index < text.size();) {
        const Rune rune = decodeRune(text, index);
        width += std::max(0, runeWidth(rune.code));
        index += rune.bytes;
    }
    return width;
}

// Байтовый индекс, после которого ширина не превышает cells.
inline std::size_t cutIndex(std::string_view text, int cells) {
    std::size_t index = 0;
    int width = 0;
    while (index < text.size()) {
        const Rune rune = decodeRune(text, index);
        const int runeCells = std::max(0, runeWidth(rune.code));
        if (width + runeCells > cells) break;
        width += runeCells;
        index += rune.bytes;
    }
    // Комбинирующие знаки не отрываются от базового символа.
    while (index < text.size()) {
        const Rune rune = decodeRune(text, index);
        if (rune.code != 0x200D && runeWidth(rune.code) != 0) break;
        index += rune.bytes;
    }
    return index;
}

inline std::string utf8Prefix(std::string_view text, int cells) {
    return std::string(text.substr(0, cutIndex(text, cells)));
}

// Кодирование одного знака в UTF-8 — обратная к decodeRune операция. Нужна
// сборщикам текста по клеткам: уменьшение ASCII-арта выбирает знак лесенки и
// должен вернуть его целым, а не байтами.
inline void appendRune(std::string& out, char32_t code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

inline std::string encodeRune(char32_t code) {
    std::string result;
    appendRune(result, code);
    return result;
}

// Повтор глифа cells раз: рамки и полосы собраны из многобайтных знаков,
// поэтому повторять нужно глиф, а не байт.
inline std::string glyphRun(std::string_view glyph, int cells) {
    std::string result;
    if (cells <= 0 || glyph.empty()) return result;
    // Одна аллокация вместо роста строки по одному глифу.
    result.reserve(glyph.size() * static_cast<std::size_t>(cells));
    for (int index = 0; index < cells; ++index) result += glyph;
    return result;
}

inline std::string clip(std::string_view text, int cells) {
    if (cells <= 0) return {};
    if (textWidth(text) <= cells) return std::string(text);
    if (cells == 1) return ".";
    std::string result(text.substr(0, cutIndex(text, cells - 1)));
    while (!result.empty() && result.back() == ' ') result.pop_back();
    result += '.';
    return result;
}

// Строка ровно из cells ячеек: обрезка по ширине и дополнение пробелами.
// Панели с рамкой печатаются отрезками фиксированной ширины, иначе рамка съезжает.
inline std::string padCells(std::string_view text, int cells) {
    if (cells <= 0) return {};
    std::string result = clip(text, cells);
    result.append(static_cast<std::size_t>(cells - textWidth(result)), ' ');
    return result;
}

// Текст по центру отрезка в cells ячеек: слева на одну ячейку больше, если
// остаток нечётный. Длинный текст обрезается так же, как padCells.
inline std::string centerCells(std::string_view text, int cells) {
    if (cells <= 0) return {};
    const std::string value = clip(text, cells);
    const int slack = cells - textWidth(value);
    const int left = slack / 2;
    return std::string(static_cast<std::size_t>(left), ' ') + value +
           std::string(static_cast<std::size_t>(slack - left), ' ');
}

inline std::vector<std::string> wrap(std::string_view text, int cells, int maxLines) {
    std::vector<std::string> result;
    if (cells <= 0 || maxLines <= 0) return result;

    std::string remaining(text);
    while (!remaining.empty()) {
        if (textWidth(remaining) <= cells) {
            result.push_back(clip(remaining, cells));
            break;
        }
        if (static_cast<int>(result.size()) + 1 >= maxLines) {
            result.push_back(clip(remaining, cells));
            break;
        }
        std::size_t cut = cutIndex(remaining, cells);
        if (cut == 0) cut = decodeRune(remaining, 0).bytes;
        // Перенос по последнему пробелу, если он не в самом начале строки.
        const std::size_t space = remaining.rfind(' ', cut > 0 ? cut - 1 : 0);
        if (space != std::string::npos && space > 0 &&
            textWidth(std::string_view(remaining).substr(0, space)) >= cells / 2) {
            cut = space;
        }
        std::string part = remaining.substr(0, cut);
        while (!part.empty() && part.back() == ' ') part.pop_back();
        result.push_back(part);
        std::size_t next = cut;
        while (next < remaining.size() && remaining[next] == ' ') ++next;
        remaining.erase(0, next);
    }
    if (result.empty()) result.push_back({});
    return result;
}

// Заглавные для ASCII-букв: название трека на экране печатается капсом, как и
// остальная статика. Кириллица и буквы с диакритикой остаются как в имени файла.
inline std::string toUpperAscii(std::string_view text) {
    std::string result(text);
    for (char& c : result) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return result;
}

inline void appendTwoDigits(std::string& out, int value) {
    out.push_back(static_cast<char>('0' + value / 10));
    out.push_back(static_cast<char>('0' + value % 10));
}

inline std::string formatTime(int milliseconds) {
    const int seconds = std::max(0, milliseconds) / 1000;
    std::string result = std::to_string(seconds / 60);
    result.push_back(':');
    appendTwoDigits(result, seconds % 60);
    return result;
}

// Время для интерфейса: до часа — `M:SS`, начиная с часа — `H:MM:SS`.
// Длинные записи не превращаются в «125:40», по которому не видно часов.
// Форматируется вручную: функция вызывается каждый кадр, а ostringstream
// на каждый вызов тянет локаль и лишние аллокации.
inline std::string formatClock(int milliseconds) {
    const int total = std::max(0, milliseconds) / 1000;
    const int hours = total / 3600;
    const int minutes = (total / 60) % 60;
    const int seconds = total % 60;
    std::string result;
    if (hours > 0) {
        result = std::to_string(hours);
        result.push_back(':');
        appendTwoDigits(result, minutes);
    } else {
        result = std::to_string(minutes);
    }
    result.push_back(':');
    appendTwoDigits(result, seconds);
    return result;
}

namespace detail {

inline bool isDigit(char c) { return c >= '0' && c <= '9'; }

inline int digitValue(char c) { return c - '0'; }

inline char lowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool equalAsciiFold(std::string_view text, std::size_t pos, std::string_view expected) {
    if (pos + expected.size() > text.size()) return false;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (lowerAscii(text[pos + index]) != expected[index]) return false;
    }
    return true;
}

}  // namespace detail

}  // namespace slmm
