#pragma once

// Список треков: как из имени файла получить название с исполнителем, в каком
// порядке треки стоят в списке и как переходить между ними. Работает только с
// UTF-8-строками и индексами — про файловую систему и терминал здесь ничего нет,
// поэтому всё проверяется юнит-тестами без диска.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "core/text.h"

namespace slmm {

// ---------------------------------------------------------------------------
// Имя файла: расширение, название, исполнитель
// ---------------------------------------------------------------------------

namespace detail {

// Оба вида разделителя: путь приходит и из Win32, и из настроек в UTF-8.
inline std::string_view baseName(std::string_view path) {
    const std::size_t separator = path.find_last_of("/\\");
    return separator == std::string_view::npos ? path : path.substr(separator + 1);
}

inline std::string_view withoutExtension(std::string_view name) {
    const std::size_t dot = name.find_last_of('.');
    // Точка в начале — часть имени («.hidden»), а не расширение.
    if (dot == std::string_view::npos || dot == 0) return name;
    return name.substr(0, dot);
}

inline std::string_view trimSpaces(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
    return text.substr(begin, end - begin);
}

}  // namespace detail

inline bool hasAudioExtension(std::string_view path) {
    const std::string_view name = detail::baseName(path);
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0) return false;
    std::string extension(name.substr(dot));
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".mp3" || extension == ".wav";
}

struct TrackInfo {
    std::string title;   // имя без расширения и без последней пары скобок
    std::string artist;  // то, что стоит в последних скобках
};

// «first light (demo artist).mp3» даёт название «first light» и исполнителя
// «demo artist». Скобки берутся последние: в именах файлов впереди часто стоят
// служебные пометки — «(2020 Remaster)», «(Official Audio)», «(flac)».
// Пустая пара или отсутствие скобок — исполнитель пустой, название целое.
inline TrackInfo trackInfoFromPath(std::string_view path) {
    const std::string_view name = detail::withoutExtension(detail::baseName(path));

    TrackInfo info;
    const std::size_t close = name.rfind(')');
    const std::size_t open = close == std::string_view::npos ? std::string_view::npos
                                                             : name.rfind('(', close);
    if (open == std::string_view::npos || open + 1 >= close) {
        info.title = std::string(detail::trimSpaces(name));
        return info;
    }
    info.title = std::string(detail::trimSpaces(name.substr(0, open)));
    info.artist = std::string(detail::trimSpaces(name.substr(open + 1, close - open - 1)));
    return info;
}

// ---------------------------------------------------------------------------
// Порядок списка и переходы
// ---------------------------------------------------------------------------

using TrackList = std::vector<std::string>;

// Порядок по имени файла, а не по полному пути: иначе папка или префикс длинного
// пути поставили бы «B.mp3» перед «A.mp3». Регистр ASCII не учитывается.
inline void sortTracksByFileName(TrackList& tracks) {
    const auto byName = [](const std::string& left, const std::string& right) {
        const std::string_view a = detail::baseName(left);
        const std::string_view b = detail::baseName(right);
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(),
                                            [](char x, char y) {
                                                return detail::lowerAscii(x) < detail::lowerAscii(y);
                                            });
    };
    std::stable_sort(tracks.begin(), tracks.end(), byName);
}

// Переход по кругу: назад от первого трека даёт последний. Вызов без выбранного
// трека (index < 0) начинает с края, в котором идёт движение.
inline int advanceIndex(int index, int count, int delta) {
    if (count <= 0) return -1;
    if (index < 0 || index >= count) return delta >= 0 ? 0 : count - 1;
    const int step = delta % count;
    return (index + step + count) % count;
}

}  // namespace slmm
