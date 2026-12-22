#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleManifestIdentity.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>
#include <ModuleManager/include/coreOnly/tye/module/AsyncCapabilityPolicy.hpp>

namespace tye::service {
namespace {

class JsonValue final {
public:
    // The bounded input outlives this AST; retain the exact numeric lexeme.
    struct Number { std::string_view Text; };
    using Object = std::map<std::string, JsonValue, std::less<>>;
    using Array = std::vector<JsonValue>;
    using Storage = std::variant<
        std::nullptr_t,
        bool,
        Number,
        std::string,
        Array,
        Object>;

    explicit JsonValue(Storage storage) : _storage(std::move(storage)) {}

    [[nodiscard]] const Object* AsObject() const noexcept {
        return std::get_if<Object>(&_storage);
    }
    [[nodiscard]] const Array* AsArray() const noexcept {
        return std::get_if<Array>(&_storage);
    }
    [[nodiscard]] const std::string* AsString() const noexcept {
        return std::get_if<std::string>(&_storage);
    }
    [[nodiscard]] const Number* AsNumber() const noexcept {
        return std::get_if<Number>(&_storage);
    }
    [[nodiscard]] const bool* AsBool() const noexcept {
        return std::get_if<bool>(&_storage);
    }
    [[nodiscard]] bool IsNull() const noexcept {
        return std::holds_alternative<std::nullptr_t>(_storage);
    }

private:
    Storage _storage;
};

class JsonParser final {
public:
    explicit JsonParser(std::string_view source) : _source(source) {}

    Result<JsonValue> Parse() {
        SkipWhitespace();
        auto value = ParseValue();
        if (!value) {
            return value;
        }
        SkipWhitespace();
        if (_position != _source.size()) {
            return Failure("Unexpected characters after the JSON value.");
        }
        return value;
    }

private:
    static bool IsDigit(char value) noexcept {
        return value >= '0' && value <= '9';
    }

    Result<JsonValue> ParseValue() {
        SkipWhitespace();
        if (_position >= _source.size()) {
            return Failure("Unexpected end of JSON input.");
        }
        const auto character = _source[_position];
        if (character == '{') {
            return ParseObject();
        }
        if (character == '[') {
            return ParseArray();
        }
        if (character == '"') {
            auto stringResult = ParseString();
            if (!stringResult) {
                return Result<JsonValue>::Failure(stringResult.GetError());
            }
            return Result<JsonValue>::Success(
                JsonValue(std::move(stringResult).Value()));
        }
        if (character == 't' && ConsumeLiteral("true")) {
            return Result<JsonValue>::Success(JsonValue(true));
        }
        if (character == 'f' && ConsumeLiteral("false")) {
            return Result<JsonValue>::Success(JsonValue(false));
        }
        if (character == 'n' && ConsumeLiteral("null")) {
            return Result<JsonValue>::Success(JsonValue(nullptr));
        }
        if (character == '-' || IsDigit(character)) {
            return ParseNumber();
        }
        return Failure("Unknown JSON token.");
    }

    Result<JsonValue> ParseObject() {
        ++_position;
        JsonValue::Object object;
        SkipWhitespace();
        if (Consume('}')) {
            return Result<JsonValue>::Success(JsonValue(std::move(object)));
        }
        while (true) {
            SkipWhitespace();
            if (_position >= _source.size() || _source[_position] != '"') {
                return Failure("A JSON object key must be a string.");
            }
            auto keyResult = ParseString();
            if (!keyResult) {
                return Result<JsonValue>::Failure(keyResult.GetError());
            }
            SkipWhitespace();
            if (!Consume(':')) {
                return Failure("A JSON object key must be followed by ':'.");
            }
            auto valueResult = ParseValue();
            if (!valueResult) {
                return valueResult;
            }
            auto key = std::move(keyResult).Value();
            if (!object.emplace(key, std::move(valueResult).Value()).second) {
                return Failure("A JSON object contains a duplicate key.");
            }
            SkipWhitespace();
            if (Consume('}')) {
                break;
            }
            if (!Consume(',')) {
                return Failure("A JSON object member must be followed by ',' or '}'.");
            }
        }
        return Result<JsonValue>::Success(JsonValue(std::move(object)));
    }

    Result<JsonValue> ParseArray() {
        ++_position;
        JsonValue::Array array;
        SkipWhitespace();
        if (Consume(']')) {
            return Result<JsonValue>::Success(JsonValue(std::move(array)));
        }
        while (true) {
            auto valueResult = ParseValue();
            if (!valueResult) {
                return valueResult;
            }
            array.push_back(std::move(valueResult).Value());
            SkipWhitespace();
            if (Consume(']')) {
                break;
            }
            if (!Consume(',')) {
                return Failure("A JSON array value must be followed by ',' or ']'.");
            }
        }
        return Result<JsonValue>::Success(JsonValue(std::move(array)));
    }

    Result<std::uint32_t> ParseUnicodeCodeUnit() {
        if (_position + 4 > _source.size()) {
            return Result<std::uint32_t>::Failure(
                "module_manifest.json_parse_failed",
                "A JSON Unicode escape is incomplete.");
        }
        std::uint32_t unit = 0;
        for (std::size_t index = 0; index < 4; ++index) {
            const char digit = _source[_position++];
            unit <<= 4u;
            if (digit >= '0' && digit <= '9') {
                unit |= static_cast<std::uint32_t>(digit - '0');
            } else if (digit >= 'a' && digit <= 'f') {
                unit |= static_cast<std::uint32_t>(digit - 'a' + 10);
            } else if (digit >= 'A' && digit <= 'F') {
                unit |= static_cast<std::uint32_t>(digit - 'A' + 10);
            } else {
                return Result<std::uint32_t>::Failure(
                    "module_manifest.json_parse_failed",
                    "A JSON Unicode escape contains a non-hex digit.");
            }
        }
        return Result<std::uint32_t>::Success(unit);
    }

