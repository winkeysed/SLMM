#pragma once

// Настройки, которые переживают перезапуск: громкость, последний трек и позиция,
// пути к музыке, тексту и арту, режим и сдвиги текста, оформление. Формат
// версионирован, старые файлы мигрируют.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>

#include "core/appearance.h"
#include "core/json.h"
#include "core/lyrics.h"
#include "core/net_config.h"
#include "core/queue.h"

namespace slmm {

// ---------------------------------------------------------------------------
// Настройки и состояние между запусками
// ---------------------------------------------------------------------------

constexpr int kConfigVersion = 7;

// Предел числа сохранённых сдвигов текста: файл не должен расти бесконечно,
// даже если пользователь прошёл сотни треков.
constexpr std::size_t kMaxStoredLyricOffsets = 1000;

// Предел числа пользовательских цветов: ролей девять, по две на роль, остальное —
// запас на будущие роли.
constexpr std::size_t kMaxStoredThemeColors = 32;

// Публичные настройки источника SoundCloud. client_secret и токены в конфиг
// не пишутся — они лежат в отдельном файле секретов (см. S6 про DPAPI).
struct SoundCloudConfig {
    bool enabled = true;
    std::string clientId;
};

// LRCLIB ключей не требует: только включение и собственный кэш текстов.
struct LrcLibConfig {
    bool enabled = true;
};

// Всё, что переживает перезапуск. Пути лежат строками в UTF-8: файл настроек
// может открыть и отредактировать человек в любом редакторе.
struct Config {
    int version = kConfigVersion;  // версия, прочитанная из файла
    int volume = 650;              // цель громкости 0–1000
    bool resume = true;            // продолжать с сохранённой позиции
    std::string track;             // последний трек, UTF-8
    int position = 0;              // позиция в этом треке, мс
    std::string music;             // папка или файл с музыкой
    std::string lyrics;            // LRC
    std::string art;               // ASCII-арт
    // Настройка текста: режим показа, число видимых строк и сдвиг для каждого
    // трека (путь в UTF-8 -> миллисекунды).
    std::string lyricsMode = "normal";  // normal | lyrics | hidden
    int lyricsLines = 9;                // видимых строк текста
    std::map<std::string, int> lyricsOffsets;
    // Оформление: тема, пользовательские цвета ролей, символы полос, режим
    // компоновки, масштаб обложки и выравнивание по центру.
    std::string theme = "slate";                       // имя встроенной темы
    std::map<std::string, std::string> themeColors;    // роль -> цвет
    std::string layoutMode = "normal";                 // normal | compact | wide
    std::string barStyle = "blocks";                   // blocks | ascii | lines | shades | dots
    int artScale = 100;                                // масштаб обложки, 40–200 %
    int artSpeed = 100;                                // скорость вращения обложки, 20–300 %
    bool center = false;                               // центрировать обложку и текст
    // Сеть: прокси, таймауты, повторы и кэш внешних треков.
    NetConfig net;
    // Очередь: локальные файлы и внешние треки вместе с состоянием загрузки.
    Queue queue;
    // Публичные настройки источников.
    SoundCloudConfig soundcloud;
    LrcLibConfig lrclib;
};

namespace detail {

inline std::string jsonString(const JsonValue& object, std::string_view key, std::string fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::String) return fallback;
    return value->text;
}

inline int jsonInt(const JsonValue& object, std::string_view key, int fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Number) return fallback;
    return static_cast<int>(std::llround(std::clamp(value->number, -1.0e9, 1.0e9)));
}

inline bool jsonBool(const JsonValue& object, std::string_view key, bool fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Bool) return fallback;
    return value->boolean;
}

