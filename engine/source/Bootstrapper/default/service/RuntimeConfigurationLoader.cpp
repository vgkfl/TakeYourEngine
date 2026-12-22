#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
#include <ModuleSdk/include/Support/tye/common/JsonString.hpp>
#include "RuntimeConfigurationLoader.hpp"
#include "SharedEngineRelease.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <sstream>
#include <string_view>
#include <variant>
#include <vector>

#include <ModuleSdk/include/Support/tye/common/PathContract.hpp>

namespace tye::service {
namespace {

class JsonValue final {
public:
    // The bounded input outlives the AST. Keep the exact lexeme so integer
    // admission never depends on floating-point rounding or the process locale.
    struct Number { std::string_view Text; };
    using Object = std::map<std::string, JsonValue, std::less<>>;
    using Array = std::vector<JsonValue>;
    using Storage = std::variant<std::nullptr_t, bool, Number, std::string, Array, Object>;

    explicit JsonValue(Storage value) : _value(std::move(value)) {}

    [[nodiscard]] const Object* ObjectValue() const noexcept {
        return std::get_if<Object>(&_value);
    }
    [[nodiscard]] const Array* ArrayValue() const noexcept {
        return std::get_if<Array>(&_value);
    }
    [[nodiscard]] const std::string* StringValue() const noexcept {
        return std::get_if<std::string>(&_value);
    }
    [[nodiscard]] const Number* NumberValue() const noexcept {
        return std::get_if<Number>(&_value);
    }
    [[nodiscard]] const bool* BoolValue() const noexcept {
        return std::get_if<bool>(&_value);
    }

private:
    Storage _value;
};

class JsonParser final {
public:
    explicit JsonParser(std::string_view source) : _source(source) {}

    Result<JsonValue> Parse() {
        SkipWhitespace();
        auto result = ParseValue();
        if (!result) {
            return result;
        }
        SkipWhitespace();
        if (_position != _source.size()) {
            return Failure("Unexpected characters after the JSON value.");
        }
        return result;
    }

private:
    Result<JsonValue> ParseValue() {
        SkipWhitespace();
        if (_position >= _source.size()) {
            return Failure("Unexpected end of JSON input.");
        }
        switch (_source[_position]) {
            case '{': return ParseObject();
            case '[': return ParseArray();
            case '"': {
                auto string = ParseString();
                return string
                           ? Result<JsonValue>::Success(
                                 JsonValue(std::move(string).Value()))
                           : Result<JsonValue>::Failure(string.GetError());
            }
            case 't':
                if (ConsumeLiteral("true")) {
                    return Result<JsonValue>::Success(JsonValue(true));
                }
                break;
            case 'f':
                if (ConsumeLiteral("false")) {
                    return Result<JsonValue>::Success(JsonValue(false));
                }
                break;
            case 'n':
                if (ConsumeLiteral("null")) {
                    return Result<JsonValue>::Success(JsonValue(nullptr));
                }
                break;
            default:
                if (_source[_position] == '-' ||
                    IsDigit(_source[_position])) {
                    return ParseNumber();
                }
                break;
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
            auto key = ParseString();
            if (!key) {
                return Result<JsonValue>::Failure(key.GetError());
            }
            SkipWhitespace();
            if (!Consume(':')) {
                return Failure("An object key must be followed by ':'.");
            }
            auto value = ParseValue();
            if (!value) {
                return value;
            }
            if (!object.emplace(std::move(key).Value(), std::move(value).Value()).second) {
                return Failure("An object contains a duplicate key.");
            }
            SkipWhitespace();
            if (Consume('}')) {
                return Result<JsonValue>::Success(JsonValue(std::move(object)));
            }
            if (!Consume(',')) {
                return Failure("An object member must be followed by ',' or '}'.");
            }
        }
    }

    Result<JsonValue> ParseArray() {
        ++_position;
        JsonValue::Array array;
        SkipWhitespace();
        if (Consume(']')) {
            return Result<JsonValue>::Success(JsonValue(std::move(array)));
        }
        while (true) {
            auto value = ParseValue();
            if (!value) {
                return value;
            }
            array.push_back(std::move(value).Value());
            SkipWhitespace();
            if (Consume(']')) {
                return Result<JsonValue>::Success(JsonValue(std::move(array)));
            }
            if (!Consume(',')) {
                return Failure("An array value must be followed by ',' or ']'.");
            }
        }
    }