    Result<std::string> ParseString() {
        if (!Consume('"')) {
            return Result<std::string>::Failure(
                "module_manifest.json_parse_failed",
                "Expected a JSON string at byte " +
                    std::to_string(_position) + ".");
        }
        std::string result;
        while (_position < _source.size()) {
            const char character = _source[_position++];
            if (character == '"') {
                return Result<std::string>::Success(std::move(result));
            }
            if (static_cast<unsigned char>(character) < 0x20u) {
                return Result<std::string>::Failure(
                    "module_manifest.json_parse_failed",
                    "A JSON string contains an unescaped control character at byte " +
                        std::to_string(_position - 1) + ".");
            }
            if (character != '\\') {
                result.push_back(character);
                continue;
            }
            if (_position >= _source.size()) {
                return Result<std::string>::Failure(
                    "module_manifest.json_parse_failed",
                    "A JSON escape sequence is incomplete.");
            }
            const char escaped = _source[_position++];
            switch (escaped) {
                case '"':
                case '\\':
                case '/':
                    result.push_back(escaped);
                    break;
                case 'b': result.push_back('\b'); break;
                case 'f': result.push_back('\f'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                case 'u': {
                    auto unit = ParseUnicodeCodeUnit();
                    if (!unit) {
                        return Result<std::string>::Failure(unit.GetError());
                    }
                    auto codePoint = unit.Value();
                    if (codePoint >= 0xD800u && codePoint <= 0xDBFFu) {
                        if (_position + 6 > _source.size() ||
                            _source[_position] != '\\' || _source[_position + 1] != 'u') {
                            return Result<std::string>::Failure(
                                "module_manifest.json_parse_failed",
                                "A JSON high surrogate requires a low surrogate escape.");
                        }
                        _position += 2;
                        auto low = ParseUnicodeCodeUnit();
                        if (!low) {
                            return Result<std::string>::Failure(low.GetError());
                        }
                        if (low.Value() < 0xDC00u || low.Value() > 0xDFFFu) {
                            return Result<std::string>::Failure(
                                "module_manifest.json_parse_failed",
                                "A JSON high surrogate requires a low surrogate escape.");
                        }
                        codePoint = 0x10000u + ((codePoint - 0xD800u) << 10u) +
                            (low.Value() - 0xDC00u);
                    } else if (codePoint >= 0xDC00u && codePoint <= 0xDFFFu) {
                        return Result<std::string>::Failure(
                            "module_manifest.json_parse_failed",
                            "A JSON low surrogate has no high surrogate.");
                    }
                    AppendUtf8(result, codePoint);
                    break;
                }
                default:
                    return Result<std::string>::Failure(
                        "module_manifest.json_parse_failed",
                        "A JSON string contains an unknown escape sequence.");
            }
        }
        return Result<std::string>::Failure(
            "module_manifest.json_parse_failed",
            "A JSON string is not terminated.");
    }

    Result<JsonValue> ParseNumber() {
        const auto begin = _position;
        if (Consume('-') && _position >= _source.size()) {
            return Failure("A JSON number is incomplete.");
        }
        if (Consume('0')) {
            // Leading zero is complete unless a fraction/exponent follows.
        } else {
            if (_position >= _source.size() ||
                !IsDigit(_source[_position])) {
                return Failure("A JSON number requires an integer part.");
            }
            while (_position < _source.size() &&
                   IsDigit(_source[_position])) {
                ++_position;
            }
        }
        if (Consume('.')) {
            if (_position >= _source.size() ||
                !IsDigit(_source[_position])) {
                return Failure("A JSON fraction requires at least one digit.");
            }
            while (_position < _source.size() &&
                   IsDigit(_source[_position])) {
                ++_position;
            }
        }
        if (_position < _source.size() &&
            (_source[_position] == 'e' || _source[_position] == 'E')) {
            ++_position;
            if (_position < _source.size() &&
                (_source[_position] == '+' || _source[_position] == '-')) {
                ++_position;
            }
            if (_position >= _source.size() ||
                !IsDigit(_source[_position])) {
                return Failure("A JSON exponent requires at least one digit.");
            }
            while (_position < _source.size() &&
                   IsDigit(_source[_position])) {
                ++_position;
            }
        }

        return Result<JsonValue>::Success(JsonValue(JsonValue::Number{
            _source.substr(begin, _position - begin)}));
    }

    void SkipWhitespace() noexcept {
        while (_position < _source.size() &&
               (_source[_position] == ' ' || _source[_position] == '\n' ||
                _source[_position] == '\r' || _source[_position] == '\t')) {
            ++_position;
        }
    }

    bool Consume(char expected) noexcept {
        if (_position < _source.size() && _source[_position] == expected) {
            ++_position;
            return true;
        }
        return false;
    }

    bool ConsumeLiteral(std::string_view literal) noexcept {
        if (_source.substr(_position, literal.size()) == literal) {
            _position += literal.size();
            return true;
        }
        return false;
    }

    Result<JsonValue> Failure(std::string message) const {
        return Result<JsonValue>::Failure(
            "module_manifest.json_parse_failed",
            std::move(message) + " Byte " + std::to_string(_position) + ".");
    }

    static void AppendUtf8(std::string& target, std::uint32_t codePoint) {
        if (codePoint <= 0x7Fu) {
            target.push_back(static_cast<char>(codePoint));
        } else if (codePoint <= 0x7FFu) {
            target.push_back(static_cast<char>(0xC0u | (codePoint >> 6u)));
            target.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else if (codePoint <= 0xFFFFu) {
            target.push_back(static_cast<char>(0xE0u | (codePoint >> 12u)));
            target.push_back(static_cast<char>(
                0x80u | ((codePoint >> 6u) & 0x3Fu)));
            target.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        } else {
            target.push_back(static_cast<char>(0xF0u | (codePoint >> 18u)));
            target.push_back(static_cast<char>(
                0x80u | ((codePoint >> 12u) & 0x3Fu)));
            target.push_back(static_cast<char>(
                0x80u | ((codePoint >> 6u) & 0x3Fu)));
            target.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
    }

    std::string_view _source;
    std::size_t _position = 0;
};

Result<std::string> ReadUtf8File(const std::filesystem::path& path) {
    auto input = ReadJsonInput(path);
    if (!input) return Result<std::string>::Failure(
        input.GetError().Code() == "json.open_failed" ? "module_manifest.open_failed" : input.GetError().Code(),
        input.GetError().Message());
    auto text = std::move(input).Value();
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.erase(0, 3);
    }
    return Result<std::string>::Success(std::move(text));
}

const JsonValue* Find(
    const JsonValue::Object& object,
    std::string_view key) noexcept {
    const auto iterator = object.find(key);
    return iterator == object.end() ? nullptr : &iterator->second;
}

Result<std::string> RequireString(
    const JsonValue::Object& object,
    std::string_view key) {
    const auto* value = Find(object, key);
    if (value == nullptr || value->AsString() == nullptr) {
        return Result<std::string>::Failure(
            "module_manifest.missing_string",
            "Module manifest field '" + std::string(key) +
                "' must be a string.");
    }
    return Result<std::string>::Success(*value->AsString());
}

Result<std::uint32_t> RequireUnsigned(
    const JsonValue::Object& object,
    std::string_view key) {
    const auto* value = Find(object, key);
    if (value == nullptr || value->AsNumber() == nullptr) {
        return Result<std::uint32_t>::Failure(
            "module_manifest.missing_number",
            "Module manifest field '" + std::string(key) +
                "' must be a number.");
    }
    const auto invalid = [&] {
        return Result<std::uint32_t>::Failure(
            "module_manifest.invalid_number",
            "Module manifest field '" + std::string(key) +
                "' must be an unsigned integer.");
    };
    const auto text = value->AsNumber()->Text;
    const bool negative = text.front() == '-';
    const auto begin = negative ? std::size_t{1} : std::size_t{0};
    const auto exponentAt = text.find_first_of("eE");
    const auto mantissaEnd = exponentAt == std::string_view::npos ? text.size() : exponentAt;
    const auto pointAt = text.find('.');
    const auto fractionDigits = pointAt == std::string_view::npos ? std::int64_t{0}
        : static_cast<std::int64_t>(mantissaEnd - pointAt - 1);
    auto significantEnd = mantissaEnd;
    std::int64_t trailingZeros = 0;
    while (significantEnd > begin) {
        const auto digit = text[significantEnd - 1];
        if (digit != '.' && digit != '0') break;
        if (digit == '0') ++trailingZeros;
        --significantEnd;
    }
    if (significantEnd == begin) return Result<std::uint32_t>::Success(0);
    if (negative) return invalid();
    std::int64_t exponent = 0;
    if (exponentAt != std::string_view::npos) {
        auto position = exponentAt + 1;
        const bool negativeExponent = text[position] == '-';
        if (text[position] == '-' || text[position] == '+') ++position;
        // A larger magnitude cannot be offset by this bounded mantissa
        // while still yielding a nonzero uint32.
        const auto limit = static_cast<std::int64_t>(text.size()) + 10;
        for (; position < text.size(); ++position)
            exponent = std::min(limit, exponent * 10 + (text[position] - '0'));
        if (negativeExponent) exponent = -exponent;
    }
    const auto scale = exponent - fractionDigits + trailingZeros;
    if (scale < 0 || scale > 9) return invalid();
    std::uint32_t result = 0;
    const auto append = [&](std::uint32_t digit) {
        if (result > (std::numeric_limits<std::uint32_t>::max() - digit) / 10) return false;
        result = result * 10 + digit;
        return true;
    };
    for (auto position = begin; position < significantEnd; ++position) {
        if (text[position] != '.' && !append(static_cast<unsigned>(text[position] - '0')))
            return invalid();
    }
    for (std::int64_t zero = 0; zero < scale; ++zero)
        if (!append(0)) return invalid();
    return Result<std::uint32_t>::Success(result);
}

Result<bool> RequireBool(
    const JsonValue::Object& object,
    std::string_view key) {
    const auto* value = Find(object, key);
    if (value == nullptr || value->AsBool() == nullptr) {
        return Result<bool>::Failure(
            "module_manifest.missing_bool",
            "Module manifest field '" + std::string(key) +
                "' must be a boolean.");
    }
    return Result<bool>::Success(*value->AsBool());
}

Result<std::vector<std::string>> ReadStringArray(
    const JsonValue::Object& object,
    std::string_view key) {
    const auto* value = Find(object, key);
    if (value == nullptr) {
        return Result<std::vector<std::string>>::Success({});
    }
    const auto* array = value->AsArray();
    if (array == nullptr) {
        return Result<std::vector<std::string>>::Failure(
            "module_manifest.invalid_array",
            "Module manifest field '" + std::string(key) +
                "' must be an array of strings.");
    }
    std::vector<std::string> result;
    result.reserve(array->size());
    for (const auto& item : *array) {
        const auto* text = item.AsString();
        if (text == nullptr) {
            return Result<std::vector<std::string>>::Failure(
                "module_manifest.invalid_array_item",
                "Module manifest field '" + std::string(key) +
                    "' contains a non-string item.");
        }
        result.push_back(*text);
    }
    return Result<std::vector<std::string>>::Success(std::move(result));
}

Result<ModuleKind> ParseKind(std::string_view text) {
    if (text == "core") {
        return Result<ModuleKind>::Success(ModuleKind::Core);
    }
    if (text == "launcher") {
        return Result<ModuleKind>::Success(ModuleKind::Launcher);
    }
    if (text == "ordinary") {
        return Result<ModuleKind>::Success(ModuleKind::Ordinary);
    }
    if (text == "infrastructure") {
        return Result<ModuleKind>::Success(ModuleKind::Infrastructure);
    }
    return Result<ModuleKind>::Failure(
        "module_manifest.invalid_kind",
        "Module kind must be core, launcher, ordinary, or infrastructure.");
}

Result<ModuleGenerationPolicy> ParseGenerationPolicy(std::string_view text) {
    if (text == "multi_generation") {
        return Result<ModuleGenerationPolicy>::Success(
            ModuleGenerationPolicy::MultiGeneration);
    }
    if (text == "single_generation_only") {
        return Result<ModuleGenerationPolicy>::Success(
            ModuleGenerationPolicy::SingleGenerationOnly);
    }
    return Result<ModuleGenerationPolicy>::Failure(
        "module_manifest.invalid_generation_policy",
        "Module generationPolicy must be multi_generation or single_generation_only.");
}

Result<void> ValidateKeys(
    const JsonValue::Object& object,
    std::initializer_list<std::string_view> allowed,
    std::string_view label) {
    for (const auto& [key, value] : object) {
        static_cast<void>(value);
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            return Result<void>::Failure(
                "module_manifest.unknown_field",
                std::string(label) + " contains unknown field '" + key + "'.");
        }
    }
    return Result<void>::Success();
}

Result<std::uint64_t> RequireHex64(
    const JsonValue::Object& object,
    std::string_view key) {
    auto text = RequireString(object, key);
    if (!text || text.Value().size() != 16) {
        return Result<std::uint64_t>::Failure(
            "module_manifest.invalid_contract_hash",
            "A contract summary hash must contain exactly 16 hexadecimal digits.");
    }
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(
        text.Value().data(),
        text.Value().data() + text.Value().size(),
        value,
        16);
    if (parsed.ec != std::errc{} ||
        parsed.ptr != text.Value().data() + text.Value().size()) {
        return Result<std::uint64_t>::Failure(
            "module_manifest.invalid_contract_hash",
            "A contract summary hash contains a non-hexadecimal digit.");
    }
    return Result<std::uint64_t>::Success(value);
}

Result<abi::RuntimeContractSummary> ReadContractSummary(
    const JsonValue::Object& root) {
    const auto* value = Find(root, "contracts");
    if (value == nullptr || value->AsArray() == nullptr) {
        return Result<abi::RuntimeContractSummary>::Failure(
            "module_manifest.contracts_missing",
            "Module manifest schemaVersion 10 requires a contracts array.");
    }
    abi::RuntimeContractSummary result;
    std::array<bool, 5> seen{};
    for (const auto& item : *value->AsArray()) {
        const auto* object = item.AsObject();
        if (object == nullptr) {
            return Result<abi::RuntimeContractSummary>::Failure(
                "module_manifest.contract_summary_invalid",
                "Every contracts entry must be an object.");
        }
        auto keys = ValidateKeys(*object, {"kind", "count", "hash"}, "contracts entry");
        auto kind = RequireString(*object, "kind");
        auto count = RequireUnsigned(*object, "count");
        auto hash = RequireHex64(*object, "hash");
        if (!keys || !kind || !count || !hash) {
            const auto& error = !keys ? keys.GetError()
                                      : !kind ? kind.GetError()
                                              : !count ? count.GetError()
                                                       : hash.GetError();
            return Result<abi::RuntimeContractSummary>::Failure(error);
        }
        if (count.Value() == 0 || hash.Value() == 0) {
            return Result<abi::RuntimeContractSummary>::Failure(
                "module_manifest.contract_summary_invalid",
                "A present contracts entry requires non-zero count and hash values.");
        }
        std::size_t slot = 0;
        if (kind.Value() == "exported_control") slot = 0;
        else if (kind.Value() == "exported_system") slot = 1;
        else if (kind.Value() == "exported_host_port") slot = 2;
        else if (kind.Value() == "required_host_port") slot = 3;
        else if (kind.Value() == "launcher_pairing") slot = 4;
        else {
            return Result<abi::RuntimeContractSummary>::Failure(
                "module_manifest.contract_kind_invalid",
                "A contracts entry contains an unknown kind.");
        }
        if (seen[slot]) {
            return Result<abi::RuntimeContractSummary>::Failure(
                "module_manifest.contract_kind_duplicate",
                "A contracts kind may be declared only once.");
        }
        seen[slot] = true;
        if (slot == 0) {
            result.ExportedControlCount = count.Value();
            result.ExportedControlHash = hash.Value();
        } else if (slot == 1) {
            result.ExportedSystemCount = count.Value();
            result.ExportedSystemHash = hash.Value();
        } else if (slot == 2) {
            result.ExportedHostPortCount = count.Value();
            result.ExportedHostPortHash = hash.Value();
        } else if (slot == 3) {
            result.RequiredHostPortCount = count.Value();
            result.RequiredHostPortHash = hash.Value();
        } else {
            result.LauncherPairingCount = count.Value();
            result.LauncherPairingHash = hash.Value();
        }
    }
    return Result<abi::RuntimeContractSummary>::Success(result);
}

Result<AsyncCapabilityManifest> ReadAsyncCapabilities(
    const JsonValue::Object& root) {
    const auto* capabilitiesValue = Find(root, "capabilities");
    if (capabilitiesValue == nullptr ||
        capabilitiesValue->AsObject() == nullptr) {
        return Result<AsyncCapabilityManifest>::Failure(
            "module_manifest.capabilities_missing",
            "Module manifest schemaVersion 10 requires a capabilities object.");
    }
    const auto& capabilities = *capabilitiesValue->AsObject();
    auto capabilityKeys = ValidateKeys(
        capabilities, {"async", "plan", "location"}, "capabilities");
    const auto* asyncValue = Find(capabilities, "async");
    if (capabilityKeys && asyncValue && asyncValue->IsNull())
        return Result<AsyncCapabilityManifest>::Success({});
    if (!capabilityKeys || asyncValue == nullptr ||
        asyncValue->AsObject() == nullptr) {
        return Result<AsyncCapabilityManifest>::Failure(
            !capabilityKeys ? capabilityKeys.GetError().Code()
                            : "module_manifest.async_capability_missing",
            !capabilityKeys ? capabilityKeys.GetError().Message()
                            : "capabilities.async must be an object.");
    }
    const auto& async = *asyncValue->AsObject();
    auto keys = ValidateKeys(
        async,
        {"requiredFeatures", "optionalFeatures", "synchronousFallback",
         "queueDepth", "maxAdmittedTasks", "maxExecutingTasks", "maxNestedDepth", "workBudgetBytes",
         "resultBudgetBytes"},
        "capabilities.async");
    if (!keys) {
        return Result<AsyncCapabilityManifest>::Failure(keys.GetError());
    }
    if (Find(async, "requiredFeatures") == nullptr ||
        Find(async, "optionalFeatures") == nullptr) {
        return Result<AsyncCapabilityManifest>::Failure(
            "module_manifest.async_features_missing",
            "capabilities.async requires requiredFeatures and optionalFeatures arrays.");
    }
    auto required = ReadStringArray(async, "requiredFeatures");
    auto optional = ReadStringArray(async, "optionalFeatures");
    auto fallback = RequireBool(async, "synchronousFallback");
    auto queueDepth = RequireUnsigned(async, "queueDepth");
    auto concurrency = RequireUnsigned(async, "maxAdmittedTasks");
    auto executing = RequireUnsigned(async, "maxExecutingTasks");
    auto nested = RequireUnsigned(async, "maxNestedDepth");
    auto work = RequireUnsigned(async, "workBudgetBytes");
    auto result = RequireUnsigned(async, "resultBudgetBytes");
    if (!required || !optional || !fallback || !queueDepth ||
        !concurrency || !executing || !nested || !work || !result) {
        const Error* error = nullptr;
        if (!required) error = &required.GetError();
        else if (!optional) error = &optional.GetError();
        else if (!fallback) error = &fallback.GetError();
        else if (!queueDepth) error = &queueDepth.GetError();
        else if (!concurrency) error = &concurrency.GetError();
        else if (!executing) error = &executing.GetError();
        else if (!nested) error = &nested.GetError();
        else if (!work) error = &work.GetError();
        else error = &result.GetError();
        return Result<AsyncCapabilityManifest>::Failure(
            error->Code(), error->Message());
    }
    AsyncCapabilityManifest value;
    value.RequiredFeatures = std::move(required).Value();
    value.OptionalFeatures = std::move(optional).Value();
    value.SynchronousFallback = fallback.Value();
    value.QueueDepth = queueDepth.Value();
    value.MaxAdmittedTasks = concurrency.Value();
    value.MaxExecutingTasks = executing.Value();
    value.MaxNestedDepth = nested.Value();
    value.WorkBudgetBytes = work.Value();
    value.ResultBudgetBytes = result.Value();
    return Result<AsyncCapabilityManifest>::Success(std::move(value));
}

Result<std::array<std::uint32_t, 3>> ParseSemanticVersion(
    std::string_view text,
    std::string_view label) {
    std::array<std::uint32_t, 3> parts{};
    std::size_t begin = 0;
    for (std::size_t index = 0; index < parts.size(); ++index) {
        const auto separator = text.find('.', begin);
        const auto end = separator == std::string_view::npos
                             ? text.size()
                             : separator;
        if (begin == end || (index + 1 < parts.size() &&
                             separator == std::string_view::npos) ||
            (index + 1 == parts.size() &&
             separator != std::string_view::npos)) {
            return Result<std::array<std::uint32_t, 3>>::Failure(
                "module_manifest.invalid_semantic_version",
                std::string(label) + " must use numeric major.minor.patch format.");
        }
        const auto parsed = std::from_chars(
            text.data() + begin, text.data() + end, parts[index]);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + end) {
            return Result<std::array<std::uint32_t, 3>>::Failure(
                "module_manifest.invalid_semantic_version",
                std::string(label) + " must use numeric major.minor.patch format.");
        }
        begin = end + 1;
    }
    return Result<std::array<std::uint32_t, 3>>::Success(parts);
}

Result<void> ReadProtocolManifest(
    const JsonValue::Object& root, ModuleManifest& manifest) {
    const auto fail = [] { return Result<void>::Failure(
        "module_manifest.protocol_shape_invalid",
        "schema10 requires complete protocol, object-role, Plan and top-level identity declarations."); };
    const auto* identity = Find(root, "identity");
    if (!identity || !identity->AsObject()) return fail();
    const auto& id = *identity->AsObject();
    if (!ValidateKeys(id, {"packageRevision", "declarationHash", "manifestFingerprint",
            "planInputFingerprint"}, "identity")) return fail();
    auto revision = RequireUnsigned(id, "packageRevision");
    auto declaration = RequireHex64(id, "declarationHash");
    auto fingerprint = RequireHex64(id, "manifestFingerprint");
    auto planInput = RequireHex64(id, "planInputFingerprint");
    if (!revision || !declaration || !fingerprint || !planInput) return fail();
    manifest.Async.PackageRevision = revision.Value();
    manifest.Async.DeclarationHash = declaration.Value();
    manifest.Async.ManifestFingerprint = fingerprint.Value();
    manifest.Async.PlanInputFingerprint = planInput.Value();
    const auto* protocols = Find(root, "protocols");
    const auto* objects = Find(root, "objects");
    const auto* capabilities = Find(root, "capabilities");
    if (!protocols || !protocols->AsArray() || !objects || !objects->AsArray() ||
        !capabilities || !capabilities->AsObject()) return fail();
    const auto* async = Find(*capabilities->AsObject(), "async");
    const auto* plan = Find(*capabilities->AsObject(), "plan");
    const auto* location = Find(*capabilities->AsObject(), "location");
    if (!async || !plan || !location) return fail();
    manifest.AsyncPresent = !async->IsNull();
    const auto* requests = Find(root, "hostRequests");
    if (!requests || !requests->AsArray() || requests->AsArray()->size() > UINT32_MAX) return fail();
    for (const auto& item : *requests->AsArray()) {
        if (!item.AsObject()) return fail();
        const auto& value = *item.AsObject();
        if (!ValidateKeys(value, {"feature", "required", "id", "hash", "version", "minimumPrefix", "scope", "lifetime"}, "Host request")) return fail();
        auto feature = RequireString(value, "feature");
        auto required = RequireBool(value, "required");
        auto id = RequireHex64(value, "id"), hash = RequireHex64(value, "hash");
        auto version = RequireUnsigned(value, "version"), prefix = RequireUnsigned(value, "minimumPrefix");
        auto scope = RequireUnsigned(value, "scope"), lifetime = RequireUnsigned(value, "lifetime");
        if (!feature || !required || !id || !hash || !version || !prefix || !scope || !lifetime) return fail();
        manifest.HostRequests.push_back({feature.Value(), required.Value() ? TYE_PROTOCOL_REQUIRED : TYE_PROTOCOL_OPTIONAL,
            scope.Value(), id.Value(), hash.Value(), version.Value(), prefix.Value(), lifetime.Value()});
    }
    if (!abi::NormalizeHostRequests(manifest.HostRequests, manifest.Async.RequiredFeatures,
            manifest.Async.OptionalFeatures, manifest.AsyncPresent)) return fail();
    for (const auto& item : *protocols->AsArray()) {
        if (!item.AsObject()) return fail();
        const auto& value = *item.AsObject();
        if (!ValidateKeys(value, {"id", "version", "hash", "minimumPrefix", "tableBytes",
                "scope", "lifetime", "required"}, "protocol")) return fail();
        auto interfaceId = RequireHex64(value, "id");
        auto version = RequireUnsigned(value, "version");
        auto hash = RequireHex64(value, "hash");
        auto prefix = RequireUnsigned(value, "minimumPrefix");
        auto bytes = RequireUnsigned(value, "tableBytes");
        auto scope = RequireUnsigned(value, "scope");
        auto lifetime = RequireUnsigned(value, "lifetime");
        auto required = RequireBool(value, "required");
        if (!interfaceId || !version || !hash || !prefix || !bytes ||
            !scope || !lifetime || !required) return fail();
        manifest.Protocols.push_back({sizeof(TyeModuleProtocolEntryV1),
            required.Value() ? TYE_PROTOCOL_REQUIRED : TYE_PROTOCOL_OPTIONAL,
            interfaceId.Value(), hash.Value(), version.Value(), prefix.Value(), bytes.Value(),
            scope.Value(), lifetime.Value(), 0, nullptr});
    }
    std::sort(manifest.Protocols.begin(), manifest.Protocols.end(),
        [](const auto& a, const auto& b) { return a.InterfaceId < b.InterfaceId; });
    for (const auto& item : *objects->AsArray()) {
        if (!item.AsObject()) return fail();
        const auto& value = *item.AsObject();
        if (!ValidateKeys(value, {"kind", "id", "planRole"}, "object")) return fail();
        auto kind = RequireUnsigned(value, "kind");
        auto objectId = RequireHex64(value, "id");
        auto role = RequireUnsigned(value, "planRole");
        if (!kind || !objectId || !role) return fail();
        manifest.Objects.push_back({kind.Value(), objectId.Value(), role.Value()});
    }
    std::sort(manifest.Objects.begin(), manifest.Objects.end(), [](const auto& a, const auto& b) {
        return std::pair{a.Kind, a.Id} < std::pair{b.Kind, b.Id};
    });
    if (!plan->IsNull()) {
        if (!plan->AsObject()) return fail();
        const auto& value = *plan->AsObject();
        if (!ValidateKeys(value, {"viewVersion", "viewHash", "viewPrefixBytes",
                "minSourceSnapshotBytes", "minGenerationPlanBytes",
                "minSourceRecords", "minGenerationRecords"}, "plan")) return fail();
        auto version = RequireUnsigned(value, "viewVersion");
        auto hash = RequireHex64(value, "viewHash");
        auto prefix = RequireUnsigned(value, "viewPrefixBytes");
        /* Full-width byte minima use the same unambiguous 16-hex-digit
         * encoding as uint64 IDs; JSON double parsing must not round them. */
        auto sourceBytes = RequireHex64(value, "minSourceSnapshotBytes");
        auto generationBytes = RequireHex64(value, "minGenerationPlanBytes");
        auto sourceRecords = RequireUnsigned(value, "minSourceRecords");
        auto generationRecords = RequireUnsigned(value, "minGenerationRecords");
        if (!version || !hash || !prefix || !sourceBytes || !generationBytes ||
            !sourceRecords || !generationRecords) return fail();
        manifest.Plan = TyePlanDeclarationV1{sizeof(TyePlanDeclarationV1), 1,
            TYE_PLAN_DECLARATION_HASH, version.Value(), prefix.Value(), hash.Value(),
            sourceBytes.Value(), generationBytes.Value(), sourceRecords.Value(), generationRecords.Value()};
    }
    if (!location->IsNull()) {
        if (!location->AsObject()) return fail();
        const auto& value = *location->AsObject();
        if (!ValidateKeys(value, {"source", "objects", "sourceObjects", "declarationFingerprint"}, "location")) return fail();
        const auto* source = Find(value, "source");
        const auto* rules = Find(value, "objects");
        const auto* sources = Find(value, "sourceObjects");
        auto fingerprint = RequireHex64(value, "declarationFingerprint");
        if (!source || !rules || !rules->AsArray() || !sources || !sources->AsArray() || !fingerprint ||
            rules->AsArray()->size() > UINT32_MAX || sources->AsArray()->size() > UINT32_MAX) return fail();
        abi::LocationManifestV1 result;
        result.DeclarationFingerprint = fingerprint.Value();
        if (!source->IsNull()) {
            if (!source->AsObject()) return fail();
            const auto& s = *source->AsObject();
            if (!ValidateKeys(s, {"version", "contractHash", "sourceInterfaceId", "sourceContractHash",
                "sourceVersion", "sourceMinimumPrefixBytes", "viewContractHash", "viewVersion", "viewMinimumPrefixBytes",
                "minSourceSnapshotBytes", "minGenerationPlanBytes", "minSourceRecords", "minGenerationRecords"}, "location source")) return fail();
            auto version = RequireUnsigned(s, "version"), sv = RequireUnsigned(s, "sourceVersion"),
                sp = RequireUnsigned(s, "sourceMinimumPrefixBytes"), vv = RequireUnsigned(s, "viewVersion"),
                vp = RequireUnsigned(s, "viewMinimumPrefixBytes"), sr = RequireUnsigned(s, "minSourceRecords"),
                gr = RequireUnsigned(s, "minGenerationRecords");
            auto hash = RequireHex64(s, "contractHash"), id = RequireHex64(s, "sourceInterfaceId"),
                sh = RequireHex64(s, "sourceContractHash"), vh = RequireHex64(s, "viewContractHash"),
                sb = RequireHex64(s, "minSourceSnapshotBytes"), gb = RequireHex64(s, "minGenerationPlanBytes");
            if (!version || !sv || !sp || !vv || !vp || !sr || !gr || !hash || !id || !sh || !vh || !sb || !gb) return fail();
            result.Source = TyeLocationSourceDeclarationV1{sizeof(TyeLocationSourceDeclarationV1), version.Value(), hash.Value(),
                id.Value(), sh.Value(), sv.Value(), sp.Value(), vh.Value(), vv.Value(), vp.Value(), sb.Value(), gb.Value(), sr.Value(), gr.Value()};
        }
        for (const auto& item : *rules->AsArray()) {
            if (!item.AsObject() || !ValidateKeys(*item.AsObject(), {"kind", "id", "roleId"}, "location object")) return fail();
            auto kind = RequireUnsigned(*item.AsObject(), "kind");
            auto id = RequireHex64(*item.AsObject(), "id"), role = RequireHex64(*item.AsObject(), "roleId");
            if (!kind || !id || !role) return fail();
            result.Objects.push_back({kind.Value(), 0, id.Value(), role.Value()});
        }
        for (const auto& item : *sources->AsArray()) {
            if (!item.AsObject() || !ValidateKeys(*item.AsObject(), {"kind", "id"}, "source object")) return fail();
            auto kind = RequireUnsigned(*item.AsObject(), "kind"); auto id = RequireHex64(*item.AsObject(), "id");
            if (!kind || !id) return fail();
            result.SourceObjects.push_back({kind.Value(), 0, id.Value()});
        }
        result.Normalize();
        if (!abi::ValidateLocationManifest(result, manifest.Objects)) return fail();
        manifest.Location = std::move(result);
    }
    return Result<void>::Success();
}

bool IsModuleId(std::string_view value) {
    if (value.empty() || !std::isalnum(
            static_cast<unsigned char>(value.front()))) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto value = static_cast<unsigned char>(character);
        return (value >= 'a' && value <= 'z') ||
               (value >= '0' && value <= '9') || character == '.' ||
               character == '_' || character == '-';
    });
}

