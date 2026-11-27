#pragma once

// Минимальный JSON для файла настроек: дерево значений, разбор с проверкой
// синтаксиса и запись с отступами. Полная поддержка спецификации не нужна.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace slmm {

// ---------------------------------------------------------------------------
// JSON: файл настроек
// ---------------------------------------------------------------------------

// Дерево значений ровно настолько, насколько нужно настройкам: объект, массив,
// строка, число, булево значение и null. Полная поддержка JSON здесь не требуется,
// но разбор идёт с проверкой синтаксиса, чтобы битый файл не читался «как получится».
enum class JsonType { Null, Bool, Number, String, Array, Object };

struct JsonValue {
    JsonType type = JsonType::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<JsonValue> items;
    std::vector<std::pair<std::string, JsonValue>> members;

    static JsonValue makeObject() {
        JsonValue value;
        value.type = JsonType::Object;
        return value;
    }

    static JsonValue makeArray() {
        JsonValue value;
        value.type = JsonType::Array;
        return value;
    }

    static JsonValue makeString(std::string value) {
        JsonValue result;
        result.type = JsonType::String;
        result.text = std::move(value);
        return result;
    }

    static JsonValue makeNumber(double value) {
        JsonValue result;
        result.type = JsonType::Number;
        result.number = value;
        return result;
    }

    static JsonValue makeBool(bool value) {
        JsonValue result;
        result.type = JsonType::Bool;
        result.boolean = value;
        return result;
    }

    // Поле объекта: создаётся при отсутствии, поэтому вызовы можно сцеплять.
    JsonValue& set(std::string key, JsonValue value) {
        type = JsonType::Object;
        for (auto& member : members) {
            if (member.first == key) {
                member.second = std::move(value);
                return member.second;
            }
        }
        members.emplace_back(std::move(key), std::move(value));
        return members.back().second;
    }

    const JsonValue* find(std::string_view key) const {
        if (type != JsonType::Object) return nullptr;
        for (const auto& member : members) {
            if (member.first == key) return &member.second;
        }
        return nullptr;
    }
};

namespace detail {

inline void appendUtf8(std::string& out, char32_t code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

// Разбор с рекурсией по вложенности, но с жёстким пределом глубины: файл настроек
// не бывает глубже нескольких уровней, а испорченный не должен ронять стек.
class JsonParser {
public:
    explicit JsonParser(std::string_view text) : text_(text) {}

    bool parse(JsonValue& value, std::string& error) {
        skipSpace();
        if (!parseValue(value, 0)) {
            error = error_.empty() ? "некорректный JSON" : error_;
            return false;
        }
        skipSpace();
        if (position_ != text_.size()) {
            error = "лишние данные после JSON";
            return false;
        }
        return true;
    }

private:
    bool fail(std::string message) {
        if (error_.empty()) error_ = std::move(message);
        return false;
    }

    static bool isDigitChar(char c) { return c >= '0' && c <= '9'; }

    void skipSpace() {
        while (position_ < text_.size()) {
            const char c = text_[position_];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
            ++position_;
        }
    }

    bool parseLiteral(std::string_view literal) {
        if (text_.compare(position_, literal.size(), literal) != 0) return fail("ожидалось значение");
        position_ += literal.size();
        return true;
    }

    bool parseValue(JsonValue& value, int depth) {
        if (depth > 32) return fail("слишком глубокая вложенность JSON");
        skipSpace();
        if (position_ >= text_.size()) return fail("неожиданный конец JSON");
        switch (text_[position_]) {
            case '{': return parseObject(value, depth);
            case '[': return parseArray(value, depth);
            case '"':
                value.type = JsonType::String;
                return parseString(value.text);
            case 't':
                if (!parseLiteral("true")) return false;
                value = JsonValue::makeBool(true);
                return true;
            case 'f':
                if (!parseLiteral("false")) return false;
                value = JsonValue::makeBool(false);
                return true;
            case 'n':
                if (!parseLiteral("null")) return false;
                value = JsonValue();
                return true;
            default: return parseNumber(value);
        }
    }

    bool parseObject(JsonValue& value, int depth) {
        value = JsonValue::makeObject();
        ++position_;  // '{'
        skipSpace();
        if (position_ < text_.size() && text_[position_] == '}') {
            ++position_;
            return true;
        }
        while (true) {
            skipSpace();
            if (position_ >= text_.size() || text_[position_] != '"') return fail("ожидалось имя поля");
            std::string key;
            if (!parseString(key)) return false;
            skipSpace();
            if (position_ >= text_.size() || text_[position_] != ':') return fail("после имени поля нужно ':'");
            ++position_;
            JsonValue member;
            if (!parseValue(member, depth + 1)) return false;
            value.set(std::move(key), std::move(member));
            skipSpace();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (position_ < text_.size() && text_[position_] == '}') {
                ++position_;
                return true;
            }
            return fail("ожидалось ',' или '}'");
        }
    }

    bool parseArray(JsonValue& value, int depth) {
        value = JsonValue::makeArray();
        ++position_;  // '['
        skipSpace();
        if (position_ < text_.size() && text_[position_] == ']') {
            ++position_;
            return true;
        }
        while (true) {
            JsonValue item;
            if (!parseValue(item, depth + 1)) return false;
            value.items.push_back(std::move(item));
            skipSpace();
            if (position_ < text_.size() && text_[position_] == ',') {
                ++position_;
                continue;
            }
            if (position_ < text_.size() && text_[position_] == ']') {
                ++position_;
                return true;
            }
            return fail("ожидалось ',' или ']'");
        }
    }

    bool parseString(std::string& out) {
        if (position_ >= text_.size() || text_[position_] != '"') return fail("ожидалась строка");
        ++position_;
        out.clear();
        while (position_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[position_]);
            if (c == '"') {
                ++position_;
                return true;
            }
            if (c == '\\') {
                ++position_;
                if (position_ >= text_.size()) return fail("обрыв экранирования");
                const char escape = text_[position_++];
                switch (escape) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u':
                        if (!parseUnicodeEscape(out)) return false;
                        break;
                    default: return fail("неизвестное экранирование");
                }
                continue;
            }
            if (c < 0x20) return fail("управляющий символ внутри строки");
            out.push_back(static_cast<char>(c));
            ++position_;
        }
        return fail("незакрытая строка");
    }

