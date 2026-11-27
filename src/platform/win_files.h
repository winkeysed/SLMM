#pragma once

// Win32-обёртки над файлами и окружением: UTF-8, длинные пути, атомарная запись,
// аргументы командной строки, папка настроек в профиле пользователя.
// Логики плеера здесь нет, поэтому слой тестируется отдельно от аудио и интерфейса.

#include <windows.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace slmm {

std::string wideToUtf8(const std::wstring& value);
std::wstring utf8ToWide(const std::string& value);

// Одинаковые ли это пути: Windows не различает регистр и принимает оба
// разделителя, поэтому сравнение идёт по одной форме через CompareStringOrdinal,
// а не через побайтовое равенство строк.
bool samePath(const std::string& left, const std::string& right);

// Аргументы командной строки в UTF-8 без имени программы. Без этого кириллица
// в argv приходила бы в ANSI-кодировке системы, а не в UTF-8.
std::vector<std::string> commandLineArguments();

// %APPDATA%\SlMM. Пустая строка, если переменная окружения недоступна.
std::filesystem::path appDataDirectory();

// Короткие имена не меняются, длинные получают префикс \\?\ (и \\?\UNC\ для сетевых).
std::wstring toExtendedPath(const std::filesystem::path& path);
// 8.3-имя как запасной вариант для MCI, если длинный путь не принят.
std::wstring toShortPath(const std::filesystem::path& path, bool* ok = nullptr);

bool fileExists(const std::filesystem::path& path);
bool readFile(const std::filesystem::path& path, std::string& out, std::string* error = nullptr);
// Рекурсивное удаление через Win32: std::filesystem::remove_all зависает на путях с \\?\.
bool removeTree(const std::filesystem::path& path);

// Запись через временный файл и MoveFileEx: сбой не оставляет полупустой файл.
bool writeFileAtomic(const std::filesystem::path& path, std::string_view data, std::string* error = nullptr);
bool ensureDirectory(const std::filesystem::path& path);

}  // namespace slmm
