#ifndef TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_CONTEXT_HPP
#define TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_CONTEXT_HPP

// Public Scheduler contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Scheduler/include/Interface/tye/system/CommandAccess.hpp>
#include <ModuleSdk/include/Support/tye/common/Handle.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <ModuleManager/include/Support/tye/module/ControlAccess.hpp>
#include <ModuleManager/include/Support/tye/module/StructuredTask.hpp>
#include <ModuleManager/include/Support/tye/module/AsyncWork.hpp>
#include <Scheduler/include/Interface/tye/system/CommandIdentity.hpp>
#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceLoad.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceView.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceAccess.hpp>

namespace tye {

class ResourceManager;

struct CommandContextObjects final {
    void* Bind = nullptr;
    void* Run = nullptr;
};

struct CommandContextTable final {
    std::unordered_map<TypeId, CommandContextObjects> Entries;
};

class CommandBindContext;
class CommandRunContext;
namespace detail {
class CommandRunContextHostAccess;
class HostBuildContextAccess;
}
namespace abi {
class CAbiCommandContextAccess;
}

template <typename T>
struct CommandContextExtension {
    static T& Bind(CommandBindContext& context);
    static T& Run(CommandRunContext& context);
};

class CommandBindContext final {
public:
    CommandBindContext(
        LogicalCommandId command,
        std::shared_ptr<const CommandContextTable> contexts,
        std::shared_ptr<CommandBindingState> binding = {},
        ModuleGenerationOwner owner = {},
        std::span<const ModuleGenerationOwner> capabilityProviders = {},
        bool capabilityProviderScopeSpecified = false,
        TyeAbiHostExtensionQueryApi resourceLoads = {}) noexcept
        : _command(command),
          _contexts(std::move(contexts)),
          _binding(std::move(binding)),
          _owner(owner),
          _capabilityProviders(capabilityProviders),
          _capabilityProviderScopeSpecified(
              capabilityProviderScopeSpecified), _resourceLoads(resourceLoads) {}

    template <typename T>
    Result<ResourceLoadDeclaration<T>> DeclareLoad(ResourceAddress address) {
        static_assert(HasStableTypeId<T>);
        auto token = detail::DeclareResourceLoad(_resourceLoads, StableTypeIdOf<T>(), address.Value(), TYE_ABI_RESOURCE_LOAD_INDEPENDENT);
        if (!token) return Result<ResourceLoadDeclaration<T>>::Failure(token.GetError());
        return Result<ResourceLoadDeclaration<T>>::Success(ResourceLoadDeclaration<T>(token.Value()));
    }

    template <typename T>
    Result<ResourceReadOnlyLoadDeclaration<T>> DeclareLoadToRead(ResourceAddress address) {
        static_assert(HasStableTypeId<T>);
        auto token = detail::DeclareResourceLoad(_resourceLoads, StableTypeIdOf<T>(), address.Value(), TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY);
        if (!token) return Result<ResourceReadOnlyLoadDeclaration<T>>::Failure(token.GetError());
        return Result<ResourceReadOnlyLoadDeclaration<T>>::Success(ResourceReadOnlyLoadDeclaration<T>(token.Value()));
    }

    template<class T> Result<ResourcePreparedViewBinding<T>> DeclareView(
        const ResourceLoadDeclaration<T>& request, TyeResourceViewKeyV1 key) {
        return PrepareResourceView<T>(request._token, key);
    }
    template<class T> Result<ResourcePreparedViewBinding<T>> DeclareView(
        const ResourceReadOnlyLoadDeclaration<T>& request, TyeResourceViewKeyV1 key) {
        return PrepareResourceView<T>(request._token, key);
    }

    template <typename T>
    Result<ResourcePreparedReadBinding<T>> Read(const ResourceLoadDeclaration<T>& request) {
        return PrepareResourceRead<T>(request._token);
    }

