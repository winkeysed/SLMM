#pragma once

// Модель очереди: пункт — локальный файл или внешний трек. Источник, id,
// метаданные и состояние загрузки лежат рядом, поэтому очередь целиком
// сериализуется в config.json и переживает перезапуск.

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/json.h"
#include "core/music_source.h"

namespace slmm {

struct QueueItem {
    SourceKind source = SourceKind::Local;
    std::string id;         // путь к файлу или id внешнего трека
    std::string title;
    std::string artist;
    int durationMs = 0;
    bool preview = false;
    DownloadState state = DownloadState::None;
    int progress = 0;       // 0–100, для строки «скачивание 43 %»
    std::string error;      // текст при DownloadState::Error
    std::string sourceUrl;  // ссылка для атрибуции
    // Скачанный файл в кэше: пусто — внешний трек ещё не на диске. Локальному
    // пункту поле не нужно: у него путь уже в id.
    std::string path;
};

inline bool isLocalItem(const QueueItem& item) { return item.source == SourceKind::Local; }
inline bool isExternalItem(const QueueItem& item) { return !isLocalItem(item); }

// Звук для пункта уже лежит на диске: локальный файл или скачанный внешний.
// Существование файла проверяет вызывающий код — здесь только модель.
inline bool queueItemPlayable(const QueueItem& item) { return isLocalItem(item) || !item.path.empty(); }

namespace detail {

// Текст ошибки для строки очереди: одна строка и разумная длина, иначе
// сообщение сервера вытеснит из панели само название трека.
inline std::string queueShortText(std::string_view text, std::size_t limit = 48) {
    std::string out;
    out.reserve(std::min(text.size(), limit));
    for (const char c : text) {
        if (out.size() >= limit) {
            out += "...";
            break;
        }
        out.push_back(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
    }
    return out;
}

}  // namespace detail

// Плашка источника в очереди и поиске. Локальный файл — «[файл]», остальные —
// короткий код платформы. Строки живут в core, потому что их видят и экран,
// и тесты: интерфейс не должен придумывать свой словарь.
inline std::string_view queueBadge(SourceKind kind) {
    switch (kind) {
        case SourceKind::Local: return "[файл]";
        case SourceKind::SoundCloud: return "[SC]";
        case SourceKind::Deezer: return "[DZ]";
        case SourceKind::Spotify: return "[SP]";
        case SourceKind::Unknown: return "[?]";
    }
    return "[?]";
}

// Состояние загрузки человеческим текстом. Пустая строка — у пункта нет
// отдельного состояния: локальный файл уже на диске.
inline std::string queueStatusText(const QueueItem& item) {
    switch (item.state) {
        case DownloadState::None: return {};
        case DownloadState::Queued: return "queued";
        case DownloadState::Downloading:
            return "downloading " + std::to_string(std::clamp(item.progress, 0, 100)) + "%";
        case DownloadState::Ready: return isExternalItem(item) ? "cached" : std::string();
        case DownloadState::Preview: return "preview 30 s";
        case DownloadState::MetadataOnly: return "metadata only";
        case DownloadState::Error:
            return "error: " + (item.error.empty() ? std::string("unknown") : detail::queueShortText(item.error));
        case DownloadState::Unavailable: return "unavailable";
    }
    return {};
}

inline QueueItem localQueueItem(std::string path, std::string title = {}, std::string artist = {}) {
    QueueItem item;
    item.source = SourceKind::Local;
    item.id = std::move(path);
    item.title = std::move(title);
    item.artist = std::move(artist);
    item.state = DownloadState::Ready;  // локальный файл уже на диске
    return item;
}

inline QueueItem trackQueueItem(const SourceTrack& track) {
    QueueItem item;
    item.source = track.kind;
    item.id = track.id;
    item.title = track.title;
    item.artist = track.artist;
    item.durationMs = track.durationMs;
    item.preview = track.preview;
    item.sourceUrl = track.sourceUrl;
    item.state = track.kind == SourceKind::Spotify ? DownloadState::MetadataOnly
                                                   : (track.preview ? DownloadState::Preview : DownloadState::Queued);
    return item;
}

class Queue {
public:
    const std::vector<QueueItem>& items() const { return items_; }
    std::vector<QueueItem>& items() { return items_; }

    int size() const { return static_cast<int>(items_.size()); }
    bool empty() const { return items_.empty(); }
    int selected() const { return selected_; }

    void select(int index) {
        if (index < 0 || index >= size()) {
            selected_ = -1;
            return;
        }
        selected_ = index;
    }

    void add(QueueItem item) {
        items_.push_back(std::move(item));
        if (selected_ < 0) selected_ = 0;
    }

    bool remove(int index) {
        if (index < 0 || index >= size()) return false;
        items_.erase(items_.begin() + index);
        if (selected_ > index) --selected_;
        if (items_.empty()) selected_ = -1;
        else if (selected_ < 0) selected_ = 0;
        else if (selected_ >= size()) selected_ = size() - 1;
        return true;
    }

    void clear() {
        items_.clear();
        selected_ = -1;
    }