// Версия 0 — черновой файл без поля version: громкость в процентах, позиция
// в секундах, пути лежат в корне. Приводит дерево к текущему виду.
inline void migrateDraftConfig(JsonValue& root) {
    auto copy = [&root](std::string_view key) {
        JsonValue value;
        if (const JsonValue* found = root.find(key)) value = *found;
        return value;
    };

    const JsonValue volumeValue = copy("volume");
    if (volumeValue.type == JsonType::Number) {
        const long long percent = std::clamp(std::llround(volumeValue.number), 0LL, 100LL);
        root.set("volume", JsonValue::makeNumber(static_cast<double>(percent * 10)));
    }

    JsonValue session = JsonValue::makeObject();
    const JsonValue track = copy("track");
    if (track.type == JsonType::String) session.set("track", JsonValue::makeString(track.text));
    const JsonValue seconds = copy("positionSeconds");
    if (seconds.type == JsonType::Number) {
        session.set("position", JsonValue::makeNumber(std::llround(seconds.number) * 1000.0));
    }

    JsonValue paths = JsonValue::makeObject();
    for (const char* key : {"music", "lyrics", "art"}) {
        const JsonValue value = copy(key);
        if (value.type == JsonType::String) paths.set(key, JsonValue::makeString(value.text));
    }

    root.set("session", std::move(session));
    root.set("paths", std::move(paths));
    // Черновой формат соответствует версии 1: следующие шаги миграции
    // (1 → 2, поля текста) должны пройти и для него.
    root.set("version", JsonValue::makeNumber(1));
}

// Шаги идут по одной версии за раз, поэтому старый файл проходит все миграции.
inline void migrateConfig(JsonValue& root, int from) {
    for (int version = from; version < kConfigVersion; ++version) {
        if (version == 0) migrateDraftConfig(root);
        // Версия 1 → 2: добавлены mode/lines/offsets текста. Старые поля не
        // меняются, отсутствующие берут значения по умолчанию при чтении.
        // Версия 2 → 3: добавлены тема, цвета, режим компоновки, символы полос,
        // масштаб обложки и центрирование. Переписывать тоже нечего.
        // Версия 3 → 4: добавлена секция «net» с прокси, таймаутами и кэшем.
        // Версия 4 → 5: добавлена очередь «queue» с состоянием загрузки.
        // Версия 5 → 6: добавлены публичные настройки источников «sources».
        // Версия 6 → 7: в «sources» добавлен LRCLIB (только включение).
        // Все шаги ничего не переписывают: новые секции отсутствуют в старом
        // файле и получают значения по умолчанию при чтении.
    }
}

inline SoundCloudConfig readSoundCloudConfig(const JsonValue& root) {
    SoundCloudConfig result;
    const JsonValue* sources = root.find("sources");
    if (!sources || sources->type != JsonType::Object) return result;
    const JsonValue* soundcloud = sources->find("soundcloud");
    if (!soundcloud || soundcloud->type != JsonType::Object) return result;
    result.enabled = jsonBool(*soundcloud, "enabled", true);
    result.clientId = jsonString(*soundcloud, "clientId", {});
    return result;
}

inline LrcLibConfig readLrcLibConfig(const JsonValue& root) {
    LrcLibConfig result;
    const JsonValue* sources = root.find("sources");
    if (!sources || sources->type != JsonType::Object) return result;
    const JsonValue* lrclib = sources->find("lrclib");
    if (!lrclib || lrclib->type != JsonType::Object) return result;
    result.enabled = jsonBool(*lrclib, "enabled", true);
    return result;
}

// Одна секция «sources» на все источники: так запись не плодит дубли ключей.
inline JsonValue writeSourcesConfig(const SoundCloudConfig& soundcloudConfig, const LrcLibConfig& lrcLibConfig) {
    JsonValue soundcloud = JsonValue::makeObject();
    soundcloud.set("enabled", JsonValue::makeBool(soundcloudConfig.enabled));
    soundcloud.set("clientId", JsonValue::makeString(soundcloudConfig.clientId));
    JsonValue lrclib = JsonValue::makeObject();
    lrclib.set("enabled", JsonValue::makeBool(lrcLibConfig.enabled));
    JsonValue sources = JsonValue::makeObject();
    sources.set("soundcloud", std::move(soundcloud));
    sources.set("lrclib", std::move(lrclib));
    return sources;
}

}  // namespace detail

