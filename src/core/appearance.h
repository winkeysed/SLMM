#pragma once

// Внешний вид: роли цвета, встроенные темы, пользовательские цвета из настроек,
// символы полос, режим компоновки и масштаб обложки.
//
// Роль цвета — это не цвет, а место в интерфейсе: рамка, акцент, ошибка. Тема
// подставляет в роль цвет. Поэтому интерфейс красится по смыслу, а не по вкусу, и
// одна и та же роль остаётся узнаваемой в любой теме.
//
// Здесь нет `windows.h`: атрибут консоли собирается из индекса 16-цветной
// палитры арифметикой (`blue = 1`, `green = 2`, `red = 4`, `intensity = 8`), а
// RGB-темы несут тройки байт. Раскладку цветов по клеткам делает `ui`.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace slmm {

// Порядок ролей совпадает с константами `Color` из `ui/canvas.h`: индекс роли —
// это и есть значение, которое принимает `Canvas::put`.
enum class ColorRole : int { Normal, Dim, Bright, Frame, Accent, Good, Alert, Selected, SelectedDim };
constexpr std::size_t kColorRoleCount = 9;

inline std::size_t roleIndex(ColorRole role) { return static_cast<std::size_t>(role); }

// Роль в настройках пишется словом, а не индексом: файл читает человек.
struct RoleName {
    const char* name;
    ColorRole role;
};

inline constexpr RoleName kRoleNames[] = {
    {"normal", ColorRole::Normal},         {"dim", ColorRole::Dim},       {"bright", ColorRole::Bright},
    {"frame", ColorRole::Frame},           {"accent", ColorRole::Accent}, {"good", ColorRole::Good},
    {"alert", ColorRole::Alert},           {"selected", ColorRole::Selected},
    {"selected_dim", ColorRole::SelectedDim},
};

