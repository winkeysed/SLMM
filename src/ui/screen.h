#pragma once

// Экран плеера: компоновка кадра, клавиатура и мышь. Файлов, настроек и MCI
// экран не касается — всё приходит через AudioPlayer и Canvas, а наружу
// уходят только просьбы: перейти к треку, сохранить текст.

#include <string>
#include <vector>

#include "audio/mci_player.h"
#include "core/appearance.h"
#include "core/art.h"
#include "core/layout.h"
#include "core/lyrics.h"
#include "core/music_source.h"
#include "ui/canvas.h"

namespace slmm {

// Стрелки и колесо мыши работают у той панели, что в фокусе.
enum class Focus { Player, Playlist };

// Экраны S8. Player — обычный кадр, остальные занимают тело окна: сеть и файлы
// остаются в main, экран только собирает ввод и показывает ответы.
enum class Screen { Player, Add, Search, Sources, Downloads, Services };

// Строка очереди: то, что видно. Пути и id экрану не нужны — их знает main.
struct PlaylistItem {
    std::string title;
    std::string artist;
    std::string badge;   // [файл], [SC], [DZ], [SP]
    std::string status;  // queued, downloading 43%, preview 30 s...
    bool lrc = false;    // рядом есть текст: плашка [LRC]
    bool external = false;
};

// Результат поиска: трек и то, как его показать. main решает, что добавлять.
struct SearchHit {
    SourceTrack track;
    std::string badge;
    std::string status;
};

// Форма экрана источников. main заполняет её из настроек, забирает правки и
// сам пишет config.json — экран не знает ни про файлы, ни про сеть.
struct SourcesForm {
    bool soundcloudEnabled = true;
    std::string soundcloudClientId;
    bool lrclibEnabled = true;
    std::string proxy;
    int cacheLimitMb = 0;
    int row = 0;
    bool editing = false;
    std::string buffer;
};

// Отложенные действия экрана источников: применить форму, подставить WARP,
// очистить кэш или запустить диагностику сети.
enum class SourcesAction { None, Apply, WarpPreset, ClearCache, NetCheck };

struct RenderCache {
    int artWidth = -1;
    int artHeight = -1;
    int artScale = 100;
    // Кадры обложки, уже растянутые под панель: пересчитываются только при смене
    // размера, масштаба или числа кадров, а не на каждом шаге анимации.
    std::vector<std::vector<std::string>> artFrames;

    // Линии рамки последнего кадра: хранятся здесь, чтобы не выделять память
    // каждый кадр.
    LineGrid grid;
    // Окно списка последнего кадра: нужно, чтобы список не запрыгивал при
    // каждом шаге стрелкой.
    int playlistFirst = 0;
    int searchFirst = 0;
    int sourcesFirst = 0;
    int downloadsFirst = 0;

    // Плавная смена строк текста: активная строка прошлого кадра, сдвиг в клетках
    // и время, к которому сдвиг догорит до нуля. Пока идёт анимация, меняется
    // только область текста, остальной кадр не трогается.
    int lyricActive = -1;
    int lyricShift = 0;
    long long lyricShiftEnd = 0;

