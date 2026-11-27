#pragma once

// Разбор URL, percent-encoding и склейка query. Чистая логика: ни сети, ни
// windows.h. Нужна сетевому слою и разбору ссылок на платформы.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace slmm {
namespace net {

// Разобранный адрес. Для обычных адресов (http, https) заполнены host, port
// и path, для схем без авторитета (spotify:track:ID) — scheme, path и opaque.
struct Url {
    std::string scheme;    // без двоеточия, в нижнем регистре
    std::string userInfo;  // логин:пароль, если были
    std::string host;      // без порта и без квадратных скобок IPv6
    int port = 0;          // 0 — порт по умолчанию для схемы
    std::string path;      // с ведущим '/' либо без него у opaque-форм
    std::string query;     // без '?'
    std::string fragment;  // без '#'
    bool opaque = false;   // true для spotify:track:ID и подобных
    bool valid = false;
};

// Порт по умолчанию для схемы. 0 — схема неизвестна.
int defaultPortForScheme(std::string_view scheme);

// Разбирает адрес. Возвращает false, если нет схемы или адрес битый.
bool parseUrl(std::string_view text, Url& out);

// Собирает адрес обратно из разобранного.
std::string buildUrl(const Url& url);

// Кодирование: unreserved-символы (A-Z a-z 0-9 - . _ ~) не трогаются,
// остальные идут как %XX в верхнем регистре.
std::string percentEncode(std::string_view text);
// То же, но для пути: сохраняются ещё '/', ':', '@' и подразделители.
std::string percentEncodePath(std::string_view text);
std::string percentDecode(std::string_view text);

// Значение параметра запроса: пробел — «+», остальное как в percentEncode.
std::string encodeFormValue(std::string_view text);
std::string decodeFormValue(std::string_view text);

struct QueryParam {
    std::string name;
    std::string value;
};

// Склейка query: name=value&name2=value2, имена и значения кодируются.
std::string buildQuery(const std::vector<QueryParam>& params);
// Разбор query: «a=1&b=2»; параметр без «=» — имя с пустым значением.
bool parseQuery(std::string_view query, std::vector<QueryParam>& out);
// Значение первого параметра с таким именем. Пустая строка, если его нет.
std::string queryValue(const std::vector<QueryParam>& params, std::string_view name);

// Хост для заголовка Host: порт по умолчанию не пишется.
std::string hostForHeader(const Url& url);

// Разрешение адреса из заголовка Location относительно текущего.
std::string resolveRedirect(const std::string& base, const std::string& location);

}  // namespace net
}  // namespace slmm
