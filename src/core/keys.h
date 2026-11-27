#pragma once

// Нормализация нажатий. Клавиши сравниваются по кодам виртуальных клавиш Win32,
// а не по символам: символ зависит от раскладки, и на русской раскладке клавиша
// `N` отдаёт «т», из-за чего горячие клавиши переставали работать.
//
// Коды виртуальных клавиш здесь не подключаются из `windows.h`: слой `core`
// обязан собираться без него. Совпадение с Win32 проверяет тест в `test_win.cpp`.

#include <vector>

namespace slmm {

// Коды, которые возвращает normalizeKey вместо символов. Отдельный диапазон,
// чтобы не столкнуться с буквой или цифрой.
constexpr int kKeyUp = 0x100;
constexpr int kKeyDown = 0x101;
constexpr int kKeyLeft = 0x102;
constexpr int kKeyRight = 0x103;
constexpr int kKeyPageUp = 0x104;
constexpr int kKeyPageDown = 0x105;
constexpr int kKeyHome = 0x106;
constexpr int kKeyEnd = 0x107;

// Виртуальные коды, нужные таблице ниже.
constexpr int kVkBack = 0x08;
constexpr int kVkTab = 0x09;
constexpr int kVkReturn = 0x0D;
constexpr int kVkEscape = 0x1B;
constexpr int kVkSpace = 0x20;
constexpr int kVkPageUp = 0x21;
constexpr int kVkPageDown = 0x22;
constexpr int kVkEnd = 0x23;
constexpr int kVkHome = 0x24;
constexpr int kVkLeft = 0x25;
constexpr int kVkUp = 0x26;
constexpr int kVkRight = 0x27;
constexpr int kVkDown = 0x28;
constexpr int kVkNumpad0 = 0x60;
constexpr int kVkNumpad9 = 0x69;
constexpr int kVkNumpadMultiply = 0x6A;
constexpr int kVkNumpadAdd = 0x6B;
constexpr int kVkNumpadSubtract = 0x6D;
constexpr int kVkNumpadDecimal = 0x6E;
constexpr int kVkNumpadDivide = 0x6F;
constexpr int kVkOem1 = 0xBA;
constexpr int kVkOemPlus = 0xBB;
constexpr int kVkOemComma = 0xBC;
constexpr int kVkOemMinus = 0xBD;
constexpr int kVkOemPeriod = 0xBE;
constexpr int kVkOem2 = 0xBF;
constexpr int kVkOem3 = 0xC0;
constexpr int kVkOem4 = 0xDB;
constexpr int kVkOem5 = 0xDC;
constexpr int kVkOem6 = 0xDD;
constexpr int kVkOem7 = 0xDE;

// virtualKey — код клавиши из события консоли, shift — нажат ли Shift,
// character — символ, который дала раскладка (0, если символа нет).
// Возвращает код клавиши для handleKey: букву или цифру в нужном регистре, знак
// препинания, пробел, 27 для Esc, одно из kKey* для служебных клавиш, либо 0.
inline int normalizeKey(int virtualKey, bool shift, int character) {
    // Буквы и цифры основной клавиатуры: их виртуальные коды совпадают с ASCII
    // верхним регистром, поэтому сравнение сразу даёт нужную букву.
    if (virtualKey >= 'A' && virtualKey <= 'Z') {
        return shift ? virtualKey : virtualKey + ('a' - 'A');
    }
    if (virtualKey >= '0' && virtualKey <= '9') return virtualKey;
    if (virtualKey >= kVkNumpad0 && virtualKey <= kVkNumpad9) {
        return '0' + (virtualKey - kVkNumpad0);
    }

    switch (virtualKey) {
        case kVkSpace: return ' ';
        case kVkEscape: return 27;
        case kVkBack: return 8;
        case kVkReturn: return 13;
        case kVkTab: return 9;
        case kVkUp: return kKeyUp;
        case kVkDown: return kKeyDown;
        case kVkLeft: return kKeyLeft;
        case kVkRight: return kKeyRight;
        case kVkPageUp: return kKeyPageUp;
        case kVkPageDown: return kKeyPageDown;
        case kVkHome: return kKeyHome;
        case kVkEnd: return kKeyEnd;
        // Знаки: раскладка кладёт на эти клавиши свои символы, а плееру важна
        // именно клавиша, поэтому пара «без Shift / с Shift» задана здесь.
        case kVkOem4: return shift ? '{' : '[';
        case kVkOem6: return shift ? '}' : ']';
        case kVkOem5: return '\\';
        case kVkOemComma: return shift ? '<' : ',';
        case kVkOemPeriod: return shift ? '>' : '.';
        case kVkOemMinus: return shift ? '_' : '-';
        case kVkOemPlus: return shift ? '+' : '=';
        case kVkOem2: return shift ? '?' : '/';
        case kVkOem1: return shift ? ':' : ';';
        case kVkOem7: return shift ? '"' : '\'';
        case kVkOem3: return shift ? '~' : '`';
        case kVkNumpadAdd: return '+';
        case kVkNumpadSubtract: return '-';
        case kVkNumpadDecimal: return '.';
        case kVkNumpadMultiply: return '*';
        case kVkNumpadDivide: return '/';
        default: break;
    }

    // Клавиша вне таблицы: если раскладка дала печатный ASCII-символ, берём его.
    if (character >= 32 && character < 127) return character;
    return 0;
}

}  // namespace slmm