    template<class T> Result<ResourceViewBinding<T>> DeclareView(const abi::ResourceHostApi& resources,
        Handle<T> handle, TyeResourceViewKeyV1 key) {
        return DeclareHandleView<T>(resources.Leases.ProviderIdentity, {handle.Index, handle.Generation}, key);
    }
    template<class T> Result<ResourceViewBinding<T>> DeclareView(const abi::ResourceHostApi& resources,
        ReadOnlyHandle<T> handle, TyeResourceViewKeyV1 key) {
        return DeclareHandleView<T>(resources.Leases.ProviderIdentity, {handle.Index, handle.Generation}, key);
    }
    template <typename T>
    Result<ResourcePreparedReadBinding<T>> Read(const ResourceReadOnlyLoadDeclaration<T>& request) {
        return PrepareResourceRead<T>(request._token);
    }
    template <typename T>
    Result<ResourcePreparedWriteBinding<T>> Write(const ResourceLoadDeclaration<T>& request) {
        auto access = detail::DeclareResourceNative<T>(_resourceLoads, request._token, TYE_ABI_ACCESS_WRITE);
        if (!access) return Result<ResourcePreparedWriteBinding<T>>::Failure(access.GetError());
        return Result<ResourcePreparedWriteBinding<T>>::Success(ResourcePreparedWriteBinding<T>(request._token));
    }

    template <typename T>
    decltype(auto) Get() {
        return CommandContextExtension<T>::Bind(*this);
    }

    template <typename T, typename Provider, typename Key>
    auto Read(Provider& provider, Key&& key) {
        return CommandAccessTraits<std::remove_cvref_t<Provider>>::
            template BindRead<T>(
                *this, provider, std::forward<Key>(key));
    }

    template <typename Target>
    auto Read(Target&& target) {
        return CommandAccessTraits<std::remove_cvref_t<Target>>::BindRead(
            *this, std::forward<Target>(target));
    }

    template <typename Provider, typename Key>
    auto Read(Provider& provider, Key&& key) {
        return CommandAccessTraits<std::remove_cvref_t<Provider>>::BindRead(
            *this, provider, std::forward<Key>(key));
    }

    template <typename T, typename Provider, typename Key>
    auto Write(Provider& provider, Key&& key) {
        return CommandAccessTraits<std::remove_cvref_t<Provider>>::
            template BindWrite<T>(
                *this, provider, std::forward<Key>(key));
    }

    template <typename Provider, typename Key>
    auto Write(Provider& provider, Key&& key) {
        return CommandAccessTraits<std::remove_cvref_t<Provider>>::BindWrite(
            *this, provider, std::forward<Key>(key));
    }

    template <typename Target>
    auto Write(Target&& target) {
        return CommandAccessTraits<std::remove_cvref_t<Target>>::BindWrite(
            *this, std::forward<Target>(target));
    }

    Result<void> DeclareAccess(
        CommandAccessKey key,
        CommandAccessMode mode,
        std::string debugName = {}) {
        if (_binding == nullptr) {
            return Result<void>::Failure(
                "scheduler.command_binding_unavailable",
                "The command binding recorder is unavailable.");
        }
        return _binding->Declare(
            _command, key, mode, std::move(debugName));
    }

    Result<void> AssociateScope(SchedulerScopeId scope) {
        if (_binding == nullptr) {
            return Result<void>::Failure(
                "scheduler.command_binding_unavailable",
                "The command binding recorder is unavailable.");
        }
        return _binding->AssociateScope(scope);
    }

