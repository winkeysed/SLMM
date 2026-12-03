#include "ui/screen.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "core/keys.h"
#include "core/playback.h"
#include "core/queue.h"
#include "core/text.h"
#include "core/tracks.h"

namespace slmm {

namespace {

constexpr int kVolumeStep = 50;
// Пока трек не выбран, на месте строки названия — вот этот ряд точек.
constexpr int kNoTrackDots = 20;
// Один и тот же знак курсора в очереди и в тексте читается одинаково: «здесь».
constexpr char32_t kMarkCursor = 0x25B8;  // ▸
constexpr char32_t kMarkPlay = 0x266B;    // ♫

// Одно нажатие: код для горячих клавиш и символ раскладки для текстовых полей.
// Ссылки набираются по позиции клавиши (ASCII), а запрос поиска — по символу,
// поэтому кириллица в Search тоже работает.
struct KeyPress {
    int code = 0;
    char32_t character = 0;
};

// Три тона обложки: тень, тело и блик. Тон берётся из яркости самого знака,
// поэтому лесенка «░▒▓█» читается объёмом, а не плоской заливкой.
constexpr WORD kArtTones[] = {Color::Dim, Color::Normal, Color::Bright};

// ---------------------------------------------------------------------------
// Мелкие помощники рисования
// ---------------------------------------------------------------------------

// Подпись, врезанная в линию рамки: пробелы по краям затирают черты, и надпись
// становится частью линии, а не налипшим прямоугольником.
void putTag(Canvas& canvas, int row, int column, std::string_view text, WORD color, int cells) {
    if (cells <= 2 || text.empty()) return;
    canvas.put(row, column, clip(" " + std::string(text) + " ", cells), color);
}

// Та же подпись, прижатая к правому краю линии. Место кончилось — молча
// пропускаем: рамка важнее второстепенной надписи.
void putTagRight(Canvas& canvas, int row, int rightColumn, std::string_view text, WORD color, int leftColumn) {
    const std::string label = " " + std::string(text) + " ";
    const int column = rightColumn - textWidth(label) + 1;
    if (column < leftColumn) return;
    canvas.put(row, column, label, color);
}

std::string padLeft(std::string_view text, int cells) {
    const std::string value = clip(text, cells);
    return std::string(static_cast<std::size_t>(std::max(0, cells - textWidth(value))), ' ') + value;
}

// Линии рисуются прогонами: клетка за клеткой — тысячи вызовов, а непрерывный
// отрезок — один, и перерисовывается он только при смене размера окна.
void paintGrid(Canvas& canvas, const LineGrid& grid, WORD color) {
    for (int row = 1; row <= grid.height(); ++row) {
        std::string run;
        int runColumn = 1;
        for (int column = 1; column <= grid.width(); ++column) {
            const std::string glyph = grid.glyphAt(row, column);
            if (glyph.empty()) {
                if (!run.empty()) canvas.put(row, runColumn, run, color);
                run.clear();
                continue;
            }
            if (run.empty()) runColumn = column;
            run += glyph;
        }
        if (!run.empty()) canvas.put(row, runColumn, run, color);
    }
}

// ---------------------------------------------------------------------------
// Панели
// ---------------------------------------------------------------------------

void renderArt(Canvas& canvas, const AsciiArt& art, const Area& area, RenderCache& cache, const AppState& state,
               long long nowMs) {
    if (area.empty() || area.width() < 4 || area.height() < 2) return;

    // Обложка занимает не всю панель, а долю от неё: масштаб ниже 100 оставляет
    // поля, выше — выходит за край и обрезается. Кэш пересчитывается только при
    // смене размера области, масштаба или числа кадров.
    const int maxWidth = std::max(2, scaledArtSize(area.width(), state.artScale));
    const int maxHeight = std::max(1, scaledArtSize(area.height(), state.artScale));
    const int frameCount = std::max(1, art.frameCount());
    if (cache.artWidth != maxWidth || cache.artHeight != maxHeight || cache.artScale != state.artScale ||
        static_cast<int>(cache.artFrames.size()) != frameCount) {
        cache.artFrames.clear();
        cache.artFrames.reserve(static_cast<std::size_t>(frameCount));
        for (int index = 0; index < frameCount; ++index) {
            cache.artFrames.push_back(art.stretchedFrame(index, maxWidth, maxHeight));
        }
        cache.artWidth = maxWidth;
        cache.artHeight = maxHeight;
        cache.artScale = state.artScale;
    }

    // Многокадровый арт крутится по часам запуска: частота кадров экрана не
    // влияет на скорость вращения, а artSpeed — множитель к ней.
    const long long frameMs = artFrameMs(state.artSpeed);
    const std::vector<std::string>& lines = cache.artFrames[static_cast<std::size_t>(
        frameCount > 1 ? (nowMs / frameMs) % frameCount : 0)];
    if (lines.empty()) {
        canvas.put(area.top + area.height() / 2, area.left, centerCells("NO COVER ART", area.width()), Color::Dim);
        return;
    }

    const int size = static_cast<int>(lines.size());
    const int top = state.center ? area.top + std::max(0, (area.height() - size) / 2) : area.top;
    for (std::size_t line = 0; line < lines.size(); ++line) {
        const int row = top + static_cast<int>(line);
        if (row > area.bottom) break;
        const std::string& text = lines[line];
        const int indent = state.center ? std::max(0, (area.width() - textWidth(text)) / 2) : 0;
        int cell = area.left + indent;

        std::size_t position = 0;
        while (position < text.size()) {
            const Rune rune = decodeRune(text, position);
            position += rune.bytes;
            const int tone = artShade(rune.code);
            if (tone < 0) {  // пустая клетка своего цвета не требует
                cell += std::max(1, runeWidth(rune.code));
                continue;
            }
            std::string run = encodeRune(rune.code);
            int cells = std::max(1, runeWidth(rune.code));
            while (position < text.size()) {
                const Rune next = decodeRune(text, position);
                if (artShade(next.code) != tone) break;
                run.append(text.substr(position, next.bytes));
                position += next.bytes;
                cells += std::max(1, runeWidth(next.code));
            }
            canvas.put(row, cell, run, kArtTones[static_cast<std::size_t>(tone)]);
            cell += cells;
        }
    }
}

void renderPlaylist(Canvas& canvas, const AppState& state, const Area& area, RenderCache& cache) {
    cache.playlistArea = {};
    if (area.empty() || area.height() <= 0 || area.width() < 12) return;

    const int count = static_cast<int>(state.playlist.size());
    if (count <= 0) {
        canvas.put(area.top, area.left, clip("No tracks in the music folder", area.width()), Color::Dim);
        return;
    }

    const int cursor = std::clamp(state.cursor < 0 ? state.track.index : state.cursor, 0, count - 1);
    const ListWindow window = listWindow(cursor, count, area.height(), cache.playlistFirst);
    cache.playlistFirst = window.first;
    cache.playlistArea = {area.top, area.top + window.rows - 1, area.left, area.right};

    const int numberCells = std::max(2, static_cast<int>(std::to_string(count).size()));
    const int baseColumn = area.left + 2 + numberCells + 1;

    for (int row = 0; row < window.rows; ++row) {
        const int index = window.first + row;
        if (index >= count) break;
        const PlaylistItem& item = state.playlist[static_cast<std::size_t>(index)];
        const bool selected = index == cursor;
        const bool playing = index == state.track.index;
        const int line = area.top + row;

        const WORD textColor = selected ? Color::Selected : (playing ? Color::Accent : Color::Normal);
        const WORD sideColor = selected ? Color::SelectedDim : Color::Dim;
        const WORD statusColor = item.status.rfind("error", 0) == 0 ? Color::Alert : sideColor;

        std::string mark = " ";
        if (selected) mark = encodeRune(kMarkCursor);
        else if (playing) mark = encodeRune(kMarkPlay);
        canvas.put(line, area.left, mark, selected ? Color::Selected : Color::Accent);
        canvas.put(line, area.left + 2, padLeft(std::to_string(index + 1), numberCells), sideColor);

        // Плашка источника стоит перед названием: по ней видно, откуда пункт,
        // даже когда исполнитель не влез.
        int textColumn = baseColumn;
        if (!item.badge.empty() && textColumn + textWidth(item.badge) - 1 <= area.right) {
            canvas.put(line, textColumn, item.badge, sideColor);
            textColumn += textWidth(item.badge) + 1;
        }

        // Справа — состояние загрузки; оно важнее исполнителя и не даёт
        // названию растянуться на всю панель. [LRC] занимает угол, если
        // состояния нет.
        std::string rightTag = item.status;
        if (item.lrc) rightTag += (rightTag.empty() ? "" : " ") + std::string("[LRC]");
        const int rightCells = rightTag.empty() ? 0 : textWidth(rightTag);
        int textRight = area.right - (rightCells > 0 ? rightCells + 1 : 0);
        const int textCells = std::max(4, textRight - textColumn + 1);

        // Исполнитель дописывается, только когда влезает целиком: обрезанное
        // «(Arti» выглядит ошибкой, а не экономией места.
        const int titleWidth = textWidth(item.title);
        const bool artistFits = !item.artist.empty() && titleWidth + 2 + textWidth(item.artist) <= textCells;
        if (artistFits) {
            canvas.put(line, textColumn, item.title, textColor);
            const int artistColumn = textColumn + titleWidth + 2;
            canvas.put(line, artistColumn, padCells(item.artist, textRight - artistColumn + 1), sideColor);
        } else {
            canvas.put(line, textColumn, padCells(item.title, textCells), textColor);
        }
        if (rightCells > 0) {
            canvas.put(line, area.right - rightCells + 1, clip(rightTag, rightCells), statusColor);
        }
    }
}

void renderLyrics(Canvas& canvas, const std::vector<LyricLine>& lines, const Area& area, const AppState& state,
                  RenderCache& cache, int position, bool lyricsExist, long long nowMs) {
    if (area.empty() || area.width() < 12) return;

    if (lines.empty()) {
        const int middle = area.top + area.height() / 2;
        canvas.put(middle, area.left,
                   clip(lyricsExist ? "No synchronized lines in the lyrics file" : "Lyrics file not found",
                        area.width()),
                   Color::Bright);
        canvas.put(middle + 2, area.left, clip("Add lines like [00:12.34]Lyric text", area.width()), Color::Dim);
        canvas.put(middle + 3, area.left, clip("E opens the timing editor", area.width()), Color::Dim);
        return;
    }

    const int total = static_cast<int>(lines.size());
    const int active = std::max(0, activeLyricIndex(lines, position, state.lyricsOffset));
    const int editIndex = std::clamp(state.editIndex, 0, total - 1);
    // Метка времени есть не в каждом окне: на узкой колонке важнее сам текст.
    const bool withTimes = area.width() >= 44;
    const int textColumn = area.left + (withTimes ? 12 : 2);
    const int textCells = std::max(8, area.right - textColumn + 1);

    // Окно строк не бывает больше панели: иначе половина окна уезжала бы за
    // нижнюю рамку. Двойной шаг — только когда для него хватает места.
    const int wanted = std::clamp(std::min(state.visibleLines, area.height()), 1, total);
    const LyricRange range = visibleLyricRange(active, wanted, total);
    const int step = range.count() * 2 <= area.height() ? 2 : 1;

    // Плавная смена строк: на переходе текст получает сдвиг на пару строк и
    // догоняет новое место за доли секунды. Меняется только область текста,
    // остальной кадр остаётся на месте — canvas отправит изменившиеся клетки.
    constexpr int kMaxLyricShift = 3;
    constexpr long long kLyricShiftMs = 160;
    if (cache.lyricActive != active) {
        const int jump = cache.lyricActive >= 0 ? active - cache.lyricActive : 0;
        // Сдвиг — только для соседней строки. Перемотка прыгает через десятки
        // строк: доезжать некуда, текст встаёт на новое место сразу, иначе
        // подсветка ползёт от старого места и врёт о том, что звучит.
        if (jump == 1 || jump == -1) {
            cache.lyricShift = std::clamp(jump * step, -kMaxLyricShift, kMaxLyricShift);
            cache.lyricShiftEnd = nowMs + kLyricShiftMs;
        } else {
            cache.lyricShift = 0;
        }
        cache.lyricActive = active;
    }
    int shift = 0;
    if (cache.lyricShift != 0) {
        const long long left = cache.lyricShiftEnd - nowMs;
        if (left <= 0) {
            cache.lyricShift = 0;
        } else {
            shift = static_cast<int>(std::lround(static_cast<double>(cache.lyricShift) * static_cast<double>(left) /
                                                 static_cast<double>(kLyricShiftMs)));
        }
    }

    const int block = (range.count() - 1) * step;
    const int start = area.top + std::max(0, (area.height() - block) / 2) + shift;

    for (int index = range.first; index <= range.last; ++index) {
        const int row = start + (index - range.first) * step;
        if (row < area.top) continue;
        if (row > area.bottom) break;
        const LyricLine& line = lines[static_cast<std::size_t>(index)];
        const bool current = index == active;
        const bool editing = state.editMode && index == editIndex;

        WORD markColor = Color::Dim;
        if (editing) markColor = Color::Accent;
        else if (current) markColor = Color::Bright;
        canvas.put(row, area.left, current || editing ? encodeRune(kMarkCursor) : std::string(" "), markColor);

        if (withTimes) {
            const std::string stamp = "[" + formatClock(effectiveLyricTime(line, state.lyricsOffset)) + "]";
            canvas.put(row, area.left + 2, padLeft(stamp, 9), current ? Color::Frame : Color::Dim);
        }

        const WORD textColor =
            editing ? Color::Accent : (current ? Color::Bright : (index < active ? Color::Dim : Color::Normal));
        const std::string text = line.text.empty() ? "..." : line.text;
        const auto wrapped = wrap(text, textCells, current && step == 2 ? 2 : 1);
        for (std::size_t part = 0; part < wrapped.size(); ++part) {
            const int partRow = row + static_cast<int>(part);
            if (partRow > area.bottom) break;
            // По центру строка сдвигается сама, метка и метка времени остаются
            // у левого края: иначе колонка времени гуляла бы вместе с текстом.
            const int indent = state.center ? std::max(0, (textCells - textWidth(wrapped[part])) / 2) : 0;
            canvas.put(partRow, textColumn + indent, wrapped[part], textColor);
        }
    }
}

// Верхняя строка транспорта: что играет и где в очереди стоит.
void renderTrackLine(Canvas& canvas, const AppState& state, const Area& area) {
    if (area.empty()) return;
    const std::string title = toUpperAscii(state.track.title);
    const int counterCells = state.track.index >= 0 ? 9 : 2;
    if (title.empty()) {
        canvas.put(area.top, area.left, std::string(static_cast<std::size_t>(kNoTrackDots), '.'), Color::Dim);
    } else {
        const int rightmost = area.right - counterCells;
        int titleColumn = area.left + 2;
        canvas.put(area.top, area.left, encodeRune(kMarkPlay), Color::Accent);
        if (!state.track.badge.empty() && titleColumn + textWidth(state.track.badge) < rightmost) {
            canvas.put(area.top, titleColumn, state.track.badge, Color::Dim);
            titleColumn += textWidth(state.track.badge) + 1;
        }
        const int titleCells = std::max(4, rightmost - titleColumn + 1);
        canvas.put(area.top, titleColumn, clip(title, titleCells), Color::Bright);
        const int artistColumn = titleColumn + std::min(textWidth(title), titleCells) + 2;
        if (!state.track.artist.empty() && rightmost - artistColumn + 1 >= textWidth(state.track.artist)) {
            canvas.put(area.top, artistColumn, clip(state.track.artist, rightmost - artistColumn + 1), Color::Dim);
        }
    }
    if (state.track.index >= 0 && state.track.count > 0) {
        const std::string counter = std::to_string(state.track.index + 1) + "/" + std::to_string(state.track.count);
        putTagRight(canvas, area.top, area.right, counter, Color::Frame, area.left + 2);
    }
}

// Нижняя строка: часы, полоса прогресса, остаток и громкость. Обе полосы
// двухцветные, поэтому заполнение и остаток печатаются отдельными вызовами.
// position приходит из общего замера кадра: часы, полоса и подсветка строки
// считаются по одному числу, иначе они расходятся на границе строки текста.
void renderBars(Canvas& canvas, AudioPlayer& player, const Area& area, RenderCache& cache, BarStyle style,
                int position) {
    cache.seekArea = {};
    cache.volumeArea = {};
    if (area.empty()) return;

    const int duration = player.duration();
    const int width = area.width();

    const std::string head = formatClock(position) + " / " + (duration > 0 ? formatClock(duration) : "--:--");
    const std::string tail = duration > 0 ? "-" + formatClock(std::max(0, duration - position)) : "-";
    const std::string volumeLabel = player.muted() ? "MUTE" : "VOL";
    const std::string volumeValue = std::to_string(player.effectiveVolume() / 10) + "%";

    const int volumeCells = width >= 104 ? 12 : (width >= 88 ? 8 : 0);
    const int volumeBlock =
        textWidth(volumeLabel) + 1 + (volumeCells > 0 ? volumeCells + 1 : 0) + textWidth(volumeValue);
    int seekCells = width - textWidth(head) - textWidth(tail) - volumeBlock - 8;
    if (seekCells < 6) {
        seekCells = 0;  // полосе нет места: остаются часы и проценты громкости
    } else {
        seekCells = std::min(seekCells, 96);  // на широком окне растягивать полосу незачем
    }

    canvas.put(area.top, area.left, head, Color::Normal);
    int column = area.left + textWidth(head) + 2;

    if (seekCells > 0) {
        const Bar seek = progressBar(position, duration, seekCells, style);
        canvas.put(area.top, column, seek.filled, Color::Accent);
        canvas.put(area.top, column + textWidth(seek.filled), seek.empty, Color::Dim);
        cache.seekArea = {area.top, area.top, column, column + seekCells - 1};
        column += seekCells + 2;
    }
    canvas.put(area.top, column, tail, Color::Dim);

    const WORD volumeColor = player.muted() ? Color::Alert : Color::Good;
    const int volumeColumn = area.right - volumeBlock + 1;
    canvas.put(area.top, volumeColumn, volumeLabel, Color::Dim);
    int cursor = volumeColumn + textWidth(volumeLabel) + 1;
    if (volumeCells > 0) {
        const Bar volume = volumeBar(player.muted() ? 0 : player.effectiveVolume(), volumeCells, style);
        canvas.put(area.top, cursor, volume.filled, volumeColor);
        canvas.put(area.top, cursor + textWidth(volume.filled), volume.empty, Color::Dim);
        cache.volumeArea = {area.top, area.top, cursor, cursor + volumeCells - 1};
        cursor += volumeCells + 1;
    }
    canvas.put(area.top, cursor, volumeValue, volumeColor);
}

// ---------------------------------------------------------------------------
// Подсказки и справка
// ---------------------------------------------------------------------------

struct KeyHint {
    const char* key;
    const char* action;
};

void putHints(Canvas& canvas, const Area& area, const std::vector<KeyHint>& hints) {
    if (area.empty()) return;
    int column = area.left;
    for (const KeyHint& hint : hints) {
        const int cost = textWidth(hint.key) + textWidth(hint.action) + 3;
        if (column + cost - 1 > area.right) break;
        canvas.put(area.top, column, hint.key, Color::Bright);
        column += textWidth(hint.key) + 1;
        canvas.put(area.top, column, hint.action, Color::Dim);
        column += textWidth(hint.action) + 2;
    }
}

// Подсказки всегда про то, что сейчас работает: фокус, редактор и справка
// меняют набор клавиш, а не только текст.
void renderFooter(Canvas& canvas, const AppState& state, const Area& area) {
    if (state.helpMode) {
        putHints(canvas, area, {{"H", "close help"}, {"Q", "quit"}});
        return;
    }
    if (state.screen == Screen::Add) {
        putHints(canvas, area, {{"ENTER", "resolve/add"}, {"SHIFT+S", "source"}, {"ESC", "close"}});
        return;
    }
    if (state.screen == Screen::Search) {
        putHints(canvas, area, {{"ENTER", "search/add"}, {"UP/DOWN", "move"}, {"SHIFT+S", "source"},
                                {"ESC", "close"}});
        return;
    }
    if (state.screen == Screen::Sources) {
        putHints(canvas, area, {{"UP/DOWN", "move"}, {"ENTER", "edit/apply"}, {"SPACE", "toggle"},
                                {"ESC", "close"}});
        return;
    }
    if (state.screen == Screen::Downloads) {
        putHints(canvas, area, {{"ESC", "close"}, {"F", "close"}});
        return;
    }
    if (state.screen == Screen::Services) {
        putHints(canvas, area, {{"UP/DOWN", "choose"}, {"ENTER", "open"}, {"ESC", "close"}});
        return;
    }
    if (state.editMode) {
        putHints(canvas, area, {{"SPACE", "stamp"}, {"BACKSPACE", "back"}, {"S", "save"}, {"ESC", "close"}});
        return;
    }
    if (state.focus == Focus::Playlist) {
        putHints(canvas, area, {{"UP/DOWN", "move"}, {"PGUP/PGDN", "page"}, {"HOME/END", "edges"},
                                {"ENTER", "play"}, {"TAB", "player"}, {"Q", "quit"}});
        return;
    }
    if (area.width() < 80 || state.layoutMode == LayoutMode::Compact) {
        putHints(canvas, area, {{"SPACE", "pause"}, {"<-/->", "seek"}, {"TAB", "queue"}, {"A/G", "add/search"},
                                {"0", "sources"}, {"H", "help"}, {"Q", "quit"}});
        return;
    }
    if (area.width() < 112) {
        putHints(canvas, area, {{"SPACE", "pause"}, {"<-/->", "seek"}, {"+/-", "vol"}, {"TAB", "queue"},
                                {"N/P", "track"}, {"A/G", "add/search"}, {"0", "sources"}, {"T", "view"},
                                {"K", "theme"}, {"H", "help"}, {"Q", "quit"}});
        return;
    }
    putHints(canvas, area, {{"SPACE", "pause"}, {"<-/->", "seek"}, {"UP/DOWN", "vol"}, {"1-9", "jump"},
                            {"[ ]", "step"}, {"M", "mute"}, {"L", "repeat"}, {"TAB", "queue"}, {"N/P", "track"},
                            {"A", "add"}, {"G", "search"}, {"0", "sources"}, {"F", "downloads"},
                            {"Y", "lyrics"}, {"X", "service"}, {"W", "clear cache"}, {"T", "view"}, {"K", "theme"},
                            {"B", "bars"}, {"V", "layout"}, {"C", "center"}, {"Z", "cover"}, {"{/}", "speed"},
                            {"E", "editor"}, {"H", "help"}, {"Q", "quit"}});
}

const char* const kHelpKeys[] = {"Space",      "Left / Right", "[ / ]",      "1-9",
                                 "Up / Down",  "+ / -",        "M",          "L",
                                 "R",          "N / P",        "Home / End", ", / .",
                                 "< / >",      "\\",           "T",          "PgUp / PgDn",
                                 "E",          "Tab",          "Enter",      "Click",
                                 "Wheel",      "H / ?",        "Q / Esc",    "K",
                                 "B",          "V",            "C",          "Z / Shift+Z",
                                 "Shift+[ / ]", "A",           "G",          "S",
                                 "X",          "Y",            "W",          "F",
                                 "0"};
const char* const kHelpActions[] = {"Pause / resume", "Seek by step", "Seek step",     "Jump to 10-90%",
                                    "Volume",         "Volume",       "Mute",          "Repeat",
                                    "Restart",        "Next / prev",  "Track edges",   "Lyrics 0.1s",
                                    "Lyrics 1s",      "Reset offset", "Lyrics view",   "Visible lines",
                                    "Timing editor",  "Switch panel", "Play selected", "Play, seek, volume",
                                    "Queue / volume", "Close help",   "Quit",          "Next theme",
                                    "Bar characters", "Layout mode",  "Center art/text", "Cover scale",
                                    "Cover speed",    "Add by link",  "Search",        "Source filter",
                                    "Open in service", "Fetch LRC",   "Clear cache",   "Downloads",
                                    "Sources settings"};

void renderHelp(Canvas& canvas, const Area& area, const AppState& state) {
    constexpr int count = static_cast<int>(sizeof(kHelpKeys) / sizeof(kHelpKeys[0]));
    constexpr int keyCells = 14;
    if (area.empty()) return;

    const int columns = area.width() >= 116 ? 3 : 2;
    const int columnGap = 3;
    const int rows = (count + columns - 1) / columns;
    const int columnWidth = (area.width() - columnGap * (columns - 1)) / columns;

    canvas.put(area.top, area.left, "Keyboard and mouse", Color::Bright);
    // Текущее оформление — тут же: справка объясняет и его, а не только клавиши.
    const std::string appearance = "Theme " + std::string(themeTitle(state.theme)) + "   Bars " +
                                   barStyleTitle(state.barStyle) + "   Layout " + layoutModeTitle(state.layoutMode) +
                                   "   Cover " + std::to_string(state.artScale) + "%" + "   Speed " +
                                   std::to_string(state.artSpeed) + "%   " +
                                   (state.center ? "centered" : "left-aligned");
    canvas.put(area.top + 1, area.left, clip(appearance, area.width()), Color::Dim);

    const int top = area.top + 3;
    for (int index = 0; index < count; ++index) {
        const int column = index / rows;
        const int row = top + index % rows;
        if (row > area.bottom || columnWidth <= keyCells + 6) break;
        const int x = area.left + column * (columnWidth + columnGap);
        canvas.put(row, x, kHelpKeys[index], Color::Bright);
        canvas.put(row, x + keyCells, clip(kHelpActions[index], columnWidth - keyCells), Color::Dim);
    }
}

// ---------------------------------------------------------------------------
// Экраны S8: Add, Search, Sources, Downloads, Services
// ---------------------------------------------------------------------------

constexpr char32_t kMarkTextCursor = 0x258C;  // ▌

const char* sourceFilterLabel(SourceKind kind) {
    switch (kind) {
        case SourceKind::Local: return "FILES";
        case SourceKind::SoundCloud: return "SOUNDCLOUD";
        case SourceKind::Unknown: return "ALL";
        default: break;
    }
    return "ALL";
}

// Видимые фильтры: Deezer и Spotify появятся вместе со своими источниками,
// поэтому в S8 их в списке нет. Unknown — «все доступные».
SourceKind nextVisibleFilter(SourceKind current) {
    switch (current) {
        case SourceKind::Unknown: return SourceKind::Local;
        case SourceKind::Local: return SourceKind::SoundCloud;
        case SourceKind::SoundCloud: return SourceKind::Unknown;
        default: break;
    }
    return SourceKind::Unknown;
}

void appendTyped(std::string& text, const KeyPress& key, bool preferLayout) {
    if (preferLayout && key.character >= 0x80) {
        text += encodeRune(key.character);
        return;
    }
    if (key.code >= 32 && key.code < 127) {
        text.push_back(static_cast<char>(key.code));
        return;
    }
    if (key.character >= 32) text += encodeRune(key.character);
}

void dropLastRune(std::string& text) {
    if (text.empty()) return;
    std::size_t position = 0;
    std::size_t last = 0;
    while (position < text.size()) {
        last = position;
        const Rune rune = decodeRune(text, position);
        position += std::max<std::size_t>(1, rune.bytes);
    }
    text.resize(last);
}

void renderFilterLine(Canvas& canvas, int row, int column, int cells, SourceKind active) {
    static const SourceKind filters[] = {SourceKind::Unknown, SourceKind::Local, SourceKind::SoundCloud};
    canvas.put(row, column, "SOURCE", Color::Dim);
    int x = column + 7;
    for (const SourceKind filter : filters) {
        const std::string label = sourceFilterLabel(filter);
        if (x + textWidth(label) - 1 > column + cells - 1) break;
        const bool selected = filter == active;
        canvas.put(row, x, label, selected ? Color::Accent : Color::Dim);
        x += textWidth(label) + 2;
    }
}

void renderScreenFrame(Canvas& canvas, const Area& area, std::string_view title) {
    if (area.empty()) return;
    canvas.put(area.top, area.left + 1, clip(title, area.width() - 2), Color::Bright);
}

std::string previewLine(const SourceTrack& track) {
    const std::string badge(queueBadge(track.kind));
    std::string line = badge + " " + (track.title.empty() ? track.id : track.title);
    if (!track.artist.empty()) line += "  —  " + track.artist;
    if (track.durationMs > 0) line += "   " + formatClock(track.durationMs);
    return line;
}

void renderAddScreen(Canvas& canvas, const AppState& state, const Area& area) {
    if (area.empty()) return;
    const int row = area.top;
    const int column = area.left + 1;
    const int cells = std::max(10, area.width() - 2);
    renderScreenFrame(canvas, area, "ADD TRACK");
    renderFilterLine(canvas, row + 1, column, cells, state.sourceFilter);

    canvas.put(row + 3, column, "Paste a link or type a query:", Color::Dim);
    std::string input = state.input;
    if (state.addBusy) {
        canvas.put(row + 4, column, clip("> " + input + "  ...", cells), Color::Bright);
        canvas.put(row + 5, column, "Resolving metadata...", Color::Accent);
        return;
    }
    canvas.put(row + 4, column, clip("> " + input, cells - 1), Color::Bright);
    const int cursorColumn = column + 2 + textWidth(clip(input, cells - 3));
    canvas.put(row + 4, cursorColumn, encodeRune(kMarkTextCursor), Color::Accent);

    int line = row + 6;
    if (!state.addError.empty()) {
        canvas.put(line, column, clip(state.addError, cells), Color::Alert);
        line += 2;
    }
    if (state.addPreviewReady && !state.addPreview.empty()) {
        if (state.addPreview.size() == 1) {
            canvas.put(line, column, clip(previewLine(state.addPreview.front()), cells), Color::Bright);
        } else {
            canvas.put(line, column,
                       clip("Playlist: " + std::to_string(state.addPreview.size()) + " tracks", cells), Color::Bright);
            for (std::size_t index = 0; index < state.addPreview.size(); ++index) {
                if (line + 1 + static_cast<int>(index) > area.bottom - 2) break;
                canvas.put(line + 1 + static_cast<int>(index), column,
                           clip(previewLine(state.addPreview[index]), cells), Color::Normal);
            }
        }
        if (line + 1 <= area.bottom - 1) {
            canvas.put(area.bottom - 1, column, "ENTER adds to the queue, ESC closes", Color::Dim);
        }
    } else if (state.addError.empty()) {
        canvas.put(line, column, "ENTER resolves the link and shows the metadata first.", Color::Dim);
    }
}

void renderSearchScreen(Canvas& canvas, const AppState& state, const Area& area, RenderCache& cache) {
    if (area.empty()) return;
    const int row = area.top;
    const int column = area.left + 1;
    const int cells = std::max(10, area.width() - 2);
    renderScreenFrame(canvas, area, "SEARCH");
    renderFilterLine(canvas, row + 1, column, cells, state.sourceFilter);

    canvas.put(row + 3, column, clip("> " + state.input, cells - 1), Color::Bright);
    const int cursorColumn = column + 2 + textWidth(clip(state.input, cells - 3));
    canvas.put(row + 3, cursorColumn, encodeRune(kMarkTextCursor), Color::Accent);

    int line = row + 5;
    if (state.searchBusy) {
        canvas.put(line++, column, "Searching...", Color::Accent);
    } else if (!state.searchError.empty()) {
        canvas.put(line++, column, clip(state.searchError, cells), Color::Alert);
    }

    const int count = static_cast<int>(state.searchHits.size());
    if (count <= 0) {
        if (!state.searchBusy) canvas.put(line, column, "No results. ENTER searches again.", Color::Dim);
        return;
    }
    const int rows = std::max(1, area.bottom - line + 1);
    const int cursor = std::clamp(state.searchCursor, 0, count - 1);
    const ListWindow window = listWindow(cursor, count, rows, cache.searchFirst);
    cache.searchFirst = window.first;

    for (int offset = 0; offset < window.rows; ++offset) {
        const int index = window.first + offset;
        const SearchHit& hit = state.searchHits[static_cast<std::size_t>(index)];
        const bool selected = index == cursor;
        const int current = line + offset;
        const WORD textColor = selected ? Color::Selected : Color::Normal;
        const WORD sideColor = selected ? Color::SelectedDim : Color::Dim;
        canvas.put(current, column, selected ? encodeRune(kMarkCursor) : std::string(" "),
                   selected ? Color::Selected : Color::Dim);
        canvas.put(current, column + 2, hit.badge, sideColor);
        const int badgeCells = textWidth(hit.badge);
        const int titleColumn = column + 2 + badgeCells + 1;
        std::string tail = hit.status;
        if (!hit.track.artist.empty()) {
            tail = hit.track.artist + (hit.status.empty() ? "" : "  " + hit.status);
        }
        const int tailCells = tail.empty() ? 0 : textWidth(tail);
        const int titleRight = area.right - (tailCells > 0 ? tailCells + 1 : 0);
        const int titleCells = std::max(4, titleRight - titleColumn + 1);
        const std::string title = hit.track.title.empty() ? hit.track.id : hit.track.title;
        canvas.put(current, titleColumn, clip(title, titleCells), textColor);
        if (tailCells > 0 && titleColumn + titleCells <= area.right) {
            canvas.put(current, area.right - tailCells + 1, tail, sideColor);
        }
    }
}

constexpr int kSourcesRowCount = 8;

void renderSourcesScreen(Canvas& canvas, const AppState& state, const Area& area, RenderCache& cache) {
    if (area.empty()) return;
    const int row = area.top;
    const int column = area.left + 1;
    const int cells = std::max(12, area.width() - 2);
    renderScreenFrame(canvas, area, "SOURCES");

    std::string rows[kSourcesRowCount];
    std::string values[kSourcesRowCount];
    rows[0] = "SoundCloud";
    values[0] = state.sources.soundcloudEnabled ? "on" : "off";
    rows[1] = "  client id";
    values[1] = state.sources.soundcloudClientId.empty() ? "(empty)" : state.sources.soundcloudClientId;
    rows[2] = "LRCLIB lyrics";
    values[2] = state.sources.lrclibEnabled ? "on" : "off";
    rows[3] = "Proxy";
    values[3] = state.sources.proxy.empty() ? "direct" : state.sources.proxy;
    rows[4] = "WARP local proxy";
    values[4] = "ENTER";
    rows[5] = "Cache limit";
    values[5] = state.sources.cacheLimitMb == 0 ? "unlimited" : std::to_string(state.sources.cacheLimitMb) + " MB";
    rows[6] = "Clear cache";
    values[6] = "ENTER";
    rows[7] = "Network check";
    values[7] = "ENTER";

    const int top = row + 1;
    const int visibleRows = std::max(1, std::min(kSourcesRowCount, area.height() - 6));
    const int selected = std::clamp(state.sources.row, 0, kSourcesRowCount - 1);
    const ListWindow window = listWindow(selected, kSourcesRowCount, visibleRows, cache.sourcesFirst);
    cache.sourcesFirst = window.first;

    for (int offset = 0; offset < window.rows; ++offset) {
        const int index = window.first + offset;
        const int line = top + offset;
        const bool active = index == selected;
        const WORD labelColor = active ? Color::Selected : Color::Normal;
        const WORD valueColor = active ? Color::SelectedDim : Color::Dim;
        canvas.put(line, column, active ? encodeRune(kMarkCursor) : std::string(" "),
                   active ? Color::Selected : Color::Dim);
        canvas.put(line, column + 2, clip(rows[index], cells / 2), labelColor);
        const int valueColumn = column + std::max(18, cells / 2 + 2);
        std::string value = values[index];
        if (active && state.sources.editing && (index == 1 || index == 3)) {
            value = state.sources.buffer;
            value += encodeRune(kMarkTextCursor);
        }
        if (valueColumn <= area.right) {
            canvas.put(line, valueColumn, clip(value, area.right - valueColumn + 1),
                       active && state.sources.editing ? Color::Accent : valueColor);
        }
    }

    const int hintRow = std::min(area.bottom - 3, top + window.rows);
    if (hintRow >= top + window.rows) {
        canvas.put(hintRow, column, "SPACE toggles, ENTER edits, LEFT/RIGHT changes the limit", Color::Dim);
    }
    if (!state.sourcesReport.empty()) {
        int line = hintRow + 1;
        std::size_t position = 0;
        while (position < state.sourcesReport.size() && line <= area.bottom) {
            std::size_t end = state.sourcesReport.find('\n', position);
            if (end == std::string::npos) end = state.sourcesReport.size();
            const std::string text = state.sourcesReport.substr(position, end - position);
            canvas.put(line, column, clip(text, cells), Color::Normal);
            position = end + 1;
            ++line;
        }
    }
}

void renderDownloadsScreen(Canvas& canvas, const AppState& state, const Area& area, RenderCache& cache) {
    if (area.empty()) return;
    const int row = area.top;
    const int column = area.left + 1;
    const int cells = std::max(10, area.width() - 2);
    renderScreenFrame(canvas, area, "DOWNLOADS");

    std::vector<int> indexes;
    for (std::size_t index = 0; index < state.playlist.size(); ++index) {
        if (state.playlist[index].external) indexes.push_back(static_cast<int>(index));
    }
    if (indexes.empty()) {
        canvas.put(row + 2, column, "No external tracks in the queue.", Color::Dim);
        canvas.put(row + 3, column, "A adds a link, G searches; ENTER downloads.", Color::Dim);
        return;
    }

    const int visibleRows = std::max(1, area.height() - 3);
    const ListWindow window = listWindow(0, static_cast<int>(indexes.size()), visibleRows, cache.downloadsFirst);
    cache.downloadsFirst = window.first;
    const int titles = std::max(12, cells / 2);
    for (int offset = 0; offset < window.rows; ++offset) {
        const int index = indexes[static_cast<std::size_t>(window.first + offset)];
        const PlaylistItem& item = state.playlist[static_cast<std::size_t>(index)];
        const int line = row + 1 + offset;
        canvas.put(line, column, item.badge, Color::Accent);
        const int titleColumn = column + textWidth(item.badge) + 1;
        canvas.put(line, titleColumn, clip(item.title, titles), Color::Normal);
        const int statusColumn = titleColumn + titles + 1;
        const WORD statusColor = item.status.rfind("error", 0) == 0 ? Color::Alert : Color::Dim;
        if (statusColumn <= area.right) {
            canvas.put(line, statusColumn, clip(item.status, area.right - statusColumn + 1), statusColor);
        }
    }
}

// Сервисы, в которые можно открыть трек. Deezer и Spotify появятся вместе со
// своими этапами (S5/S6), поэтому до тех пор их в списке нет.
struct ServiceEntry {
    SourceKind kind;
    const char* name;
};

const ServiceEntry kServices[] = {{SourceKind::SoundCloud, "SoundCloud"}};
constexpr int kServiceCount = static_cast<int>(sizeof(kServices) / sizeof(kServices[0]));

void renderServicesScreen(Canvas& canvas, const AppState& state, const Area& area) {
    if (area.empty()) return;
    const int row = area.top;
    const int column = area.left + 1;
    const int cells = std::max(10, area.width() - 2);
    renderScreenFrame(canvas, area, "OPEN IN");

    const SourceKind source = state.track.source;
    if (state.track.index < 0) {
        canvas.put(row + 2, column, "No track selected: the queue is empty.", Color::Dim);
        canvas.put(row + 4, column, "ESC closes", Color::Dim);
        return;
    }
    if (source == SourceKind::Local || source == SourceKind::Unknown) {
        canvas.put(row + 2, column, "This track is a local file: there is no web page to open.", Color::Dim);
        canvas.put(row + 4, column, "ESC closes", Color::Dim);
        return;
    }

    const std::string title = state.track.title.empty() ? state.track.artist : state.track.title;
    canvas.put(row + 2, column, clip("Track: " + title, cells), Color::Dim);

    const int cursor = std::clamp(state.serviceCursor, 0, kServiceCount - 1);
    for (int index = 0; index < kServiceCount; ++index) {
        const int line = row + 4 + index;
        if (line > area.bottom - 3) break;
        const bool active = index == cursor;
        const bool own = kServices[index].kind == source;
        canvas.put(line, column, active ? encodeRune(kMarkCursor) : std::string(" "),
                   active ? Color::Selected : Color::Dim);
        const int badgeColumn = column + 2;
        canvas.put(line, badgeColumn, std::string(queueBadge(kServices[index].kind)),
                   active ? Color::SelectedDim : Color::Dim);
        const int nameColumn = badgeColumn + textWidth(queueBadge(kServices[index].kind)) + 1;
        canvas.put(line, nameColumn, kServices[index].name, active ? Color::Selected : Color::Normal);
        if (own) {
            const int tailColumn = nameColumn + textWidth(kServices[index].name) + 2;
            if (tailColumn <= area.right) canvas.put(line, tailColumn, "current source", Color::Dim);
        }
    }

    const int hintRow = std::min(area.bottom - 1, row + 5 + kServiceCount);
    if (hintRow > row + 4 + kServiceCount - 1) {
        canvas.put(hintRow, column, "UP/DOWN chooses, ENTER opens, ESC closes", Color::Dim);
    }
}

// ---------------------------------------------------------------------------
// Ввод
// ---------------------------------------------------------------------------

// Нажатия и клики с прошлого кадра. Читаются через ReadConsoleInputW, а не через
// _getch: консольный CRT отдаёт символ по раскладке, и на русской клавиатуре
// буквы и знаки переставали совпадать с подсказками на экране. Отпускание
// клавиш и движение без кнопки отбрасываются — считается одно нажатие.
// Координаты мыши консоль отдаёт в клетках всего буфера, поэтому из них
// вычитается левый верхний угол окна.
// Возвращает false, если консольного ввода нет — тогда работать с клавишами
// нечем и запуск смысла продолжать не имеет.
bool readInput(std::vector<KeyPress>& keys, std::vector<MouseClick>& clicks) {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD pending = 0;
    if (input == nullptr || input == INVALID_HANDLE_VALUE || !GetNumberOfConsoleInputEvents(input, &pending)) {
        return false;
    }
    if (pending == 0) return true;

    COORD origin{0, 0};
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        origin.X = info.srWindow.Left;
        origin.Y = info.srWindow.Top;
    }

