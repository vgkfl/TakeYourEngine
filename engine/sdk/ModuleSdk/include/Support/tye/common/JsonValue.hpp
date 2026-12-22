#pragma once

#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonString.hpp>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace tye::json {

class Json final {
public:
    using Object = std::map<std::string, Json, std::less<>>;
    using Array = std::vector<Json>;
    struct Number final {
        double Value = 0;
        std::string Text;
    };
    using Storage =
        std::variant<std::nullptr_t, bool, Number, std::string, Array, Object>;

    explicit Json(Storage value) : Value(std::move(value)) {}

    const Object* AsObject() const noexcept { return std::get_if<Object>(&Value); }
    Object* AsObject() noexcept { return std::get_if<Object>(&Value); }
    const Array* AsArray() const noexcept { return std::get_if<Array>(&Value); }
    Array* AsArray() noexcept { return std::get_if<Array>(&Value); }
    const std::string* AsString() const noexcept {
        return std::get_if<std::string>(&Value);
    }
    const double* AsNumber() const noexcept {
        const auto* number = std::get_if<Number>(&Value);
        return number == nullptr ? nullptr : &number->Value;
    }
    const Number* AsJsonNumber() const noexcept { return std::get_if<Number>(&Value); }
    const bool* AsBool() const noexcept { return std::get_if<bool>(&Value); }
    const Storage& Raw() const noexcept { return Value; }

private:
    Storage Value;
};

inline void AppendJsonString(std::string& output, std::string_view value) {
    output.push_back('"');
    for (const unsigned char character : value) {
        switch (character) {
            case '"': output += "\\\""; break;
            case '\\': output += "\\\\"; break;
            case '\b': output += "\\b"; break;
            case '\f': output += "\\f"; break;
            case '\n': output += "\\n"; break;
            case '\r': output += "\\r"; break;
            case '\t': output += "\\t"; break;
            default:
                if (character < 0x20u) {
                    constexpr char hex[] = "0123456789abcdef";
                    output += "\\u00";
                    output.push_back(hex[character >> 4]);
                    output.push_back(hex[character & 15]);
                } else {
                    output.push_back(static_cast<char>(character));
                }
        }
    }
    output.push_back('"');
}

inline void AppendJson(std::string& output, const Json& value) {
    if (std::holds_alternative<std::nullptr_t>(value.Raw())) {
        output += "null";
    } else if (const auto* boolean = value.AsBool()) {
        output += *boolean ? "true" : "false";
    } else if (const auto* number = value.AsJsonNumber()) {
        output += number->Text;
    } else if (const auto* string = value.AsString()) {
        AppendJsonString(output, *string);
    } else if (const auto* array = value.AsArray()) {
        output.push_back('[');
        for (std::size_t index = 0; index < array->size(); ++index) {
            if (index != 0) output.push_back(',');
            AppendJson(output, (*array)[index]);
        }
        output.push_back(']');
    } else if (const auto* object = value.AsObject()) {
        output.push_back('{');
        bool first = true;
        for (const auto& [key, child] : *object) {
            if (!first) output.push_back(',');
            first = false;
            AppendJsonString(output, key);
            output.push_back(':');
            AppendJson(output, child);
        }
        output.push_back('}');
    }
}

class Parser final {
public:
    explicit Parser(std::string_view source) : _source(source) {}

    bool Parse(Json& output, std::string& error) {
        const auto bounds = CheckJsonInputLimits(_source, "JSON");
        if (!bounds) { error = bounds.GetError().Message(); return false; }
        Skip();
        if (!Value(output, error)) return false;
        Skip();
        if (_position != _source.size()) {
            error = "Unexpected characters after the JSON value.";
            return false;
        }
        return true;
    }

private:
    bool Value(Json& output, std::string& error) {
        Skip();
        if (_position >= _source.size()) return Fail(error, "Unexpected end of JSON.");
        if (_source[_position] == '{') return Object(output, error);
        if (_source[_position] == '[') return Array(output, error);
        if (_source[_position] == '"') {
            std::string value;
            if (!String(value, error)) return false;
            output = Json(std::move(value));
            return true;
        }
        if (Literal("true")) { output = Json(true); return true; }
        if (Literal("false")) { output = Json(false); return true; }
        if (Literal("null")) { output = Json(nullptr); return true; }
        return Number(output, error);
    }

    bool Object(Json& output, std::string& error) {
        ++_position;
        Json::Object object;
        Skip();
        if (Take('}')) { output = Json(std::move(object)); return true; }
        while (true) {
            std::string key;
            if (!String(key, error)) return false;
            Skip();
            if (!Take(':')) return Fail(error, "Expected ':' after an object key.");
            Json value(nullptr);
            if (!Value(value, error)) return false;
            if (!object.emplace(std::move(key), std::move(value)).second) {
                return Fail(error, "A JSON object contains a duplicate key.");
            }
            Skip();
            if (Take('}')) break;
            if (!Take(',')) return Fail(error, "Expected ',' or '}' in an object.");
            Skip();
        }
        output = Json(std::move(object));
        return true;
    }