    template <TypedControlApi TApi>
    Result<ControlBinding<TApi>> BindControl(
        const ControlTarget<TApi>& target,
        abi::AccessMode access) {
        if (_binding == nullptr || !target.IsValid()) {
            return Result<ControlBinding<TApi>>::Failure(
                "control.access_context_unavailable",
                "The Command has no valid typed Control access context.");
        }
        abi::ControlAccessRequest request{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ControlAccessRequest)),
            .Scope = target._scope,
            .Access = access,
            .Type = static_cast<TypeId>(TApi::TyeControlType),
            .World = target._world,
            .InterfaceVersion = static_cast<std::uint32_t>(
                TApi::TyeInterfaceVersion),
            .InterfaceSize = static_cast<std::uint32_t>(sizeof(TApi)),
            .ContractHash = static_cast<std::uint64_t>(TApi::TyeContractHash),
            .Execution = abi::ExecutionContextIdentity{
                .CommandHost = _command.Host,
                .CommandSlot = _command.Slot,
                .CommandGeneration = _command.Generation,
            },
        };
        abi::ControlAccessToken token{};
        abi::ModuleError error{};
        const auto& declarations = _controlDeclarations &&
                _controlDeclarations->ProviderIdentity == target._host.ProviderIdentity
            ? *_controlDeclarations : target._host;
        if (declarations.Declare(
                declarations.Context, &request, &token, &error) == 0) {
            return Result<ControlBinding<TApi>>::Failure(Error::FromBuffers(error.Code, error.Message,
                "control.access_declare_failed", "Core rejected the typed Control declaration."));
        }
        ModuleGenerationOwner provider{};
        if (target._host.QueryOwner(
                target._host.Context, token, &provider, &error) == 0) {
            const auto failure = Error::FromBuffers(error.Code, error.Message,
                "control.access_owner_unavailable", "Core could not verify the typed Control provider owner.");
            abi::ModuleError ignored{};
            static_cast<void>(target._host.Release(
                target._host.Context, token, &ignored));
            return Result<ControlBinding<TApi>>::Failure(failure);
        }
        const auto mix = [](std::uint64_t left, std::uint64_t right) noexcept {
            left ^= right + 0x9e3779b97f4a7c15ull + (left << 6u) +
                    (left >> 2u);
            return left == 0 ? 1 : left;
        };
        std::uint64_t providerKey = target._host.ProviderIdentity;
        providerKey = mix(providerKey, provider.Module.Index);
        providerKey = mix(providerKey, provider.Module.Generation);
        providerKey = mix(providerKey, provider.CodeGeneration);
        std::uint64_t objectKey = mix(
            static_cast<std::uint64_t>(target._scope),
            static_cast<std::uint64_t>(target._world.Index) << 32u |
                target._world.Generation);
        objectKey = mix(
            objectKey, static_cast<std::uint64_t>(TApi::TyeControlType));
        auto declared = DeclareAccess(
            CommandAccessKey{
                ControlCommandAccessDomain,
                providerKey,
                objectKey,
                static_cast<TypeId>(TApi::TyeControlType)},
            access == abi::AccessMode::Write ? CommandAccessMode::Write
                                             : CommandAccessMode::Read,
            "typed-control");
        if (declared) {
            declared = _binding->DeclareControl(
                _command,
                static_cast<TypeId>(TApi::TyeControlType),
                provider,
                static_cast<std::uint64_t>(TApi::TyeContractHash));
        }
        if (!declared) {
            static_cast<void>(
                target._host.Release(target._host.Context, token, &error));
            return Result<ControlBinding<TApi>>::Failure(declared.GetError());
        }
        return Result<ControlBinding<TApi>>::Success(ControlBinding<TApi>(
            target._host, token, provider, access));
    }

    template <typename T>
    T& Require() {
        using Value = std::remove_cv_t<T>;
        static_assert(
            HasStableTypeId<Value>,
            "Command Context capabilities must declare TyeStableTypeName.");
        auto* value = Resolve(StableTypeIdOf<Value>());
        if (value == nullptr) {
            throw std::runtime_error(
                "The Command requested an unavailable Context capability.");
        }
        return *static_cast<T*>(value);
    }

    template <CapabilityInterface T>
    Result<CapabilityRead<T>> RequireCapability() {
        auto* capabilities = static_cast<CapabilityContext*>(
            Resolve(StableTypeIdOf<CapabilityContext>()));
        if (capabilities == nullptr) {
            return Result<CapabilityRead<T>>::Failure(
                "module.capability_context_unavailable",
                "The command host did not provide a capability context.");
        }
        auto capability = capabilities->BindForCommand<T>(
            _command,
            _capabilityProviders,
            _capabilityProviderScopeSpecified);
        if (!capability || _binding == nullptr) {
            return capability;
        }
        const auto declared = _binding->DeclareCapability(
            _command,
            static_cast<TypeId>(T::TyeCapabilityId),
            capability.Value().ProviderOwner(),
            capability.Value().ContractRevision());
        if (!declared) {
            return Result<CapabilityRead<T>>::Failure(declared.GetError());
        }
        return capability;
    }

    Result<CapabilityLeaseData> RequireCapabilityData(const CapabilityRequirement& requirement) {
        auto* capabilities = static_cast<CapabilityContext*>(
            Resolve(StableTypeIdOf<CapabilityContext>()));
        if (!capabilities || !_binding) return Result<CapabilityLeaseData>::Failure(
            "module.capability_context_unavailable", "The command host did not supply a capability binding context.");
        auto lease = capabilities->AcquireForBinding(requirement, _capabilityProviders,
            _capabilityProviderScopeSpecified);
        if (!lease) return lease;
        auto declared = _binding->DeclareCapability(_command, requirement.Capability,
            lease.Value().Owner, lease.Value().ContractRevision);
        if (!declared) return Result<CapabilityLeaseData>::Failure(declared.GetError());
        return lease;
    }

    [[nodiscard]] void* Resolve(TypeId type) const noexcept {
        if (_contexts == nullptr) {
            return nullptr;
        }
        const auto found = _contexts->Entries.find(type);
        return found == _contexts->Entries.end() ? nullptr : found->second.Bind;
    }

    void Reject(std::string_view code, std::string_view message) {
        _diagnostics.push_back(Error{std::move(code), std::move(message)});
    }

    [[nodiscard]] LogicalCommandId Command() const noexcept {
        return _command;
    }
    [[nodiscard]] const std::vector<Error>& Diagnostics() const noexcept {
        return _diagnostics;
    }
    [[nodiscard]] std::shared_ptr<const CommandContextTable> Contexts() const {
        return _contexts;
    }

