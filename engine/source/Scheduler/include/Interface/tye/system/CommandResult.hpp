#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_RESULT_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_RESULT_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <string_view>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Severity.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <Scheduler/include/Interface/tye/system/SchedulerScope.hpp>

namespace tye {

struct CommandResult {
    bool Succeeded = true;
    Severity Level = Severity::Info;
    CommandFailureImpact Impact = CommandFailureImpact::None;
    Error Diagnostic;

    CommandResult() noexcept = default;
    CommandResult(bool succeeded, Severity level, CommandFailureImpact impact,
                  std::string_view code, std::string_view message) noexcept
        : Succeeded(succeeded), Level(level), Impact(impact), Diagnostic(code, message) {}
    [[nodiscard]] std::string_view Code() const noexcept { return Diagnostic.Code(); }
    [[nodiscard]] std::string_view Message() const noexcept { return Diagnostic.Message(); }

    static CommandResult Success() noexcept { return {}; }

    static CommandResult Failure(Severity severity, Error error) noexcept {
        CommandResult result;
        result.Succeeded = false;
        result.Level = severity;
        result.Impact = severity == Severity::CoreFatal ? CommandFailureImpact::StopScheduler : CommandFailureImpact::None;
        result.Diagnostic = std::move(error);
        return result;
    }

    static CommandResult Failure(
        Severity severity,
        std::string_view code, std::string_view message) noexcept {
        return CommandResult{
            false,
            severity,
            severity == Severity::CoreFatal
                ? CommandFailureImpact::StopScheduler
                : CommandFailureImpact::None,
            std::move(code),
            std::move(message),
        };
    }

    static CommandResult ScopeFailure(
        Severity severity,
        std::string_view code, std::string_view message) noexcept {
        return CommandResult{
            false,
            severity,
            severity == Severity::CoreFatal
                ? CommandFailureImpact::StopScheduler
                : CommandFailureImpact::PrimaryScope,
            std::move(code),
            std::move(message),
        };
    }

    static CommandResult AllScopesFailure(
        Severity severity,
        std::string_view code, std::string_view message) noexcept {
        return CommandResult{
            false,
            severity,
            severity == Severity::CoreFatal
                ? CommandFailureImpact::StopScheduler
                : CommandFailureImpact::AllScopes,
            std::move(code),
            std::move(message),
        };
    }

    static CommandResult Fatal(
        std::string_view code, std::string_view message) noexcept {
        return CommandResult{
            false,
            Severity::CoreFatal,
            CommandFailureImpact::StopScheduler,
            std::move(code),
            std::move(message),
        };
    }
};

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_RESULT_HPP