std::array<std::uint64_t, 3> ComputeManifestIdentities(const ModuleManifest& manifest) {
    return {manifest.Async.DeclarationHash,
        abi::ComputeModuleManifestFingerprintV10(manifest), manifest.Async.PlanInputFingerprint};
}

Result<std::vector<ModuleDependency>> ReadDependencies(
    const JsonValue::Object& root) {
    const auto* value = Find(root, "dependencies");
    if (value == nullptr || value->AsArray() == nullptr) {
        return Result<std::vector<ModuleDependency>>::Failure(
            "module_manifest.dependencies_missing",
            "Module manifest field 'dependencies' must be an array.");
    }
    std::vector<ModuleDependency> dependencies;
    dependencies.reserve(value->AsArray()->size());
    for (const auto& item : *value->AsArray()) {
        const auto* object = item.AsObject();
        if (object == nullptr) {
            return Result<std::vector<ModuleDependency>>::Failure(
                "module_manifest.invalid_dependency",
                "Each module dependency must be an object.");
        }
        auto keys = ValidateKeys(
            *object,
            {"id", "minInclusive", "maxExclusive"},
            "A module dependency");
        auto id = RequireString(*object, "id");
        auto minimum = RequireString(*object, "minInclusive");
        auto maximum = RequireString(*object, "maxExclusive");
        if (!keys || !id || !minimum || !maximum) {
            const auto& error = !keys ? keys.GetError()
                                      : !id ? id.GetError()
                                            : !minimum ? minimum.GetError()
                                                       : maximum.GetError();
            return Result<std::vector<ModuleDependency>>::Failure(error);
        }
        dependencies.push_back(ModuleDependency{
            std::move(id).Value(),
            std::move(minimum).Value(),
            std::move(maximum).Value(),
        });
    }
    std::sort(
        dependencies.begin(),
        dependencies.end(),
        [](const auto& left, const auto& right) {
            return left.Id < right.Id;
        });
    return Result<std::vector<ModuleDependency>>::Success(
        std::move(dependencies));
}

}  // namespace