private:
    friend struct HostBuildContext;
    friend class detail::HostBuildContextAccess;
    // Borrowed only for the synchronous Host Bind call, never retained by a plan.
    const abi::ControlAccessHostApi* _controlDeclarations = nullptr;
    friend class AccessRegistry;
    friend struct CommandAccessTraits<ResourceManager>;
    friend struct CommandAccessTraits<abi::ResourceHostApi>;

    template<class T> Result<ResourceViewBinding<T>> DeclareHandleView(std::uint64_t provider,
        TyeAbiHandle handle, TyeResourceViewKeyV1 key) {
        auto api = detail::QueryAccessTable<TyeResourceBindingHostV1>(_resourceLoads,
            TYE_RESOURCE_BINDING_INTERFACE_ID, TYE_RESOURCE_BINDING_CONTRACT_HASH);
        if (!api) return Result<ResourceViewBinding<T>>::Failure(api.GetError());
        if (!api.Value().Declare) return Result<ResourceViewBinding<T>>::Failure("resource.binding_contract_invalid", "Missing declaration operation.");
        TyeResourceBindingRequestV1 request{}; request.StructSize = sizeof(request); request.Mode = TYE_ABI_ACCESS_READ;
        request.Provider = provider; request.StableType = StableTypeIdOf<T>(); request.Resource = handle;
        request.Representation = TYE_ACCESS_REPRESENTATION_STABLE_VIEW; request.VersionPolicy = TYE_RESOURCE_VERSION_CAPTURE; request.ViewKey = key;
        TyeAccessGrant grant{}; TyeAbiModuleError error{};
        if (!api.Value().Declare(api.Value().Header.Context, &request, &grant, &error)) {
            auto e = detail::ResourceLoadError(error); return Result<ResourceViewBinding<T>>::Failure(e);
        }
        if (!grant.Provider || !grant.Generation)
            return Result<ResourceViewBinding<T>>::Failure("resource.binding_contract_invalid", "Missing declared View grant.");
        return Result<ResourceViewBinding<T>>::Success(ResourceViewBinding<T>(grant, handle, key, _command));
    }

    template<class T> Result<ResourcePreparedViewBinding<T>> PrepareResourceView(
        TyeAbiOpaqueHandle token, TyeResourceViewKeyV1 key) {
        auto api = detail::QueryResourceView(_resourceLoads);
        if (!api) return Result<ResourcePreparedViewBinding<T>>::Failure(api.GetError());
        TyeAbiResourceViewRequestV1 request{};
        request.StructSize = sizeof(request); request.Access = TYE_ABI_ACCESS_READ;
        request.Acquisition = token; request.StableType = StableTypeIdOf<T>(); request.Key = key;
        TyeAbiModuleError error{};
        if (!api.Value().Declare(api.Value().Context, &request, &error)) {
            auto e = detail::ResourceLoadError(error);
            return Result<ResourcePreparedViewBinding<T>>::Failure(e);
        }
        return Result<ResourcePreparedViewBinding<T>>::Success(ResourcePreparedViewBinding<T>(token, key));
    }

    template <typename T>
    Result<ResourcePreparedReadBinding<T>> PrepareResourceRead(TyeAbiOpaqueHandle token) {
        auto access = detail::DeclareResourceNative<T>(_resourceLoads, token, TYE_ABI_ACCESS_READ);
        if (!access) return Result<ResourcePreparedReadBinding<T>>::Failure(access.GetError());
        return Result<ResourcePreparedReadBinding<T>>::Success(ResourcePreparedReadBinding<T>(token));
    }

    Result<void> DeclareHostVerifiedAccess(
        CommandAccessKey key,
        CommandAccessMode mode,
        std::string debugName,
        CommandAccessLayoutEvidence layout) {
        if (_binding == nullptr) {
            return Result<void>::Failure(
                "scheduler.command_binding_unavailable",
                "The command binding recorder is unavailable.");
        }
        return _binding->Declare(
            _command,
            key,
            mode,
            std::move(debugName),
            layout);
    }

    LogicalCommandId _command;
    std::shared_ptr<const CommandContextTable> _contexts;
    std::shared_ptr<CommandBindingState> _binding;
    ModuleGenerationOwner _owner;
    std::span<const ModuleGenerationOwner> _capabilityProviders;
    bool _capabilityProviderScopeSpecified = false;
    TyeAbiHostExtensionQueryApi _resourceLoads{};
    std::vector<Error> _diagnostics;
};