// Пустой файл и отсутствие файла — не ошибка: просто настройки по умолчанию.
// Битая конфигурация возвращает false и не меняет переданную структуру.
inline bool parseConfig(std::string_view text, Config& config, std::string& error) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }
    if (text.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        config = Config{};
        return true;
    }

    JsonValue root;
    if (!parseJson(text, root, error)) return false;
    if (root.type != JsonType::Object) {
        error = "корень настроек должен быть объектом";
        return false;
    }

    Config result;
    result.version = detail::jsonInt(root, "version", 0);
    if (result.version > kConfigVersion) {
        // Файл записан более новой версией программы. Знакомые поля читаются,
        // но перезаписывать такой файл нельзя — это решает вызывающий код.
    } else {
        detail::migrateConfig(root, result.version);
        result.version = kConfigVersion;
    }

    result.volume = std::clamp(detail::jsonInt(root, "volume", Config{}.volume), 0, 1000);
    result.resume = detail::jsonBool(root, "resume", true);

    if (const JsonValue* session = root.find("session"); session && session->type == JsonType::Object) {
        result.track = detail::jsonString(*session, "track", {});
        result.position = std::max(0, detail::jsonInt(*session, "position", 0));
    }
    if (const JsonValue* paths = root.find("paths"); paths && paths->type == JsonType::Object) {
        result.music = detail::jsonString(*paths, "music", {});
        result.lyrics = detail::jsonString(*paths, "lyrics", {});
        result.art = detail::jsonString(*paths, "art", {});
    }
    if (const JsonValue* lyrics = root.find("lyrics"); lyrics && lyrics->type == JsonType::Object) {
        const std::string mode = detail::jsonString(*lyrics, "mode", Config{}.lyricsMode);
        LyricsMode parsedMode = LyricsMode::Normal;
        result.lyricsMode = parseLyricsMode(mode, parsedMode) ? mode : Config{}.lyricsMode;
        result.lyricsLines = clampVisibleLyricLines(detail::jsonInt(*lyrics, "lines", Config{}.lyricsLines));

        if (const JsonValue* offsets = lyrics->find("offsets"); offsets && offsets->type == JsonType::Object) {
            for (const auto& member : offsets->members) {
                if (member.first.empty() || member.second.type != JsonType::Number) continue;
                if (result.lyricsOffsets.size() >= kMaxStoredLyricOffsets) break;
                const int value =
                    static_cast<int>(std::llround(std::clamp(member.second.number, -1.0e9, 1.0e9)));
                const int offset = clampLyricOffset(value);
                if (offset != 0) result.lyricsOffsets[member.first] = offset;
            }
        }
    }
    if (const JsonValue* theme = root.find("theme"); theme && theme->type == JsonType::Object) {
        const std::string name = detail::jsonString(*theme, "name", Config{}.theme);
        result.theme = themeIndexByName(name, -1) >= 0 ? name : Config{}.theme;

        if (const JsonValue* colors = theme->find("colors"); colors && colors->type == JsonType::Object) {
            for (const auto& member : colors->members) {
                if (member.first.empty() || member.second.type != JsonType::String) continue;
                if (result.themeColors.size() >= kMaxStoredThemeColors) break;
                // Проверка та же, что при применении: имя роли и цвет из имени
                // или `#rrggbb`. Мусор в файле не должен ломать оформление.
                Palette probe = makePalette(0);
                if (applyColorOverride(probe, member.first, member.second.text)) {
                    result.themeColors[member.first] = member.second.text;
                }
            }
        }
    }
    if (const JsonValue* view = root.find("view"); view && view->type == JsonType::Object) {
        const std::string layout = detail::jsonString(*view, "layout", Config{}.layoutMode);
        LayoutMode parsedLayout = LayoutMode::Normal;
        result.layoutMode = layoutModeByName(layout, parsedLayout) ? layout : Config{}.layoutMode;

        const std::string bars = detail::jsonString(*view, "bars", Config{}.barStyle);
        BarStyle parsedBar = BarStyle::Blocks;
        result.barStyle = barStyleByIndex(bars, parsedBar) ? bars : Config{}.barStyle;

        result.artScale = clampArtScale(detail::jsonInt(*view, "artScale", Config{}.artScale));
        result.artSpeed = clampArtSpeed(detail::jsonInt(*view, "artSpeed", Config{}.artSpeed));
        result.center = detail::jsonBool(*view, "center", false);
    }
    result.net = detail::readNetConfig(root);
    readQueueJson(root, result.queue);
    result.soundcloud = detail::readSoundCloudConfig(root);
    result.lrclib = detail::readLrcLibConfig(root);

    config = result;
    return true;
}