    bool parseHex4(char32_t& code) {
        if (position_ + 4 > text_.size()) return fail("обрыв \\u");
        code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[position_++];
            int digit = 0;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return fail("неверная цифра в \\u");
            code = code * 16 + static_cast<char32_t>(digit);
        }
        return true;
    }

    bool parseUnicodeEscape(std::string& out) {
        char32_t code = 0;
        if (!parseHex4(code)) return false;
        if (code >= 0xD800 && code <= 0xDBFF) {
            // Суррогатная пара: младшая половина идёт сразу за старшей.
            if (position_ + 2 > text_.size() || text_[position_] != '\\' || text_[position_ + 1] != 'u') {
                code = 0xFFFD;
            } else {
                position_ += 2;
                char32_t low = 0;
                if (!parseHex4(low)) return false;
                code = (low >= 0xDC00 && low <= 0xDFFF) ? 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00)
                                                         : 0xFFFD;
            }
        } else if (code >= 0xDC00 && code <= 0xDFFF) {
            code = 0xFFFD;  // одиночная младшая половина
        }
        appendUtf8(out, code);
        return true;
    }

    bool parseNumber(JsonValue& value) {
        const std::size_t start = position_;
        if (position_ < text_.size() && text_[position_] == '-') ++position_;
        std::size_t digits = 0;
        while (position_ < text_.size() && isDigitChar(text_[position_])) {
            ++position_;
            ++digits;
        }
        if (digits == 0) return fail("ожидалось число");
        if (position_ < text_.size() && text_[position_] == '.') {
            ++position_;
            std::size_t fraction = 0;
            while (position_ < text_.size() && isDigitChar(text_[position_])) {
                ++position_;
                ++fraction;
            }
            if (fraction == 0) return fail("ожидалась дробная часть");
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) ++position_;
            std::size_t exponent = 0;
            while (position_ < text_.size() && isDigitChar(text_[position_])) {
                ++position_;
                ++exponent;
            }
            if (exponent == 0) return fail("ожидался порядок числа");
        }
        const std::string number(text_.substr(start, position_ - start));
        value.type = JsonType::Number;
        value.number = std::strtod(number.c_str(), nullptr);
        return true;
    }

    std::string_view text_;
    std::size_t position_ = 0;
    std::string error_;
};

inline std::string formatJsonNumber(double value) {
    if (std::isfinite(value) && value == std::floor(value) && std::fabs(value) < 9.0e15) {
        return std::to_string(static_cast<long long>(value));
    }
    char buffer[32]{};
    std::snprintf(buffer, sizeof buffer, "%.17g", value);
    return buffer;
}

inline void writeJsonString(std::string& out, std::string_view text) {
    out.push_back('"');
    for (const char raw : text) {
        const unsigned char c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[8]{};
                    std::snprintf(buffer, sizeof buffer, "\\u%04X", static_cast<unsigned>(c));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

inline void writeJsonValue(std::string& out, const JsonValue& value, int indent, int level) {
    const std::string pad(static_cast<std::size_t>(indent) * static_cast<std::size_t>(level), ' ');
    const std::string padInner(static_cast<std::size_t>(indent) * static_cast<std::size_t>(level + 1), ' ');

    switch (value.type) {
        case JsonType::Null:
            out += "null";
            return;
        case JsonType::Bool:
            out += value.boolean ? "true" : "false";
            return;
        case JsonType::Number:
            out += formatJsonNumber(value.number);
            return;
        case JsonType::String:
            writeJsonString(out, value.text);
            return;
        case JsonType::Array:
            if (value.items.empty()) {
                out += "[]";
                return;
            }
            out += "[\n";
            for (std::size_t i = 0; i < value.items.size(); ++i) {
                out += padInner;
                writeJsonValue(out, value.items[i], indent, level + 1);
                if (i + 1 < value.items.size()) out += ',';
                out += '\n';
            }
            out += pad;
            out += ']';
            return;
        case JsonType::Object:
            if (value.members.empty()) {
                out += "{}";
                return;
            }
            out += "{\n";
            for (std::size_t i = 0; i < value.members.size(); ++i) {
                out += padInner;
                writeJsonString(out, value.members[i].first);
                out += ": ";
                writeJsonValue(out, value.members[i].second, indent, level + 1);
                if (i + 1 < value.members.size()) out += ',';
                out += '\n';
            }
            out += pad;
            out += '}';
            return;
    }
}

}  // namespace detail

inline bool parseJson(std::string_view text, JsonValue& value, std::string& error) {
    detail::JsonParser parser(text);
    return parser.parse(value, error);
}

inline std::string writeJson(const JsonValue& value, int indent = 2) {
    std::string out;
    detail::writeJsonValue(out, value, indent, 0);
    out.push_back('\n');
    return out;
}

}  // namespace slmm