    // Очередь за кадр может быть длиннее разумного: лишнее останется в консоли
    // и придёт следующим кадром.
    INPUT_RECORD records[32];
    const DWORD want = pending < 32 ? pending : 32;
    DWORD read = 0;
    if (!ReadConsoleInputW(input, records, want, &read)) return false;

    for (DWORD i = 0; i < read; ++i) {
        if (records[i].EventType == KEY_EVENT) {
            const KEY_EVENT_RECORD& event = records[i].Event.KeyEvent;
            if (!event.bKeyDown) continue;
            const bool shift = (event.dwControlKeyState & SHIFT_PRESSED) != 0;
            const int code = normalizeKey(event.wVirtualKeyCode, shift, event.uChar.UnicodeChar);
            if (code == 0) continue;
            KeyPress press;
            press.code = code;
            const wchar_t character = event.uChar.UnicodeChar;
            if (character >= 32 && character != 0x7F) press.character = static_cast<char32_t>(character);
            keys.push_back(press);
            continue;
        }
        if (records[i].EventType != MOUSE_EVENT) continue;
        const MOUSE_EVENT_RECORD& event = records[i].Event.MouseEvent;
        MouseClick click;
        click.row = event.dwMousePosition.Y - origin.Y + 1;
        click.column = event.dwMousePosition.X - origin.X + 1;
        if (event.dwEventFlags == MOUSE_WHEELED) {
            const short notch = static_cast<short>(HIWORD(event.dwButtonState));
            click.wheel = notch > 0 ? 1 : (notch < 0 ? -1 : 0);
        } else if (event.dwEventFlags != 0 || event.dwButtonState == 0) {
            continue;  // двойные нажатия, движение без кнопки и отпускание
        }
        if (click.row > 0 && click.column > 0) clicks.push_back(click);
    }
    return true;
}

WORD stateColor(PlaybackMode mode) {
    switch (mode) {
        case PlaybackMode::Playing: return Color::Good;
        case PlaybackMode::Paused: return Color::Accent;
        case PlaybackMode::Failed: return Color::Alert;
        case PlaybackMode::Finished: return Color::Bright;
        case PlaybackMode::Idle: break;
    }
    return Color::Dim;
}

// Открыть/закрыть экран S8: общее для клавиш и мыши. Сеть и файлы не трогаются,
// экран только поднимает флаги, которые разбирает main.
void openScreen(AppState& state, Screen screen) {
    state.screen = screen;
    state.input.clear();
    state.addBusy = false;
    state.addPreviewReady = false;
    state.addPreview.clear();
    state.addError.clear();
    state.searchBusy = false;
    state.searchError.clear();
    state.searchHits.clear();
    state.searchCursor = 0;
    if (screen == Screen::Sources) {
        state.sourcesNeedsFill = true;
        state.sourcesReport.clear();
    }
}

void closeScreen(AppState& state) {
    state.screen = Screen::Player;
    state.input.clear();
    state.addBusy = false;
    state.addPreviewReady = false;
    state.addPreview.clear();
    state.addError.clear();
    state.searchBusy = false;
    state.searchHits.clear();
    state.searchError.clear();
    state.sources.editing = false;
    state.sources.buffer.clear();
}

void cycleSourceFilter(AppState& state) {
    state.sourceFilter = nextVisibleFilter(state.sourceFilter);
    state.addPreviewReady = false;
    state.addPreview.clear();
    state.addError.clear();
    state.searchHits.clear();
    state.searchError.clear();
    state.searchCursor = 0;
    state.notice = std::string("Source filter: ") + sourceFilterLabel(state.sourceFilter);
}

void stepCacheLimit(SourcesForm& form, int direction) {
    static const int limits[] = {0, 100, 500, 1000, 2000, 5000, 10000};
    constexpr int count = static_cast<int>(sizeof(limits) / sizeof(limits[0]));
    int index = 0;
    for (int i = 0; i < count; ++i) {
        if (limits[i] == form.cacheLimitMb) {
            index = i;
            break;
        }
    }
    index = std::clamp(index + direction, 0, count - 1);
    form.cacheLimitMb = limits[index];
}

// Клавиатура экранов Add/Search/Sources/Downloads/Services. Пока экран открыт,
// он забирает всё: буквы в поле ввода не должны переключать трек или тему.
void handleScreenKeys(AppState& state, const RenderCache& cache, const std::vector<KeyPress>& keys) {
    (void)cache;
    for (const KeyPress& press : keys) {
        const int key = press.code;

        if (state.screen == Screen::Sources && state.sources.editing) {
            if (key == 27) {
                state.sources.editing = false;
                state.sources.buffer.clear();
                state.notice = "Editing cancelled";
                continue;
            }
            if (key == 13) {
                if (state.sources.row == 1) state.sources.soundcloudClientId = state.sources.buffer;
                else if (state.sources.row == 3) state.sources.proxy = state.sources.buffer;
                state.sources.editing = false;
                state.sources.buffer.clear();
                state.sourcesApply = true;
                state.notice = "Sources updated";
                continue;
            }
            if (key == 8) {
                dropLastRune(state.sources.buffer);
                continue;
            }
            // client id и прокси — ASCII: на русской раскладке буквы берутся
            // по позиции клавиши, иначе в настройки попадёт кириллица.
            if (key >= 32) appendTyped(state.sources.buffer, press, false);
            continue;
        }

        if (key == 27) {
            closeScreen(state);
            state.notice = "Player";
            continue;
        }
        if (state.screen == Screen::Downloads && (key == 'f' || key == 'F')) {
            closeScreen(state);
            continue;
        }
        if (state.screen == Screen::Services) {
            if (key == kKeyUp) {
                state.serviceCursor = std::max(0, state.serviceCursor - 1);
            } else if (key == kKeyDown) {
                state.serviceCursor = std::min(kServiceCount - 1, state.serviceCursor + 1);
            } else if (key == kKeyHome) {
                state.serviceCursor = 0;
            } else if (key == kKeyEnd) {
                state.serviceCursor = kServiceCount - 1;
            } else if (key == 13) {
                const int choice = std::clamp(state.serviceCursor, 0, kServiceCount - 1);
                state.serviceChoice = kServices[choice].kind;
                state.openServiceRequest = true;
                closeScreen(state);
            }
            continue;
        }
        if (key == 'S') {  // Shift+S: фильтр источника, обычная s остаётся текстом
            cycleSourceFilter(state);
            continue;
        }

        if (state.screen == Screen::Sources) {
            if (key == kKeyUp) state.sources.row = std::max(0, state.sources.row - 1);
            else if (key == kKeyDown) state.sources.row = std::min(kSourcesRowCount - 1, state.sources.row + 1);
            else if (key == kKeyLeft || key == kKeyRight) {
                if (state.sources.row == 5) {
                    stepCacheLimit(state.sources, key == kKeyRight ? 1 : -1);
                    state.sourcesApply = true;
                }
            } else if (key == 13 || key == ' ') {
                switch (state.sources.row) {
                    case 0:
                        state.sources.soundcloudEnabled = !state.sources.soundcloudEnabled;
                        state.sourcesApply = true;
                        break;
                    case 1:
                    case 3:
                        state.sources.editing = true;
                        state.sources.buffer =
                            state.sources.row == 1 ? state.sources.soundcloudClientId : state.sources.proxy;
                        break;
                    case 2:
                        state.sources.lrclibEnabled = !state.sources.lrclibEnabled;
                        state.sourcesApply = true;
                        break;
                    case 4:
                        state.sourcesAction = SourcesAction::WarpPreset;
                        break;
                    case 5:
                        stepCacheLimit(state.sources, 1);
                        state.sourcesApply = true;
                        break;
                    case 6:
                        state.sourcesAction = SourcesAction::ClearCache;
                        break;
                    case 7:
                        state.sourcesAction = SourcesAction::NetCheck;
                        break;
                    default: break;
                }
            }
            continue;
        }

        // Общая строка ввода Add и Search.
        if (key == 8) {
            dropLastRune(state.input);
            if (state.screen == Screen::Search) {
                state.searchHits.clear();
                state.searchError.clear();
                state.searchCursor = 0;
            }
            if (state.screen == Screen::Add) {
                state.addPreviewReady = false;
                state.addPreview.clear();
                state.addError.clear();
            }
            continue;
        }
        if (key == 13) {
            if (state.screen == Screen::Add) {
                if (state.addPreviewReady && state.addPreviewQuery == state.input) state.addConfirm = true;
                else state.addSubmit = true;
            } else if (!state.searchHits.empty()) {
                state.searchAdd = std::clamp(state.searchCursor, 0, static_cast<int>(state.searchHits.size()) - 1);
            } else {
                state.searchSubmit = true;
            }
            continue;
        }
        if (state.screen == Screen::Search && !state.searchHits.empty()) {
            const int count = static_cast<int>(state.searchHits.size());
            if (key == kKeyUp) {
                state.searchCursor = advanceIndex(state.searchCursor, count, -1);
                continue;
            }
            if (key == kKeyDown) {
                state.searchCursor = advanceIndex(state.searchCursor, count, 1);
                continue;
            }
            if (key == kKeyHome) {
                state.searchCursor = 0;
                continue;
            }
            if (key == kKeyEnd) {
                state.searchCursor = count - 1;
                continue;
            }
        }
        if (key >= 32) {
            appendTyped(state.input, press, state.screen == Screen::Search);
            if (state.screen == Screen::Search) {
                state.searchHits.clear();
                state.searchError.clear();
                state.searchCursor = 0;
            }
            if (state.screen == Screen::Add) {
                state.addPreviewReady = false;
                state.addPreview.clear();
                state.addError.clear();
            }
        }
    }
}

}  // namespace