    bool move(int from, int to) {
        if (from < 0 || from >= size() || to < 0 || to >= size()) return false;
        if (from == to) return true;
        QueueItem item = std::move(items_[static_cast<std::size_t>(from)]);
        items_.erase(items_.begin() + from);
        items_.insert(items_.begin() + to, std::move(item));
        if (selected_ == from) selected_ = to;
        else if (from < selected_ && selected_ <= to) --selected_;
        else if (to <= selected_ && selected_ < from) ++selected_;
        return true;
    }

    const QueueItem* current() const { return selected_ >= 0 && selected_ < size() ? &items_[selected_] : nullptr; }
    QueueItem* current() { return selected_ >= 0 && selected_ < size() ? &items_[selected_] : nullptr; }

private:
    std::vector<QueueItem> items_;
    int selected_ = -1;
};

// Файлы папки, которых в очереди ещё нет, дописываются в конец. Очередь из
// настроек — главный список, но она не должна прятать новые файлы: раньше
// папка читалась только при пустой очереди, и положенный позже трек пропадал.
// Сравнение путей вынесено наружу: в программе это samePath (Windows не
// различает регистр), в тестах хватает обычного равенства. Порядок уже
// добавленных пунктов, выбранный индекс и внешние треки не меняются.
template <typename SamePath, typename MakeItem>
int addMissingLocalFiles(Queue& queue, const std::vector<std::string>& files, SamePath same, MakeItem make) {
    int added = 0;
    for (const std::string& path : files) {
        bool known = false;
        for (const QueueItem& item : queue.items()) {
            if (isLocalItem(item) && same(item.id, path)) {
                known = true;
                break;
            }
        }
        if (known) continue;
        queue.add(make(path));
        ++added;
    }
    return added;
}

namespace detail {

inline std::string queueString(const JsonValue& object, std::string_view key) {
    const JsonValue* value = object.find(key);
    return value && value->type == JsonType::String ? value->text : std::string();
}

inline int queueInt(const JsonValue& object, std::string_view key, int fallback) {
    const JsonValue* value = object.find(key);
    if (!value || value->type != JsonType::Number) return fallback;
    return static_cast<int>(std::llround(std::clamp(value->number, -1.0e6, 1.0e6)));
}

}  // namespace detail

// В конфиге очередь лежит объектом «queue»: selected — индекс текущего пункта,
// items — массив пунктов. Неизвестные значения 상태/источника отбрасываются.
inline JsonValue writeQueueJson(const Queue& queue) {
    JsonValue section = JsonValue::makeObject();
    section.set("selected", JsonValue::makeNumber(queue.selected()));
    JsonValue items = JsonValue::makeArray();
    for (const QueueItem& item : queue.items()) {
        JsonValue value = JsonValue::makeObject();
        value.set("source", JsonValue::makeString(std::string(sourceKindName(item.source))));
        value.set("id", JsonValue::makeString(item.id));
        value.set("title", JsonValue::makeString(item.title));
        value.set("artist", JsonValue::makeString(item.artist));
        value.set("durationMs", JsonValue::makeNumber(item.durationMs));
        value.set("preview", JsonValue::makeBool(item.preview));
        value.set("state", JsonValue::makeString(std::string(downloadStateName(item.state))));
        value.set("progress", JsonValue::makeNumber(std::clamp(item.progress, 0, 100)));
        if (!item.error.empty()) value.set("error", JsonValue::makeString(item.error));
        if (!item.sourceUrl.empty()) value.set("sourceUrl", JsonValue::makeString(item.sourceUrl));
        if (!item.path.empty()) value.set("path", JsonValue::makeString(item.path));
        items.items.push_back(std::move(value));
    }
    section.set("items", std::move(items));
    return section;
}

inline bool readQueueJson(const JsonValue& root, Queue& queue) {
    queue = Queue{};
    const JsonValue* section = root.find("queue");
    if (!section || section->type != JsonType::Object) return true;

    const int selected = detail::queueInt(*section, "selected", -1);
    if (const JsonValue* items = section->find("items"); items && items->type == JsonType::Array) {
        for (const JsonValue& value : items->items) {
            if (value.type != JsonType::Object) continue;
            QueueItem item;
            SourceKind kind = SourceKind::Unknown;
            if (const std::string name = detail::queueString(value, "source"); sourceKindByName(name, kind)) {
                item.source = kind;
            }
            item.id = detail::queueString(value, "id");
            if (item.id.empty()) continue;  // пункт без id бесполезен
            item.title = detail::queueString(value, "title");
            item.artist = detail::queueString(value, "artist");
            item.durationMs = std::max(0, detail::queueInt(value, "durationMs", 0));
            const JsonValue* preview = value.find("preview");
            item.preview = preview && preview->type == JsonType::Bool && preview->boolean;
            DownloadState state = DownloadState::None;
            if (const std::string name = detail::queueString(value, "state"); downloadStateByName(name, state)) {
                item.state = state;
            }
            item.progress = std::clamp(detail::queueInt(value, "progress", 0), 0, 100);
            item.error = detail::queueString(value, "error");
            item.sourceUrl = detail::queueString(value, "sourceUrl");
            item.path = detail::queueString(value, "path");
            queue.add(std::move(item));
        }
    }
    queue.select(selected);
    return true;
}

}  // namespace slmm