    // Клетки последнего кадра для мыши: клик и колесо попадают в панель, а не
    // «в вообще».
    Area artArea;
    Area playlistArea;
    Area seekArea;
    Area volumeArea;
};

// Строка названия трека. Экран не знает ни про файлы, ни про список: название с
// исполнителем приходят из main, а переход по списку — только просьба, которую
// выполняет main.
struct TrackView {
    std::string title;   // пусто — трек не выбран, на экране точки
    std::string artist;
    std::string badge;   // плашка источника в строке транспорта
    std::string status;  // состояние загрузки для внешнего трека
    SourceKind source = SourceKind::Local;
    int index = -1;  // положение в списке, -1 — выбранного трека нет
    int count = 0;   // всего треков в списке
};

// Событие мыши в клетках окна: 1-based, как у Canvas::put; wheel — -1/0/+1.
struct MouseClick {
    int row = 0;
    int column = 0;
    int wheel = 0;
};

struct AppState {
    bool running = true;
    bool helpMode = false;
    std::string notice;
    TrackView track;
    // Очередь для панели списка: заполняет main, экран только показывает.
    std::vector<PlaylistItem> playlist;
    Focus focus = Focus::Player;
    // Курсор в списке; -1 — курсора нет, тогда показывается играющий трек.
    int cursor = -1;
    // Просьба воспроизвести трек с этим индексом; -1 — просьбы нет.
    int playRequest = -1;
    // Просьба перейти по списку: -1 предыдущий, +1 следующий, 0 перехода нет.
    int trackChange = 0;
    // Шаг перемотки клавишами LEFT/RIGHT: 1, 5, 10 или 30 секунд.
    int seekStepMs = 5000;
    // Текст: сдвиг относительно таймкодов файла, окно видимых строк и режим.
    int lyricsOffset = 0;
    int visibleLines = 9;
    LyricsMode lyricsMode = LyricsMode::Normal;
    // Редактор таймкодов: какая строка следующая, были ли правки и запрошена ли запись.
    bool editMode = false;
    int editIndex = 0;
    bool lyricsDirty = false;
    bool saveLyricsRequested = false;
    // Изменились настройки текста: main сохранит их в config.json без ожидания 20 секунд.
    bool settingsDirty = false;
    // Оформление: тема, символы полос, режим компоновки, масштаб обложки и
    // выравнивание. Живёт в настройках, поэтому меняется только через config.
    int theme = 0;
    BarStyle barStyle = BarStyle::Blocks;
    LayoutMode layoutMode = LayoutMode::Normal;
    int artScale = 100;
    int artSpeed = 100;  // скорость вращения обложки, проценты
    bool center = false;

    // ------------------------------------------------------------------
    // S8: экраны добавления, поиска, источников и загрузок
    // ------------------------------------------------------------------
    Screen screen = Screen::Player;
    // Общая строка ввода. Add принимает ссылку или запрос, Search — запрос.
    std::string input;
    // Фильтр источника: Unknown — все, Local — только файлы, SoundCloud — сеть.
    SourceKind sourceFilter = SourceKind::Unknown;

    // Add: ответ на resolve/поиск, предпросмотр перед добавлением.
    bool addBusy = false;
    bool addPreviewReady = false;
    std::string addError;
    std::string addPreviewQuery;
    std::vector<SourceTrack> addPreview;

    // Search: результаты, курсор и состояние фонового запроса.
    bool searchBusy = false;
    std::string searchError;
    std::vector<SearchHit> searchHits;
    int searchCursor = 0;

    // Просьбы к main. Экран поднимает флаг, main выполняет и сбрасывает.
    bool addSubmit = false;       // Enter: разобрать ссылку или запрос
    bool addConfirm = false;      // Enter на готовом предпросмотре
    bool searchSubmit = false;    // Enter: запустить поиск
    int searchAdd = -1;           // Enter на результате: добавить в очередь
    int lyricsRequest = -1;       // Y: скачать LRC для пункта очереди
    bool openServiceRequest = false;  // X: открыть трек в сервисе
    bool clearCacheRequest = false;   // W: очистить кэш (с подтверждением)
    bool sourcesNeedsFill = false;    // экран источников только что открыт
    bool sourcesApply = false;        // форму пора записать в настройки
    SourcesAction sourcesAction = SourcesAction::None;
    SourcesForm sources;
    std::string sourcesReport;        // отчёт --net-check на экране источников
    int serviceCursor = 0;
    // Выбранный сервис для X: экран «OPEN IN» отдаёт его main вместе с просьбой.
    SourceKind serviceChoice = SourceKind::SoundCloud;
};

const char* stateLabel(PlaybackMode mode);

// nowMs — миллисекунды от запуска: по ним двигается плавная смена строк.
void render(Canvas& canvas, AudioPlayer& player, const AsciiArt& art, const std::vector<LyricLine>& lyrics,
            bool lyricsExist, RenderCache& cache, const AppState& state, long long nowMs);

// Разбирает все нажатия и клики, накопившиеся с прошлого кадра. Текст передаётся
// изменяемым: редактор таймкодов правит метки на месте. Клетки последнего кадра
// нужны, чтобы понять, в какую панель попала мышь.
void handleKey(AudioPlayer& player, AppState& state, Lyrics& lyrics, const RenderCache& cache);

}  // namespace slmm
