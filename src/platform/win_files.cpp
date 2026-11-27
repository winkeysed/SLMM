#include "platform/win_files.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace slmm {

std::string wideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr,
                        nullptr);
    return result;
}

std::wstring utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

namespace {

// Windows принимает оба разделителя, поэтому «music/a.mp3» и «music\a.mp3» —
// один и тот же файл. Сравнение идёт по одной форме, иначе очередь считала бы
// такой путь новым и добавляла трек второй раз.
std::wstring withWindowsSeparators(std::wstring text) {
    for (wchar_t& symbol : text) {
        if (symbol == L'/') symbol = L'\\';
    }
    return text;
}

}  // namespace

bool samePath(const std::string& left, const std::string& right) {
    if (left.empty() || right.empty()) return false;
    const std::wstring a = withWindowsSeparators(utf8ToWide(left));
    const std::wstring b = withWindowsSeparators(utf8ToWide(right));
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::vector<std::string> commandLineArguments() {
    std::vector<std::string> result;
    int count = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (argv == nullptr) return result;
    for (int index = 1; index < count; ++index) result.push_back(wideToUtf8(argv[index]));
    LocalFree(argv);
    return result;
}

std::filesystem::path appDataDirectory() {
    const DWORD needed = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
    if (needed == 0) return {};
    std::wstring buffer(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(L"APPDATA", buffer.data(), needed);
    if (written == 0 || written >= needed) return {};
    buffer.resize(written);
    return std::filesystem::path(buffer) / L"SlMM";
}

std::wstring toExtendedPath(const std::filesystem::path& path) {
    std::error_code code;
    const std::filesystem::path absolute = std::filesystem::absolute(path, code);
    std::wstring text = (code ? path : absolute).wstring();
    if (text.size() < 240) return text;
    if (text.rfind(L"\\\\?\\", 0) == 0) return text;
    if (text.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + text.substr(2);
    return L"\\\\?\\" + text;
}

std::wstring toShortPath(const std::filesystem::path& path, bool* ok) {
    std::error_code code;
    const std::wstring full = std::filesystem::absolute(path, code).wstring();
    const DWORD needed = GetShortPathNameW(full.c_str(), nullptr, 0);
    if (needed == 0) {
        if (ok) *ok = false;
        return {};
    }
    std::wstring result(needed, L'\0');
    const DWORD written = GetShortPathNameW(full.c_str(), result.data(), needed);
    if (written == 0 || written >= needed) {
        if (ok) *ok = false;
        return {};
    }
    result.resize(written);
    if (ok) *ok = true;
    return result;
}

bool fileExists(const std::filesystem::path& path) {
    return GetFileAttributesW(toExtendedPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool readFile(const std::filesystem::path& path, std::string& out, std::string* error) {
    out.clear();
    const HANDLE file = CreateFileW(toExtendedPath(path).c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = "не открывается, код " + std::to_string(GetLastError());
        return false;
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        if (error) *error = "размер файла недоступен";
        return false;
    }
    if (size.QuadPart < 0 || size.QuadPart > (64LL << 20)) {
        CloseHandle(file);
        if (error) *error = "недопустимый размер файла";
        return false;
    }

    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t total = 0;
    while (total < out.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - total, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(file, out.data() + total, chunk, &read, nullptr)) {
            CloseHandle(file);
            out.clear();
            if (error) *error = "ошибка чтения, код " + std::to_string(GetLastError());
            return false;
        }
        if (read == 0) break;
        total += read;
    }
    CloseHandle(file);
    out.resize(total);
    return true;
}

bool removeTree(const std::filesystem::path& path) {
    const std::wstring mask = toExtendedPath(path) + L"\\*";
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW(mask.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::filesystem::path child = path / name;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                removeTree(child);
            } else {
                DeleteFileW(toExtendedPath(child).c_str());
            }
        } while (FindNextFileW(find, &data) != FALSE);
        FindClose(find);
    }
    return RemoveDirectoryW(toExtendedPath(path).c_str()) != 0;
}

bool writeFileAtomic(const std::filesystem::path& path, std::string_view data, std::string* error) {
    const std::wstring target = toExtendedPath(path);
    const std::wstring temporary = target + L".tmp";

    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = "временный файл не создаётся, код " + std::to_string(GetLastError());
        return false;
    }

    std::size_t total = 0;
    while (total < data.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - total, 1u << 20));
        DWORD written = 0;
        if (WriteFile(file, data.data() + total, chunk, &written, nullptr) == FALSE || written == 0) {
            CloseHandle(file);
            DeleteFileW(temporary.c_str());
            if (error) *error = "ошибка записи, код " + std::to_string(GetLastError());
            return false;
        }
        total += written;
    }
    const BOOL flushed = FlushFileBuffers(file);
    CloseHandle(file);
    if (flushed == FALSE) {
        DeleteFileW(temporary.c_str());
        if (error) *error = "не удалось сбросить данные на диск";
        return false;
    }

    // Подмена имени: читатель видит либо старый файл целиком, либо новый целиком.
    if (MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ==
        FALSE) {
        const DWORD code = GetLastError();
        DeleteFileW(temporary.c_str());
        if (error) *error = "переименование не удалось, код " + std::to_string(code);
        return false;
    }
    return true;
}

bool ensureDirectory(const std::filesystem::path& path) {
    if (path.empty()) return false;
    std::error_code createError;
    std::filesystem::create_directories(path, createError);
    if (!createError) return true;
    std::error_code checkError;
    return std::filesystem::is_directory(path, checkError);
}

}  // namespace slmm