    Result<std::string> ParseString() {
        std::string result;
        if (DecodeJsonString(_source, _position, result))
            return Result<std::string>::Success(std::move(result));
        return Result<std::string>::Failure(
            "runtime_config.json_parse_failed",
            "A JSON string or Unicode escape is invalid.");
    }

    Result<JsonValue> ParseNumber() {
        const auto begin = _position;
        Consume('-');
        if (!Consume('0')) {
            if (_position >= _source.size() || !IsDigit(_source[_position])) {
                return Failure("A JSON number requires an integer part.");
            }
            while (_position < _source.size() && IsDigit(_source[_position])) {
                ++_position;
            }
        }
        if (Consume('.')) {
            if (_position >= _source.size() || !IsDigit(_source[_position])) {
                return Failure("A JSON fraction requires at least one digit.");
            }
            while (_position < _source.size() && IsDigit(_source[_position])) {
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
            if (_position >= _source.size() || !IsDigit(_source[_position])) {
                return Failure("A JSON exponent requires at least one digit.");
            }
            while (_position < _source.size() && IsDigit(_source[_position])) {
                ++_position;
            }
        }
        return Result<JsonValue>::Success(JsonValue(JsonValue::Number{
            _source.substr(begin, _position - begin)}));
    }

    static bool IsDigit(char value) noexcept { return value >= '0' && value <= '9'; }

    bool Consume(char character) noexcept {
        if (_position >= _source.size() || _source[_position] != character) {
            return false;
        }
        ++_position;
        return true;
    }
    bool ConsumeLiteral(std::string_view literal) noexcept {
        if (_source.substr(_position, literal.size()) != literal) {
            return false;
        }
        _position += literal.size();
        return true;
    }
    void SkipWhitespace() noexcept {
        while (_position < _source.size() &&
               (_source[_position] == ' ' || _source[_position] == '\t' ||
                _source[_position] == '\r' || _source[_position] == '\n')) {
            ++_position;
        }
    }
    Result<JsonValue> Failure(std::string message) const {
        return Result<JsonValue>::Failure(
            "runtime_config.json_parse_failed", std::move(message));
    }

    std::string_view _source;
    std::size_t _position = 0;
};

const JsonValue* Field(
    const JsonValue::Object& object,
    std::string_view name) {
    const auto iterator = object.find(name);
    return iterator == object.end() ? nullptr : &iterator->second;
}

bool HasOnly(
    const JsonValue::Object& object,
    std::initializer_list<std::string_view> names) {
    for (const auto& [key, value] : object) {
        static_cast<void>(value);
        bool known = false;
        for (const auto name : names) {
            known = known || key == name;
        }
        if (!known) {
            return false;
        }
    }
    return true;
}

Result<std::string> StringField(
    const JsonValue::Object& object,
    std::string_view name,
    bool required) {
    const auto* value = Field(object, name);
    if (value == nullptr) {
        return required
                   ? Result<std::string>::Failure(
                         "runtime_config.field_missing",
                         "A required runtime configuration field is missing.")
                   : Result<std::string>::Success({});
    }
    const auto* string = value->StringValue();
    if (string == nullptr) {
        return Result<std::string>::Failure(
            "runtime_config.field_type_invalid",
            "A runtime configuration string field has the wrong type.");
    }
    if (required && string->empty()) {
        return Result<std::string>::Failure(
            "runtime_config.field_empty",
            "A required runtime configuration string cannot be empty.");
    }
    return Result<std::string>::Success(*string);
}

Result<bool> BoolField(
    const JsonValue::Object& object,
    std::string_view name,
    bool defaultValue) {
    const auto* value = Field(object, name);
    if (value == nullptr) {
        return Result<bool>::Success(defaultValue);
    }
    const auto* boolean = value->BoolValue();
    return boolean == nullptr
               ? Result<bool>::Failure(
                     "runtime_config.field_type_invalid",
                     "A runtime configuration boolean field has the wrong type.")
               : Result<bool>::Success(*boolean);
}

Result<std::uint64_t> IntegerField(
    const JsonValue::Object& object,
    std::string_view name) {
    const auto* value = Field(object, name);
    const auto* number = value == nullptr ? nullptr : value->NumberValue();
    const auto invalid = [] {
        return Result<std::uint64_t>::Failure(
            "runtime_config.schema_invalid",
            "A runtime configuration integer must be non-negative and fit uint64.");
    };
    if (number == nullptr) return invalid();
    const auto text = number->Text;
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
    if (significantEnd == begin) return Result<std::uint64_t>::Success(0);
    if (negative) return invalid();

    std::int64_t exponent = 0;
    if (exponentAt != std::string_view::npos) {
        auto position = exponentAt + 1;
        const bool negativeExponent = text[position] == '-';
        if (text[position] == '-' || text[position] == '+') ++position;
        // A larger magnitude cannot be offset by this bounded mantissa and
        // still produce a nonzero uint64. Saturation bounds exponent arithmetic.
        const auto limit = static_cast<std::int64_t>(text.size()) + 20;
        for (; position < text.size(); ++position) {
            exponent = std::min(limit, exponent * 10 + (text[position] - '0'));
        }
        if (negativeExponent) exponent = -exponent;
    }
    const auto scale = exponent - fractionDigits + trailingZeros;
    if (scale < 0 || scale > 19) return invalid();
    std::uint64_t result = 0;
    const auto append = [&](std::uint64_t digit) {
        if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        result = result * 10 + digit;
        return true;
    };
    for (auto position = begin; position < significantEnd; ++position) {
        if (text[position] != '.' && !append(static_cast<unsigned>(text[position] - '0'))) return invalid();
    }
    for (std::int64_t zero = 0; zero < scale; ++zero) {
        if (!append(0)) return invalid();
    }
    return Result<std::uint64_t>::Success(result);
}

Result<AmbiguousAccessPolicy> ParseAccessPolicy(std::string_view value) {
    if (value == "reject") {
        return Result<AmbiguousAccessPolicy>::Success(AmbiguousAccessPolicy::Reject);
    }
    if (value == "stableSerialize" || value == "stable_serialize") {
        return Result<AmbiguousAccessPolicy>::Success(
            AmbiguousAccessPolicy::StableSerialize);
    }
    return Result<AmbiguousAccessPolicy>::Failure(
        "runtime_config.access_policy_invalid",
        "ambiguousAccessPolicy must be reject or stableSerialize.");
}

}  // namespace

Result<RuntimeBootstrapConfiguration> LoadRuntimeConfiguration(
    const std::filesystem::path& path, const std::filesystem::path& executable,
    int inheritedEngineLease) {
    if (path.empty()) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.path_empty", "A runtime configuration path is required.");
    }
    if (path.native().find(std::filesystem::path::value_type{}) !=
        std::filesystem::path::string_type::npos) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.path_invalid", "A runtime configuration path cannot contain NUL characters.");
    }
    std::error_code canonicalError;
    const auto source = std::filesystem::canonical(path, canonicalError);
    if (canonicalError) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.path_invalid", "The runtime configuration path is invalid.");
    }
    auto content = ReadJsonInput(source);
    if (!content) return Result<RuntimeBootstrapConfiguration>::Failure(
        content.GetError().Code() == "json.open_failed" ? "runtime_config.open_failed" : content.GetError().Code(),
        content.GetError().Message());
    auto parsed = JsonParser(content.Value()).Parse();
    if (!parsed) {
        return Result<RuntimeBootstrapConfiguration>::Failure(parsed.GetError());
    }
    const auto* root = parsed.Value().ObjectValue();
    if (root == nullptr || !HasOnly(
            *root,
            {"schemaVersion", "projectManager", "scheduler", "runtimeChanges",
             "budget", "engineStore"})) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.schema_invalid", "The runtime configuration has an unknown field.");
    }
    auto schema = IntegerField(*root, "schemaVersion");
    if (!schema || (schema.Value() != 4 && schema.Value() != 5)) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.schema_invalid", "Runtime configuration schemaVersion 4 or 5 is required.");
    }
    RuntimeBootstrapConfiguration result;
    result.Source = source;
    const auto* projectValue = Field(*root, "projectManager");
    const auto* project = projectValue == nullptr
                              ? nullptr
                              : projectValue->ObjectValue();
    if (project == nullptr || !HasOnly(
            *project,
            {"manifest", "projectRoot", "launchProfile", "restartOnChange"})) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.project_manager_invalid",
            "projectManager must be an object containing a manifest and projectRoot.");
    }
    auto manifest = StringField(*project, "manifest", true);
    const bool projectEntry = schema.Value() == 5;
    if (projectEntry && (source.filename() != "runtime.json" ||
        source.parent_path().filename() != ".tye" || Field(*project, "projectRoot"))) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.project_entry_invalid",
            "Schema 5 lives at <project>/.tye/runtime.json and derives its project root.");
    }
    auto projectRoot = projectEntry ? Result<std::string>::Success({})
        : StringField(*project, "projectRoot", true);
    auto launchProfile = StringField(*project, "launchProfile", false);
    auto restart = BoolField(*project, "restartOnChange", true);
    if (!manifest || !projectRoot || !launchProfile || !restart) {
        const auto& failure = !manifest ? manifest.GetError()
                              : !projectRoot ? projectRoot.GetError()
                              : !launchProfile ? launchProfile.GetError()
                                               : restart.GetError();
        return Result<RuntimeBootstrapConfiguration>::Failure(failure);
    }
    const auto base = projectEntry ? source.parent_path().parent_path() : source.parent_path();
    if (const auto* storeField = Field(*root, "engineStore")) {
        const auto* store = storeField->StringValue();
        if (!projectEntry || !store || store->empty() || store->find('\0') != std::string::npos)
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.engine_store_invalid", "engineStore requires a non-empty path in a project runtime configuration.");
        auto release = SharedEngineRelease::Open(base / *store, executable, inheritedEngineLease);
        if (!release) return Result<RuntimeBootstrapConfiguration>::Failure(release.GetError());
        result.EngineRelease = std::move(release).Value();
    } else if (inheritedEngineLease >= 0) {
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.engine_store_invalid", "The inherited release requires an engineStore.");
    }
    constexpr std::string_view shared = "shared:";
    auto resolvedManifest = result.EngineRelease && manifest.Value().starts_with(shared)
        ? project::ResolveExistingPathWithinRoot(result.EngineRelease->Modules(),
            std::string_view(manifest.Value()).substr(shared.size()))
        : project::ResolveExistingPathWithinRoot(base, manifest.Value());
    auto resolvedProjectRoot = projectEntry ? project::CanonicalizeApprovedRoot(base)
        : project::ResolveExistingPathWithinRoot(base, projectRoot.Value());
    auto validatedLaunchProfile = launchProfile.Value().empty()
        ? Result<void>::Success()
        : project::ValidateLogicalPath(launchProfile.Value());
    if (!resolvedManifest || !resolvedProjectRoot || !validatedLaunchProfile) {
        const auto& failure = !resolvedManifest
            ? resolvedManifest.GetError()
            : !resolvedProjectRoot
                ? resolvedProjectRoot.GetError()
                : validatedLaunchProfile.GetError();
        return Result<RuntimeBootstrapConfiguration>::Failure(
            "runtime_config.path_contract_invalid", failure.Message());
    }
    result.ProjectManager.Manifest = std::move(resolvedManifest).Value();
    result.ProjectManager.ProjectRoot = std::move(resolvedProjectRoot).Value();
    if (!launchProfile.Value().empty()) {
        result.ProjectManager.LaunchProfile =
            std::filesystem::path(launchProfile.Value());
    }
    result.ProjectManager.RestartOnChange = restart.Value();
    if (const auto* scheduler = Field(*root, "scheduler")) {
        const auto* object = scheduler->ObjectValue();
        if (object == nullptr || !HasOnly(*object, {"ambiguousAccessPolicy", "maxConcurrentBuilds", "maxQueuedBuilds", "executionMode"})) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.scheduler_invalid", "The scheduler configuration is invalid.");
        }
        auto policyText = StringField(*object, "ambiguousAccessPolicy", true);
        if (!policyText) return Result<RuntimeBootstrapConfiguration>::Failure(policyText.GetError());
        auto policy = ParseAccessPolicy(policyText.Value());
        if (!policy) return Result<RuntimeBootstrapConfiguration>::Failure(policy.GetError());
        result.AccessPolicy = policy.Value();
        if (Field(*object, "executionMode") != nullptr) {
            auto mode = StringField(*object, "executionMode", true);
            if (!mode || (mode.Value() != "parallel" && mode.Value() != "strictStable")) {
                return Result<RuntimeBootstrapConfiguration>::Failure(
                    "runtime_config.execution_mode_invalid", "executionMode must be parallel or strictStable.");
            }
            result.Mode = mode.Value() == "strictStable" ? ExecutionMode::StrictStable : ExecutionMode::Parallel;
        }
        auto builds = Field(*object, "maxConcurrentBuilds") == nullptr
            ? Result<std::uint64_t>::Success(2) : IntegerField(*object, "maxConcurrentBuilds");
        auto queue = Field(*object, "maxQueuedBuilds") == nullptr
            ? Result<std::uint64_t>::Success(16) : IntegerField(*object, "maxQueuedBuilds");
        if (!builds || !queue || builds.Value() == 0 || builds.Value() > 64 ||
            queue.Value() == 0 || queue.Value() > 4096) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.scheduler_build_limits_invalid",
                "Scheduler build limits must be concurrency 1..64 and queue 1..4096.");
        }
        result.MaxConcurrentSchedulerBuilds = static_cast<std::size_t>(builds.Value());
        result.MaxQueuedSchedulerBuilds = static_cast<std::size_t>(queue.Value());
    }
    if (const auto* changesValue = Field(*root, "runtimeChanges")) {
        const auto* changes = changesValue->ObjectValue();
        if (changes == nullptr || !HasOnly(
                *changes,
                {"pollMilliseconds", "maxPendingChanges",
                 "maxConcurrentBuilds", "maxStateMiB",
                 "maxStateMiBPerChange", "maxQueuedRequests",
                 "maxRequestsPerEpoch", "requestAgingEpochs",
                 "maxAutomaticRetries"})) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.changes_invalid",
                "runtimeChanges contains an unknown or invalid field.");
        }
        const auto read = [&](std::string_view name, std::uint64_t fallback)
            -> Result<std::uint64_t> {
            return Field(*changes, name) == nullptr
                       ? Result<std::uint64_t>::Success(fallback)
                       : IntegerField(*changes, name);
        };
        auto poll = read("pollMilliseconds", 250);
        auto pending = read("maxPendingChanges", 32);
        auto builds = read("maxConcurrentBuilds", 2);
        auto totalState = read("maxStateMiB", 256);
        auto changeState = read("maxStateMiBPerChange", 64);
        auto queued = read("maxQueuedRequests", 256);
        auto perEpoch = read("maxRequestsPerEpoch", 8);
        auto aging = read("requestAgingEpochs", 8);
        auto retries = read("maxAutomaticRetries", 2);
        if (!poll || !pending || !builds || !totalState || !changeState ||
            !queued || !perEpoch || !aging || !retries) {
            const auto& failure = !poll ? poll.GetError()
                                  : !pending ? pending.GetError()
                                  : !builds ? builds.GetError()
                                  : !totalState ? totalState.GetError()
                                  : !changeState ? changeState.GetError()
                                  : !queued ? queued.GetError()
                                  : !perEpoch ? perEpoch.GetError()
                                  : !aging ? aging.GetError()
                                           : retries.GetError();
            return Result<RuntimeBootstrapConfiguration>::Failure(failure);
        }
        if (poll.Value() < 10 || poll.Value() > 60000 ||
            pending.Value() == 0 || pending.Value() > 1024 ||
            builds.Value() == 0 || builds.Value() > pending.Value() ||
            totalState.Value() == 0 || changeState.Value() == 0 ||
            changeState.Value() > totalState.Value() ||
            totalState.Value() > 16384 || queued.Value() == 0 ||
            queued.Value() > 4096 || perEpoch.Value() == 0 ||
            perEpoch.Value() > queued.Value() || aging.Value() == 0 ||
            aging.Value() > 1000000 || retries.Value() > 16) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.changes_out_of_range",
                "runtimeChanges values are outside their supported bounds.");
        }
        constexpr std::uint64_t MiB = 1024u * 1024u;
        result.Changes.PollMilliseconds =
            static_cast<std::uint32_t>(poll.Value());
        result.Changes.MaxPendingChanges =
            static_cast<std::size_t>(pending.Value());
        result.Changes.MaxConcurrentBuilds =
            static_cast<std::size_t>(builds.Value());
        result.Changes.MaxStateBytes =
            static_cast<std::size_t>(totalState.Value() * MiB);
        result.Changes.MaxStateBytesPerChange =
            static_cast<std::size_t>(changeState.Value() * MiB);
        result.Changes.MaxQueuedRequests =
            static_cast<std::size_t>(queued.Value());
        result.Changes.MaxRequestsPerEpoch =
            static_cast<std::size_t>(perEpoch.Value());
        result.Changes.RequestAgingEpochs = aging.Value();
        result.Changes.MaxAutomaticRetries =
            static_cast<std::uint32_t>(retries.Value());
    }
    if (const auto* budgetValue = Field(*root, "budget")) {
        const auto* budget = budgetValue->ObjectValue();
        if (budget == nullptr || !HasOnly(
                *budget,
                {"global", "resource", "runtime", "module", "graph",
                 "diagnostic", "emergency", "reservationSlots",
                 "emergencyReservationSlots",
                 "emergencyArenaKiB", "criticalDiagnosticSlots",
                 "opaqueModuleAdmissionMiB", "unavailableMarginMiB",
                 "graphEstimateVersion", "diagnosticReaderScratchMiB",
                 "moduleProtocolRecords", "moduleMetadataRecords", "moduleMetadataMiB",
                 "planPolicyRevision", "planSourceRecords", "planGenerationRecords", "planCandidateRecords",
                 "planSourceMiB", "planGenerationMiB", "planCandidateMiB"})) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.budget_invalid",
                "budget contains an unknown or invalid field.");
        }
        constexpr std::uint64_t MiB = 1024u * 1024u;
        constexpr std::uint64_t KiB = 1024u;
        const auto read = [&](const JsonValue::Object& object,
                              std::string_view name,
                              std::uint64_t fallback)
            -> Result<std::uint64_t> {
            return Field(object, name) == nullptr
                       ? Result<std::uint64_t>::Success(fallback)
                       : IntegerField(object, name);
        };
        const auto multiply = [](
            std::uint64_t value,
            std::uint64_t unit) -> Result<std::uint64_t> {
            if (value > std::numeric_limits<std::uint64_t>::max() / unit) {
                return Result<std::uint64_t>::Failure(
                    "runtime_config.budget_overflow",
                    "A configured budget value overflows its byte representation.");
            }
            return Result<std::uint64_t>::Success(value * unit);
        };
        const auto parseWatermarks = [&](std::string_view name,
                                         BudgetWatermarks fallback)
            -> Result<BudgetWatermarks> {
            const auto* value = Field(*budget, name);
            if (value == nullptr) {
                return Result<BudgetWatermarks>::Success(fallback);
            }
            const auto* object = value->ObjectValue();
            if (object == nullptr || !HasOnly(
                    *object, {"softMiB", "admissionMiB", "hardMiB"})) {
                return Result<BudgetWatermarks>::Failure(
                    "runtime_config.budget_invalid",
                    "A budget watermark entry is invalid.");
            }
            auto soft = read(*object, "softMiB", fallback.SoftLimit / MiB);
            auto admission = read(
                *object, "admissionMiB", fallback.AdmissionLimit / MiB);
            auto hard = read(*object, "hardMiB", fallback.HardLimit / MiB);
            if (!soft || !admission || !hard) {
                const auto& failure = !soft ? soft.GetError()
                                      : !admission ? admission.GetError()
                                                   : hard.GetError();
                return Result<BudgetWatermarks>::Failure(failure);
            }
            auto softBytes = multiply(soft.Value(), MiB);
            auto admissionBytes = multiply(admission.Value(), MiB);
            auto hardBytes = multiply(hard.Value(), MiB);
            if (!softBytes || !admissionBytes || !hardBytes) {
                const auto& failure = !softBytes ? softBytes.GetError()
                                      : !admissionBytes
                                          ? admissionBytes.GetError()
                                          : hardBytes.GetError();
                return Result<BudgetWatermarks>::Failure(failure);
            }
            return Result<BudgetWatermarks>::Success(BudgetWatermarks{
                softBytes.Value(), admissionBytes.Value(), hardBytes.Value()});
        };

        auto global = parseWatermarks("global", result.Budget.Global);
        auto resource = parseWatermarks(
            "resource",
            result.Budget.Subsystems[BudgetSubsystemIndex(
                BudgetSubsystem::Resource)]);
        auto runtime = parseWatermarks(
            "runtime",
            result.Budget.Subsystems[BudgetSubsystemIndex(
                BudgetSubsystem::Runtime)]);
        auto module = parseWatermarks(
            "module",
            result.Budget.Subsystems[BudgetSubsystemIndex(
                BudgetSubsystem::Module)]);
        auto graph = parseWatermarks(
            "graph",
            result.Budget.Subsystems[BudgetSubsystemIndex(
                BudgetSubsystem::Graph)]);
        auto diagnostic = parseWatermarks(
            "diagnostic",
            result.Budget.Subsystems[BudgetSubsystemIndex(
                BudgetSubsystem::Diagnostic)]);
        if (!global || !resource || !runtime || !module || !graph ||
            !diagnostic) {
            const auto& failure = !global ? global.GetError()
                                  : !resource ? resource.GetError()
                                  : !runtime ? runtime.GetError()
                                  : !module ? module.GetError()
                                  : !graph ? graph.GetError()
                                           : diagnostic.GetError();
            return Result<RuntimeBootstrapConfiguration>::Failure(failure);
        }
        result.Budget.Global = global.Value();
        result.Budget.Subsystems[BudgetSubsystemIndex(
            BudgetSubsystem::Resource)] = resource.Value();
        result.Budget.Subsystems[BudgetSubsystemIndex(
            BudgetSubsystem::Runtime)] = runtime.Value();
        result.Budget.Subsystems[BudgetSubsystemIndex(
            BudgetSubsystem::Module)] = module.Value();
        result.Budget.Subsystems[BudgetSubsystemIndex(
            BudgetSubsystem::Graph)] = graph.Value();
        result.Budget.Subsystems[BudgetSubsystemIndex(
            BudgetSubsystem::Diagnostic)] = diagnostic.Value();

        if (const auto* emergencyValue = Field(*budget, "emergency")) {
            const auto* emergency = emergencyValue->ObjectValue();
            if (emergency == nullptr || !HasOnly(
                    *emergency,
                    {"rollbackMiB", "stopMiB", "diagnosticCriticalMiB",
                     "retirementMiB"})) {
                return Result<RuntimeBootstrapConfiguration>::Failure(
                    "runtime_config.budget_invalid",
                    "budget.emergency contains an unknown or invalid field.");
            }
            constexpr std::array names{
                std::string_view("rollbackMiB"),
                std::string_view("stopMiB"),
                std::string_view("diagnosticCriticalMiB"),
                std::string_view("retirementMiB"),
            };
            for (std::size_t index = 0; index < names.size(); ++index) {
                auto value = read(
                    *emergency,
                    names[index],
                    result.Budget.EmergencyCategoryBytes[index] / MiB);
                if (!value) {
                    return Result<RuntimeBootstrapConfiguration>::Failure(value.GetError());
                }
                auto bytes = multiply(value.Value(), MiB);
                if (!bytes) {
                    return Result<RuntimeBootstrapConfiguration>::Failure(bytes.GetError());
                }
                result.Budget.EmergencyCategoryBytes[index] = bytes.Value();
            }
        }

        const auto setCount = [&](std::string_view name,
                                  std::size_t& target)
            -> Result<void> {
            auto value = read(*budget, name, target);
            if (!value || value.Value() >
                              std::numeric_limits<std::size_t>::max()) {
                return Result<void>::Failure(
                    "runtime_config.budget_overflow",
                    "A configured budget count is out of range.");
            }
            target = static_cast<std::size_t>(value.Value());
            return Result<void>::Success();
        };
        auto reservationSlots = setCount(
            "reservationSlots", result.Budget.ReservationSlots);
        auto emergencyReservationSlots = setCount(
            "emergencyReservationSlots",
            result.Budget.EmergencyReservationSlots);
        auto criticalSlots = setCount(
            "criticalDiagnosticSlots",
            result.Budget.CriticalDiagnosticSlots);
        auto arenaKiB = read(
            *budget,
            "emergencyArenaKiB",
            result.Budget.EmergencyArenaBytes / KiB);
        auto opaqueMiB = read(
            *budget,
            "opaqueModuleAdmissionMiB",
            result.Budget.OpaqueModuleAdmissionCharge / MiB);
        auto marginMiB = read(
            *budget,
            "unavailableMarginMiB",
            result.Budget.UnavailableMargin / MiB);
        auto graphVersion = read(
            *budget,
            "graphEstimateVersion",
            result.Budget.GraphEstimateVersion);
        auto scratchMiB = read(
            *budget,
            "diagnosticReaderScratchMiB",
            result.Budget.DiagnosticReaderScratchLimit / MiB);
        if (!reservationSlots || !emergencyReservationSlots ||
            !criticalSlots || !arenaKiB || !opaqueMiB ||
            !marginMiB || !graphVersion || !scratchMiB ||
            graphVersion.Value() > std::numeric_limits<std::uint32_t>::max()) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.budget_invalid",
                "A budget capacity or estimate field is invalid.");
        }
        auto arenaBytes = multiply(arenaKiB.Value(), KiB);
        auto opaqueBytes = multiply(opaqueMiB.Value(), MiB);
        auto marginBytes = multiply(marginMiB.Value(), MiB);
        auto scratchBytes = multiply(scratchMiB.Value(), MiB);
        if (!arenaBytes || !opaqueBytes || !marginBytes || !scratchBytes ||
            arenaBytes.Value() > std::numeric_limits<std::size_t>::max()) {
            return Result<RuntimeBootstrapConfiguration>::Failure(
                "runtime_config.budget_overflow",
                "A configured budget byte capacity overflows.");
        }
        result.Budget.EmergencyArenaBytes =
            static_cast<std::size_t>(arenaBytes.Value());
        result.Budget.OpaqueModuleAdmissionCharge = opaqueBytes.Value();
        result.Budget.UnavailableMargin = marginBytes.Value();
        result.Budget.GraphEstimateVersion =
            static_cast<std::uint32_t>(graphVersion.Value());
        result.Budget.DiagnosticReaderScratchLimit = scratchBytes.Value();

        for (const auto& [name, target] : std::initializer_list<std::pair<const char*, std::uint32_t*>>{
                 {"moduleProtocolRecords", &result.Budget.ModuleProtocolRecords},
                 {"moduleMetadataRecords", &result.Budget.ModuleMetadataRecords},
                 {"planPolicyRevision", &result.Budget.PlanPolicyRevision},
                 {"planSourceRecords", &result.Budget.PlanSourceRecords},
                 {"planGenerationRecords", &result.Budget.PlanGenerationRecords},
                 {"planCandidateRecords", &result.Budget.PlanCandidateRecords}}) {
            auto value = read(*budget, name, *target);
            if (!value || value.Value() > std::numeric_limits<std::uint32_t>::max())
                return Result<RuntimeBootstrapConfiguration>::Failure("runtime_config.budget_invalid", "Invalid module/Plan record capacity.");
            *target = static_cast<std::uint32_t>(value.Value());
        }
        for (const auto& [name, target] : std::initializer_list<std::pair<const char*, std::uint64_t*>>{
                 {"moduleMetadataMiB", &result.Budget.ModuleMetadataBytes},
                 {"planSourceMiB", &result.Budget.PlanSourceBytes},
                 {"planGenerationMiB", &result.Budget.PlanGenerationBytes},
                 {"planCandidateMiB", &result.Budget.PlanCandidateBytes}}) {
            auto value = read(*budget, name, *target / MiB);
            if (!value) return Result<RuntimeBootstrapConfiguration>::Failure(value.GetError());
            auto bytes = multiply(value.Value(), MiB);
            if (!bytes) return Result<RuntimeBootstrapConfiguration>::Failure(bytes.GetError());
            *target = bytes.Value();
        }

        auto validBudget = ValidateBudgetLedgerConfig(result.Budget);
        if (!validBudget) {
            return Result<RuntimeBootstrapConfiguration>::Failure(validBudget.GetError());
        }
    }
    return Result<RuntimeBootstrapConfiguration>::Success(std::move(result));
}

}  // namespace tye::service
