#pragma once

// Журнал с уровнями. Пишет в файл, считает записи по уровням для тестов,
// в консоль намеренно ничего не выводит: интерфейс не должен засоряться.

#include <cstddef>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>

namespace slmm {

// ---------------------------------------------------------------------------
// Журнал
// ---------------------------------------------------------------------------

enum class LogLevel { Info = 0, Warning = 1, Error = 2 };

inline const char* levelName(LogLevel level) {
    switch (level) {
        case LogLevel::Info: return "INFO";
        case LogLevel::Warning: return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "?";
}

// Пишет в файл рядом с программой: сообщения не попадают поверх интерфейса.
class Logger {
public:
    // Файл открывается на дозапись и усекается, если вырос больше 4 МиБ.
    bool open(const std::filesystem::path& path) {
        std::error_code code;
        const auto size = std::filesystem::file_size(path, code);
        const bool tooBig = !code && size > (4u << 20);
        stream_.open(path, tooBig ? (std::ios::out | std::ios::trunc) : (std::ios::out | std::ios::app));
        enabled_ = static_cast<bool>(stream_);
        if (tooBig && enabled_) write(LogLevel::Info, "log rotated");
        return enabled_;
    }

    bool enabled() const { return enabled_; }

    void info(std::string_view message) { write(LogLevel::Info, message); }
    void warning(std::string_view message) { write(LogLevel::Warning, message); }
    void error(std::string_view message) { write(LogLevel::Error, message); }

    // Счётчики нужны тестам: фильтрация уровней проверяется без разбора файла.
    std::size_t count(LogLevel level) const { return counts_[static_cast<std::size_t>(level)]; }

private:
    static std::string timestamp() {
        const std::time_t raw = std::time(nullptr);
        std::tm parts{};
#ifdef _WIN32
        localtime_s(&parts, &raw);
#else
        localtime_r(&raw, &parts);
#endif
        char buffer[32]{};
        std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M:%S", &parts);
        return buffer;
    }

    void write(LogLevel level, std::string_view message) {
        ++counts_[static_cast<std::size_t>(level)];
        if (!enabled_) return;
        stream_ << '[' << timestamp() << "] [" << levelName(level) << "] " << message << '\n';
        stream_.flush();
    }

    std::ofstream stream_;
    bool enabled_ = false;
    std::size_t counts_[3]{};
};

}  // namespace slmm