const char* stateLabel(PlaybackMode mode) {
    switch (mode) {
        case PlaybackMode::Playing: return "PLAYING";
        case PlaybackMode::Paused: return "PAUSED";
        case PlaybackMode::Finished: return "FINISHED";
        case PlaybackMode::Failed: return "ERROR";
        case PlaybackMode::Idle: return "NO AUDIO";
    }
    return "PLAYING";
}

void render(Canvas& canvas, AudioPlayer& player, const AsciiArt& art, const std::vector<LyricLine>& lyrics,
            bool lyricsExist, RenderCache& cache, const AppState& state, long long nowMs) {
    const int width = canvas.width();
    const int height = canvas.height();

    if (width < kMinLayoutWidth || height < kMinLayoutHeight) {
        canvas.put(2, 2, "Increase the terminal window to at least 72x22.", Color::Bright);
        canvas.put(4, 2, "Q - quit", Color::Dim);
        return;
    }

    const bool overlay = state.screen != Screen::Player;
    const bool showLyrics = !state.helpMode && !overlay && state.lyricsMode != LyricsMode::Hidden;
    const bool showArt = !state.helpMode && !overlay && state.lyricsMode != LyricsMode::OnlyLyrics;
    const int position = player.position();

    LayoutInput input;
    input.width = width;
    input.height = height;
    input.showArt = showArt;
    input.showLyrics = showLyrics;
    input.mode = state.helpMode || overlay ? LayoutMode::Normal : state.layoutMode;
    // В справке и на экранах S8 левой колонки нет: всё окно отдаётся содержимому.
    input.trackCount = state.helpMode || overlay ? 0 : static_cast<int>(state.playlist.size());
    const Layout layout = makeLayout(input);

    cache.grid.resize(width, height);
    layoutLines(layout, cache.grid);
    paintGrid(canvas, cache.grid, Color::Frame);

    const char* modeText = stateLabel(player.mode());
    putTag(canvas, layout.frame.top, layout.frame.left + 1, "SLMM", Color::Bright,
           layout.split > 0 ? layout.split - 3 : layout.frame.width() - 4);
    putTagRight(canvas, layout.frame.top, layout.frame.right - 1, modeText, stateColor(player.mode()),
                layout.split > 0 ? layout.split + 1 : layout.frame.left + 2);

    // В компактном режиме строки названия нет: название врезается в рамку рядом
    // с логотипом, правее остаются состояние и заголовок панели.
    if (layout.titleLine.empty() && !state.helpMode && !overlay) {
        const std::string title = toUpperAscii(state.track.title);
        const int leftEdge = layout.frame.left + 1 + textWidth(" SLMM ") + 1;
        const int rightEdge = (layout.split > 0 ? layout.split - 1 : layout.frame.right) - textWidth(modeText) - 3;
        if (!title.empty() && rightEdge > leftEdge) {
            putTag(canvas, layout.frame.top, leftEdge, clip(title, rightEdge - leftEdge + 1), Color::Bright,
                   rightEdge - leftEdge + 2);
        }
    }

    if (layout.split > 0 && showLyrics) {
        std::string title = "TEXT";
        if (state.editMode) {
            const int total = static_cast<int>(lyrics.size());
            title = "TIMING EDIT " + std::to_string(std::min(state.editIndex + 1, total)) + "/" +
                    std::to_string(total);
        } else if (state.lyricsOffset != 0) {
            title = "OFFSET " + formatLyricOffset(state.lyricsOffset);
        } else if (state.lyricsMode != LyricsMode::Normal) {
            title = lyricsModeLabel(state.lyricsMode);
        }
        putTag(canvas, layout.frame.top, layout.split + 1, title, state.editMode ? Color::Accent : Color::Frame,
               layout.frame.width() - layout.split - textWidth(modeText) - 8);
    }

    if (layout.playlistRow > 0) {
        const int cursor = std::clamp(state.cursor < 0 ? state.track.index : state.cursor, 0,
                                      std::max(0, static_cast<int>(state.playlist.size()) - 1));
        const std::string title = "QUEUE " + std::to_string(cursor + 1) + "/" + std::to_string(state.playlist.size());
        putTag(canvas, layout.playlistRow, layout.frame.left + 1, title,
               state.focus == Focus::Playlist ? Color::Accent : Color::Frame, layout.split - 2);
    }

    // Флаги режима — на разделителе над транспортом: в самих строках остаётся
    // ровно место на название и полосы.
    std::string flags = "STEP " + std::to_string(state.seekStepMs / 1000) + "s";
    if (player.loop()) flags += "   REPEAT";
    if (player.muted()) flags += "   MUTED";
    if (player.demo()) flags += "   DEMO TIMER";
    if (state.lyricsMode != LyricsMode::Normal) flags += std::string("   ") + lyricsModeLabel(state.lyricsMode);
    putTag(canvas, layout.dividerRow, layout.frame.left + 1, flags,
           player.muted() ? Color::Alert : Color::Frame, layout.frame.width() - 4);

    if (state.helpMode) {
        cache.artArea = {};
        cache.playlistArea = {};
        renderHelp(canvas, layout.body, state);
    } else if (overlay) {
        cache.artArea = {};
        cache.playlistArea = {};
        switch (state.screen) {
            case Screen::Add: renderAddScreen(canvas, state, layout.body); break;
            case Screen::Search: renderSearchScreen(canvas, state, layout.body, cache); break;
            case Screen::Sources: renderSourcesScreen(canvas, state, layout.body, cache); break;
            case Screen::Downloads: renderDownloadsScreen(canvas, state, layout.body, cache); break;
            case Screen::Services: renderServicesScreen(canvas, state, layout.body); break;
            case Screen::Player: break;
        }
    } else {
        cache.artArea = showArt && layout.showPlaylist ? layout.art : Area{};
        if (showArt) renderArt(canvas, art, layout.art, cache, state, nowMs);
        if (layout.showPlaylist) renderPlaylist(canvas, state, layout.playlist, cache);
        else cache.playlistArea = {};
        if (showLyrics) renderLyrics(canvas, lyrics, layout.right, state, cache, position, lyricsExist, nowMs);
    }

    const Area barsRow = {layout.transport.bottom, layout.transport.bottom, layout.transport.left,
                          layout.transport.right};
    if (!layout.titleLine.empty()) renderTrackLine(canvas, state, layout.titleLine);
    renderBars(canvas, player, barsRow, cache, state.barStyle, position);
    renderFooter(canvas, state, layout.footer);

    const bool error = !player.message().empty();
    const std::string& status = error ? player.message() : state.notice;
    if (!status.empty()) {
        canvas.put(layout.statusRow, 2, clip(status, width - 2), error ? Color::Alert : Color::Accent);
    }
}