// Версия в файле всегда текущая: миграции уже применены при чтении.
inline std::string writeConfig(const Config& config) {
    JsonValue root = JsonValue::makeObject();
    root.set("version", JsonValue::makeNumber(kConfigVersion));
    root.set("volume", JsonValue::makeNumber(std::clamp(config.volume, 0, 1000)));
    root.set("resume", JsonValue::makeBool(config.resume));

    JsonValue session = JsonValue::makeObject();
    session.set("track", JsonValue::makeString(config.track));
    session.set("position", JsonValue::makeNumber(std::max(0, config.position)));
    root.set("session", std::move(session));

    JsonValue paths = JsonValue::makeObject();
    paths.set("music", JsonValue::makeString(config.music));
    paths.set("lyrics", JsonValue::makeString(config.lyrics));
    paths.set("art", JsonValue::makeString(config.art));
    root.set("paths", std::move(paths));

    JsonValue lyrics = JsonValue::makeObject();
    LyricsMode mode = LyricsMode::Normal;
    lyrics.set("mode", JsonValue::makeString(parseLyricsMode(config.lyricsMode, mode) ? config.lyricsMode : "normal"));
    lyrics.set("lines", JsonValue::makeNumber(clampVisibleLyricLines(config.lyricsLines)));
    JsonValue offsets = JsonValue::makeObject();
    for (const auto& entry : config.lyricsOffsets) {
        const int offset = clampLyricOffset(entry.second);
        if (entry.first.empty() || offset == 0) continue;
        offsets.set(entry.first, JsonValue::makeNumber(offset));
    }
    lyrics.set("offsets", std::move(offsets));
    root.set("lyrics", std::move(lyrics));

    JsonValue theme = JsonValue::makeObject();
    theme.set("name", JsonValue::makeString(themeIndexByName(config.theme, -1) >= 0 ? config.theme : "slate"));
    JsonValue colors = JsonValue::makeObject();
    for (const auto& entry : config.themeColors) {
        unsigned char index = 0;
        unsigned char rgb[3] = {0, 0, 0};
        if (entry.first.empty() || !parseColorValue(entry.second, index, rgb)) continue;
        ColorRole role = ColorRole::Normal;
        const bool background = entry.first.size() > 3 && entry.first.substr(entry.first.size() - 3) == "_bg";
        const std::string_view key =
            background ? std::string_view(entry.first).substr(0, entry.first.size() - 3) : std::string_view(entry.first);
        if (!roleByName(key, role)) continue;
        colors.set(entry.first, JsonValue::makeString(entry.second));
    }
    theme.set("colors", std::move(colors));
    root.set("theme", std::move(theme));

    JsonValue view = JsonValue::makeObject();
    LayoutMode layout = LayoutMode::Normal;
    view.set("layout", JsonValue::makeString(layoutModeByName(config.layoutMode, layout) ? config.layoutMode : "normal"));
    BarStyle bars = BarStyle::Blocks;
    view.set("bars", JsonValue::makeString(barStyleByIndex(config.barStyle, bars) ? config.barStyle : "blocks"));
    view.set("artScale", JsonValue::makeNumber(clampArtScale(config.artScale)));
    view.set("artSpeed", JsonValue::makeNumber(clampArtSpeed(config.artSpeed)));
    view.set("center", JsonValue::makeBool(config.center));
    root.set("view", std::move(view));

    root.set("net", detail::writeNetConfig(config.net));
    root.set("queue", writeQueueJson(config.queue));
    root.set("sources", detail::writeSourcesConfig(config.soundcloud, config.lrclib));

    return writeJson(root);
}

// Позиция у самого конца не запоминается: иначе следующий запуск сразу упирается
// в конец трека. Хвост 5 секунд — тот же запас, что у типичных плееров.
inline int resumePosition(int position, int duration, int tailMs = 5000) {
    if (position <= 0) return 0;
    if (duration > 0 && position >= duration - tailMs) return 0;
    return position;
}

}  // namespace slmm