Result<ModuleManifest> LoadModuleManifest(
    const std::filesystem::path& manifestPath) {
    auto textResult = ReadUtf8File(manifestPath);
    if (!textResult) {
        return Result<ModuleManifest>::Failure(textResult.GetError());
    }
    JsonParser parser(textResult.Value());
    auto jsonResult = parser.Parse();
    if (!jsonResult) {
        return Result<ModuleManifest>::Failure(jsonResult.GetError());
    }
    const auto* root = jsonResult.Value().AsObject();
    if (root == nullptr) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.root_not_object",
            "A module manifest root must be a JSON object.");
    }

    auto schemaResult = RequireUnsigned(*root, "schemaVersion");
    if (!schemaResult) {
        return Result<ModuleManifest>::Failure(schemaResult.GetError());
    }
    if (schemaResult.Value() != 10) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.schema_version_unsupported",
            "Only module manifest schemaVersion 10 is supported; schemaVersion 9 and older are rejected.");
    }

    auto rootKeys = ValidateKeys(
        *root,
        {"schemaVersion", "id", "name", "version", "kind",
         "generationPolicy", "binary", "abi", "dependencies",
         "hostServices", "contracts", "capabilities", "tags", "protocols", "hostRequests", "objects", "identity"},
        "The module manifest");
    if (!rootKeys) {
        return Result<ModuleManifest>::Failure(rootKeys.GetError());
    }
    if (Find(*root, "kind") == nullptr) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.kind_missing",
            "Module manifest schemaVersion 10 requires field 'kind'.");
    }
    if (Find(*root, "generationPolicy") == nullptr) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.generation_policy_missing",
            "Module manifest schemaVersion 10 requires field 'generationPolicy'.");
    }

    auto idResult = RequireString(*root, "id");
    auto nameResult = RequireString(*root, "name");
    auto versionResult = RequireString(*root, "version");
    auto kindTextResult = RequireString(*root, "kind");
    auto generationPolicyTextResult = RequireString(
        *root, "generationPolicy");
    auto binaryResult = RequireString(*root, "binary");
    if (!idResult || !nameResult || !versionResult ||
        !kindTextResult || !generationPolicyTextResult || !binaryResult) {
        const Error* error = nullptr;
        if (!idResult) error = &idResult.GetError();
        else if (!nameResult) error = &nameResult.GetError();
        else if (!versionResult) error = &versionResult.GetError();
        else if (!kindTextResult) error = &kindTextResult.GetError();
        else if (!generationPolicyTextResult) {
            error = &generationPolicyTextResult.GetError();
        } else {
            error = &binaryResult.GetError();
        }
        return Result<ModuleManifest>::Failure(error->Code(), error->Message());
    }
    auto kindResult = ParseKind(kindTextResult.Value());
    if (!kindResult) {
        return Result<ModuleManifest>::Failure(kindResult.GetError());
    }
    auto generationPolicyResult = ParseGenerationPolicy(
        generationPolicyTextResult.Value());
    if (!generationPolicyResult) {
        return Result<ModuleManifest>::Failure(generationPolicyResult.GetError());
    }

    ModuleManifest manifest;
    manifest.SchemaVersion = schemaResult.Value();
    manifest.Id = std::move(idResult).Value();
    manifest.Name = std::move(nameResult).Value();
    manifest.Version = std::move(versionResult).Value();
    manifest.Kind = kindResult.Value();
    manifest.GenerationPolicy = generationPolicyResult.Value();
    manifest.Binary = std::move(binaryResult).Value();
    manifest.ManifestPath = manifestPath;

    const auto* abiValue = Find(*root, "abi");
    if (abiValue == nullptr || abiValue->AsObject() == nullptr) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.abi_missing",
            "A module manifest requires an abi object.");
    }
    auto abiKeys = ValidateKeys(*abiValue->AsObject(), {"id", "version"}, "abi");
    auto abiId = RequireString(*abiValue->AsObject(), "id");
    auto abiVersion = RequireUnsigned(*abiValue->AsObject(), "version");
    if (!abiKeys || !abiId || !abiVersion) {
        const auto& error = !abiKeys ? abiKeys.GetError()
                                     : !abiId ? abiId.GetError()
                                              : abiVersion.GetError();
        return Result<ModuleManifest>::Failure(error);
    }
    manifest.AbiId = std::move(abiId).Value();
    manifest.AbiVersion = abiVersion.Value();
    if (manifest.AbiId != "tye.runtime.module" || manifest.AbiVersion != TYE_MODULE_ROOT_VERSION)
        return Result<ModuleManifest>::Failure("module_manifest.abi_unsupported",
            "The module manifest must declare tye.runtime.module ABI 15.");

    auto dependencies = ReadDependencies(*root);
    auto hostServices = ReadStringArray(*root, "hostServices");
    auto tags = ReadStringArray(*root, "tags");
    auto contracts = ReadContractSummary(*root);
    auto async = ReadAsyncCapabilities(*root);
    if (!dependencies || !hostServices || !tags || !contracts || !async) {
        const auto& error = !dependencies
                                ? dependencies.GetError()
                                : !hostServices ? hostServices.GetError()
                                : !tags ? tags.GetError()
                                : !contracts ? contracts.GetError()
                                             : async.GetError();
        return Result<ModuleManifest>::Failure(error);
    }
    manifest.Dependencies = std::move(dependencies).Value();
    manifest.HostServices = std::move(hostServices).Value();
    std::sort(manifest.HostServices.begin(), manifest.HostServices.end());
    manifest.Tags = std::move(tags).Value();
    std::sort(manifest.Tags.begin(), manifest.Tags.end());
    manifest.Contracts = contracts.Value();
    manifest.Async = std::move(async).Value();
    auto protocols = ReadProtocolManifest(*root, manifest);
    if (!protocols) return Result<ModuleManifest>::Failure(protocols.GetError());

    const auto identities = ComputeManifestIdentities(manifest);
    if (manifest.Async.DeclarationHash != identities[0] ||
        manifest.Async.ManifestFingerprint != identities[1] ||
        manifest.Async.PlanInputFingerprint != identities[2]) {
        return Result<ModuleManifest>::Failure(
            "module_manifest.fingerprint_mismatch",
            "The async declaration, manifest, or plan fingerprint does not match the schemaVersion 10 manifest contents.");
    }
    manifest.Async.ManifestFingerprint = identities[1];

    auto validation = ValidateModuleManifest(manifest);
    if (!validation) {
        return Result<ModuleManifest>::Failure(validation.GetError());
    }
    if (manifest.AsyncPresent) {
    auto grant = NegotiateAsyncCapability(
        manifest.Async.RequiredFeatures,
        manifest.Async.OptionalFeatures,
        manifest.Async.SynchronousFallback,
        manifest.Async.QueueDepth,
        manifest.Async.MaxAdmittedTasks,
        manifest.Async.MaxExecutingTasks,
        manifest.Async.MaxNestedDepth,
        manifest.Async.WorkBudgetBytes,
        manifest.Async.ResultBudgetBytes);
    if (!grant) {
        return Result<ModuleManifest>::Failure(grant.GetError());
    }
    manifest.Async.Grant = std::move(grant).Value();
    }
    return Result<ModuleManifest>::Success(std::move(manifest));
}

