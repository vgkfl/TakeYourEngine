#include <WorldManager/include/coreOnly/tye/world/AccessCAbiBridge.hpp>
#include <WorldManager/include/coreOnly/tye/world/AccessRegistry.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceLoadScope.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <algorithm>
#include <cstring>
#include <string_view>

namespace tye {
namespace {
thread_local AccessBindInvocation* ActiveBind = nullptr;
void Error(TyeAbiModuleError* output, std::string_view code, std::string_view message) noexcept {
    if (!output) return;
    *output = {};
    std::memcpy(output->Code, code.data(), std::min(sizeof(output->Code) - 1, code.size()));
    std::memcpy(output->Message, message.data(), std::min(sizeof(output->Message) - 1, message.size()));
}
template<class Operation>
std::uint32_t BindCall(TyeAbiModuleError* error, Operation&& operation) noexcept {
    if (error) *error = {};
    return detail::InvokeCAbi(error, "access.bridge_failed", "The Host could not complete this binding operation.", [&]() -> std::uint32_t {
        auto result = operation();
        if (result) return 1;
        if (error) result.GetError().WriteToBuffers(error->Code, error->Message);
        return 0;
    });
}
template<class Operation>
std::uint32_t ProviderCall(void* context, TyeAbiModuleError* error, Operation&& operation) noexcept {
    if (error) *error = {};
    return detail::InvokeCAbi(error, "access.bridge_failed", "The Host could not complete this operation.", [&]() -> std::uint32_t {
        auto provider = AccessRegistry::ResolveProvider(context);
        if (!provider) {
            Error(error, provider.GetError().Code(), provider.GetError().Message());
            return 0;
        }
        auto result = operation(provider.Value());
        if (result) return 1;
        Error(error, result.GetError().Code(), result.GetError().Message());
        return 0;
    });
}
AccessBackingHandle Backing(TyeBacking value) noexcept { return {value.Index, value.Generation, value.Provider}; }
TyeBacking Backing(AccessBackingHandle value) noexcept { return {value.Index, value.Generation, value.Provider}; }
std::uint32_t TYE_ABI_CALL Register(void* context, const TyeNativeBackingV1* descriptor,
    TyeBacking* output, TyeAbiModuleError* error) {
    return ProviderCall(context, error, [&](AccessRegistry& provider) -> Result<void> {
        if (!descriptor || !output) return Result<void>::Failure("access.invalid_descriptor", "Registration needs a complete descriptor and output.");
        auto registered = provider.RegisterProviderNative(*descriptor);
        if (!registered) return Result<void>::Failure(registered.GetError());
        *output = Backing(registered.Value());
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL Alias(void* context, TyeBacking backing, std::uint64_t offset,
    std::uint64_t length, TyeBacking* output, TyeAbiModuleError* error) {
    return ProviderCall(context, error, [&](AccessRegistry& provider) -> Result<void> {
        if (!output) return Result<void>::Failure("access.invalid_output", "Alias needs output storage.");
        auto alias = provider.Alias(provider.ProviderSession()->Owner(), Backing(backing), offset, length);
        if (!alias) return Result<void>::Failure(alias.GetError());
        *output = Backing(alias.Value()); return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL Revoke(void* context, TyeBacking backing, TyeAbiModuleError* error) {
    return ProviderCall(context, error, [&](AccessRegistry& provider) {
        return provider.Revoke(provider.ProviderSession()->Owner(), Backing(backing));
    });
}
std::uint32_t TYE_ABI_CALL Release(void* context, TyeBacking backing, TyeAbiModuleError* error) {
    return ProviderCall(context, error, [&](AccessRegistry& provider) {
        return provider.Release(provider.ProviderSession()->Owner(), Backing(backing));
    });
}
TyeAccessProviderV1 ProviderTable(void* context) noexcept {
    return {{sizeof(TyeAccessProviderV1), TYE_ACCESS_PROVIDER_VERSION, TYE_ACCESS_PROVIDER_INTERFACE_ID,
        TYE_ACCESS_PROVIDER_CONTRACT_HASH, TYE_ABI_HOST_SCOPE_OBJECT, TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE,
        context}, &Register, &Alias, &Revoke, &Release};
}
}

std::uint32_t QueryAccessProviderExtension(void* context, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t outputSize, TyeAbiModuleError* error) noexcept {
    return ProviderCall(context, error, [&](AccessRegistry&) -> Result<void> {
        constexpr auto prefix = sizeof(TyeHostTableHeaderV1);
        if (!request || request->StructSize < sizeof(*request) || !request->MinimumVersion ||
            request->MinimumVersion > TYE_ACCESS_PROVIDER_VERSION || request->Scope != TYE_ABI_HOST_SCOPE_OBJECT ||
            request->InterfaceId != TYE_ACCESS_PROVIDER_INTERFACE_ID || request->ContractHash != TYE_ACCESS_PROVIDER_CONTRACT_HASH ||
            request->MinimumStructSize < prefix || request->MinimumStructSize > sizeof(TyeAccessProviderV1) ||
            (request->MinimumStructSize - prefix) % sizeof(void*) ||
            request->Reserved[0] || request->Reserved[1] || !output || outputSize < request->MinimumStructSize)
            return Result<void>::Failure("host.extension_query_rejected", "The Provider table request is incompatible.");
        const auto table = ProviderTable(context);
        const auto bytes = std::min<std::size_t>(outputSize, sizeof(table));
        std::memcpy(output, &table, bytes - (bytes - prefix) % sizeof(void*));
        return Result<void>::Success();
    });
}

TyeAccessBindV1 AccessBindInvocation::Table(void* context) noexcept {
    return {{sizeof(TyeAccessBindV1), TYE_ACCESS_BIND_VERSION, TYE_ACCESS_BIND_INTERFACE_ID,
        TYE_ACCESS_BIND_CONTRACT_HASH, TYE_ABI_HOST_SCOPE_COMMAND_BIND, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK,
        context}, &FromResource, &Bind};
}
TyeResourceBindingHostV1 AccessBindInvocation::ResourceTable(void* context) noexcept {
    return {{sizeof(TyeResourceBindingHostV1), TYE_RESOURCE_BINDING_VERSION, TYE_RESOURCE_BINDING_INTERFACE_ID,
        TYE_RESOURCE_BINDING_CONTRACT_HASH, TYE_ABI_HOST_SCOPE_COMMAND_BIND, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK,
        context}, &DeclareResourceBinding};
}
void AccessBindInvocation::AppendHostInterfaces(std::vector<HostInterfaceContract>& output) {
    const auto bind = Table(nullptr); const auto resource = ResourceTable(nullptr);
    if (bind.FromResource && bind.Bind) {
        const auto& h = bind.Header; output.push_back({h.InterfaceId, h.ContractHash, h.InterfaceVersion, h.StructSize, h.Scope,
            h.Lifetime, sizeof(TyeHostTableHeaderV1), sizeof(void*), HostInterfaceContract::Acquisition::Query, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT});
    }
    if (resource.Declare) {
        const auto& h = resource.Header; output.push_back({h.InterfaceId, h.ContractHash, h.InterfaceVersion, h.StructSize, h.Scope,
            h.Lifetime, sizeof(TyeHostTableHeaderV1), sizeof(void*), HostInterfaceContract::Acquisition::Query, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT});
    }
}
void AppendAccessHostInterfaces(std::vector<HostInterfaceContract>& output) {
    const auto table = ProviderTable(nullptr);
    if (table.RegisterNative && table.Alias && table.Revoke && table.Release) {
        const auto& h = table.Header; output.push_back({h.InterfaceId, h.ContractHash, h.InterfaceVersion, h.StructSize, h.Scope,
            h.Lifetime, sizeof(TyeHostTableHeaderV1), sizeof(void*), HostInterfaceContract::Acquisition::Query, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT});
    }
    AccessBindInvocation::AppendHostInterfaces(output);
}

AccessBindInvocation::AccessBindInvocation(AccessRegistry* directory, CommandBindContext& command,
    ResourceLoadInvocation& loads, ModuleGenerationOwner owner, const AsyncRuntimeGrant& grant,
    TyeAbiHostExtensionQueryApi fallback) noexcept
    : _directory(directory), _command(command), _loads(loads), _owner(owner), _grant(grant),
      _fallback(fallback), _previous(ActiveBind), _identity([&] {
          if (auto* key = HostCallbackContext<ResourceLoadInvocation>::Context(loads))
              return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(key));
          return loads.CallbackRequests ? std::uint64_t{0} : AllocateHostInvocationIdentity();
      }()),
      _execution(HostCallbackContext<ResourceLoadInvocation>::Context(loads) ?
          HostCallbackExecutionScope::CurrentIdentity() : _identity) {
    ActiveBind = this;
}
AccessBindInvocation::~AccessBindInvocation() { Finish(); }
void AccessBindInvocation::Finish() noexcept {
    if (!_active) return;
    _active = false;
    ActiveBind = _previous;
    for (std::size_t i = 0; i < _sourceCount; ++i) {
        try { static_cast<void>(_directory->Release(_owner, _sources[i])); } catch (...) {}
    }
    _sourceCount = 0;
    _execution.Finish();
}
AccessBindInvocation* AccessBindInvocation::Resolve(void* context) noexcept {
    const auto identity = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(context));
    return identity && ActiveBind && ActiveBind->_active && ActiveBind->_loads.RequestsOpen() && ActiveBind->_execution.IsCurrent() &&
        ActiveBind->_identity == identity ? ActiveBind : nullptr;
}
bool AccessBindInvocation::Available() const noexcept {
    return _directory && _directory->CommandAvailable() && _grant.IsValid() &&
        _grant.PlanFingerprint == ComputeAsyncRuntimePlanFingerprint(_owner, _grant) &&
        HasAsyncHostFeature(_grant.GrantedFeatures, AsyncHostFeature::AccessGrant) &&
        _loads.Owner == _owner && _loads.Command == _command.Command();
}
TyeAbiHostExtensionQueryApi AccessBindInvocation::QueryApi() const noexcept {
    auto query = _fallback;
    query.Context = reinterpret_cast<void*>(static_cast<std::uintptr_t>(_identity));
    query.QueryExtension = &Query;
    return query;
}
std::uint32_t TYE_ABI_CALL AccessBindInvocation::Query(void* context, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t size, TyeAbiModuleError* error) {
    auto* active = Resolve(context);
    const bool completeRequest = request && request->StructSize >= sizeof(*request);
    if (active && completeRequest && request->InterfaceId != TYE_ACCESS_BIND_INTERFACE_ID &&
        request->InterfaceId != TYE_RESOURCE_BINDING_INTERFACE_ID && active->_fallback.QueryExtension)
        return active->_fallback.QueryExtension(active->_fallback.Context, request, output, size, error);
    return BindCall(error, [&]() -> Result<void> {
        if (!active || !active->Available())
            return Result<void>::Failure("host.extension_unavailable", "Access binding requires the actual granted Command callback.");
        constexpr auto prefix = sizeof(TyeHostTableHeaderV1);
        const bool complete = completeRequest && request->InterfaceId == TYE_RESOURCE_BINDING_INTERFACE_ID;
        const auto tableSize = complete ? sizeof(TyeResourceBindingHostV1) : sizeof(TyeAccessBindV1);
        if (!completeRequest || !active->_grant.Selection ||
            !active->_grant.Selection->Allows(request->InterfaceId, request->ContractHash, 1,
                TYE_ABI_HOST_SCOPE_COMMAND_BIND, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK))
            return Result<void>::Failure("host.extension_query_rejected", "The Bind contract was not selected.");
        if (!request->MinimumVersion ||
            request->MinimumVersion > (complete ? TYE_RESOURCE_BINDING_VERSION : TYE_ACCESS_BIND_VERSION) ||
            (!complete && request->InterfaceId != TYE_ACCESS_BIND_INTERFACE_ID) ||
            request->ContractHash != (complete ? TYE_RESOURCE_BINDING_CONTRACT_HASH : TYE_ACCESS_BIND_CONTRACT_HASH) ||
            request->Scope != TYE_ABI_HOST_SCOPE_COMMAND_BIND ||
            request->MinimumStructSize < prefix || request->MinimumStructSize > tableSize ||
            (request->MinimumStructSize - prefix) % sizeof(void*) || request->Reserved[0] || request->Reserved[1] ||
            !output || size < request->MinimumStructSize)
            return Result<void>::Failure("host.extension_query_rejected", "The Access Bind table request is incompatible.");
        if (complete) {
            const auto table = ResourceTable(context);
            const auto bytes = std::min<std::size_t>(size, sizeof(table));
            std::memcpy(output, &table, bytes - (bytes - prefix) % sizeof(void*));
            return Result<void>::Success();
        }
        const auto table = Table(context);
        const auto bytes = std::min<std::size_t>(size, sizeof(table));
        std::memcpy(output, &table, bytes - (bytes - prefix) % sizeof(void*));
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL AccessBindInvocation::FromResource(void* context, const TyeResourceGrantSourceV1* source,
    TyeBacking* output, TyeAbiModuleError* error) {
    return BindCall(error, [&]() -> Result<void> {
        auto* active = Resolve(context);
        if (!active || !active->Available())
            return Result<void>::Failure("access.bind_context_invalid", "The granted Bind callback is no longer active.");
        if (!source || source->StructSize != sizeof(*source) || !output ||
            (source->Kind != TYE_ACCESS_SOURCE_LOAD && source->Kind != TYE_ACCESS_SOURCE_LEASE))
            return Result<void>::Failure("access.resource_source_invalid", "A complete original Resource source is required.");
        if (source->Kind == TYE_ACCESS_SOURCE_LOAD) {
            std::uint64_t unused = 0;
            std::memcpy(&unused, reinterpret_cast<const unsigned char*>(&source->Token) + sizeof(TyeAbiOpaqueHandle), sizeof(unused));
            if (unused) return Result<void>::Failure("access.resource_source_invalid", "Unused acquisition union storage must be zero.");
        }
        if (active->_sourceCount == active->_sources.size())
            return Result<void>::Failure("access.source_limit", "The bounded Bind source capacity is exhausted.");
        auto scope = EnsureResourceLoadScope(active->_loads);
        if (!scope) return Result<void>::Failure(scope.GetError());
        auto proof = source->Kind == TYE_ACCESS_SOURCE_LOAD
            ? scope.Value()->CaptureAcquisitionProof(source->Token.Acquisition)
            : scope.Value()->CaptureBindingProof(source->Token.Lease.Provider,
                {source->Token.Lease.Id, source->Token.Lease.Generation});
        if (!proof) return Result<void>::Failure(proof.GetError());
        auto backing = active->_directory->FromResource(std::move(proof).Value(), active->_grant.Scope);
        if (!backing) return Result<void>::Failure(backing.GetError());
        active->_sources[active->_sourceCount++] = backing.Value();
        *output = Backing(backing.Value());
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL AccessBindInvocation::DeclareResourceBinding(void* context,
    const TyeResourceBindingRequestV1* request, TyeAccessGrant* output, TyeAbiModuleError* error) {
    return BindCall(error, [&]() -> Result<void> {
        auto* active = Resolve(context);
        if (!active || !active->Available())
            return Result<void>::Failure("access.bind_context_invalid", "The original granted Bind callback has ended.");
        if (!request || !output)
            return Result<void>::Failure("resource.binding_declaration_invalid", "Request and output are required.");
        auto scope = EnsureResourceLoadScope(active->_loads);
        if (!scope) return Result<void>::Failure(scope.GetError());
        auto declared = scope.Value()->DeclareCompleteBinding(*request,
            [&](std::shared_ptr<const ResourceAccessProof> proof) -> Result<TyeAccessGrant> {
                using Output = Result<TyeAccessGrant>;
                auto source = active->_directory->FromResource(std::move(proof), active->_grant.Scope);
                if (!source) return Output::Failure(source.GetError());
                struct Source final {
                    AccessRegistry* Directory; ModuleGenerationOwner Owner; AccessBackingHandle Handle;
                    ~Source() { static_cast<void>(Directory->Release(Owner, Handle)); }
                } cleanup{active->_directory, active->_owner, source.Value()};
                TyeAccessRequestV1 binding{};
                binding.StructSize = sizeof(binding); binding.Mode = request->Mode;
                binding.Backing = Backing(source.Value());
                binding.LayoutRevision = request->ExpectedLayoutRevision;
                binding.Representation = request->Representation; binding.ViewKey = request->ViewKey;
                auto grant = active->_directory->BindCommand(active->_command, active->_grant.Scope, binding);
                if (!grant) return Output::Failure(grant.GetError());
                return Output::Success(grant.Value()->Handle());
            });
        if (!declared) return Result<void>::Failure(declared.GetError());
        *output = declared.Value();
        return Result<void>::Success();
    });
}
std::uint32_t TYE_ABI_CALL AccessBindInvocation::Bind(void* context, const TyeAccessRequestV1* request,
    TyeAccessGrant* output, TyeAbiModuleError* error) {
    return BindCall(error, [&]() -> Result<void> {
        auto* active = Resolve(context);
        if (!active || !active->Available())
            return Result<void>::Failure("access.bind_context_invalid", "The granted Bind callback is no longer active.");
        if (!request || !output || request->StructSize != sizeof(*request) || request->Mode > TYE_ACCESS_STRUCTURE_WRITE ||
            request->Representation > TYE_ACCESS_REPRESENTATION_STABLE_VIEW || request->Flags ||
            request->ReservedRepresentation || request->ViewKey.Reserved)
            return Result<void>::Failure("access.invalid_request", "A complete supported access request is required.");
        auto grant = active->_directory->BindCommand(active->_command, active->_grant.Scope, *request);
        if (!grant) return Result<void>::Failure(grant.GetError());
        *output = grant.Value()->Handle();
        return Result<void>::Success();
    });
}
}