class CommandRunContext final {
public:
    ~CommandRunContext() noexcept {
        _nativeCallback.reset();
        for (const auto& host : _controlLeaseHosts) {
            host.EndExecution(host.Context, &_execution);
        }
        for (const auto& host : _resourceLeaseHosts) {
            host.EndExecution(host.Context, &_execution);
        }
    }

    CommandRunContext(const CommandRunContext&) = delete;
    CommandRunContext& operator=(const CommandRunContext&) = delete;
    CommandRunContext(CommandRunContext&&) = delete;
    CommandRunContext& operator=(CommandRunContext&&) = delete;

    Result<StructuredTaskContext> Tasks() {
        if (!_nativeCallback) {
            try { _nativeCallback = std::make_shared<unsigned char>(0); }
            catch (...) { return Result<StructuredTaskContext>::Failure("task.sdk_callback_allocation_failed", "Cannot track callback lifetime."); }
        }
        return StructuredTaskContext::FromCommand(_resourceLoads, _nativeCallback);
    }

    Result<AsyncWorkContext> Work() {
        if (!_nativeCallback) {
            try { _nativeCallback = std::make_shared<unsigned char>(0); }
            catch (...) { return Result<AsyncWorkContext>::Failure("work.sdk_callback_allocation_failed", "Cannot track callback lifetime."); }
        }
        return Result<AsyncWorkContext>::Success(AsyncWorkContext(_resourceLoads, _asyncExecution, _nativeCallback));
    }

    template <typename T>
    Result<Handle<T>> Resolve(const ResourceLoadDeclaration<T>& request) {
        auto value = detail::ResolveResourceLoad(_resourceLoads, request._token, TYE_ABI_RESOURCE_LOAD_INDEPENDENT);
        if (!value) return Result<Handle<T>>::Failure(value.GetError());
        return Result<Handle<T>>::Success({value.Value().Resource.Index, value.Value().Resource.Generation});
    }
    template <typename T>
    Result<ReadOnlyHandle<T>> Resolve(const ResourceReadOnlyLoadDeclaration<T>& request) {
        auto value = detail::ResolveResourceLoad(_resourceLoads, request._token, TYE_ABI_RESOURCE_LOAD_SHARED_READ_ONLY);
        if (!value) return Result<ReadOnlyHandle<T>>::Failure(value.GetError());
        return Result<ReadOnlyHandle<T>>::Success({value.Value().Resource.Index, value.Value().Resource.Generation});
    }
    template <typename T>
    Result<void> Release(const ResourceLoadDeclaration<T>& request) {
        return detail::ReleaseResourceLoad(_resourceLoads, request._token);
    }
    template <typename T>
    Result<void> Release(const ResourceReadOnlyLoadDeclaration<T>& request) {
        return detail::ReleaseResourceLoad(_resourceLoads, request._token);
    }