Result<void> ValidateModuleManifest(const ModuleManifest& manifest) {
    if (manifest.SchemaVersion != 10) {
        return Result<void>::Failure(
            "module_manifest.schema_version_unsupported",
            "Only module manifest schemaVersion 10 is supported.");
    }
    if (static_cast<std::uint8_t>(manifest.GenerationPolicy) >
        static_cast<std::uint8_t>(
            ModuleGenerationPolicy::SingleGenerationOnly)) {
        return Result<void>::Failure(
            "module_manifest.invalid_generation_policy",
            "The module manifest contains an unknown generation policy.");
    }
    if (manifest.Id.empty() || manifest.Name.empty() ||
        manifest.Version.empty() || manifest.Binary.empty()) {
        return Result<void>::Failure(
            "module_manifest.required_field_empty",
            "id, name, version, and binary must be non-empty.");
    }
    if (manifest.Binary.find('\0') != std::string::npos) {
        return Result<void>::Failure(
            "module_manifest.binary_path_invalid", "The module binary path contains an embedded NUL.");
    }
    auto binaryPath = project::ValidateLogicalPath(manifest.Binary);
    if (!binaryPath) {
        return Result<void>::Failure(
            "module_manifest.binary_path_invalid",
            binaryPath.GetError().Message());
    }
    if (!IsModuleId(manifest.Id)) {
        return Result<void>::Failure(
            "module_manifest.invalid_id",
            "A module id may contain lowercase letters, numbers, '.', '_' and '-'.");
    }
    auto version = ParseSemanticVersion(manifest.Version, "Module version");
    if (!version) {
        return Result<void>::Failure(version.GetError());
    }
    if (manifest.AbiId != "tye.runtime.module" ||
        manifest.AbiVersion != 15) {
        return Result<void>::Failure(
            "module_manifest.abi_unsupported",
            "The module manifest must declare tye.runtime.module ABI 15.");
    }
    bool metadataFound = false, requiredPlan = false, needsPlan = false, locationFound = false;
    for (std::size_t i = 0; i < manifest.Protocols.size(); ++i) {
        const auto& p = manifest.Protocols[i];
        if (p.StructSize != sizeof(p) || !p.InterfaceId || !p.ContractHash || !p.InterfaceVersion ||
            (p.Flags != TYE_PROTOCOL_REQUIRED && p.Flags != TYE_PROTOCOL_OPTIONAL) ||
            p.MinimumPrefixSize < sizeof(TyeHostTableHeaderV1) ||
            p.TableBytes < p.MinimumPrefixSize || !p.Scope || !p.Lifetime || p.Reserved || p.Table ||
            (i && manifest.Protocols[i - 1].InterfaceId >= p.InterfaceId))
            return Result<void>::Failure("module_manifest.protocol_invalid",
                "Protocol declarations must be canonical, unique and complete.");
        if (p.InterfaceId == TYE_MODULE_METADATA_ID) {
            metadataFound = p.Flags == TYE_PROTOCOL_REQUIRED && p.InterfaceVersion == TYE_MODULE_METADATA_VERSION &&
                p.ContractHash == TYE_MODULE_METADATA_HASH &&
                p.MinimumPrefixSize == sizeof(TyeMetadataProtocolV2) &&
                p.TableBytes == sizeof(TyeMetadataProtocolV2) &&
                p.Scope == TYE_ABI_HOST_SCOPE_MODULE_LOAD &&
                p.Lifetime == TYE_PROTOCOL_LIFETIME_GENERATION;
        }
        if (p.InterfaceId == TYE_MODULE_PLAN_ID)
            requiredPlan = p.Flags == TYE_PROTOCOL_REQUIRED && p.InterfaceVersion == 1 &&
                p.ContractHash == TYE_MODULE_PLAN_HASH &&
                p.MinimumPrefixSize == sizeof(TyeObjectPlanProtocolV1) &&
                p.TableBytes == sizeof(TyeObjectPlanProtocolV1) &&
                p.Scope == TYE_ABI_HOST_SCOPE_OBJECT &&
                p.Lifetime == TYE_PROTOCOL_LIFETIME_GENERATION;
        const bool knownMetadata = p.InterfaceId == TYE_MODULE_METADATA_ID && p.InterfaceVersion == TYE_MODULE_METADATA_VERSION &&
            p.ContractHash == TYE_MODULE_METADATA_HASH;
        const bool knownPlan = p.InterfaceId == TYE_MODULE_PLAN_ID && p.InterfaceVersion == 1 &&
            p.ContractHash == TYE_MODULE_PLAN_HASH;
        const bool knownLocation = p.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID && p.InterfaceVersion == 1 &&
            p.ContractHash == TYE_LOCATION_REQUIREMENTS_HASH;
        if (p.InterfaceId == TYE_LOCATION_REQUIREMENTS_ID) {
            if (!knownLocation || p.Flags != TYE_PROTOCOL_REQUIRED ||
                p.MinimumPrefixSize != sizeof(TyeLocationRequirementsV1) || p.TableBytes != sizeof(TyeLocationRequirementsV1) ||
                p.Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD || p.Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION)
                return Result<void>::Failure("module_manifest.location_protocol_invalid", "Location requires its complete published tuple.");
            locationFound = true;
        }
        if (p.Flags == TYE_PROTOCOL_REQUIRED && !knownMetadata && !knownPlan && !knownLocation)
            return Result<void>::Failure("module_manifest.required_protocol_unsupported",
                "The Host does not support this required protocol version and hash.");
        if ((knownMetadata && !metadataFound) || (knownPlan &&
                (p.MinimumPrefixSize != sizeof(TyeObjectPlanProtocolV1) ||
                 p.TableBytes != sizeof(TyeObjectPlanProtocolV1) || p.Scope != TYE_ABI_HOST_SCOPE_OBJECT ||
                 p.Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION)))
            return Result<void>::Failure("module_manifest.protocol_contract_invalid",
                "A supported protocol must declare its exact published prefix, scope and lifetime.");
    }
    for (std::size_t i = 0; i < manifest.Objects.size(); ++i) {
        const auto& o = manifest.Objects[i];
        if (!o.Id || o.Kind < TYE_PLAN_OBJECT_CONTROL || o.Kind > TYE_PLAN_OBJECT_LAUNCHER ||
            o.Role > TYE_PLAN_ROLE_PLAN ||
            (o.Kind != TYE_PLAN_OBJECT_CONTROL && o.Role != TYE_PLAN_ROLE_PLAN) ||
            (i && std::pair{manifest.Objects[i - 1].Kind, manifest.Objects[i - 1].Id} >=
                   std::pair{o.Kind, o.Id}))
            return Result<void>::Failure("module_manifest.object_role_invalid",
                "Object roles must declare unique valid kind/ID tuples.");
        needsPlan = needsPlan || (o.Role == TYE_PLAN_ROLE_PLAN &&
            (!manifest.Location || !abi::HasLocationSource(*manifest.Location, o.Kind, o.Id)));
    }
    if (locationFound != manifest.Location.has_value() ||
        (manifest.Location && !abi::ValidateLocationManifest(*manifest.Location, manifest.Objects)))
        return Result<void>::Failure("module_manifest.location_invalid", "Location declaration and protocol/object inputs disagree.");
    if (!metadataFound || (needsPlan && (!requiredPlan || !manifest.Plan)) ||
        (manifest.Plan && !TyeValidatePlanDeclarationV1(&*manifest.Plan)))
        return Result<void>::Failure("module_manifest.required_protocol_missing",
            "The module requires Metadata and every protocol needed by its declared object roles.");
    if (!manifest.AsyncPresent && (!manifest.Async.RequiredFeatures.empty() ||
        !manifest.Async.OptionalFeatures.empty() || manifest.Async.SynchronousFallback ||
        manifest.Async.QueueDepth || manifest.Async.MaxAdmittedTasks || manifest.Async.MaxExecutingTasks ||
        manifest.Async.MaxNestedDepth || manifest.Async.WorkBudgetBytes || manifest.Async.ResultBudgetBytes))
        return Result<void>::Failure("module_manifest.async_absence_invalid",
            "An absent Async declaration cannot carry demands or an effective grant.");
    auto normalizedRequests = manifest.HostRequests;
    if (!abi::NormalizeHostRequests(normalizedRequests, manifest.Async.RequiredFeatures,
            manifest.Async.OptionalFeatures, manifest.AsyncPresent) || normalizedRequests != manifest.HostRequests)
        return Result<void>::Failure("module_manifest.host_requests_invalid",
            "Host requests must be canonical and match their feature declarations.");
    for (std::size_t index = 0; index < manifest.Dependencies.size(); ++index) {
        const auto& dependency = manifest.Dependencies[index];
        if (!IsModuleId(dependency.Id) || dependency.Id == manifest.Id) {
            return Result<void>::Failure(
                "module_manifest.invalid_dependency",
                "A dependency requires a valid id different from its module.");
        }
        if (index != 0 &&
            manifest.Dependencies[index - 1].Id == dependency.Id) {
            return Result<void>::Failure(
                "module_manifest.duplicate_dependency",
                "A module manifest contains a duplicate dependency id.");
        }
        auto minimum = ParseSemanticVersion(
            dependency.MinInclusive, "Dependency minInclusive");
        auto maximum = ParseSemanticVersion(
            dependency.MaxExclusive, "Dependency maxExclusive");
        if (!minimum || !maximum || minimum.Value() >= maximum.Value()) {
            return Result<void>::Failure(
                "module_manifest.invalid_dependency_range",
                "A dependency requires a valid non-empty semantic version range.");
        }
    }
    if (std::adjacent_find(
            manifest.HostServices.begin(),
            manifest.HostServices.end()) != manifest.HostServices.end()) {
        return Result<void>::Failure(
            "module_manifest.duplicate_host_service",
            "A module manifest contains a duplicate host service.");
    }
    for (const auto& service : manifest.HostServices) {
        if (!IsModuleId(service)) {
            return Result<void>::Failure(
                "module_manifest.invalid_host_service",
                "A host service requires a stable lowercase id.");
        }
    }
    if ((manifest.AsyncPresent && (manifest.Async.QueueDepth != 1 ||
        manifest.Async.MaxAdmittedTasks == 0 ||
        manifest.Async.MaxExecutingTasks == 0 ||
        manifest.Async.MaxNestedDepth == 0 ||
        manifest.Async.WorkBudgetBytes == 0 || manifest.Async.ResultBudgetBytes == 0)) ||
        manifest.Async.PackageRevision == 0 ||
        manifest.Async.DeclarationHash == 0 ||
        manifest.Async.ManifestFingerprint == 0 ||
        manifest.Async.PlanInputFingerprint == 0) {
        return Result<void>::Failure(
            "module_manifest.async_capability_invalid",
            "capabilities.async requires single-flight queueDepth 1 and positive budgets and revisions.");
    }
    auto validateFeatures = [](const std::vector<std::string>& values) {
        return std::all_of(values.begin(), values.end(), [](const auto& value) {
            return IsModuleId(value);
        }) && std::adjacent_find(values.begin(), values.end()) == values.end();
    };
    auto required = manifest.Async.RequiredFeatures;
    auto optional = manifest.Async.OptionalFeatures;
    std::sort(required.begin(), required.end());
    std::sort(optional.begin(), optional.end());
    if (!validateFeatures(required) || !validateFeatures(optional) ||
        std::any_of(required.begin(), required.end(), [&](const auto& value) {
            return std::binary_search(optional.begin(), optional.end(), value);
        })) {
        return Result<void>::Failure(
            "module_manifest.async_feature_invalid",
            "Async feature declarations must be valid, unique, and disjoint.");
    }
    if (std::adjacent_find(manifest.Tags.begin(), manifest.Tags.end()) !=
        manifest.Tags.end()) {
        return Result<void>::Failure(
            "module_manifest.duplicate_tag",
            "Display tags must be unique.");
    }
    if (manifest.AsyncPresent) {
    auto negotiated = NegotiateAsyncCapability(
        required, optional, manifest.Async.SynchronousFallback,
        manifest.Async.QueueDepth, manifest.Async.MaxAdmittedTasks, manifest.Async.MaxExecutingTasks,
        manifest.Async.MaxNestedDepth, manifest.Async.WorkBudgetBytes,
        manifest.Async.ResultBudgetBytes);
    if (!negotiated) {
        return Result<void>::Failure(negotiated.GetError());
    }
    }
    const auto identities = ComputeManifestIdentities(manifest);
    if (manifest.Async.DeclarationHash != identities[0] ||
        manifest.Async.ManifestFingerprint != identities[1] ||
        manifest.Async.PlanInputFingerprint != identities[2]) {
        return Result<void>::Failure(
            "module_manifest.fingerprint_mismatch",
            "The async declaration, manifest, or plan fingerprint does not match the normalized schemaVersion 10 inputs.");
    }
    return Result<void>::Success();
}

}  // namespace tye::service