inline bool roleByName(std::string_view name, ColorRole& role) {
    for (const RoleName& entry : kRoleNames) {
        if (name == entry.name) {
            role = entry.role;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// 16-цветная палитра консоли
// ---------------------------------------------------------------------------

// Стандартные цвета консоли в порядке атрибута: биты blue/green/red/intensity.
// Таблица нужна дважды: как запасной вариант для RGB-темы в терминале без VT и
// как основа для пользовательского цвета в конфигурации.
inline constexpr unsigned char kVgaRgb[16][3] = {
    {0, 0, 0},       {0, 0, 128},     {0, 128, 0},     {0, 128, 128},   {128, 0, 0},   {128, 0, 128},
    {128, 128, 0},   {192, 192, 192}, {128, 128, 128}, {0, 0, 255},     {0, 255, 0},   {0, 255, 255},
    {255, 0, 0},     {255, 0, 255},   {255, 255, 0},   {255, 255, 255},
};

inline constexpr const char* kColorNames[16] = {
    "black",  "blue",         "green",  "cyan",        "red",   "magenta", "yellow", "lightgray",
    "gray",   "brightblue",   "brightgreen", "brightcyan", "brightred", "brightmagenta", "brightyellow",
    "white",
};

// Индекс цвета по имени; -1 — имени нет. Нужно разбору `theme.colors`.
inline int colorIndexByName(std::string_view name) {
    for (int index = 0; index < 16; ++index) {
        if (name == kColorNames[index]) return index;
    }
    // Пара привычных синонимов: `darkgray` — это `gray`, `brown` — тёмный жёлтый.
    if (name == "darkgray" || name == "darkgrey") return 8;
    if (name == "grey") return 7;
    if (name == "brown") return 6;
    return -1;
}

inline int hexDigit(char symbol) {
    if (symbol >= '0' && symbol <= '9') return symbol - '0';
    if (symbol >= 'a' && symbol <= 'f') return symbol - 'a' + 10;
    if (symbol >= 'A' && symbol <= 'F') return symbol - 'A' + 10;
    return -1;
}

// Ближайший цвет палитры: нужен, чтобы RGB-тема работала и без VT. Сравнение
// по сумме квадратов разностей каналов.
inline unsigned char nearestVgaColor(const unsigned char rgb[3]) {
    int best = 7;
    long long bestGap = -1;
    for (int index = 0; index < 16; ++index) {
        const long long dr = static_cast<long long>(rgb[0]) - kVgaRgb[index][0];
        const long long dg = static_cast<long long>(rgb[1]) - kVgaRgb[index][1];
        const long long db = static_cast<long long>(rgb[2]) - kVgaRgb[index][2];
        const long long gap = dr * dr + dg * dg + db * db;
        if (bestGap < 0 || gap < bestGap) {
            bestGap = gap;
            best = index;
        }
    }
    return static_cast<unsigned char>(best);
}

// Цвет из настроек: имя палитры или `#rgb` / `#rrggbb`. Возвращает false, если
// значение не разобрано; тогда поле настроек считается испорченным и роль
// остаётся тем, что дала тема.
inline bool parseColorValue(std::string_view text, unsigned char& index, unsigned char rgb[3]) {
    if (text.empty()) return false;
    if (text[0] == '#') {
        text.remove_prefix(1);
        if (text.size() != 3 && text.size() != 6) return false;
        unsigned char value[3] = {0, 0, 0};
        const std::size_t step = text.size() / 3;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            int parsed = 0;
            for (std::size_t digit = 0; digit < step; ++digit) {
                const int nibble = hexDigit(text[channel * step + digit]);
                if (nibble < 0) return false;
                parsed = parsed * 16 + nibble;
            }
            // `#rgb` — это `#rrggbb`: одиночная цифра растягивается.
            value[channel] = static_cast<unsigned char>(step == 1 ? parsed * 17 : parsed);
        }
        for (std::size_t channel = 0; channel < 3; ++channel) rgb[channel] = value[channel];
        index = nearestVgaColor(rgb);
        return true;
    }
    const int named = colorIndexByName(text);
    if (named < 0) return false;
    index = static_cast<unsigned char>(named);
    for (std::size_t channel = 0; channel < 3; ++channel) rgb[channel] = kVgaRgb[named][channel];
    return true;
}

// ---------------------------------------------------------------------------
// Темы
// ---------------------------------------------------------------------------

// Цвет роли: индекс палитры для консольного вывода и тройка байт для VT. Поле
// `bg` есть только у выбранных ролей: подсветка требует фона, остальным хватает
// фона терминала.
struct RoleColor {
    unsigned char fg = 7;
    unsigned char bg = 0;
    std::array<unsigned char, 3> fgRgb{192, 192, 192};
    std::array<unsigned char, 3> bgRgb{0, 0, 0};

    void setForeground(unsigned char index) {
        fg = index;
        fgRgb = {kVgaRgb[index][0], kVgaRgb[index][1], kVgaRgb[index][2]};
    }
    void setBackground(unsigned char index) {
        bg = index;
        bgRgb = {kVgaRgb[index][0], kVgaRgb[index][1], kVgaRgb[index][2]};
    }
    // Пользовательский цвет приходит готовой тройкой: индекс палитры уже
    // подобран как ближайший, а сами байты терять нельзя.
    void setForegroundRgb(unsigned char index, const unsigned char rgb[3]) {
        fg = index;
        fgRgb = {rgb[0], rgb[1], rgb[2]};
    }
    void setBackgroundRgb(unsigned char index, const unsigned char rgb[3]) {
        bg = index;
        bgRgb = {rgb[0], rgb[1], rgb[2]};
    }
};

struct Palette {
    std::array<RoleColor, kColorRoleCount> roles;
    bool rgb = false;
};

// Встроенная тема. У 16-цветных `rgbFg` не заполнен, у RGB-тем — тройки по
// ролям, и тогда `rgb` включается; индекс палитры для них всё равно считается,
// чтобы был запасной вариант без VT.
struct ThemeDef {
    const char* name;
    const char* title;
    std::array<unsigned char, kColorRoleCount> fg;
    std::array<std::array<unsigned char, 3>, kColorRoleCount> rgbFg;
    bool rgb = false;
};

using ThemeFg = std::array<unsigned char, kColorRoleCount>;
using ThemeRgb = std::array<std::array<unsigned char, 3>, kColorRoleCount>;

inline constexpr ThemeFg kThemeFgSlate = {7, 8, 15, 11, 14, 10, 12, 15, 7};
inline constexpr ThemeFg kThemeFgMono = {7, 8, 15, 7, 15, 15, 15, 15, 7};
inline constexpr ThemeFg kThemeFgAmber = {7, 8, 15, 6, 14, 6, 12, 15, 7};
inline constexpr ThemeFg kThemeFgMoss = {7, 8, 15, 2, 10, 10, 12, 15, 7};
inline constexpr ThemeFg kThemeFgViolet = {7, 8, 15, 5, 13, 10, 12, 15, 7};
inline constexpr ThemeFg kThemeFgIce = {7, 8, 15, 9, 11, 10, 12, 15, 7};

// RGB-темы: акцент и рамка заданы тройками, поэтому их вид зависит от терминала,
// а не от палитры консоли.
inline constexpr ThemeRgb kThemeRgbNeon = {{
    {224, 224, 232}, {104, 104, 120}, {255, 255, 255}, {0, 220, 220}, {255, 64, 200}, {0, 255, 140},
    {255, 80, 80},   {255, 255, 255}, {96, 96, 112},
}};
inline constexpr ThemeRgb kThemeRgbSunset = {{
    {236, 220, 208}, {128, 104, 96}, {255, 245, 235}, {196, 112, 60}, {255, 170, 80}, {160, 220, 140},
    {255, 96, 96},   {255, 240, 220}, {112, 72, 56},
}};
inline constexpr ThemeRgb kThemeRgbForest = {{
    {214, 226, 214}, {96, 112, 96},  {240, 255, 240}, {64, 160, 96},  {190, 230, 120}, {120, 230, 160},
    {255, 110, 110}, {245, 255, 245}, {64, 96, 72},
}};

inline constexpr ThemeDef kThemes[] = {
    {"slate", "Slate", kThemeFgSlate, {}, false},      {"mono", "Mono", kThemeFgMono, {}, false},
    {"amber", "Amber", kThemeFgAmber, {}, false},      {"moss", "Moss", kThemeFgMoss, {}, false},
    {"violet", "Violet", kThemeFgViolet, {}, false},   {"ice", "Ice", kThemeFgIce, {}, false},
    {"neon", "Neon (RGB)", kThemeFgSlate, kThemeRgbNeon, true},
    {"sunset", "Sunset (RGB)", kThemeFgSlate, kThemeRgbSunset, true},
    {"forest", "Forest (RGB)", kThemeFgSlate, kThemeRgbForest, true},
};

constexpr int kThemeCount = static_cast<int>(sizeof(kThemes) / sizeof(kThemes[0]));

// Тело подсветки: без фона выбранная строка не читается, поэтому у двух ролей
// фон синий во всех темах.
inline constexpr unsigned char kThemeBgNormal = 0;
inline constexpr unsigned char kThemeBgSelected = 1;

inline const char* themeName(int index) {
    if (index < 0 || index >= kThemeCount) return kThemes[0].name;
    return kThemes[index].name;
}

inline const char* themeTitle(int index) {
    if (index < 0 || index >= kThemeCount) return kThemes[0].title;
    return kThemes[index].title;
}

inline bool isRgbTheme(int index) { return index >= 0 && index < kThemeCount && kThemes[index].rgb; }

inline int themeIndexByName(std::string_view name, int fallback = 0) {
    for (int index = 0; index < kThemeCount; ++index) {
        if (name == kThemes[index].name) return index;
    }
    return fallback;
}

// Клавиша темы листает список по кругу, поэтому с последней темы попадаешь на первую.
inline int nextThemeIndex(int index, int delta) {
    if (kThemeCount <= 0) return 0;
    int value = index + delta;
    while (value < 0) value += kThemeCount;
    return value % kThemeCount;
}

inline Palette makePalette(int themeIndex) {
    const int index = themeIndex < 0 || themeIndex >= kThemeCount ? 0 : themeIndex;
    const ThemeDef& theme = kThemes[index];
    Palette palette;
    palette.rgb = theme.rgb;
    for (std::size_t role = 0; role < kColorRoleCount; ++role) {
        RoleColor& color = palette.roles[role];
        if (theme.rgb) {
            for (std::size_t channel = 0; channel < 3; ++channel) color.fgRgb[channel] = theme.rgbFg[role][channel];
            color.fg = nearestVgaColor(color.fgRgb.data());
        } else {
            color.setForeground(theme.fg[role]);
        }
        const unsigned char bg = role == roleIndex(ColorRole::Selected) || role == roleIndex(ColorRole::SelectedDim)
                                     ? kThemeBgSelected
                                     : kThemeBgNormal;
        color.setBackground(bg);
    }
    return palette;
}

// Пользовательский цвет из `theme.colors`: имя роли и значение. Ключ `bg` после
// имени меняет фон роли, иначе меняется цвет знака. Неизвестная роль или
// негодное значение — false, тема остаётся нетронутой.
inline bool applyColorOverride(Palette& palette, std::string_view key, std::string_view value) {
    bool background = false;
    if (key.size() > 3 && key.substr(key.size() - 3) == "_bg") {
        background = true;
        key.remove_suffix(3);
    }
    ColorRole role = ColorRole::Normal;
    if (!roleByName(key, role)) return false;

    unsigned char index = 0;
    unsigned char rgb[3] = {0, 0, 0};
    if (!parseColorValue(value, index, rgb)) return false;

    RoleColor& color = palette.roles[roleIndex(role)];
    if (background) {
        color.setBackgroundRgb(index, rgb);
    } else {
        color.setForegroundRgb(index, rgb);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Полосы прогресса и громкости
// ---------------------------------------------------------------------------

// Набор символов полосы. Разделители называются по виду: блоки, решётки, линии,
// тени и точки. Клеток в полосе — сколько дали, поэтому все наборы рисуются
// одинаково, а различаются только знаком.
enum class BarStyle { Blocks, Ascii, Lines, Shades, Dots };
constexpr std::size_t kBarStyleCount = 5;

inline constexpr const char* kBarStyleNames[kBarStyleCount] = {"blocks", "ascii", "lines", "shades", "dots"};
inline constexpr const char* kBarStyleTitles[kBarStyleCount] = {"Blocks", "ASCII", "Lines", "Shades", "Dots"};

// Знак заполнения и остатка пары. Восьмые доли есть только у блоков: у остальных
// наборов граница полосы ставится целой клеткой.
inline char32_t barFillGlyph(BarStyle style) {
    switch (style) {
        case BarStyle::Blocks: return U'█';
        case BarStyle::Ascii: return U'=';
        case BarStyle::Lines: return U'━';
        case BarStyle::Shades: return U'▓';
        case BarStyle::Dots: return U'●';
    }
    return U'█';
}

// Заполнение шкалы громкости: у блоков оно мягче прогресса (▓ вместо █), чтобы
// шкала не спорила с полосой трека.
inline char32_t barVolumeFillGlyph(BarStyle style) {
    switch (style) {
        case BarStyle::Blocks: return U'▓';
        case BarStyle::Ascii: return U'=';
        case BarStyle::Lines: return U'━';
        case BarStyle::Shades: return U'▒';
        case BarStyle::Dots: return U'●';
    }
    return U'▓';
}

inline char32_t barEmptyGlyph(BarStyle style) {
    switch (style) {
        case BarStyle::Blocks: return U'░';
        case BarStyle::Ascii: return U'-';
        case BarStyle::Lines: return U'─';
        case BarStyle::Shades: return U'░';
        case BarStyle::Dots: return U'○';
    }
    return U'░';
}

inline bool barStyleByIndex(std::string_view name, BarStyle& style) {
    for (std::size_t index = 0; index < kBarStyleCount; ++index) {
        if (name == kBarStyleNames[index]) {
            style = static_cast<BarStyle>(index);
            return true;
        }
    }
    return false;
}

inline const char* barStyleName(BarStyle style) {
    const std::size_t index = static_cast<std::size_t>(style);
    return index < kBarStyleCount ? kBarStyleNames[index] : kBarStyleNames[0];
}

inline const char* barStyleTitle(BarStyle style) {
    const std::size_t index = static_cast<std::size_t>(style);
    return index < kBarStyleCount ? kBarStyleTitles[index] : kBarStyleTitles[0];
}

inline BarStyle nextBarStyle(BarStyle style) {
    return static_cast<BarStyle>((static_cast<std::size_t>(style) + 1) % kBarStyleCount);
}

// ---------------------------------------------------------------------------
// Компоновка и обложка
// ---------------------------------------------------------------------------

// Компактный режим убирает обложку и строку названия, широкий отдаёт левой
// колонке больше места. Обычный — как было.
enum class LayoutMode { Normal, Compact, Wide };

inline constexpr const char* kLayoutModeNames[] = {"normal", "compact", "wide"};
constexpr std::size_t kLayoutModeCount = 3;

inline bool layoutModeByName(std::string_view name, LayoutMode& mode) {
    for (std::size_t index = 0; index < kLayoutModeCount; ++index) {
        if (name == kLayoutModeNames[index]) {
            mode = static_cast<LayoutMode>(index);
            return true;
        }
    }
    return false;
}

inline const char* layoutModeName(LayoutMode mode) {
    const std::size_t index = static_cast<std::size_t>(mode);
    return index < kLayoutModeCount ? kLayoutModeNames[index] : kLayoutModeNames[0];
}

inline const char* layoutModeTitle(LayoutMode mode) {
    switch (mode) {
        case LayoutMode::Normal: return "Normal";
        case LayoutMode::Compact: return "Compact";
        case LayoutMode::Wide: return "Wide";
    }
    return "Normal";
}

inline LayoutMode nextLayoutMode(LayoutMode mode) {
    return static_cast<LayoutMode>((static_cast<std::size_t>(mode) + 1) % kLayoutModeCount);
}

// Масштаб обложки в процентах от области: 100 — обложка занимает её всю.
constexpr int kMinArtScale = 40;
constexpr int kMaxArtScale = 200;
constexpr int kArtScaleStep = 10;

inline int clampArtScale(int scale) {
    if (scale < kMinArtScale) return kMinArtScale;
    if (scale > kMaxArtScale) return kMaxArtScale;
    return scale;
}

inline int nextArtScale(int scale, int steps) {
    return clampArtScale(scale + steps * kArtScaleStep);
}

// Размер обложки внутри области при выбранном масштабе. Область не растягивается:
// масштаб больше 100 выходит за её край и обрезается при отрисовке.
inline int scaledArtSize(int size, int scale) {
    if (size <= 0) return 0;
    return std::max(1, size * clampArtScale(scale) / 100);
}

// Скорость вращения анимированной обложки в процентах: 100 — один кадр за
// 160 мс, то есть оборот из шестнадцати кадров чуть дольше двух секунд.
constexpr int kMinArtSpeed = 20;
constexpr int kMaxArtSpeed = 300;
constexpr int kArtSpeedStep = 20;

inline int clampArtSpeed(int speed) {
    if (speed < kMinArtSpeed) return kMinArtSpeed;
    if (speed > kMaxArtSpeed) return kMaxArtSpeed;
    return speed;
}

inline int nextArtSpeed(int speed, int steps) {
    return clampArtSpeed(speed + steps * kArtSpeedStep);
}

// Сколько миллисекунд держится один кадр при этой скорости. Нижняя граница
// держит анимацию в пределах частоты кадров экрана.
inline int artFrameMs(int speed) {
    return std::max(16, 160 * 100 / clampArtSpeed(speed));
}

}  // namespace slmm