    template <typename T>
    decltype(auto) Get() {
        return CommandContextExtension<T>::Run(*this);
    }

    template <typename Token>
    auto Read(Token& token) {
        return CommandAccessTokenTraits<std::remove_cvref_t<Token>>::Read(
            *this, token);
    }

    template<class T> Result<ResourcePreparedLease<const T>> Read(ResourcePreparedReadBinding<T>& binding) {
        return BorrowPrepared<const T>(binding._token, TYE_ABI_ACCESS_READ);
    }
    template<class T> Result<ResourcePreparedLease<T>> Write(ResourcePreparedWriteBinding<T>& binding) {
        return BorrowPrepared<T>(binding._token, TYE_ABI_ACCESS_WRITE);
    }

    template<class T> Result<ResourceViewLease<T>> BorrowView(const ResourcePreparedViewBinding<T>& binding) {
        auto api = detail::QueryResourceView(_resourceLoads);
        if (!api) return Result<ResourceViewLease<T>>::Failure(api.GetError());
        std::shared_ptr<detail::SdkViewLifetime> lifetime;
        try {
            if (!_nativeCallback) _nativeCallback = std::make_shared<unsigned char>(0);
            lifetime = std::make_shared<detail::SdkViewLifetime>();
            lifetime->Callback = _nativeCallback;
        } catch (...) {
            return Result<ResourceViewLease<T>>::Failure("resource.view_marker_allocation_failed", "Cannot track callback-local view lifetime.");
        }
        TyeAbiResourceViewV1 view{}; view.StructSize = sizeof(view);
        TyeAbiModuleError error{};
        if (!api.Value().Borrow(api.Value().Context, binding._token, &view, &error)) {
            auto e = detail::ResourceLoadError(error);
            return Result<ResourceViewLease<T>>::Failure(e);
        }
        // Adopt before any validation/error construction. Every subsequent
        // exception or refusal uses the same noexcept exactly-once cleanup.
        ResourceViewLease<T> lease(api.Value(), view, std::move(lifetime));
        if (!detail::SdkViewValid(view, StableTypeIdOf<T>(), binding._key))
            return Result<ResourceViewLease<T>>::Failure("resource.view_contract_invalid", "View does not match its prepared binding.");
        return Result<ResourceViewLease<T>>::Success(std::move(lease));
    }

    template<class T> Result<ResourceViewLease<T>> BorrowView(const ResourceViewBinding<T>& binding) {
        if (binding._command != _command) return detail::SdkViewStale<ResourceViewLease<T>>();
        if (!_nativeCallback) {
            try { _nativeCallback = std::make_shared<unsigned char>(0); }
            catch (...) { return Result<ResourceViewLease<T>>::Failure("resource.callback_allocation_failed", "Cannot track callback."); }
        }
        return ResourceViewLease<T>::Borrow(_resourceLoads, _nativeCallback, binding);
    }

    template <typename Token>
    auto Write(Token& token) {
        return CommandAccessTokenTraits<std::remove_cvref_t<Token>>::Write(
            *this, token);
    }

    template <typename Token, typename Intent>
    auto Write(Token& token, Intent&& intent) {
        return CommandAccessTokenTraits<std::remove_cvref_t<Token>>::Write(
            *this, token, std::forward<Intent>(intent));
    }

    template <typename T>
    T& Require() {
        using Value = std::remove_cv_t<T>;
        static_assert(
            HasStableTypeId<Value>,
            "Command Context capabilities must declare TyeStableTypeName.");
        auto* value = Resolve(StableTypeIdOf<Value>());
        if (value == nullptr) {
            throw std::runtime_error(
                "The Command requested an unavailable Context capability.");
        }
        return *static_cast<T*>(value);
    }

    [[nodiscard]] void* Resolve(TypeId type) const noexcept {
        if (_contexts == nullptr) {
            return nullptr;
        }
        const auto found = _contexts->Entries.find(type);
        return found == _contexts->Entries.end() ? nullptr : found->second.Run;
    }

    [[nodiscard]] LogicalCommandId Command() const noexcept {
        return _command;
    }
    [[nodiscard]] abi::ExecutionContextIdentity Execution() const noexcept {
        return _execution;
    }

private:
    friend class detail::CommandRunContextHostAccess;
    friend class abi::CAbiCommandContextAccess;
    template <typename>
    friend struct CommandAccessTokenTraits;

