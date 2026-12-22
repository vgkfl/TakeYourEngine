#ifndef TYE_MODULE_CONTROL_ACCESS_HPP
#define TYE_MODULE_CONTROL_ACCESS_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <cstdint>
#include <concepts>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleManager/include/Interface/tye/module/RuntimeModuleHostApi.hpp>

namespace tye {

class CommandBindContext;

template <typename T>
concept TypedControlApi = std::is_standard_layout_v<T> &&
                          std::is_trivially_copyable_v<T> && requires {
    { T::TyeControlType } -> std::convertible_to<TypeId>;
    { T::TyeInterfaceVersion } -> std::convertible_to<std::uint32_t>;
    { T::TyeContractHash } -> std::convertible_to<std::uint64_t>;
};

template <TypedControlApi TApi>
class ControlTarget final {
public:
    ControlTarget() noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept {
        return _host.StructSize >= sizeof(abi::ControlAccessHostApi) &&
               _host.InterfaceVersion == abi::ControlAccessHostApiVersion &&
               _host.ProviderIdentity != 0 &&
               _host.Context != nullptr && _host.Declare != nullptr &&
               _host.Resolve != nullptr && _host.Release != nullptr &&
               _host.QueryOwner != nullptr && _host.EndExecution != nullptr;
    }

private:
    template <typename>
    friend struct CommandAccessTraits;
    friend class CommandBindContext;
    friend class StaticContext;
    friend class WorldContext;

    ControlTarget(
        abi::ControlAccessHostApi host,
        abi::ObjectScope scope,
        WorldHandle world) noexcept
        : _host(host), _scope(scope), _world(world) {}

    abi::ControlAccessHostApi _host{};
    abi::ObjectScope _scope = abi::ObjectScope::World;
    WorldHandle _world{};
};

template <TypedControlApi TApi>
class ControlBinding final {
public:
    ControlBinding() noexcept = default;
    ~ControlBinding() { Reset(); }

    ControlBinding(const ControlBinding&) = delete;
    ControlBinding& operator=(const ControlBinding&) = delete;

    ControlBinding(ControlBinding&& other) noexcept
        : _host(other._host),
          _token(std::exchange(other._token, {})),
          _owner(other._owner),
          _access(other._access) {
        other._host = {};
        other._owner = {};
    }

    ControlBinding& operator=(ControlBinding&& other) noexcept {
        if (this == &other) return *this;
        Reset();
        _host = other._host;
        _token = std::exchange(other._token, {});
        _owner = other._owner;
        _access = other._access;
        other._host = {};
        other._owner = {};
        return *this;
    }

    [[nodiscard]] bool IsValid() const noexcept {
        return _token.IsValid() && _owner.IsValid();
    }
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept {
        return _owner;
    }

private:
    template <typename>
    friend struct CommandAccessTraits;
    template <typename>
    friend struct CommandAccessTokenTraits;
    friend class CommandBindContext;

    ControlBinding(
        abi::ControlAccessHostApi host,
        abi::ControlAccessToken token,
        ModuleGenerationOwner owner,
        abi::AccessMode access) noexcept
        : _host(host), _token(token), _owner(owner), _access(access) {}

    void Reset() noexcept {
        if (_token.IsValid() && _host.Release != nullptr) {
            abi::ModuleError ignored{};
            static_cast<void>(
                _host.Release(_host.Context, _token, &ignored));
        }
        _token = {};
        _owner = {};
    }

    abi::ControlAccessHostApi _host{};
    abi::ControlAccessToken _token{};
    ModuleGenerationOwner _owner{};
    abi::AccessMode _access = abi::AccessMode::Read;
};

template <TypedControlApi TApi>
class ControlLease final {
public:
    ControlLease() noexcept = default;
    ~ControlLease() { Reset(); }

    ControlLease(const ControlLease&) = delete;
    ControlLease& operator=(const ControlLease&) = delete;

    ControlLease(ControlLease&& other) noexcept
        : _host(other._host), _view(other._view) {
        other._host = {};
        other._view = {};
    }

    ControlLease& operator=(ControlLease&& other) noexcept {
        if (this == &other) return *this;
        Reset();
        _host = other._host;
        _view = other._view;
        other._host = {};
        other._view = {};
        return *this;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return IsLive();
    }
    [[nodiscard]] const TApi& Api() const {
        if (!IsLive()) {
            throw std::logic_error(
                "The typed Control lease is stale or outside its Command callback.");
        }
        return *static_cast<const TApi*>(_view.Interface);
    }
    [[nodiscard]] void* Instance() const noexcept {
        return IsLive() ? _view.Instance : nullptr;
    }
    [[nodiscard]] ModuleGenerationOwner Owner() const noexcept {
        return _view.Owner;
    }

    Result<void> Release() noexcept {
        if (!_view.Token.IsValid() || _host.Release == nullptr) {
            return Result<void>::Failure(
                "control.lease_invalid",
                "The typed Control lease is not active.");
        }
        abi::ModuleError error{};
        const auto released =
            _host.Release(_host.Context, _view.Token, &error);
        _view = {};
        if (released != 0) return Result<void>::Success();
        return Result<void>::Failure(Error::FromBuffers(error.Code, error.Message,
            "control.lease_release_failed", "Core rejected the typed Control lease release."));
    }

private:
    template <typename>
    friend struct CommandAccessTokenTraits;

    ControlLease(
        abi::ControlAccessHostApi host,
        abi::ControlAccessView view) noexcept
        : _host(host), _view(view) {}

    [[nodiscard]] bool IsLive() const noexcept {
        if (!_view.Token.IsValid() || _view.Interface == nullptr ||
            _view.Instance == nullptr || _host.QueryOwner == nullptr) {
            return false;
        }
        ModuleGenerationOwner owner{};
        abi::ModuleError ignored{};
        return _host.QueryOwner(
                   _host.Context, _view.Token, &owner, &ignored) != 0 &&
               owner == _view.Owner;
    }

    void Reset() noexcept {
        if (_view.Token.IsValid() && _host.Release != nullptr) {
            abi::ModuleError ignored{};
            static_cast<void>(
                _host.Release(_host.Context, _view.Token, &ignored));
        }
        _view = {};
    }

    abi::ControlAccessHostApi _host{};
    abi::ControlAccessView _view{};
};

}  // namespace tye

#endif  // TYE_MODULE_CONTROL_ACCESS_HPP
