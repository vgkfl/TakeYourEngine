#ifndef TYE_CORE_SCHEDULER_INTERFACE_COMMAND_REGISTRATION_HPP
#define TYE_CORE_SCHEDULER_INTERFACE_COMMAND_REGISTRATION_HPP

#include <cstdint>
#include <string>
#include <string_view>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye {

// Specialize this trait next to a module's command registration, not inside
// the command type. The key is a permanent, globally namespaced project ID.
template <typename T>
struct CommandTypeRegistration {};

struct RegisteredCommandType final {
    TypeId StableId = 0;
    std::string StableKey;
    // Persistent migration number for StableKey; never derived from a runtime
    // generation or reset by clearing project cache history.
    std::uint32_t HistoryNumber = 0;
    bool Required = true;

    [[nodiscard]] bool IsRegistered() const noexcept {
        return StableId != 0;
    }
};

template <typename T>
RegisteredCommandType RegisteredCommandOf() {
    if constexpr (requires {
        CommandTypeRegistration<T>::StableKey;
        CommandTypeRegistration<T>::HistoryNumber;
        CommandTypeRegistration<T>::Required;
    }) {
        constexpr std::string_view key = CommandTypeRegistration<T>::StableKey;
        constexpr std::uint32_t history = CommandTypeRegistration<T>::HistoryNumber;
        static_assert(!key.empty(), "A registered Command needs a stable key.");
        static_assert(history != 0, "A registered Command needs a history number.");
        return RegisteredCommandType{
            MakeTypeId(key), std::string(key), history,
            CommandTypeRegistration<T>::Required};
    } else {
        return {};
    }
}

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_INTERFACE_COMMAND_REGISTRATION_HPP