    template<class T> Result<ResourcePreparedLease<T>> BorrowPrepared(TyeAbiOpaqueHandle token, std::uint32_t access) {
        auto api = detail::QueryResourceNative(_resourceLoads);
        if (!api) return Result<ResourcePreparedLease<T>>::Failure(api.GetError());
        if (!_nativeCallback) {
            try { _nativeCallback = std::make_shared<unsigned char>(0); }
            catch (...) { return Result<ResourcePreparedLease<T>>::Failure("resource.native_callback_allocation_failed", "Cannot track callback lifetime."); }
        }
        TyeAbiResourceNativeViewV1 view{}; view.StructSize = sizeof(view);
        TyeAbiModuleError error{};
        if (!api.Value().Borrow(api.Value().Context, token, &view, &error)) {
            auto failure = detail::ResourceLoadError(error);
            return Result<ResourcePreparedLease<T>>::Failure(failure);
        }
        if (view.StructSize < sizeof(view) || !view.Token.Id || !view.Token.Provider || !view.Payload ||
            view.StableType != StableTypeIdOf<std::remove_const_t<T>>() || view.Access != access || !view.PayloadRevision ||
            view.PayloadSize != sizeof(T) || view.PayloadAlignment != alignof(T) ||
            std::any_of(std::begin(view.Reserved), std::end(view.Reserved), [](auto v) { return v != 0; })) {
            api.Value().Release(api.Value().Context, view.Token, &error);
            return Result<ResourcePreparedLease<T>>::Failure("resource.native_contract_invalid", "Native result does not match the prepared binding.");
        }
        return Result<ResourcePreparedLease<T>>::Success(ResourcePreparedLease<T>(api.Value(), view, _nativeCallback));
    }
    std::shared_ptr<void> _nativeCallback;

    CommandRunContext(
        LogicalCommandId command,
        std::shared_ptr<const CommandContextTable> contexts,
        abi::ExecutionContextIdentity execution,
        std::uint64_t planGeneration = 0,
        std::uint64_t partition = 0,
        ModuleGenerationOwner owner = {},
        WorldHandle world = {}) noexcept
        : _command(command),
          _contexts(std::move(contexts)),
          _execution(execution),
          _planGeneration(planGeneration),
          _partition(partition),
          _owner(owner),
          _world(world) {}