    bool Array(Json& output, std::string& error) {
        ++_position;
        Json::Array array;
        Skip();
        if (Take(']')) { output = Json(std::move(array)); return true; }
        while (true) {
            Json value(nullptr);
            if (!Value(value, error)) return false;
            array.push_back(std::move(value));
            Skip();
            if (Take(']')) break;
            if (!Take(',')) return Fail(error, "Expected ',' or ']' in an array.");
        }
        output = Json(std::move(array));
        return true;
    }

    bool String(std::string& output, std::string& error) {
        Skip();
        return tye::DecodeJsonString(_source, _position, output) ||
            Fail(error, "Invalid JSON string or Unicode escape.");
    }

    bool Number(Json& output, std::string& error) {
        const auto begin = _position;
        if (_position < _source.size() && _source[_position] == '-') ++_position;
        if (_position >= _source.size()) return Fail(error, "Invalid JSON number.");
        if (_source[_position] == '0') {
            ++_position;
        } else {
            if (_source[_position] < '1' || _source[_position] > '9')
                return Fail(error, "Unknown JSON token.");
            while (_position < _source.size() &&
                   std::isdigit(static_cast<unsigned char>(_source[_position])) != 0)
                ++_position;
        }
        if (_position < _source.size() && _source[_position] == '.') {
            ++_position;
            const auto digits = _position;
            while (_position < _source.size() &&
                   std::isdigit(static_cast<unsigned char>(_source[_position])) != 0)
                ++_position;
            if (_position == digits) return Fail(error, "Invalid JSON fraction.");
        }
        if (_position < _source.size() &&
            (_source[_position] == 'e' || _source[_position] == 'E')) {
            ++_position;
            if (_position < _source.size() &&
                (_source[_position] == '+' || _source[_position] == '-')) ++_position;
            const auto digits = _position;
            while (_position < _source.size() &&
                   std::isdigit(static_cast<unsigned char>(_source[_position])) != 0)
                ++_position;
            if (_position == digits) return Fail(error, "Invalid JSON exponent.");
        }
        try {
            double number=0;
            const auto parsed=std::from_chars(_source.data()+begin,_source.data()+_position,number);
            if (parsed.ec!=std::errc{} || parsed.ptr!=_source.data()+_position || !std::isfinite(number))
                return Fail(error, "Invalid JSON number.");
            output = Json(Json::Number{number,
                std::string(_source.substr(begin, _position - begin))});
            return true;
        } catch (...) {
            return Fail(error, "Invalid JSON number.");
        }
    }

    bool Take(char value) noexcept {
        if (_position >= _source.size() || _source[_position] != value) return false;
        ++_position;
        return true;
    }
    bool Literal(std::string_view value) noexcept {
        if (_source.substr(_position, value.size()) != value) return false;
        _position += value.size();
        return true;
    }
    void Skip() noexcept {
        while (_position < _source.size() &&
               (_source[_position]==' ' || _source[_position]=='\t' ||
                _source[_position]=='\n' || _source[_position]=='\r')) {
            ++_position;
        }
    }
    static bool Fail(std::string& error, std::string message) {
        error = std::move(message);
        return false;
    }

    std::string_view _source;
    std::size_t _position = 0;
};

inline const Json* Find(const Json::Object& object, std::string_view key) {
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &found->second;
}

inline bool Only(const Json::Object& object, std::initializer_list<std::string_view> keys) {
    for (const auto& [key, value] : object) {
        static_cast<void>(value);
        bool known = false;
        for (const auto allowed : keys) known = known || key == allowed;
        if (!known) return false;
    }
    return true;
}

inline bool RequiredString(
    const Json::Object& object,
    std::string_view key,
    std::string& output) {
    const auto* value = Find(object, key);
    const auto* string = value == nullptr ? nullptr : value->AsString();
    if (string == nullptr || string->empty()) return false;
    output = *string;
    return true;
}

inline bool OptionalString(
    const Json::Object& object,
    std::string_view key,
    std::string& output) {
    const auto* value = Find(object, key);
    if (value == nullptr) return true;
    const auto* string = value->AsString();
    if (string == nullptr) return false;
    output = *string;
    return true;
}

inline bool Schema(const Json::Object& object, double expected) {
    const auto* value = Find(object, "schemaVersion");
    const auto* number = value == nullptr ? nullptr : value->AsNumber();
    return number != nullptr && *number == expected;
}

inline bool LoadObject(
    const std::filesystem::path& path,
    Json::Object& output,
    std::string& error,
    std::string& errorCode) {
    auto content = tye::ReadJsonInput(path);
    if (!content) {
        errorCode = content.GetError().Code();
        error = content.GetError().Message();
        return false;
    }
    Json root(nullptr);
    if (!Parser(content.Value()).Parse(root, error)) return false;
    const auto* object = root.AsObject();
    if (object == nullptr) { error = "A JSON root must be an object."; return false; }
    output = *object;
    return true;
}


} // namespace tye::json