void handleKey(AudioPlayer& player, AppState& state, Lyrics& lyrics, const RenderCache& cache) {
    std::vector<KeyPress> keys;
    std::vector<MouseClick> clicks;
    if (!readInput(keys, clicks)) {
        state.running = false;
        return;
    }

    // Открытый экран S8 забирает клавиатуру целиком: буквы в поле ввода не
    // должны переключать трек, тему или выключать звук.
    if (state.screen != Screen::Player) {
        handleScreenKeys(state, cache, keys);
        return;
    }

    auto setOffset = [&](int delta) {
        state.lyricsOffset = shiftLyricOffset(state.lyricsOffset, delta);
        state.settingsDirty = true;
        state.notice = "Lyrics offset " + formatLyricOffset(state.lyricsOffset);
    };

    const int trackCount = static_cast<int>(state.playlist.size());
    const int pageCells = std::max(1, cache.playlistArea.height() - 1);

    auto cursorIndex = [&state]() { return state.cursor >= 0 ? state.cursor : state.track.index; };
    auto moveCursor = [&](int delta) {
        if (trackCount <= 0) {
            state.focus = Focus::Player;
            state.notice = "The queue is empty";
            return;
        }
        const int next = advanceIndex(cursorIndex(), trackCount, delta);
        state.cursor = next;
        state.notice = "Queue: " + state.playlist[static_cast<std::size_t>(next)].title;
    };
    auto requestPlay = [&](int index) {
        if (index < 0 || index >= trackCount) {
            state.notice = trackCount > 0 ? "Nothing selected in the queue" : "The queue is empty";
            return;
        }
        state.cursor = index;
        state.playRequest = index;
    };

    // Мышь: клик и колесо бьются по клеткам последнего кадра.
    for (const MouseClick& click : clicks) {
        if (state.helpMode) {
            state.helpMode = false;
            continue;
        }
        if (click.wheel != 0) {
            if (state.focus == Focus::Playlist || inside(cache.playlistArea, click.row, click.column)) {
                moveCursor(click.wheel > 0 ? -1 : 1);
            } else {
                player.changeVolume(click.wheel > 0 ? kVolumeStep : -kVolumeStep);
                state.notice = "Volume " + std::to_string(player.volume() / 10) + "%";
            }
            continue;
        }
        if (inside(cache.playlistArea, click.row, click.column)) {
            state.focus = Focus::Playlist;
            requestPlay(cache.playlistFirst + (click.row - cache.playlistArea.top));
            continue;
        }
        if (inside(cache.seekArea, click.row, click.column)) {
            const int duration = player.duration();
            if (duration > 0) {
                const int tenth = (click.column - cache.seekArea.left + 1) * 10 / std::max(1, cache.seekArea.width());
                player.seek(percentPosition(duration, tenth));
                state.notice = "Seek to " + std::to_string(tenth * 10) + "%";
            }
            continue;
        }
        if (inside(cache.volumeArea, click.row, click.column)) {
            const int perMille =
                (click.column - cache.volumeArea.left + 1) * 1000 / std::max(1, cache.volumeArea.width());
            player.setVolume(std::clamp(perMille, 0, 1000));
            state.notice = "Volume " + std::to_string(player.volume() / 10) + "%";
            continue;
        }
        if (inside(cache.artArea, click.row, click.column)) {
            player.togglePause();
            state.notice = player.paused() ? "Paused" : "Playing";
        }
    }

    for (const KeyPress& press : keys) {
        const int key = press.code;
        if (state.helpMode) {
            if (key == 'q' || key == 'Q') state.running = false;
            if (key == 'h' || key == 'H' || key == '?' || key == 27 || key == 13) state.helpMode = false;
            continue;
        }
        if (key == 'h' || key == 'H' || key == '?') {
            state.helpMode = true;
            continue;
        }

        // Редактор таймкодов перехватывает только свои клавиши: пробел ставит
        // метку, Esc закрывает редактор, а не программу, остальное работает как обычно.
        if (state.editMode) {
            const int total = static_cast<int>(lyrics.lines.size());
            if (key == 27 || key == 'e' || key == 'E') {
                state.editMode = false;
                state.notice =
                    state.lyricsDirty ? "Timing editor closed, changes are not saved" : "Timing editor closed";
                continue;
            }
            if (key == ' ') {
                if (state.editIndex >= total) {
                    state.notice = "All lines are stamped, S saves";
                    continue;
                }
                int time = player.position() - state.lyricsOffset;
                if (state.editIndex > 0) {
                    // Монотонные метки: строка не может начаться раньше предыдущей.
                    time = std::max(time, lyrics.lines[static_cast<std::size_t>(state.editIndex - 1)].time + 1);
                }
                const int newIndex = setLyricTime(lyrics.lines, state.editIndex, time);
                state.editIndex = newIndex + 1;
                state.lyricsDirty = true;
                state.notice = "Stamped line " + std::to_string(newIndex + 1) + "/" + std::to_string(total) + " at " +
                               formatClock(lyrics.lines[static_cast<std::size_t>(newIndex)].time);
                continue;
            }
            if (key == 's' || key == 'S') {
                if (state.lyricsDirty) {
                    state.saveLyricsRequested = true;
                    state.notice = "Saving lyrics...";
                } else {
                    state.notice = "No timing changes to save";
                }
                continue;
            }
            if (key == 8) {  // Backspace
                state.editIndex = std::max(0, state.editIndex - 1);
                state.notice = "Line " + std::to_string(state.editIndex + 1) + "/" + std::to_string(total);
                continue;
            }
        } else if (key == 'e' || key == 'E') {
            if (lyrics.lines.empty()) {
                state.notice = "No synchronized lines to edit";
            } else {
                state.editMode = true;
                state.editIndex = std::max(0, activeLyricIndex(lyrics.lines, player.position(), state.lyricsOffset));
                state.notice = "Timing editor: SPACE stamp, S save, ESC close";
            }
            continue;
        }

        // Экраны S8. Экран поднимает просьбы, main выполняет их после кадра.
        if (key == 'a' || key == 'A') {
            openScreen(state, Screen::Add);
            state.notice = "Add: paste a link or type a query";
            continue;
        }
        if (key == 'g' || key == 'G') {
            openScreen(state, Screen::Search);
            state.notice = "Search: type a query and press ENTER";
            continue;
        }
        if (key == '0') {
            openScreen(state, Screen::Sources);
            state.notice = "Sources: UP/DOWN, ENTER edits or applies";
            continue;
        }
        if (key == 'f' || key == 'F') {
            openScreen(state, Screen::Downloads);
            state.notice = "Downloads: ESC closes";
            continue;
        }
        if (key == 'x' || key == 'X') {
            openScreen(state, Screen::Services);
            state.notice = "Open the track in its service";
            continue;
        }
        if (key == 'y' || key == 'Y') {
            if (state.track.index >= 0) {
                state.lyricsRequest = state.track.index;
                state.notice = "Looking for lyrics...";
            } else {
                state.notice = "No track selected";
            }
            continue;
        }
        if (key == 'w' || key == 'W') {
            state.clearCacheRequest = true;
            continue;
        }
        if (key == 's' || key == 'S') {
            cycleSourceFilter(state);
            continue;
        }

        if (key == 9) {  // Tab
            state.focus = state.focus == Focus::Player ? Focus::Playlist : Focus::Player;
            if (state.focus == Focus::Playlist && trackCount <= 0) {
                state.focus = Focus::Player;
                state.notice = "The queue is empty";
            } else {
                state.notice = state.focus == Focus::Playlist ? "Focus: queue" : "Focus: player";
            }
            continue;
        }

        // Стрелки, колесо и Enter относятся к панели в фокусе, остальное — плееру.
        if (state.focus == Focus::Playlist) {
            if (key == kKeyUp) {
                moveCursor(-1);
                continue;
            }
            if (key == kKeyDown) {
                moveCursor(1);
                continue;
            }
            if (key == kKeyPageUp) {
                moveCursor(-pageCells);
                continue;
            }
            if (key == kKeyPageDown) {
                moveCursor(pageCells);
                continue;
            }
            if (key == kKeyHome || key == kKeyEnd) {
                if (trackCount > 0) {
                    state.cursor = key == kKeyHome ? 0 : trackCount - 1;
                    state.notice = key == kKeyHome ? "Queue: first track" : "Queue: last track";
                }
                continue;
            }
            if (key == 13) {  // Enter
                requestPlay(cursorIndex());
                continue;
            }
        }

        if (key == 'q' || key == 'Q' || key == 27) state.running = false;
        if (key == ' ') player.togglePause();
        if (key == 'r' || key == 'R') player.seek(0);
        if (key == '+' || key == '=') player.changeVolume(kVolumeStep);
        if (key == '-') player.changeVolume(-kVolumeStep);
        if (key == 'm' || key == 'M') {
            player.toggleMute();
            state.notice = player.muted() ? "Sound muted, press M to restore" : "Sound on";
        }
        if (key == 'l' || key == 'L') {
            player.toggleLoop();
            state.notice = player.loop() ? "Repeat: on" : "Repeat: off";
        }
        // Список треков живёт в main: экран поднимает просьбу, сам он файлов не открывает.
        if (key == 'n' || key == 'N') state.trackChange = 1;
        if (key == 'p' || key == 'P') state.trackChange = -1;
        if (key == '[' || key == ']') {
            state.seekStepMs = nextSeekStep(state.seekStepMs, key == ']' ? 1 : -1);
            state.notice = "Seek step: " + std::to_string(state.seekStepMs / 1000) + " s";
        }
        // Сдвиг текста: запятая и точка — 100 мс, угловые скобки — 1000 мс.
        if (key == ',' || key == '.') setOffset(key == '.' ? kLyricOffsetStepMs : -kLyricOffsetStepMs);
        if (key == '<' || key == '>') setOffset(key == '>' ? kLyricOffsetFastStepMs : -kLyricOffsetFastStepMs);
        if (key == '\\') {
            state.lyricsOffset = 0;
            state.settingsDirty = true;
            state.notice = "Lyrics offset reset to the file timings";
        }
        if (key == 't' || key == 'T') {
            state.lyricsMode = nextLyricsMode(state.lyricsMode);
            state.settingsDirty = true;
            state.notice = std::string("Lyrics view: ") + lyricsModeLabel(state.lyricsMode);
        }
        // Оформление: тема, символы полос, компоновка, центрирование и масштаб
        // обложки. Всё это поля настроек, поэтому сразу пишется в config.json.
        if (key == 'k' || key == 'K') {
            state.theme = nextThemeIndex(state.theme, 1);
            state.settingsDirty = true;
            state.notice = std::string("Theme: ") + themeTitle(state.theme);
        }
        if (key == 'b' || key == 'B') {
            state.barStyle = nextBarStyle(state.barStyle);
            state.settingsDirty = true;
            state.notice = std::string("Bar characters: ") + barStyleTitle(state.barStyle);
        }
        if (key == 'v' || key == 'V') {
            state.layoutMode = nextLayoutMode(state.layoutMode);
            state.settingsDirty = true;
            state.notice = std::string("Layout: ") + layoutModeTitle(state.layoutMode);
        }
        if (key == 'c' || key == 'C') {
            state.center = !state.center;
            state.settingsDirty = true;
            state.notice = state.center ? "Cover and text are centered" : "Cover and text are left-aligned";
        }
        // Z и Shift+Z: X занят открытием трека в сервисе.
        if (key == 'z' || key == 'Z') {
            state.artScale = nextArtScale(state.artScale, key == 'Z' ? 1 : -1);
            state.settingsDirty = true;
            state.notice = "Cover scale: " + std::to_string(state.artScale) + "%";
        }
        // Shift+[ и Shift+] — скорость вращения обложки, рядом с шагом перемотки.
        if (key == '{' || key == '}') {
            state.artSpeed = nextArtSpeed(state.artSpeed, key == '}' ? 1 : -1);
            state.settingsDirty = true;
            state.notice = "Cover speed: " + std::to_string(state.artSpeed) + "%";
        }
        // Клавиши 1–9: 1 — 10 %, 9 — 90 % длительности. Ноль занят экраном
        // источников, поэтому «в начало» остаётся за Home и R.
        if (key >= '1' && key <= '9') {
            player.seek(percentPosition(player.duration(), key - '0'));
            state.notice = "Jump to " + std::to_string((key - '0') * 10) + "%";
        }
        // Служебные клавиши приходят кодами kKey*, а не парой «префикс + код»:
        // ReadConsoleInputW отдаёт виртуальный код, и раскладка на него не влияет.
        if (key == kKeyLeft) player.seek(player.position() - state.seekStepMs);
        if (key == kKeyRight) player.seek(player.position() + state.seekStepMs);
        if (key == kKeyUp) player.changeVolume(kVolumeStep);
        if (key == kKeyDown) player.changeVolume(-kVolumeStep);
        if (key == kKeyHome) player.seek(0);
        if (key == kKeyEnd && player.duration() > 0) player.seek(std::max(0, player.duration() - 1000));
        // PgUp/PgDn вне очереди меняют число видимых строк текста.
        if (key == kKeyPageUp || key == kKeyPageDown) {
            state.visibleLines = clampVisibleLyricLines(state.visibleLines + (key == kKeyPageUp ? 2 : -2));
            state.settingsDirty = true;
            state.notice = "Lyrics lines: " + std::to_string(state.visibleLines);
        }
    }
}

}  // namespace slmm