    bool RegisterControlLeaseHost(
        const abi::ControlAccessHostApi& host) noexcept {
        const auto known = std::find_if(
            _controlLeaseHosts.begin(),
            _controlLeaseHosts.end(),
            [&](const auto& candidate) {
                return candidate.ProviderIdentity == host.ProviderIdentity &&
                       candidate.Context == host.Context;
            });
        if (known != _controlLeaseHosts.end()) return true;
        try {
            _controlLeaseHosts.push_back(host);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool RegisterResourceLeaseHost(
        const abi::ResourceLeaseHostApi& host) noexcept {
        const auto known = std::find_if(
            _resourceLeaseHosts.begin(),
            _resourceLeaseHosts.end(),
            [&](const auto& candidate) {
                return candidate.ProviderIdentity == host.ProviderIdentity &&
                       candidate.Context == host.Context;
            });
        if (known != _resourceLeaseHosts.end()) return true;
        try {
            _resourceLeaseHosts.push_back(host);
            return true;
        } catch (...) {
            return false;
        }
    }

    LogicalCommandId _command;
    std::shared_ptr<const CommandContextTable> _contexts;
    abi::ExecutionContextIdentity _execution{};
    std::uint64_t _planGeneration = 0;
    std::uint64_t _partition = 0;
    ModuleGenerationOwner _owner;
    WorldHandle _world;
    TyeAbiExecutionIdentity _asyncExecution{};
    TyeAbiHostExtensionQueryApi _resourceLoads{};
    std::vector<abi::ControlAccessHostApi> _controlLeaseHosts;
    std::vector<abi::ResourceLeaseHostApi> _resourceLeaseHosts;
};

template <typename T>
struct CommandAccessTraits<ResourceLoadDeclaration<T>> final {
    static auto BindRead(CommandBindContext& context, const ResourceLoadDeclaration<T>& request) {
        return context.Read(request);
    }
    static auto BindWrite(CommandBindContext& context, const ResourceLoadDeclaration<T>& request) {
        return context.Write(request);
    }
};

template <typename T>
struct CommandAccessTraits<ResourceReadOnlyLoadDeclaration<T>> final {
    static auto BindRead(CommandBindContext& context, const ResourceReadOnlyLoadDeclaration<T>& request) {
        return context.Read(request);
    }
};

template <TypedControlApi TApi>
struct CommandAccessTraits<ControlTarget<TApi>> final {
    static Result<ControlBinding<TApi>> BindRead(
        CommandBindContext& context,
        const ControlTarget<TApi>& target) {
        return context.BindControl(target, abi::AccessMode::Read);
    }

    static Result<ControlBinding<TApi>> BindWrite(
        CommandBindContext& context,
        const ControlTarget<TApi>& target) {
        return context.BindControl(target, abi::AccessMode::Write);
    }
};

template <TypedControlApi TApi>
struct CommandAccessTokenTraits<ControlBinding<TApi>> final {
    static Result<ControlLease<TApi>> Read(
        CommandRunContext& context,
        ControlBinding<TApi>& binding) {
        return Resolve(context, binding, abi::AccessMode::Read);
    }

    static Result<ControlLease<TApi>> Write(
        CommandRunContext& context,
        ControlBinding<TApi>& binding) {
        return Resolve(context, binding, abi::AccessMode::Write);
    }

private:
    static Result<ControlLease<TApi>> Resolve(
        CommandRunContext& context,
        ControlBinding<TApi>& binding,
        abi::AccessMode requested) {
        if (!binding.IsValid() || binding._access != requested ||
            !context.Execution().IsValid()) {
            return Result<ControlLease<TApi>>::Failure(
                "control.lease_context_mismatch",
                "The typed Control binding does not belong to this access or execution context.");
        }
        abi::ControlAccessView view{
            .StructSize = static_cast<std::uint32_t>(
                sizeof(abi::ControlAccessView))};
        abi::ModuleError error{};
        const auto execution = context.Execution();
        if (!context.RegisterControlLeaseHost(binding._host)) {
            return Result<ControlLease<TApi>>::Failure(
                "control.execution_tracking_failed",
                "Core could not track the typed Control borrow for callback-scoped release.");
        }
        if (binding._host.Resolve(
                binding._host.Context,
                binding._token,
                &execution,
                &view,
                &error) == 0) {
            return Result<ControlLease<TApi>>::Failure(Error::FromBuffers(error.Code, error.Message,
                "control.lease_resolve_failed", "Core rejected the typed Control lease resolution."));
        }
        if (view.Owner != binding._owner ||
            view.InterfaceVersion != TApi::TyeInterfaceVersion ||
            view.InterfaceSize != sizeof(TApi) ||
            view.ContractHash != TApi::TyeContractHash ||
            view.Interface == nullptr || view.Instance == nullptr ||
            !view.Token.IsValid()) {
            static_cast<void>(binding._host.Release(
                binding._host.Context, view.Token, &error));
            return Result<ControlLease<TApi>>::Failure(
                "control.lease_contract_mismatch",
                "Core returned a typed Control lease with inconsistent frozen evidence.");
        }
        return Result<ControlLease<TApi>>::Success(
            ControlLease<TApi>(binding._host, view));
    }
};

template <CapabilityInterface T>
struct CommandAccessTokenTraits<CapabilityRead<T>> {
    static Result<CapabilityLease<T>> Read(
        CommandRunContext& context,
        CapabilityRead<T>& token) {
        if (!token.IsValid() || token._command != context.Command()) {
            return Result<CapabilityLease<T>>::Failure(
                "module.capability_credential_owner_mismatch",
                "A capability credential can be used only by its binding command.");
        }
        return Result<CapabilityLease<T>>::Success(token._lease);
    }
};

template <typename T>
T& CommandContextExtension<T>::Bind(CommandBindContext& context) {
    return context.template Require<T>();
}

template <typename T>
T& CommandContextExtension<T>::Run(CommandRunContext& context) {
    return context.template Require<T>();
}

}  // namespace tye

#endif  // TYE_CORE_SCHEDULER_CORE_COMMAND_COMMAND_CONTEXT_HPP
