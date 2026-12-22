#ifndef TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_EXPORT_HPP
#define TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_EXPORT_HPP

// Public ModuleManager contract, aggregated by TYE::ModuleSdk.

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <ModuleManager/include/Interface/tye/module/RuntimeModuleApi.hpp>
#include <ModuleManager/include/Support/tye/module/ModuleDeclarationIdentity.h>
#include <ResourceManager/include/Support/tye/resource/ResourceClient.hpp>
#include <Scheduler/include/Interface/tye/system/ISystemHostProvider.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>

#if defined(_WIN32)
#define TYE_RUNTIME_MODULE_EXPORT extern "C" __declspec(dllexport)
#else
#define TYE_RUNTIME_MODULE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace tye::abi
{

// Explicit native representation used by Bind v2 copy/declaration operations.
// Its hash describes C++ layout only; actual callback authority is checked by
// the Host for every call. No writable Core binding context crosses the SDK.
using CommandBindContextOwner = std::shared_ptr<const CommandContextTable>;
inline constexpr std::uint64_t CommandBindNativeContractHash = [] {
    std::uint64_t value = 1469598103934665603ull;
    const auto append = [&](std::uint64_t part) {
        for (unsigned shift = 0; shift != 64; shift += 8)
            value = (value ^ ((part >> shift) & 0xffu)) * 1099511628211ull;
    };
    append(TYE_ABI_COMMAND_BIND_NATIVE_CONTRACT_HASH);
    append(sizeof(CommandBindContextOwner)); append(alignof(CommandBindContextOwner));
    append(sizeof(CommandAccessDeclaration)); append(alignof(CommandAccessDeclaration));
    append(sizeof(CommandContextTable)); append(alignof(CommandContextTable));
    append(sizeof(ModuleGenerationOwner)); append(alignof(ModuleGenerationOwner));
#if defined(_LIBCPP_VERSION)
    append(1); append(_LIBCPP_ABI_VERSION);
#elif defined(__GLIBCXX__)
    append(2); append(_GLIBCXX_USE_CXX11_ABI);
#elif defined(_MSVC_STL_VERSION)
    append(3); append(_ITERATOR_DEBUG_LEVEL);
#else
    append(0); append(0);
#endif
    return value;
}();
inline constexpr std::uint64_t CommandBindNativeCapabilityHash =
    MakeTypeId("tye.command.bind.native.capability.v1") ^ CommandBindNativeContractHash;

inline void CopyModuleText(char* destination, std::size_t capacity, std::string_view text) noexcept
{
    if (destination == nullptr || capacity == 0)
    {
        return;
    }
    const auto length = std::min(capacity - 1, text.size());
    std::copy_n(text.data(), length, destination);
    destination[length] = '\0';
}

inline void SetModuleError(ModuleError* error, std::string_view code,
                           std::string_view message) noexcept
{
    if (error == nullptr)
    {
        return;
    }
    *error = {};
    CopyModuleText(error->Code, ModuleErrorCodeCapacity, code);
    CopyModuleText(error->Message, ModuleErrorMessageCapacity, message);
}

struct CAbiCppObjectBridgeRetirementToken final {
    using Reaper = void (*)(void*, std::uint64_t) noexcept;

    void* Context = nullptr;
    Reaper Reap = nullptr;
    std::uint64_t Id = 0;

    ~CAbiCppObjectBridgeRetirementToken() noexcept {
        const auto reaper = Reap;
        const auto context = Context;
        const auto id = Id;
        Reap = nullptr;
        Context = nullptr;
        if (reaper != nullptr) reaper(context, id);
    }
};

namespace detail {

enum class ResourceMintKind : std::uint8_t {
    Binding,
    Borrow,
};

struct ResourceMintTokenHash final {
    std::size_t operator()(ResourceLeaseToken token) const noexcept {
        auto hash = static_cast<std::size_t>(token.Id);
        hash ^= static_cast<std::size_t>(token.Generation) +
                0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        return hash;
    }
};

struct ResourceMintExecutionHash final {
    std::size_t operator()(
        const ExecutionContextIdentity& execution) const noexcept {
        auto hash = static_cast<std::size_t>(execution.ExecutionSet);
        const auto combine = [&hash](std::uint64_t value) noexcept {
            hash ^= static_cast<std::size_t>(value) +
                    0x9e3779b97f4a7c15ull + (hash << 6u) + (hash >> 2u);
        };
        combine(execution.Epoch);
        combine(execution.CommandHost);
        combine(execution.CommandSlot);
        combine(execution.CommandGeneration);
        return hash;
    }
};

// Each ABI translation layer owns one instance. The caller supplies the lock
// so downstream token operations and this ledger can be linearized together.
class ResourceMintLedger final {
public:
    [[nodiscard]] bool Track(
        ResourceMintKind kind,
        ResourceLeaseToken token,
        ExecutionContextIdentity execution) noexcept {
        if (!token.IsValid()) return false;
        try {
            const auto [tokenEntry, inserted] = _tokens.emplace(
                token, ResourceMintRecord{kind, execution});
            if (!inserted) return false;
            if (kind != ResourceMintKind::Borrow || !execution.IsValid()) {
                return true;
            }

            bool createdExecution = false;
            try {
                auto found = _executions.find(execution);
                if (found == _executions.end()) {
                    const auto insertedExecution =
                        _executions.try_emplace(execution);
                    found = insertedExecution.first;
                    createdExecution = insertedExecution.second;
                }
                if (!found->second.emplace(token).second) {
                    if (createdExecution && found->second.empty()) {
                        _executions.erase(found);
                    }
                    _tokens.erase(tokenEntry);
                    return false;
                }
            } catch (...) {
                const auto found = _executions.find(execution);
                if (createdExecution && found != _executions.end() &&
                    found->second.empty()) {
                    _executions.erase(found);
                }
                _tokens.erase(tokenEntry);
                return false;
            }
            return true;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] bool Contains(ResourceLeaseToken token) const noexcept {
        return token.IsValid() && _tokens.contains(token);
    }

    [[nodiscard]] bool Release(ResourceLeaseToken token) noexcept {
        const auto found = _tokens.find(token);
        if (found == _tokens.end()) return false;
        const auto execution = found->second.Execution;
        if (execution.IsValid()) {
            const auto reverse = _executions.find(execution);
            if (reverse != _executions.end()) {
                reverse->second.erase(token);
                if (reverse->second.empty()) _executions.erase(reverse);
            }
        }
        _tokens.erase(found);
        return true;
    }

    std::size_t ReleaseExecution(
        const ExecutionContextIdentity& execution) noexcept {
        if (!execution.IsValid()) return 0;
        const auto found = _executions.find(execution);
        if (found == _executions.end()) return 0;
        const auto released = found->second.size();
        for (const auto token : found->second) {
            _tokens.erase(token);
        }
        _executions.erase(found);
        return released;
    }

    [[nodiscard]] std::size_t Size() const noexcept { return _tokens.size(); }
    [[nodiscard]] bool Empty() const noexcept { return _tokens.empty(); }

private:
    struct ResourceMintRecord final {
        ResourceMintKind Kind = ResourceMintKind::Binding;
        ExecutionContextIdentity Execution;
    };

    std::unordered_map<
        ResourceLeaseToken,
        ResourceMintRecord,
        ResourceMintTokenHash>
        _tokens;
    std::unordered_map<
        ExecutionContextIdentity,
        std::unordered_set<ResourceLeaseToken, ResourceMintTokenHash>,
        ResourceMintExecutionHash>
        _executions;
};

}  // namespace detail

inline bool IsValidControlAccessHostApi(
    const ControlAccessHostApi& controls) noexcept {
    return controls.StructSize >= sizeof(ControlAccessHostApi) &&
           controls.InterfaceVersion == ControlAccessHostApiVersion &&
           controls.ProviderIdentity != 0 &&
           controls.Context != nullptr && controls.Declare != nullptr &&
           controls.Resolve != nullptr && controls.Release != nullptr &&
           controls.QueryOwner != nullptr && controls.EndExecution != nullptr &&
           std::all_of(
               std::begin(controls.Reserved),
               std::end(controls.Reserved),
               [](std::uint64_t value) { return value == 0; });
}

inline bool IsValidResourceLeaseHostApi(
    const ResourceLeaseHostApi& leases) noexcept {
    return leases.StructSize >= sizeof(ResourceLeaseHostApi) &&
           leases.InterfaceVersion == ResourceLeaseHostApiVersion &&
           leases.ProviderIdentity != 0 && leases.Context != nullptr &&
           leases.Declare != nullptr && leases.Borrow != nullptr &&
           leases.Release != nullptr && leases.Query != nullptr &&
           leases.EndExecution != nullptr &&
           std::all_of(
               std::begin(leases.Reserved),
               std::end(leases.Reserved),
               [](std::uint64_t value) { return value == 0; });
}

inline bool IsValidResourceHostApi(
    const ResourceHostApi& resources) noexcept {
    return resources.StructSize >= sizeof(ResourceHostApi) &&
           resources.Reserved == 0 && resources.Context != nullptr &&
           resources.Allocate != nullptr && resources.Release != nullptr &&
           resources.RetainForReload != nullptr &&
           resources.IsActive != nullptr &&
           resources.PrepareBinding != nullptr &&
           resources.CommitBinding != nullptr &&
           resources.RollbackBinding != nullptr &&
           resources.GetRevision != nullptr &&
           resources.ReadBinding != nullptr &&
           IsValidResourceLeaseHostApi(resources.Leases);
}

template <typename T, typename... Args>
std::uint32_t ConstructObject(void* storage, std::size_t storageSize, ModuleError* outError,
                              Args&&... args) noexcept
{
    static_assert(!std::is_array_v<T>);
    if (storage == nullptr || storageSize < sizeof(T))
    {
        SetModuleError(outError, "runtime_module.object_storage_too_small",
                       "Core provided insufficient storage for a registered object.");
        return 0;
    }
    if (reinterpret_cast<std::uintptr_t>(storage) % alignof(T) != 0)
    {
        SetModuleError(outError, "runtime_module.object_storage_misaligned",
                       "Core provided misaligned storage for a registered object.");
        return 0;
    }
    try
    {
        std::construct_at(static_cast<T*>(storage), std::forward<Args>(args)...);
        return 1;
    }
    catch (...)
    {
        SetModuleError(outError, "runtime_module.object_construction_failed",
                       "A registered object constructor threw across the module boundary.");
        return 0;
    }
}

template <typename T>
std::uint32_t DefaultConstructObject(void* storage, std::size_t storageSize,
                                     ModuleError* outError) noexcept
{
    return ConstructObject<T>(storage, storageSize, outError);
}

template <typename T>
std::uint32_t HostConstructObject(void* storage, std::size_t storageSize,
                                  const ObjectHostContext* host, ModuleError* outError) noexcept
{
    if (host == nullptr || host->StructSize < sizeof(ObjectHostContext) ||
        host->Reserved != 0 ||
        host->CodeGeneration == 0 ||
        !IsValidResourceHostApi(host->Resources) ||
        !IsValidControlAccessHostApi(host->Controls) ||
        host->Diagnostics.StructSize < sizeof(DiagnosticHostApi) ||
        host->Diagnostics.InterfaceVersion != DiagnosticHostApiVersion ||
        host->Diagnostics.Context == nullptr || host->Diagnostics.Emit == nullptr ||
        std::any_of(
            std::begin(host->Diagnostics.Reserved),
            std::end(host->Diagnostics.Reserved),
            [](std::uint64_t value) { return value != 0; }))
    {
        SetModuleError(outError, "runtime_module.host_context_missing",
                       "Core did not provide the host services required by the registered object.");
        return 0;
    }
    if constexpr (std::is_constructible_v<T, const ObjectHostContext&>)
    {
        return ConstructObject<T>(storage, storageSize, outError, *host);
    }
    else if constexpr (std::is_constructible_v<
                           T, ModuleHandle, DiagnosticHostApi, WorldHandle>)
    {
        return ConstructObject<T>(storage, storageSize, outError, host->Owner,
                                  host->Diagnostics, host->World);
    }
    else
    {
        static_assert(std::is_constructible_v<T, ModuleHandle, DiagnosticHostApi>);
        return ConstructObject<T>(storage, storageSize, outError, host->Owner,
                                  host->Diagnostics);
    }
}

template <typename T> void DestroyObject(void* storage) noexcept
{
    if (storage != nullptr)
    {
        std::destroy_at(static_cast<T*>(storage));
    }
}

template <typename T>
std::uint32_t CaptureModuleInstanceState(const void* instance, StateWriter* writer,
                                         ModuleError* outError) noexcept
{
    if (instance == nullptr || writer == nullptr || writer->Write == nullptr)
    {
        SetModuleError(outError, "runtime_module.instance_state_writer_missing",
                       "Core did not provide a module-instance state writer.");
        return 0;
    }
    if constexpr (requires(const T& value, StateWriter& stateWriter, ModuleError* error) {
                      {
                          value.CaptureState(stateWriter, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<const T*>(instance)->CaptureState(*writer, outError);
    }
    else
    {
        return 1;
    }
}

template <typename T>
std::uint32_t RestoreModuleInstanceState(void* instance, const StateReader* reader,
                                         ModuleError* outError) noexcept
{
    if (instance == nullptr || reader == nullptr)
    {
        SetModuleError(outError, "runtime_module.instance_state_reader_missing",
                       "Core did not provide module-instance state bytes.");
        return 0;
    }
    if constexpr (requires(T& value, const StateReader& stateReader, ModuleError* error) {
                      {
                          value.RestoreState(stateReader, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<T*>(instance)->RestoreState(*reader, outError);
    }
    else
    {
        return reader->Size == 0 ? 1u : 0u;
    }
}

template <typename T>
std::uint32_t CaptureObjectState(const void* storage, ObjectStateWriter* writer,
                                 ModuleError* outError) noexcept
{
    if (storage == nullptr || writer == nullptr)
    {
        SetModuleError(outError, "runtime_module.object_state_writer_missing",
                       "Core did not provide an object state writer.");
        return 0;
    }
    if constexpr (requires(const T& value, ObjectStateWriter& stateWriter, ModuleError* error) {
                      {
                          value.CaptureState(stateWriter, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<const T*>(storage)->CaptureState(*writer, outError);
    }
    else
    {
        return 1;
    }
}

template <typename T>
std::uint32_t RestoreObjectState(void* storage, const ObjectStateReader* reader,
                                 ModuleError* outError) noexcept
{
    if (storage == nullptr || reader == nullptr)
    {
        SetModuleError(outError, "runtime_module.object_state_reader_missing",
                       "Core did not provide an object state reader.");
        return 0;
    }
    if constexpr (requires(T& value, const ObjectStateReader& stateReader, ModuleError* error) {
                      {
                          value.RestoreState(stateReader, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<T*>(storage)->RestoreState(*reader, outError);
    }
    else
    {
        return reader->Size == 0 ? 1u : 0u;
    }
}

template <typename T>
concept DeclaresControlBind = requires { &T::BindControl; };

template <typename T>
concept HasControlBind = requires(
    T& value,
    const ControlBindContext& context,
    ModuleError* error) {
    { value.BindControl(context, error) } noexcept
        -> std::same_as<std::uint32_t>;
};

template <typename T>
concept DeclaresControlSystemHost = requires { &T::GetSystemHost; };

template <typename T>
concept HasControlSystemHost = requires(T& value) {
    { value.GetSystemHost() } noexcept -> std::same_as<ISystemHost&>;
};

template <typename T>
concept DeclaresLegacyQuiesce = requires { &T::Quiesce; };

template <typename T>
concept DeclaresPrepareQuiesce = requires { &T::PrepareQuiesce; };

template <typename T>
concept DeclaresCommitQuiesce = requires { &T::CommitQuiesce; };

template <typename T>
concept DeclaresAbortQuiesce = requires { &T::AbortQuiesce; };

template <typename T>
concept HasTransactionalQuiesce = requires(
    T& value,
    const ObjectQuiesceContext& context,
    QuiesceTransactionHandle transaction,
    ModuleError* error) {
    { value.PrepareQuiesce(context, error) } noexcept
        -> std::same_as<std::uint32_t>;
    { value.CommitQuiesce(transaction, error) } noexcept
        -> std::same_as<std::uint32_t>;
    { value.AbortQuiesce(transaction, error) } noexcept
        -> std::same_as<std::uint32_t>;
};

template <typename T>
constexpr bool DeclaresAnyTransactionalQuiesce =
    DeclaresPrepareQuiesce<T> || DeclaresCommitQuiesce<T> ||
    DeclaresAbortQuiesce<T>;

template <typename T>
std::uint32_t BindControlObject(
    void* storage,
    const ControlBindContext* context,
    ModuleError* outError) noexcept {
    if (storage == nullptr || context == nullptr ||
        context->StructSize < sizeof(ControlBindContext) ||
        context->Reserved != 0 || context->Reserved0 != 0 ||
        context->Reserved1 != 0 ||
        static_cast<std::uint8_t>(context->Scope) >
            static_cast<std::uint8_t>(ObjectScope::Static) ||
        (context->Scope == ObjectScope::World) != context->World.IsValid() ||
        !IsValidControlAccessHostApi(context->Controls)) {
        SetModuleError(
            outError,
            "runtime_module.control_bind_context_missing",
            "Core did not provide a complete Control bind context.");
        return 0;
    }
    return static_cast<T*>(storage)->BindControl(*context, outError);
}

template <typename T>
ISystemHost* GetControlObjectSystemHost(void* storage) noexcept {
    return storage == nullptr
               ? nullptr
               : &static_cast<T*>(storage)->GetSystemHost();
}

template <typename T>
std::uint32_t PrepareQuiesceObject(
    void* storage,
    const ObjectQuiesceContext* context,
    ModuleError* outError) noexcept {
    if (storage == nullptr || context == nullptr ||
        context->StructSize < sizeof(ObjectQuiesceContext) ||
        !context->Transaction.IsValid() || !context->Owner.IsValid()) {
        SetModuleError(
            outError,
            "runtime_module.quiesce_context_invalid",
            "Core did not provide a complete object Quiesce transaction.");
        return 0;
    }
    return static_cast<T*>(storage)->PrepareQuiesce(*context, outError);
}

template <typename T>
std::uint32_t CommitQuiesceObject(
    void* storage,
    QuiesceTransactionHandle transaction,
    ModuleError* outError) noexcept {
    if (storage == nullptr || !transaction.IsValid()) {
        SetModuleError(
            outError,
            "runtime_module.quiesce_transaction_invalid",
            "Core cannot Commit an invalid object Quiesce transaction.");
        return 0;
    }
    return static_cast<T*>(storage)->CommitQuiesce(transaction, outError);
}

template <typename T>
std::uint32_t AbortQuiesceObject(
    void* storage,
    QuiesceTransactionHandle transaction,
    ModuleError* outError) noexcept {
    if (storage == nullptr || !transaction.IsValid()) {
        SetModuleError(
            outError,
            "runtime_module.quiesce_transaction_invalid",
            "Core cannot Abort an invalid object Quiesce transaction.");
        return 0;
    }
    return static_cast<T*>(storage)->AbortQuiesce(transaction, outError);
}

template <typename T>
constexpr BindControlFunction ControlBindAccessor() noexcept {
    static_assert(
        !DeclaresControlBind<T> || HasControlBind<T>,
        "BindControl must be noexcept, return uint32_t, and accept (const ControlBindContext&, ModuleError*).");
    if constexpr (HasControlBind<T>) {
        return &BindControlObject<T>;
    }
    return nullptr;
}

template <typename T>
constexpr GetSystemHostFunction ControlSystemHostAccessor() noexcept {
    static_assert(
        !DeclaresControlSystemHost<T> || HasControlSystemHost<T>,
        "GetSystemHost must be noexcept and return ISystemHost&.");
    if constexpr (HasControlSystemHost<T>) {
        return &GetControlObjectSystemHost<T>;
    }
    return nullptr;
}

template <typename T>
constexpr PrepareObjectQuiesceFunction PrepareQuiesceAccessor() noexcept {
    static_assert(
        !DeclaresLegacyQuiesce<T>,
        "ABI 13 removed one-way Quiesce; implement PrepareQuiesce, CommitQuiesce, and AbortQuiesce.");
    static_assert(
        !DeclaresAnyTransactionalQuiesce<T> || HasTransactionalQuiesce<T>,
        "Transactional Quiesce must implement all three noexcept callbacks with the ABI 13 signatures.");
    if constexpr (HasTransactionalQuiesce<T>) {
        return &PrepareQuiesceObject<T>;
    }
    return nullptr;
}

template <typename T>
constexpr FinishObjectQuiesceFunction CommitQuiesceAccessor() noexcept {
    static_cast<void>(PrepareQuiesceAccessor<T>());
    if constexpr (HasTransactionalQuiesce<T>) {
        return &CommitQuiesceObject<T>;
    }
    return nullptr;
}

template <typename T>
constexpr FinishObjectQuiesceFunction AbortQuiesceAccessor() noexcept {
    static_cast<void>(PrepareQuiesceAccessor<T>());
    if constexpr (HasTransactionalQuiesce<T>) {
        return &AbortQuiesceObject<T>;
    }
    return nullptr;
}

inline void SetCAbiModuleError(
    TyeAbiModuleError* error,
    std::string_view code,
    std::string_view message) noexcept {
    if (error == nullptr) return;
    *error = {};
    CopyModuleText(
        error->Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY, code);
    CopyModuleText(
        error->Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY, message);
}

inline ModuleHandle FromCAbi(TyeAbiHandle value) noexcept {
    return ModuleHandle{value.Index, value.Generation};
}

inline WorldHandle WorldFromCAbi(TyeAbiHandle value) noexcept {
    return WorldHandle{value.Index, value.Generation};
}

inline ModuleGenerationOwner FromCAbi(
    TyeAbiGenerationOwner value) noexcept {
    return ModuleGenerationOwner{FromCAbi(value.Module), value.CodeGeneration};
}

inline void CopyCAbiError(
    const TyeAbiModuleError& source,
    ModuleError* target) noexcept {
    if (target == nullptr) return;
    *target = {};
    CopyModuleText(target->Code, ModuleErrorCodeCapacity, source.Code);
    CopyModuleText(target->Message, ModuleErrorMessageCapacity, source.Message);
}

class CAbiCommandContextAccess final {
public:
    static void BindResourceLoads(CommandRunContext& context, TyeAbiHostExtensionQueryApi query,
        const TyeAbiExecutionIdentity& execution = {}) noexcept {
        context._resourceLoads = query;
        context._asyncExecution = execution;
    }
    [[nodiscard]] static CommandRunContext Create(
        LogicalCommandId command,
        std::shared_ptr<const CommandContextTable> contexts,
        const TyeAbiExecutionIdentity& execution) noexcept {
        return CommandRunContext(
            command,
            std::move(contexts),
            ExecutionContextIdentity{
                execution.ExecutionSet,
                execution.Epoch,
                command.Host,
                command.Slot,
                command.Generation},
            execution.PlanGeneration,
            execution.Partition,
            FromCAbi(execution.Owner),
            WorldFromCAbi(execution.World));
    }
};

class CAbiCapabilityBridge final {
public:
    explicit CAbiCapabilityBridge(
        const TyeAbiCapabilityHostApi& host) noexcept
        : _host(host),
          // The resolver borrows this bridge. AcquiredHandle owns every returned
          // C handle independently; this non-owning marker needs no control block.
          _lifetime(std::shared_ptr<const void>{}, this) {
        if (_host.StructSize >= sizeof(_host) &&
            _host.InterfaceVersion == TYE_ABI_CAPABILITY_HOST_VERSION &&
            _host.ContractHash == TYE_ABI_CAPABILITY_HOST_CONTRACT_HASH &&
            _host.Context != nullptr && _host.Acquire != nullptr &&
            _host.AcquireForOwner != nullptr &&
            _host.Release != nullptr && Clear(_host.Reserved)) {
            _context = CapabilityContext(CapabilityResolver{
                this,
                &Acquire,
                _lifetime,
                &AcquireForOwner,
            });
        }
    }

    [[nodiscard]] CapabilityContext* Context() noexcept {
        return _context.IsValid() ? &_context : nullptr;
    }

private:
    struct AcquiredHandle final {
        TyeAbiCapabilityHostApi Host;
        TyeAbiOpaqueHandle Handle;

        AcquiredHandle(TyeAbiCapabilityHostApi host, TyeAbiOpaqueHandle handle) noexcept
            : Host(host), Handle(handle) {}
        ~AcquiredHandle() noexcept { Release(Host, Handle); }

        static void Release(const TyeAbiCapabilityHostApi& host, TyeAbiOpaqueHandle handle) noexcept {
            if (!host.Release || !handle.Provider || !handle.Generation) return;
            TyeAbiModuleError ignored{};
            try { static_cast<void>(host.Release(host.Context, handle, &ignored)); }
            catch (...) {}
        }
    };

    template <std::size_t N>
    static bool Clear(const std::uint64_t (&values)[N]) noexcept {
        for (const auto value : values) {
            if (value != 0) return false;
        }
        return true;
    }

    static TyeAbiCapabilityRequest MakeRequest(
        const CapabilityRequirement& requirement) noexcept {
        TyeAbiCapabilityRequest request{};
        request.StructSize = sizeof(request);
        request.MinimumVersion = requirement.MinimumVersion;
        request.InterfaceSize = requirement.InterfaceSize;
        request.Capability = requirement.Capability;
        request.ContractHash = requirement.ContractHash;
        return request;
    }

    static Result<CapabilityLeaseData> Convert(
        CAbiCapabilityBridge& bridge,
        const TyeAbiCapabilityRequest& request,
        TyeAbiOpaqueHandle handle,
        const void* interfaceValue,
        std::uint32_t version,
        TyeAbiGenerationOwner owner,
        std::uint64_t contractRevision,
        const TyeAbiModuleError& error) {
        if (interfaceValue == nullptr || version < request.MinimumVersion ||
            request.InterfaceSize == 0 || contractRevision == 0 ||
            !handle.Provider || !handle.Generation || !FromCAbi(owner).IsValid() ||
            !Clear(request.Reserved)) {
            AcquiredHandle::Release(bridge._host, handle);
            return Result<CapabilityLeaseData>::Failure(Error::FromBuffers(error.Code, error.Message,
                "module.capability_acquire_invalid", "The ABI 13 Capability provider returned incomplete evidence."));
        }
        std::shared_ptr<AcquiredHandle> lifetime;
        try {
            lifetime = std::make_shared<AcquiredHandle>(bridge._host, handle);
        } catch (...) {
            AcquiredHandle::Release(bridge._host, handle);
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_lease_allocation_failed",
                "The SDK could not retain the acquired Capability handle.");
        }
        return Result<CapabilityLeaseData>::Success(CapabilityLeaseData{
            std::move(lifetime),
            interfaceValue,
            FromCAbi(owner),
            version,
            request.InterfaceSize,
            request.ContractHash,
            contractRevision,
        });
    }

    static Result<CapabilityLeaseData> Acquire(
        void* opaque,
        const CapabilityRequirement& requirement) {
        auto* bridge = static_cast<CAbiCapabilityBridge*>(opaque);
        if (bridge == nullptr || bridge->_host.Acquire == nullptr) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_context_unavailable",
                "The ABI 13 Capability host is unavailable.");
        }
        const auto request = MakeRequest(requirement);
        TyeAbiOpaqueHandle handle{};
        const void* interfaceValue = nullptr;
        std::uint32_t version = 0;
        TyeAbiGenerationOwner owner{};
        std::uint64_t contractRevision = 0;
        TyeAbiModuleError error{};
        if (bridge->_host.Acquire(
                bridge->_host.Context,
                &request,
                &handle,
                &interfaceValue,
                &version,
                &owner,
                &contractRevision,
                &error) == 0) {
            return Result<CapabilityLeaseData>::Failure(Error::FromBuffers(error.Code, error.Message));
        }
        return Convert(
            *bridge,
            request,
            handle,
            interfaceValue,
            version,
            owner,
            contractRevision,
            error);
    }

    static Result<CapabilityLeaseData> AcquireForOwner(
        void* opaque,
        const CapabilityRequirement& requirement,
        ModuleGenerationOwner requestedOwner) {
        auto* bridge = static_cast<CAbiCapabilityBridge*>(opaque);
        if (bridge == nullptr || bridge->_host.AcquireForOwner == nullptr) {
            return Result<CapabilityLeaseData>::Failure(
                "module.capability_owner_resolution_unavailable",
                "The ABI 13 Capability host cannot resolve a provider owner.");
        }
        const auto request = MakeRequest(requirement);
        const TyeAbiGenerationOwner owner{
            {requestedOwner.Module.Index, requestedOwner.Module.Generation},
            requestedOwner.CodeGeneration};
        TyeAbiOpaqueHandle handle{};
        const void* interfaceValue = nullptr;
        std::uint32_t version = 0;
        TyeAbiGenerationOwner selectedOwner{};
        std::uint64_t contractRevision = 0;
        TyeAbiModuleError error{};
        if (bridge->_host.AcquireForOwner(
                bridge->_host.Context,
                &request,
                owner,
                &handle,
                &interfaceValue,
                &version,
                &selectedOwner,
                &contractRevision,
                &error) == 0) {
            return Result<CapabilityLeaseData>::Failure(Error::FromBuffers(error.Code, error.Message));
        }
        return Convert(
            *bridge,
            request,
            handle,
            interfaceValue,
            version,
            selectedOwner,
            contractRevision,
            error);
    }

    TyeAbiCapabilityHostApi _host{};
    std::shared_ptr<const void> _lifetime;
    CapabilityContext _context;
};

class CAbiCppSystemHostBridge final {
public:
    std::uint32_t ExportLocation(ISystemHost& source, std::uint64_t role,
        TyeLocationPlanSourceV1& output, TyeAbiModuleError* error) noexcept {
        if (!role) return 0;
        TyeObjectPlanSourceV1 unused{};
        if (!Export(source, unused, error)) return 0;
        auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
        if (_locationRole && _locationRole != role) return 0;
        _locationRole = role;
        output = {{sizeof(output), 1, TYE_LOCATION_PLAN_SOURCE_ID,
            TYE_LOCATION_PLAN_SOURCE_HASH, TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_PROTOCOL_LIFETIME_OBJECT, this}, &LocationSnapshotCallback, &LocationReleaseCallback};
        return 1;
    }
    using RetirementToken =
        std::shared_ptr<CAbiCppObjectBridgeRetirementToken>;

    explicit CAbiCppSystemHostBridge(
        CapabilityContext* capabilities = nullptr) noexcept
        : _capabilities(capabilities) {}

    void SetRetirementToken(RetirementToken token) noexcept {
        RetirementToken retired;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
            retired = std::exchange(_retirementToken, std::move(token));
        }
    }

    void DetachForRetirement() noexcept {
        std::unique_ptr<SnapshotStorage> snapshot;
        std::vector<std::shared_ptr<CommandCallbackState>> callbacks;
        RetirementToken token;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
            _source = nullptr;
            snapshot = std::move(_snapshot);
            callbacks.swap(_callbackHistory);
            _capabilityContextInjected = false;
            token = std::move(_retirementToken);
        }
        // Last Command/context/code owners can reenter this closed Source.
        // Their original physical teardown runs after the bridge lock leaves.
    }

    [[nodiscard]] std::uint32_t Export(
        ISystemHost& source,
        TyeObjectPlanSourceV1& output,
        TyeAbiModuleError* error) noexcept {
        auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
        if (_source != nullptr && _source != &source) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_system_host_changed",
                "One ABI object attempted to replace its exported SystemHost identity.");
            return 0;
        }
        if (_capabilities != nullptr && _capabilities->IsValid() &&
            !_capabilityContextInjected) {
            auto provided = source.ProvideContext(*_capabilities);
            if (!provided &&
                provided.GetError().Code() != "system_host.context_exists") {
                SetCAbiModuleError(
                    error,
                    provided.GetError().Code(),
                    provided.GetError().Message());
                return 0;
            }
            _capabilityContextInjected = true;
        }
        _source = &source;
        output = {};
        output.Header = {sizeof(output), 1, TYE_MODULE_PLAN_SOURCE_ID,
            TYE_MODULE_PLAN_SOURCE_HASH, TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_PROTOCOL_LIFETIME_OBJECT, this};
        output.Snapshot = &SnapshotCallback;
        output.ReleaseSnapshot = &ReleaseSnapshotCallback;
        return 1;
    }

private:
    struct CommandCallbackState final : std::enable_shared_from_this<CommandCallbackState> {
        LogicalCommandId Command;
        ModuleGenerationOwner Owner;
        RetirementToken RetiredBridge;
        std::shared_ptr<void> Instance;
        std::shared_ptr<const CommandContextTable> Contexts;
        void (*BindCallback)(void*, CommandBindContext&) noexcept = nullptr;
        SchedulerCommandInvoke RunCallback = nullptr;
        std::atomic_bool AcquiredByPlan{false};
        static std::uint32_t TYE_ABI_CALL AcquireInstance(void* opaque,void** lease,const void** identity,TyeAbiModuleError* error)noexcept{
            auto* state=static_cast<CommandCallbackState*>(opaque);
            if(!state || !state->Instance || !lease || !identity){SetCAbiModuleError(error,"runtime_module.binding_instance_invalid","A complete binding instance acquisition is required.");return 0;}
            try {
                // The Host executes the callback record as well as its binding
                // instance. Let that plan lease own both until retirement.
                auto* retained = new std::shared_ptr<CommandCallbackState>(state->shared_from_this());
                *lease = retained;
                *identity = state->Instance.get();
                state->AcquiredByPlan.store(true, std::memory_order_release);
                return 1;
            }
            catch(...){SetCAbiModuleError(error,"runtime_module.binding_instance_allocation","Could not retain the original binding instance.");return 0;}
        }
        static void TYE_ABI_CALL ReleaseInstance(void* lease) noexcept {
            delete static_cast<std::shared_ptr<CommandCallbackState>*>(lease);
        }

        static std::uint32_t TYE_ABI_CALL Bind(
            void* opaque,
            const TyeAbiCommandBindHostApi* host,
            TyeAbiModuleError* error) noexcept {
            if (error != nullptr) *error = {};
            auto* state = static_cast<CommandCallbackState*>(opaque);
            if (state == nullptr || state->Instance == nullptr ||
                state->BindCallback == nullptr || host == nullptr ||
                host->StructSize < sizeof(*host) ||
                host->InterfaceVersion != TYE_ABI_COMMAND_BIND_HOST_VERSION ||
                host->ContractHash !=
                    TYE_ABI_COMMAND_BIND_HOST_CONTRACT_HASH ||
                host->DeclareAccess == nullptr || host->GetEnvironment == nullptr ||
                host->CopyCapabilityProviders == nullptr || host->CopyNativeContexts == nullptr ||
                host->DeclareNativeAccess == nullptr) {
                SetCAbiModuleError(
                    error,
                    "runtime_module.c_abi_command_bind_host_invalid",
                    "The Host supplied an incompatible Command Bind v2 table.");
                return 0;
            }
            try {
                auto binding = std::make_shared<CommandBindingState>();
                TyeAbiCommandBindEnvironmentV2 environment{};
                environment.StructSize = sizeof(environment);
                if (!host->GetEnvironment(host->Context, &environment, error)) return 0;
                const ModuleGenerationOwner actualOwner{{environment.Owner.Module.Index,
                    environment.Owner.Module.Generation}, environment.Owner.CodeGeneration};
                if (environment.StructSize != sizeof(environment) ||
                    environment.InterfaceVersion != TYE_ABI_COMMAND_BIND_ENVIRONMENT_VERSION ||
                    environment.ContractHash != TYE_ABI_COMMAND_BIND_ENVIRONMENT_CONTRACT_HASH ||
                    !environment.Command.Host || environment.Command.Slot == TYE_ABI_INVALID_INDEX ||
                    !environment.Command.Generation || actualOwner != state->Owner ||
                    environment.CapabilityProviderScopeSpecified > 1 ||
                    environment.NativeContractHash != CommandBindNativeContractHash ||
                    environment.NativeContextsSize != sizeof(CommandBindContextOwner) ||
                    environment.NativeContextsAlignment != alignof(CommandBindContextOwner) ||
                    environment.NativeAccessSize != sizeof(CommandAccessDeclaration) ||
                    environment.NativeAccessAlignment != alignof(CommandAccessDeclaration) ||
                    environment.Reserved[0] || environment.Reserved[1]) {
                    SetCAbiModuleError(error, "runtime_module.command_bind_environment_invalid",
                        "The actual Bind environment does not match this SDK or owner."); return 0;
                }
                CommandBindContextOwner contexts;
                if (!host->CopyNativeContexts(host->Context, CommandBindNativeContractHash, &contexts,
                    sizeof(contexts), alignof(CommandBindContextOwner), error)) return 0;
                std::vector<TyeAbiGenerationOwner> wireProviders(environment.CapabilityProviderCount);
                std::uint32_t copied = 0;
                if (!host->CopyCapabilityProviders(host->Context, wireProviders.data(),
                    static_cast<std::uint32_t>(wireProviders.size()), &copied, error)) return 0;
                if (copied != wireProviders.size()) {
                    SetCAbiModuleError(error, "runtime_module.command_bind_environment_invalid",
                        "The complete immutable provider scope must be returned."); return 0;
                }
                std::vector<ModuleGenerationOwner> providers;
                providers.reserve(wireProviders.size());
                for (const auto& provider : wireProviders) providers.push_back({
                    {provider.Module.Index, provider.Module.Generation}, provider.CodeGeneration});
                // Keep exactly the current owner, including an actual empty
                // Contexts value. A former snapshot is never a fallback.
                state->Contexts = contexts;
                CommandBindContext context(
                    {environment.Command.Host, environment.Command.Slot, environment.Command.Generation},
                    contexts,
                    binding,
                    state->Owner,
                    providers,
                    environment.CapabilityProviderScopeSpecified != 0, host->Extensions);
                state->BindCallback(state->Instance.get(), context);
                if (!context.Diagnostics().empty()) {
                    const auto& failure = context.Diagnostics().front();
                    SetCAbiModuleError(
                        error, failure.Code(), failure.Message());
                    return 0;
                }
                for (const auto& access : binding->Accesses) {
                    if (access.Layout.IsValid()) {
                        if (!host->DeclareNativeAccess(host->Context, CommandBindNativeContractHash,
                            &access, sizeof(access), alignof(CommandAccessDeclaration), error)) return 0;
                        continue;
                    }
                    if (host->DeclareAccess(
                            host->Context,
                            access.Key.Domain,
                            access.Key.Provider,
                            access.Key.Object,
                            access.Key.Type,
                            static_cast<std::uint32_t>(access.Mode),
                            error) == 0) {
                        return 0;
                    }
                }
                for (const auto& capability : binding->Capabilities) {
                    if (!host->DeclareNativeAccess(host->Context, CommandBindNativeCapabilityHash,
                        &capability, sizeof(capability), alignof(CommandCapabilityDeclaration), error))
                        return 0;
                }
                return 1;
            } catch (const std::exception& exception) {
                SetCAbiModuleError(
                    error,
                    "runtime_module.c_abi_command_bind_failed",
                    exception.what());
            } catch (...) {
                SetCAbiModuleError(
                    error,
                    "runtime_module.c_abi_command_bind_failed",
                    "The C++ Command adapter failed while binding.");
            }
            return 0;
        }

        static TyeAbiCommandResult TYE_ABI_CALL Run(
            void* opaque,
            const TyeAbiCommandRunHostApi* host) noexcept {
            TyeAbiCommandResult result{};
            result.StructSize = sizeof(result);
            auto* state = static_cast<CommandCallbackState*>(opaque);
            if (state == nullptr || state->Instance == nullptr ||
                state->RunCallback == nullptr || host == nullptr ||
                host->StructSize < sizeof(*host) ||
                host->InterfaceVersion != TYE_ABI_COMMAND_RUN_HOST_VERSION ||
                host->ContractHash != TYE_ABI_COMMAND_RUN_HOST_CONTRACT_HASH) {
                static constexpr char Code[] =
                    "runtime_module.c_abi_command_run_host_invalid";
                static constexpr char Message[] =
                    "The Host supplied an incomplete ABI 13 Command run table.";
                result.Status = TYE_ABI_COMMAND_FAILURE;
                result.Severity = static_cast<std::uint32_t>(
                    Severity::CoreFatal);
                result.FailureImpact = static_cast<std::uint32_t>(
                    CommandFailureImpact::StopScheduler);
                result.Code = {Code, sizeof(Code) - 1};
                result.Message = {Message, sizeof(Message) - 1};
                return result;
            }
            try {
                auto context = CAbiCommandContextAccess::Create(
                    {host->Execution.CommandHost, host->Execution.CommandSlot, host->Execution.CommandGeneration},
                    state->Contexts, host->Execution);
                CAbiCommandContextAccess::BindResourceLoads(context, host->Extensions, host->Execution);
                auto command = state->RunCallback(
                    state->Instance.get(), context);
                result.Status = command.Succeeded
                                    ? TYE_ABI_COMMAND_SUCCESS
                                    : TYE_ABI_COMMAND_FAILURE;
                result.Severity = static_cast<std::uint32_t>(command.Level);
                result.FailureImpact =
                    static_cast<std::uint32_t>(command.Impact);
                if (!command.Succeeded) {
                    thread_local Error diagnostic;
                    diagnostic = command.Diagnostic;
                    result.Code = {diagnostic.Code().data(), diagnostic.Code().size()};
                    result.Message = {diagnostic.Message().data(), diagnostic.Message().size()};
                }
                return result;
            } catch (...) {
                static constexpr char Code[] =
                    "runtime_module.c_abi_command_run_failed";
                static constexpr char Message[] =
                    "The C++ Command adapter failed while running.";
                result.Status = TYE_ABI_COMMAND_FAILURE;
                result.Severity = static_cast<std::uint32_t>(
                    Severity::CoreFatal);
                result.FailureImpact = static_cast<std::uint32_t>(
                    CommandFailureImpact::StopScheduler);
                result.Code = {Code, sizeof(Code) - 1};
                result.Message = {Message, sizeof(Message) - 1};
                return result;
            }
        }
    };

    struct SnapshotStorage final {
        CommandPackage<SchedulerCommand> Package;
        std::vector<std::shared_ptr<CommandCallbackState>> Callbacks;
        std::size_t HistoryStart = 0;
        std::vector<std::vector<TyePlanPointRefV1>> Before;
        std::vector<std::vector<TyePlanPointRefV1>> After;
        std::vector<TyePlanHostV1> Hosts;
        std::vector<TyePlanCommandV2> Commands;
        std::vector<TyePlanCommandRegistrationV1> Registrations;
        std::vector<TyePlanBindInstanceV1> BindInstances;
        std::vector<TyeLocationPlanCommandV2> LocationCommands;
        std::vector<TyePlanDependencyV1> Dependencies;
        std::vector<TyePlanExportV1> Exports;
        std::vector<TyePlanPointV1> Points;
        std::vector<std::vector<TyePlanPointRefV1>> PointBefore;
        std::vector<std::vector<TyePlanPointRefV1>> PointAfter;
        std::vector<TyePlanTriggerV1> Triggers;
        std::vector<std::vector<TyePlanTargetV1>> Targets;
    };

    static TyeAbiCommandIdentity Convert(LogicalCommandId command) noexcept {
        return TyeAbiCommandIdentity{
            command.Host, command.Slot, command.Generation};
    }

    static std::uint32_t TYE_ABI_CALL LocationSnapshotCallback(void* opaque,
        std::uint32_t version, std::uint64_t hash, TyeLocationPlanViewV1* output,
        std::uint32_t bytes, TyeAbiModuleError* error) noexcept {
        if(opaque && output && version==TYE_PLAN_BIND_INSTANCES_SNAPSHOT_VERSION && hash==TYE_PLAN_BIND_INSTANCES_VIEW_HASH && bytes>=sizeof(TyePlanBindInstancesViewV1))return static_cast<CAbiCppSystemHostBridge*>(opaque)->BindingInstancesSnapshot(reinterpret_cast<TyePlanBindInstancesViewV1*>(output),error);
        if (opaque && output && version == TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION &&
            hash == TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH &&
            bytes >= sizeof(TyePlanCommandRegistryViewV1)) {
            return static_cast<CAbiCppSystemHostBridge*>(opaque)->RegistrySnapshot(
                reinterpret_cast<TyePlanCommandRegistryViewV1*>(output), error);
        }
        if (!opaque || !output || version != 1 || hash != TYE_LOCATION_PLAN_VIEW_HASH || bytes < sizeof(*output)) return 0;
        auto& self = *static_cast<CAbiCppSystemHostBridge*>(opaque);
        TyePlanViewV1 view{};
        if (!self.Snapshot(&view, error)) return 0;
        std::unique_ptr<SnapshotStorage> retired;
        auto lock = ::tye::detail::LockSystemHostMutex(self._mutex);
        try {
            auto& commands = self._snapshot->LocationCommands;
            *output = {sizeof(*output), 1, TYE_LOCATION_PLAN_VIEW_HASH, view.Revision, view.Name,
                view.Hosts, view.HostCount, view.CommandCount, commands.data(), view.Dependencies,
                view.DependencyCount, view.ExportCount, view.Exports, view.Points, view.PointCount,
                view.TriggerCount, view.Triggers};
            return 1;
        } catch (...) {
            retired = std::move(self._snapshot);
            SetCAbiModuleError(error, "runtime_module.location_snapshot_failed", "Named Source conversion failed; no snapshot was published.");
            return 0;
        }
    }
    static void TYE_ABI_CALL LocationReleaseCallback(void* opaque, const TyeLocationPlanViewV1* view) noexcept {
        if (!opaque || !view) return;
        auto& self = *static_cast<CAbiCppSystemHostBridge*>(opaque);
        std::unique_ptr<SnapshotStorage> retired;
        auto lock = ::tye::detail::LockSystemHostMutex(self._mutex);
        if (self._snapshot && view->Commands == self._snapshot->LocationCommands.data())
            retired = std::move(self._snapshot);
    }

    static std::uint32_t TYE_ABI_CALL SnapshotCallback(
        void* opaque,
        std::uint32_t version,
        std::uint64_t hash,
        TyePlanViewV1* output,
        std::uint32_t bytes,
        TyeAbiModuleError* error) noexcept {
        if(opaque && output && version==TYE_PLAN_BIND_INSTANCES_SNAPSHOT_VERSION && hash==TYE_PLAN_BIND_INSTANCES_VIEW_HASH && bytes>=sizeof(TyePlanBindInstancesViewV1))return static_cast<CAbiCppSystemHostBridge*>(opaque)->BindingInstancesSnapshot(reinterpret_cast<TyePlanBindInstancesViewV1*>(output),error);
        if (opaque && output && version == TYE_PLAN_COMMAND_REGISTRY_SNAPSHOT_VERSION &&
            hash == TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH &&
            bytes >= sizeof(TyePlanCommandRegistryViewV1)) {
            return static_cast<CAbiCppSystemHostBridge*>(opaque)->RegistrySnapshot(
                reinterpret_cast<TyePlanCommandRegistryViewV1*>(output), error);
        }
        return opaque == nullptr || version != 1 || hash != TYE_PLAN_VIEW_HASH ||
                       bytes < sizeof(TyePlanViewV1)
                   ? 0
                   : static_cast<CAbiCppSystemHostBridge*>(opaque)->Snapshot(
                         output, error);
    }

    std::uint32_t BindingInstancesSnapshot(TyePlanBindInstancesViewV1* output,TyeAbiModuleError* error)noexcept{
        auto lock=::tye::detail::LockSystemHostMutex(_mutex);
        if(!_snapshot || !output){SetCAbiModuleError(error,"runtime_module.plan_snapshot_missing","Binding instances require the original borrowed source snapshot.");return 0;}
        *output={sizeof(*output),1,TYE_PLAN_BIND_INSTANCES_VIEW_HASH,_snapshot->BindInstances.empty()?nullptr:_snapshot->BindInstances.data(),static_cast<std::uint32_t>(_snapshot->BindInstances.size()),0};return 1;
    }
    std::uint32_t RegistrySnapshot(
        TyePlanCommandRegistryViewV1* output,
        TyeAbiModuleError* error) noexcept {
        auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
        if (_snapshot == nullptr || output == nullptr) {
            SetCAbiModuleError(error, "runtime_module.plan_snapshot_missing",
                "Command registration requires an active Plan snapshot.");
            return 0;
        }
        const auto& registrations = _snapshot->Registrations;
        *output = {sizeof(*output), 1, TYE_PLAN_COMMAND_REGISTRY_VIEW_HASH,
            registrations.empty() ? nullptr : registrations.data(),
            static_cast<std::uint32_t>(registrations.size()), 0};
        return 1;
    }

    static void TYE_ABI_CALL ReleaseSnapshotCallback(
        void* opaque,
        const TyePlanViewV1* plan) noexcept {
        if (opaque != nullptr) {
            static_cast<CAbiCppSystemHostBridge*>(opaque)->ReleaseSnapshot(plan);
        }
    }

    std::uint32_t Snapshot(
        TyePlanViewV1* output,
        TyeAbiModuleError* error) noexcept {
        if (output == nullptr) return 0;
        // The prepared package can own the last Command/context/code reference
        // even when the Source changed after capture. Keep failed values alive
        // until the original bridge lock has left, just as published snapshots.
        CommandPackage<SchedulerCommand> package;
        std::unique_ptr<SnapshotStorage> snapshot;
        HostBuildContext context;
        auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
        if (_source == nullptr || _snapshot != nullptr) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_system_snapshot_conflict",
                "The Plan v1 source permits one outstanding snapshot.");
            return 0;
        }
        try {
            context.DeferCommandBindingsForAbiExport();
            auto built = _source->BuildCAbiPackage(context);
            if (!built) {
                SetCAbiModuleError(
                    error,
                    built.GetError().Code(),
                    built.GetError().Message());
                return 0;
            }
            package = std::move(built).Value();
            snapshot = std::make_unique<SnapshotStorage>();
            snapshot->Package = std::move(package);
            snapshot->Points.reserve(snapshot->Package.CheckPoints.size());
            snapshot->PointBefore.resize(snapshot->Package.CheckPoints.size());
            snapshot->PointAfter.resize(snapshot->Package.CheckPoints.size());
            for (std::size_t i = 0; i < snapshot->Package.CheckPoints.size(); ++i) {
                const auto& source = snapshot->Package.CheckPoints[i];
                for (const auto& ref : source.Before) snapshot->PointBefore[i].push_back({ref.Host, ref.Point});
                for (const auto& ref : source.After) snapshot->PointAfter[i].push_back({ref.Host, ref.Point});
                snapshot->Points.push_back({sizeof(TyePlanPointV1), 1, TYE_PLAN_POINT_HASH,
                    {source.Point.Host, source.Point.Point}, {source.StableName.data(), source.StableName.size()},
                    snapshot->PointBefore[i].data(), static_cast<std::uint32_t>(snapshot->PointBefore[i].size()),
                    static_cast<std::uint32_t>(snapshot->PointAfter[i].size()), snapshot->PointAfter[i].data()});
            }
            snapshot->Hosts.reserve(snapshot->Package.Hosts.size());
            for (const auto& host : snapshot->Package.Hosts) {
                snapshot->Hosts.push_back(TyePlanHostV1{
                    sizeof(TyePlanHostV1), 1, TYE_PLAN_HOST_HASH, host.Host, host.Parent,
                    {host.Name.data(), host.Name.size()}, static_cast<std::uint32_t>(host.Affinity), 0});
            }
            snapshot->Callbacks.reserve(snapshot->Package.Nodes.size());
            snapshot->Before.resize(snapshot->Package.Nodes.size());
            snapshot->After.resize(snapshot->Package.Nodes.size());
            snapshot->Commands.reserve(snapshot->Package.Nodes.size());
            snapshot->Registrations.reserve(snapshot->Package.Nodes.size());
            snapshot->BindInstances.reserve(snapshot->Package.Nodes.size());
            for (std::size_t index = 0;
                 index < snapshot->Package.Nodes.size(); ++index) {
                const auto& node = snapshot->Package.Nodes[index];
                auto callback = std::make_shared<CommandCallbackState>();
                callback->Command = node.Id.Origin;
                callback->Owner = node.Command.Owner;
                callback->RetiredBridge = _retirementToken;
                callback->Instance = node.Command.Instance;
                callback->Contexts = node.Command.Contexts;
                callback->RunCallback = node.Command.Invoke;
                if (node.DeferredBinding != nullptr) {
                    callback->BindCallback = node.DeferredBinding->Bind;
                    callback->Contexts = node.DeferredBinding->Contexts;
                    callback->Instance = node.DeferredBinding->Instance;
                    if(node.DeferredBinding->PrepareInstance){
                        auto candidate=node.DeferredBinding->PrepareInstance(node.DeferredBinding->Instance.get());
                        if(!candidate || candidate.get()==node.DeferredBinding->Instance.get()){
                            SetCAbiModuleError(error,"runtime_module.binding_candidate_invalid","The explicit binding factory must return a distinct live instance.");return 0;
                        }
                        callback->Instance=std::move(candidate);
                    }
                    callback->Owner = node.DeferredBinding->Owner;
                }
                for (const auto& placement : snapshot->Package.Placements) {
                    if (std::find(
                            placement.Boundary.Exits.begin(),
                            placement.Boundary.Exits.end(),
                            node.Id) != placement.Boundary.Exits.end()) {
                        for (const auto point : placement.Before) {
                            snapshot->Before[index].push_back({point.Host, point.Point});
                        }
                    }
                    if (std::find(
                            placement.Boundary.Entries.begin(),
                            placement.Boundary.Entries.end(),
                            node.Id) != placement.Boundary.Entries.end()) {
                        for (const auto point : placement.After) {
                            snapshot->After[index].push_back({point.Host, point.Point});
                        }
                    }
                }
                TyePlanCommandV2 command{};
                command.StructSize = sizeof(command);
                command.DescriptorVersion = TYE_PLAN_COMMAND_VERSION;
                command.ContractHash = TYE_PLAN_COMMAND_HASH;
                command.Identity = Convert(node.Id.Origin);
                command.Name = {
                    node.Command.Name.data(), node.Command.Name.size()};
                command.Affinity =
                    static_cast<std::uint32_t>(node.Command.Affinity);
                command.Before = snapshot->Before[index].empty()
                                     ? nullptr
                                     : snapshot->Before[index].data();
                command.BeforeCount = static_cast<std::uint32_t>(
                    snapshot->Before[index].size());
                command.After = snapshot->After[index].empty()
                                    ? nullptr
                                    : snapshot->After[index].data();
                command.AfterCount = static_cast<std::uint32_t>(
                    snapshot->After[index].size());
                command.Context = callback.get();
                command.Bind = callback->BindCallback == nullptr
                                   ? nullptr
                                   : &CommandCallbackState::Bind;
                command.Run = &CommandCallbackState::Run;
                snapshot->BindInstances.push_back({sizeof(TyePlanBindInstanceV1),1,TYE_PLAN_BIND_INSTANCE_HASH,Convert(node.Id.Origin),callback.get(),&CommandCallbackState::AcquireInstance,&CommandCallbackState::ReleaseInstance});
                snapshot->Callbacks.push_back(std::move(callback));
                snapshot->Commands.push_back(command);
                snapshot->Registrations.push_back(TyePlanCommandRegistrationV1{
                    sizeof(TyePlanCommandRegistrationV1), 1,
                    TYE_PLAN_COMMAND_REGISTRATION_HASH,
                    Convert(node.Id.Origin),
                    {node.Registration.StableKey.data(),
                     node.Registration.StableKey.size()},
                    node.Registration.HistoryNumber,
                    node.Registration.IsRegistered() && !node.Registration.Required
                        ? TYE_PLAN_COMMAND_REGISTRATION_OPTIONAL : 0u});
            }
            snapshot->Dependencies.reserve(snapshot->Package.Edges.size());
            for (const auto& edge : snapshot->Package.Edges) {
                TyePlanDependencyV1 dependency{};
                dependency.StructSize = sizeof(dependency);
                dependency.Version = 1;
                dependency.ContractHash = TYE_PLAN_DEPENDENCY_HASH;
                dependency.Kind = static_cast<std::uint32_t>(edge.Kind);
                dependency.Command = Convert(edge.Command.Origin);
                dependency.Dependency = Convert(edge.Dependency.Origin);
                snapshot->Dependencies.push_back(dependency);
            }
            snapshot->Exports.reserve(snapshot->Package.Exports.size());
            for (const auto& source : snapshot->Package.Exports) {
                if (source.Boundary.Entries.size() != 1 ||
                    source.Boundary.Exits.size() != 1 ||
                    source.Boundary.Entries.front() !=
                        source.Boundary.Exits.front()) {
                    SetCAbiModuleError(
                        error,
                        "runtime_module.c_abi_export_boundary_unsupported",
                        "Plan v1 requires an explicit single-Command export boundary in this revision.");
                    return 0;
                }
                TyePlanExportV1 exported{};
                exported.StructSize = sizeof(exported);
                exported.Version = 1;
                exported.ContractHash = TYE_PLAN_EXPORT_HASH;
                exported.SourceHost = source.SourceHost;
                exported.Port = source.Port;
                exported.Name = {source.Name.data(), source.Name.size()};
                exported.Command = Convert(
                    source.Boundary.Entries.front().Origin);
                snapshot->Exports.push_back(exported);
            }

            snapshot->Triggers.reserve(snapshot->Package.Triggers.size());
            snapshot->Targets.resize(snapshot->Package.Triggers.size());
            for (std::size_t i = 0; i < snapshot->Package.Triggers.size(); ++i) {
                const auto& source = snapshot->Package.Triggers[i];
                for (const auto& target : source.Targets) {
                    snapshot->Targets[i].push_back({sizeof(TyePlanTargetV1), 1, TYE_PLAN_TARGET_HASH,
                        Convert(target.Command.Origin), static_cast<std::uint32_t>(target.Policy), 0});
                }
                snapshot->Triggers.push_back({sizeof(TyePlanTriggerV1), 1, TYE_PLAN_TRIGGER_HASH,
                    source.Host, source.Trigger, Convert(source.Producer.Origin),
                    {source.ReleasePoint.Host, source.ReleasePoint.Point}, snapshot->Targets[i].data(),
                    static_cast<std::uint32_t>(snapshot->Targets[i].size()), source.QueueDepth});
            }

            if (_locationRole) {
                for (const auto& host : snapshot->Hosts)
                    if (host.Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD)
                        throw std::invalid_argument("Named Source conflicts with forced Host affinity");
                snapshot->LocationCommands.reserve(snapshot->Commands.size());
                for (const auto& source : snapshot->Commands) {
                    if (source.Affinity == TYE_ABI_EXECUTION_SCHEDULER_THREAD)
                        throw std::invalid_argument("Named Source conflicts with forced Command affinity");
                    snapshot->LocationCommands.push_back({sizeof(TyeLocationPlanCommandV2), TYE_LOCATION_PLAN_COMMAND_VERSION, TYE_LOCATION_PLAN_COMMAND_HASH,
                        source.Identity, source.Name, TYE_LOCATION_NAMED, 0, _locationRole,
                        source.Before, source.BeforeCount, source.AfterCount, source.After,
                        source.Context, source.Bind, source.Run});
                }
            }
            // Retain callback state before publishing the snapshot. Release is
            // noexcept and must never allocate while the Host unwinds a failure.
            snapshot->HistoryStart = _callbackHistory.size();
            _callbackHistory.insert(_callbackHistory.end(),
                snapshot->Callbacks.begin(), snapshot->Callbacks.end());
            *output = {};
            output->StructSize = sizeof(*output);
            output->InterfaceVersion = 1;
            output->ContractHash = TYE_PLAN_VIEW_HASH;
            output->Revision = snapshot->Package.SourceRevision;
            output->Name = {_source->Name().data(), _source->Name().size()};
            output->Hosts = snapshot->Hosts.data();
            output->HostCount = static_cast<std::uint32_t>(snapshot->Hosts.size());
            output->Commands = snapshot->Commands.empty()
                                   ? nullptr
                                   : snapshot->Commands.data();
            output->CommandCount = static_cast<std::uint32_t>(
                snapshot->Commands.size());
            output->Dependencies = snapshot->Dependencies.empty()
                                       ? nullptr
                                       : snapshot->Dependencies.data();
            output->DependencyCount = static_cast<std::uint32_t>(
                snapshot->Dependencies.size());
            output->Exports = snapshot->Exports.empty()
                                  ? nullptr
                                  : snapshot->Exports.data();
            output->ExportCount = static_cast<std::uint32_t>(
                snapshot->Exports.size());
            output->Points = snapshot->Points.empty() ? nullptr : snapshot->Points.data();
            output->PointCount = static_cast<std::uint32_t>(snapshot->Points.size());
            output->Triggers = snapshot->Triggers.empty() ? nullptr : snapshot->Triggers.data();
            output->TriggerCount = static_cast<std::uint32_t>(snapshot->Triggers.size());
            _snapshot = std::move(snapshot);
            return 1;
        } catch (const std::exception& exception) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_system_snapshot_failed",
                exception.what());
        } catch (...) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_system_snapshot_failed",
                "The C++ SystemHost adapter could not build its snapshot.");
        }
        return 0;
    }

    void ReleaseSnapshot(const TyePlanViewV1* plan) noexcept {
        std::unique_ptr<SnapshotStorage> retired;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(_mutex);
            if (_snapshot == nullptr || plan == nullptr ||
                plan->Commands != (_snapshot->Commands.empty()
                                       ? nullptr
                                       : _snapshot->Commands.data())) {
                return;
            }
            retired = std::move(_snapshot);
            // These callbacks remain owned by the departing snapshot until
            // after the mutex unlocks. Legacy snapshots rely on the history.
            auto first = _callbackHistory.begin() + retired->HistoryStart;
            _callbackHistory.erase(std::remove_if(first, _callbackHistory.end(),
                [](const auto& callback) {
                    return callback->AcquiredByPlan.load(std::memory_order_acquire);
                }), _callbackHistory.end());
        }
    }

    std::mutex _mutex;
    ISystemHost* _source = nullptr;
    std::unique_ptr<SnapshotStorage> _snapshot;
    std::vector<std::shared_ptr<CommandCallbackState>> _callbackHistory;
    RetirementToken _retirementToken;
    CapabilityContext* _capabilities = nullptr;
    bool _capabilityContextInjected = false;
    std::uint64_t _locationRole = 0;
};

class CAbiCppObjectHostBridge final {
public:
    using RetirementToken =
        CAbiCppSystemHostBridge::RetirementToken;

    explicit CAbiCppObjectHostBridge(
        const TyeAbiObjectHostContext& source) noexcept
        : _source(source),
          _capabilities(source.Capabilities),
          _systemHost(_capabilities.Context()) {
        _context.StructSize = sizeof(_context);
        _context.Owner = FromCAbi(source.Owner.Module);
        _context.CodeGeneration = source.Owner.CodeGeneration;
        _context.World = WorldFromCAbi(source.World);
        _context.Capabilities = _capabilities.Context();
        if (source.Resources.StructSize >= sizeof(source.Resources) &&
            source.Resources.Context != nullptr &&
            source.Resources.Allocate != nullptr &&
            source.Resources.Release != nullptr &&
            source.Resources.RetainForReload != nullptr &&
            source.Resources.IsActive != nullptr &&
            source.Resources.Declare != nullptr &&
            source.Resources.Borrow != nullptr &&
            source.Resources.ReleaseBorrow != nullptr &&
            source.Resources.QueryBorrow != nullptr &&
            source.Resources.EndExecution != nullptr) {
            _context.Resources.StructSize = sizeof(_context.Resources);
            _context.Resources.Context = this;
            _context.Resources.Allocate = &AllocateResource;
            _context.Resources.Release = &ReleaseResource;
            _context.Resources.RetainForReload = &RetainResourceForReload;
            _context.Resources.IsActive = &IsResourceActive;
            _context.Resources.PrepareBinding = &PrepareResourceBinding;
            _context.Resources.CommitBinding = &CommitResourceBinding;
            _context.Resources.RollbackBinding = &RollbackResourceBinding;
            _context.Resources.GetRevision = &GetResourceRevision;
            _context.Resources.ReadBinding = &ReadResourceBinding;
            _context.Resources.Leases.StructSize =
                sizeof(_context.Resources.Leases);
            _context.Resources.Leases.InterfaceVersion =
                ResourceLeaseHostApiVersion;
            _context.Resources.Leases.ProviderIdentity =
                source.Resources.ProviderIdentity;
            _context.Resources.Leases.Context = this;
            _context.Resources.Leases.Declare = &DeclareResourceLease;
            _context.Resources.Leases.Borrow = &BorrowResourceLease;
            _context.Resources.Leases.Release = &ReleaseResourceLease;
            _context.Resources.Leases.Query = &QueryResourceLease;
            _context.Resources.Leases.EndExecution = &EndResourceExecution;
        }
        if (source.Controls.StructSize >= sizeof(source.Controls) &&
            source.Controls.Context != nullptr &&
            source.Controls.Declare != nullptr &&
            source.Controls.Resolve != nullptr &&
            source.Controls.Release != nullptr &&
            source.Controls.QueryOwner != nullptr &&
            source.Controls.EndExecution != nullptr) {
            _context.Controls.StructSize = sizeof(_context.Controls);
            _context.Controls.InterfaceVersion =
                ControlAccessHostApiVersion;
            _context.Controls.ProviderIdentity =
                source.Controls.ProviderIdentity;
            _context.Controls.Context = this;
            _context.Controls.Declare = &DeclareControl;
            _context.Controls.Resolve = &ResolveControl;
            _context.Controls.Release = &ReleaseControl;
            _context.Controls.QueryOwner = &QueryControlOwner;
            _context.Controls.EndExecution = &EndControlExecution;
        }
        if (source.Diagnostics.StructSize >= sizeof(source.Diagnostics) &&
            source.Diagnostics.Emit != nullptr) {
            _context.Diagnostics.StructSize = sizeof(_context.Diagnostics);
            _context.Diagnostics.InterfaceVersion = DiagnosticHostApiVersion;
            _context.Diagnostics.Context = this;
            _context.Diagnostics.Emit = &EmitDiagnostic;
        }
        if (source.Ports.StructSize >= sizeof(source.Ports) &&
            source.Ports.Register != nullptr &&
            source.Ports.Unregister != nullptr &&
            source.Ports.Connect != nullptr &&
            source.Ports.Disconnect != nullptr) {
            _context.Ports.StructSize = sizeof(_context.Ports);
            _context.Ports.InterfaceVersion = HostPortHostApiVersion;
            _context.Ports.Context = this;
            _context.Ports.Register = &RegisterPort;
            _context.Ports.Unregister = &UnregisterPort;
            _context.Ports.Connect = &ConnectPort;
            _context.Ports.Disconnect = &DisconnectPort;
        }
        if (source.LauncherBinding != nullptr &&
            source.LauncherBinding->StructSize >=
                sizeof(TyeAbiLauncherBindingContext)) {
            const auto& input = *source.LauncherBinding;
            _launcher.StructSize = sizeof(_launcher);
            _launcher.InterfaceVersion = LauncherBindingContextVersion;
            _launcher.Binding.StructSize = sizeof(_launcher.Binding);
            _launcher.Binding.Activation =
                static_cast<LauncherActivation>(input.Binding.Activation);
            _launcher.Binding.Policy =
                static_cast<LauncherBindingPolicy>(input.Binding.Policy);
            _launcher.Binding.State =
                static_cast<LauncherBindingState>(input.Binding.State);
            _launcher.Binding.Binding = WorldLauncherBindingIdentity{
                input.Binding.Binding.Index,
                input.Binding.Binding.Generation};
            _launcher.Binding.Revision = input.Binding.Revision;
            _launcher.Binding.World = WorldFromCAbi(input.Binding.World);
            _launcher.Binding.Launcher = input.Binding.Launcher;
            _launcher.Binding.Control = input.Binding.Control;
            _launcher.Binding.Owner = FromCAbi(input.Binding.Owner);
            _launcher.Binding.Port = HostPortIdentity{
                input.Binding.Port.Index, input.Binding.Port.Generation};
            _launcher.Ports = _context.Ports;
            _context.LauncherBinding = &_launcher;
        }
    }

    [[nodiscard]] const ObjectHostContext& Context() const noexcept {
        return _context;
    }

    void SetRetirementToken(RetirementToken token) noexcept {
        _retirementObserver = token;
        _retirementToken = token;
        _systemHost.SetRetirementToken(std::move(token));
    }

    [[nodiscard]] RetirementToken Retirement() const noexcept {
        return _retirementToken;
    }

    void DetachForRetirement() noexcept {
        _retirementRequested.store(true, std::memory_order_release);
        _systemHost.DetachForRetirement();
        _retirementToken.reset();
    }

    void SetRetirementProbe(
        void (*probe)(void*, std::uint64_t) noexcept,
        void* context,
        std::uint64_t id) noexcept {
        _retirementProbe = probe;
        _retirementProbeContext = context;
        _retirementId = id;
    }

    [[nodiscard]] bool CanReap() const noexcept {
        auto lock = ::tye::detail::LockSystemHostMutex(_resourceMintMutex);
        return _retirementRequested.load(std::memory_order_acquire) &&
               _resourceMints.Empty() && _retirementObserver.expired();
    }

    std::uint32_t ExportSystemHost(
        ISystemHost& source,
        TyeObjectPlanSourceV1& output,
        TyeAbiModuleError* error) noexcept {
        return _systemHost.Export(source, output, error);
    }
    std::uint32_t ExportLocationSystemHost(ISystemHost& source, std::uint64_t role,
        TyeLocationPlanSourceV1& output, TyeAbiModuleError* error) noexcept {
        return _systemHost.ExportLocation(source, role, output, error);
    }

private:
    void NotifyResourceRetirementIfReady(bool ready) noexcept {
        if (ready && _retirementProbe != nullptr) {
            _retirementProbe(_retirementProbeContext, _retirementId);
        }
    }

    static TyeAbiOpaqueHandle ToCAbiToken(
        const ResourceLeaseToken token) noexcept {
        return EncodeResourceLeaseToken(token);
    }

    static ResourceLeaseToken FromCAbiToken(
        const TyeAbiOpaqueHandle token) noexcept {
        return DecodeResourceLeaseToken(token);
    }

    static TyeAbiOpaqueHandle ToCAbiControlToken(
        const ControlAccessToken token) noexcept {
        return TyeAbiOpaqueHandle{
            static_cast<std::uint32_t>(token.Id),
            static_cast<std::uint32_t>(token.Generation),
            token.Generation};
    }

    static ControlAccessToken FromCAbiControlToken(
        const TyeAbiOpaqueHandle token) noexcept {
        return ControlAccessToken{
            token.Index,
            token.Provider != 0 ? token.Provider : token.Generation};
    }

    static TyeAbiExecutionIdentity ToCAbiExecution(
        const ExecutionContextIdentity& execution) noexcept {
        return TyeAbiExecutionIdentity{
            execution.ExecutionSet,
            0,
            0,
            execution.Epoch,
            execution.CommandHost,
            execution.CommandSlot,
            execution.CommandGeneration,
            {},
            {Handle<struct CAbiWorldTag>::InvalidIndex, 0},
            {},
        };
    }

    static TyeAbiResourceRequest ToCAbiRequest(
        const ResourceLeaseRequest& request) noexcept {
        return TyeAbiResourceRequest{
            .StructSize = sizeof(TyeAbiResourceRequest),
            .Access = static_cast<std::uint8_t>(request.Access),
            .Type = request.Type,
            .Resource = {
                request.Resource.Index, request.Resource.Generation},
            .ExpectedPayloadRevision = request.ExpectedPayloadRevision,
            .PayloadSize = request.PayloadSize,
            .PayloadAlignment = request.PayloadAlignment,
            .Execution = ToCAbiExecution(request.Execution),
        };
    }

    static TyeAbiControlAccessRequest ToCAbiRequest(
        const ControlAccessRequest& request) noexcept {
        return TyeAbiControlAccessRequest{
            .StructSize = sizeof(TyeAbiControlAccessRequest),
            .Scope = static_cast<std::uint8_t>(request.Scope),
            .Access = static_cast<std::uint8_t>(request.Access),
            .Type = request.Type,
            .World = {request.World.Index, request.World.Generation},
            .InterfaceVersion = request.InterfaceVersion,
            .InterfaceSize = request.InterfaceSize,
            .ContractHash = request.ContractHash,
            .Execution = ToCAbiExecution(request.Execution),
        };
    }

    static void CopyResourceView(
        const TyeAbiResourceView& source,
        ResourcePayloadView& target) noexcept {
        target = {};
        target.StructSize = sizeof(target);
        target.Access = static_cast<AccessMode>(source.Access);
        target.Type = source.Type;
        target.Token = FromCAbiToken(source.Borrow);
        target.Resource = ResourceIdentity{
            source.Resource.Index, source.Resource.Generation};
        target.Owner = FromCAbi(source.Owner);
        target.Payload = source.Payload;
        target.PayloadRevision = source.PayloadRevision;
        target.PayloadSize = source.PayloadSize;
        target.PayloadAlignment = source.PayloadAlignment;
    }

    static std::uint32_t AllocateResource(
        void* opaque,
        TypeId type,
        ResourceIdentity* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiHandle convertedOutput{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Resources.Allocate(
            bridge._source.Resources.Context,
            type,
            &convertedOutput,
            &convertedError);
        if (accepted != 0) {
            *output = ResourceIdentity{
                convertedOutput.Index, convertedOutput.Generation};
        } else {
            CopyCAbiError(convertedError, error);
        }
        return accepted;
    }

    static std::uint32_t ReleaseResource(
        void* opaque,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Resources.Release(
            bridge._source.Resources.Context,
            type,
            TyeAbiHandle{handle.Index, handle.Generation},
            &convertedError);
        if (accepted == 0) CopyCAbiError(convertedError, error);
        return accepted;
    }

    static std::uint32_t RetainResourceForReload(
        void* opaque,
        TypeId type,
        ResourceIdentity handle,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Resources.RetainForReload(
            bridge._source.Resources.Context,
            type,
            TyeAbiHandle{handle.Index, handle.Generation},
            &convertedError);
        if (accepted == 0) CopyCAbiError(convertedError, error);
        return accepted;
    }

    static std::uint32_t IsResourceActive(
        void* opaque,
        TypeId type,
        ResourceIdentity handle) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        return bridge._source.Resources.IsActive(
            bridge._source.Resources.Context,
            type,
            TyeAbiHandle{handle.Index, handle.Generation});
    }

    static std::uint32_t PrepareResourceBinding(
        void*, TypeId, ResourceIdentity, std::uint64_t, ModuleError*) noexcept {
        return 1;
    }

    static std::uint32_t CommitResourceBinding(
        void*, TypeId, ResourceIdentity, ModuleError*) noexcept {
        return 1;
    }

    static std::uint32_t RollbackResourceBinding(
        void*, TypeId, ResourceIdentity, ModuleError*) noexcept {
        return 1;
    }

    static std::uint32_t GetResourceRevision(
        void* opaque,
        TypeId type,
        ResourceIdentity handle,
        std::uint64_t* revision,
        ModuleError* error) noexcept {
        if (revision != nullptr) *revision = 0;
        if (opaque == nullptr || revision == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiResourceRequest request{};
        request.StructSize = sizeof(request);
        request.Type = type;
        request.Resource = {handle.Index, handle.Generation};
        TyeAbiOpaqueHandle result{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Resources.Declare(
            bridge._source.Resources.Context,
            &request,
            &result,
            &convertedError);
        if (accepted != 0 && result.Provider != 0) {
            *revision = result.Provider;
            return 1;
        }
        CopyCAbiError(convertedError, error);
        return 0;
    }

    static std::uint32_t ReadResourceBinding(
        void* opaque,
        TypeId type,
        ResourceIdentity handle,
        ResourceBindingView* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        std::uint64_t revision = 0;
        if (GetResourceRevision(opaque, type, handle, &revision, error) == 0 ||
            output == nullptr) {
            return 0;
        }
        output->Present = 1;
        return 1;
    }

    static std::uint32_t DeclareResourceLease(
        void* opaque,
        const ResourceLeaseRequest* request,
        ResourceAccessBindingView* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        if (!HasValidResourceLeaseRequestHeader(request)) {
            SetModuleError(error, "resource.lease_request_invalid",
                "Resource declaration requires a complete supported request header.");
            return 0;
        }
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        const auto convertedRequest = ToCAbiRequest(*request);
        TyeAbiOpaqueHandle token{};
        TyeAbiModuleError convertedError{};
        auto lock = ::tye::detail::LockSystemHostMutex(bridge._resourceMintMutex);
        const auto accepted = bridge._source.Resources.Declare(
            bridge._source.Resources.Context,
            &convertedRequest,
            &token,
            &convertedError);
        if (accepted == 0) {
            CopyCAbiError(convertedError, error);
            return 0;
        }
        const auto trackedToken = FromCAbiToken(token);
        if (!bridge._resourceMints.Track(
                detail::ResourceMintKind::Binding,
                trackedToken,
                request->Execution)) {
            TyeAbiModuleError ignored{};
            static_cast<void>(bridge._source.Resources.ReleaseBorrow(
                bridge._source.Resources.Context, token, &ignored));
            SetModuleError(
                error,
                "resource.lease_tracking_failed",
                "The SDK could not retain the exact Resource binding mint.");
            return 0;
        }
        output->StructSize = sizeof(*output);
        output->Token = FromCAbiToken(token);
        output->LayoutRevision = request->ExpectedPayloadRevision;
        output->LayoutContext = bridge._source.Resources.Context;
        output->ValidateLayout = [](const void*, std::uint64_t expected) noexcept {
            return expected != 0 ? 1u : 0u;
        };
        output->TryClaimLayout = [](void*, std::uint64_t expected) noexcept {
            return expected != 0 ? 1u : 0u;
        };
        output->ReleaseLayoutClaim = [](void*) noexcept {};
        return 1;
    }

    static std::uint32_t BorrowResourceLease(
        void*, ResourceLeaseToken, const ResourceLeaseRequest*,
        ResourcePayloadView*, ModuleError* error) noexcept {
        SetModuleError(error, "resource.representation_required",
            "Public Resource borrowing requires an explicit native or stable-view Grant.");
        return 0;
    }

    static std::uint32_t ReleaseResourceLease(
        void* opaque,
        ResourceLeaseToken token,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        bool notifyRetirement = false;
        std::uint32_t accepted = 0;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(bridge._resourceMintMutex);
            if (!bridge._resourceMints.Contains(token)) {
                SetModuleError(
                    error,
                    "resource.lease_not_minted",
                    "The Resource token was not minted by this SDK Host bridge.");
                return 0;
            }
            accepted = bridge._source.Resources.ReleaseBorrow(
                bridge._source.Resources.Context,
                ToCAbiToken(token),
                &convertedError);
            if (accepted != 0) {
                static_cast<void>(bridge._resourceMints.Release(token));
                notifyRetirement =
                    bridge._retirementRequested.load(
                        std::memory_order_acquire) &&
                    bridge._resourceMints.Empty();
            }
        }
        if (accepted == 0) {
            CopyCAbiError(convertedError, error);
        } else {
            bridge.NotifyResourceRetirementIfReady(notifyRetirement);
        }
        return accepted;
    }

    static std::uint32_t QueryResourceLease(
        void* opaque,
        ResourceLeaseToken token,
        ResourcePayloadView* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiResourceView convertedView{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Resources.QueryBorrow(
            bridge._source.Resources.Context,
            ToCAbiToken(token),
            &convertedView,
            &convertedError);
        if (accepted == 0) {
            CopyCAbiError(convertedError, error);
            return 0;
        }
        CopyResourceView(convertedView, *output);
        return 1;
    }

    static void EndResourceExecution(
        void* opaque,
        const ExecutionContextIdentity* execution) noexcept {
        if (opaque == nullptr || execution == nullptr) return;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        const auto converted = ToCAbiExecution(*execution);
        bool notifyRetirement = false;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(bridge._resourceMintMutex);
            bridge._source.Resources.EndExecution(
                bridge._source.Resources.Context, &converted);
            static_cast<void>(
                bridge._resourceMints.ReleaseExecution(*execution));
            notifyRetirement =
                bridge._retirementRequested.load(std::memory_order_acquire) &&
                bridge._resourceMints.Empty();
        }
        bridge.NotifyResourceRetirementIfReady(notifyRetirement);
    }

    static std::uint32_t DeclareControl(
        void* opaque,
        const ControlAccessRequest* request,
        ControlAccessToken* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        if (!HasValidControlAccessRequestHeader(request)) {
            SetModuleError(error, "control.access_request_invalid",
                "Control declaration requires a complete supported request header.");
            return 0;
        }
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        const auto convertedRequest = ToCAbiRequest(*request);
        TyeAbiOpaqueHandle token{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Controls.Declare(
            bridge._source.Controls.Context,
            &convertedRequest,
            &token,
            &convertedError);
        if (accepted != 0) {
            *output = FromCAbiControlToken(token);
        } else {
            CopyCAbiError(convertedError, error);
        }
        return accepted;
    }

    static std::uint32_t ResolveControl(
        void* opaque,
        ControlAccessToken token,
        const ExecutionContextIdentity* execution,
        ControlAccessView* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || execution == nullptr || output == nullptr) {
            return 0;
        }
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        const auto convertedExecution = ToCAbiExecution(*execution);
        TyeAbiControlAccessView convertedView{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Controls.Resolve(
            bridge._source.Controls.Context,
            ToCAbiControlToken(token),
            &convertedExecution,
            &convertedView,
            &convertedError);
        if (accepted != 0) {
            output->StructSize = sizeof(*output);
            output->Token = FromCAbiControlToken(convertedView.Borrow);
            output->Owner = FromCAbi(convertedView.Owner);
            output->Interface = convertedView.Interface;
            output->Instance = convertedView.Instance;
            output->InterfaceVersion = convertedView.InterfaceVersion;
            output->InterfaceSize = convertedView.InterfaceSize;
            output->ContractHash = convertedView.ContractHash;
        } else {
            CopyCAbiError(convertedError, error);
        }
        return accepted;
    }

    static std::uint32_t ReleaseControl(
        void* opaque,
        ControlAccessToken token,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Controls.Release(
            bridge._source.Controls.Context,
            ToCAbiControlToken(token),
            &convertedError);
        if (accepted == 0) CopyCAbiError(convertedError, error);
        return accepted;
    }

    static std::uint32_t QueryControlOwner(
        void* opaque,
        ControlAccessToken token,
        ModuleGenerationOwner* output,
        ModuleError* error) noexcept {
        if (output != nullptr) *output = {};
        if (opaque == nullptr || output == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiGenerationOwner convertedOwner{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Controls.QueryOwner(
            bridge._source.Controls.Context,
            ToCAbiControlToken(token),
            &convertedOwner,
            &convertedError);
        if (accepted != 0) {
            *output = FromCAbi(convertedOwner);
        } else {
            CopyCAbiError(convertedError, error);
        }
        return accepted;
    }

    static void EndControlExecution(
        void* opaque,
        const ExecutionContextIdentity* execution) noexcept {
        if (opaque == nullptr || execution == nullptr) return;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        const auto converted = ToCAbiExecution(*execution);
        bridge._source.Controls.EndExecution(
            bridge._source.Controls.Context, &converted);
    }

    static void CopyError(
        const TyeAbiModuleError& source,
        ModuleError* target) noexcept {
        CopyCAbiError(source, target);
    }

    static std::uint32_t EmitDiagnostic(
        void* opaque,
        const ModuleDiagnosticEventView* event,
        ModuleError* error) noexcept {
        if (opaque == nullptr || event == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        std::vector<TyeAbiDiagnosticSubject> subjects;
        try {
            subjects.reserve(event->SubjectCount);
            for (std::uint32_t index = 0; index < event->SubjectCount; ++index) {
                const auto& source = event->Subjects[index];
                TyeAbiDiagnosticSubject target{};
                target.StructSize = sizeof(target);
                target.Kind = static_cast<std::uint32_t>(source.Kind);
                std::copy(
                    std::begin(source.Values), std::end(source.Values),
                    std::begin(target.Values));
                subjects.push_back(target);
            }
        } catch (...) {
            SetModuleError(
                error,
                "runtime_module.diagnostic_allocation_failed",
                "The SDK could not translate a diagnostic event.");
            return 0;
        }
        TyeAbiDiagnosticEvent converted{};
        converted.StructSize = sizeof(converted);
        converted.Severity = static_cast<std::uint32_t>(event->Level);
        converted.Code = event->Code;
        converted.CodeName = {
            event->CodeName.Data, event->CodeName.Size};
        converted.Message = {
            event->Message.Data, event->Message.Size};
        converted.Subjects = subjects.empty() ? nullptr : subjects.data();
        converted.SubjectCount = static_cast<std::uint32_t>(subjects.size());
        TyeAbiModuleError convertedError{};
        const auto emitted = bridge._source.Diagnostics.Emit(
            bridge._source.Diagnostics.Context, &converted, &convertedError);
        CopyError(convertedError, error);
        return emitted;
    }

    static std::uint32_t RegisterPort(
        void* opaque,
        const HostPortRegistrationRequest* request,
        HostPortIdentity* output,
        ModuleError* error) noexcept {
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiHostPortRegistration converted{};
        converted.StructSize = sizeof(converted);
        converted.Scope = static_cast<std::uint8_t>(request->Scope);
        converted.Port = request->Port;
        converted.ProviderObject = request->ProviderObject;
        converted.World = {request->World.Index, request->World.Generation};
        converted.ContractVersion = request->ContractVersion;
        converted.CommandFormatVersion = request->CommandFormatVersion;
        converted.ContractHash = request->ContractHash;
        converted.CommandFormatHash = request->CommandFormatHash;
        converted.Owner = {
            {request->ProviderOwner.Module.Index,
             request->ProviderOwner.Module.Generation},
            request->ProviderOwner.CodeGeneration};
        TyeAbiOpaqueHandle handle{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Ports.Register(
            bridge._source.Ports.Context,
            &converted,
            &handle,
            &convertedError);
        *output = HostPortIdentity{handle.Index, handle.Generation};
        CopyError(convertedError, error);
        return accepted;
    }

    static std::uint32_t UnregisterPort(
        void* opaque,
        HostPortIdentity port,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Ports.Unregister(
            bridge._source.Ports.Context,
            TyeAbiOpaqueHandle{port.Index, port.Generation, 1},
            &convertedError);
        CopyError(convertedError, error);
        return accepted;
    }

    static std::uint32_t ConnectPort(
        void* opaque,
        const HostPortConnectionRequest* request,
        HostPortConnectionIdentity* output,
        ModuleError* error) noexcept {
        if (opaque == nullptr || request == nullptr || output == nullptr) {
            return 0;
        }
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiHostPortConnection converted{};
        converted.StructSize = sizeof(converted);
        converted.Scope = static_cast<std::uint8_t>(request->Scope);
        converted.Port = request->Port;
        converted.World = {request->World.Index, request->World.Generation};
        converted.ContractVersion = request->ContractVersion;
        converted.CommandFormatVersion = request->CommandFormatVersion;
        converted.ContractHash = request->ContractHash;
        converted.CommandFormatHash = request->CommandFormatHash;
        converted.Owner = {
            {request->ConsumerOwner.Module.Index,
             request->ConsumerOwner.Module.Generation},
            request->ConsumerOwner.CodeGeneration};
        TyeAbiOpaqueHandle handle{};
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Ports.Connect(
            bridge._source.Ports.Context,
            &converted,
            &handle,
            &convertedError);
        *output = HostPortConnectionIdentity{handle.Index, handle.Generation};
        CopyError(convertedError, error);
        return accepted;
    }

    static std::uint32_t DisconnectPort(
        void* opaque,
        HostPortConnectionIdentity connection,
        ModuleError* error) noexcept {
        if (opaque == nullptr) return 0;
        auto& bridge = *static_cast<CAbiCppObjectHostBridge*>(opaque);
        TyeAbiModuleError convertedError{};
        const auto accepted = bridge._source.Ports.Disconnect(
            bridge._source.Ports.Context,
            TyeAbiOpaqueHandle{
                connection.Index, connection.Generation, 1},
            &convertedError);
        CopyError(convertedError, error);
        return accepted;
    }

    TyeAbiObjectHostContext _source{};
    CAbiCapabilityBridge _capabilities;
    ObjectHostContext _context{};
    LauncherBindingContext _launcher{};
    RetirementToken _retirementToken;
    std::weak_ptr<CAbiCppObjectBridgeRetirementToken> _retirementObserver;
    CAbiCppSystemHostBridge _systemHost;
    mutable std::mutex _resourceMintMutex;
    detail::ResourceMintLedger _resourceMints;
    std::atomic<bool> _retirementRequested{false};
    void (*_retirementProbe)(void*, std::uint64_t) noexcept = nullptr;
    void* _retirementProbeContext = nullptr;
    std::uint64_t _retirementId = 0;
};

template <typename T>
class CAbiCppObjectHostRegistry final {
public:
    static bool Add(
        void* storage,
        const std::shared_ptr<CAbiCppObjectHostBridge>& bridge) noexcept {
        if (!storage || !bridge) return false;
        try {
            const auto id = NextRetirementId();
            if (!id) return false;
            auto token = std::make_shared<RetirementToken>();
            // Allocate the sole registry node while preparation may still fail.
            Registry prepared;
            prepared.emplace(ActiveKey(storage), bridge);
            auto node = prepared.extract(ActiveKey(storage));
            if (!::tye::detail::ResourceHostLifetimeRegistry::Register(
                    bridge.get(),
                    std::shared_ptr<const void>(
                        bridge, bridge.get()))) {
                return false;
            }
            struct PendingRegistration final {
                void* Context;
                ~PendingRegistration() noexcept {
                    if (Context) ::tye::detail::ResourceHostLifetimeRegistry::Unregister(Context);
                }
            } registration{bridge.get()};
            token->Reap = &ReapCallback;
            token->Id = id;
            bridge->SetRetirementToken(token);
            bridge->SetRetirementProbe(&TryReapCallback, nullptr, id);
            {
                auto lock = ::tye::detail::LockSystemHostMutex(Mutex());
                auto inserted = Records().insert(std::move(node));
                if (!inserted.inserted) return false;
            }
            registration.Context = nullptr;
            return true;
        } catch (...) {
            return false;
        }
    }

    static CAbiCppObjectHostBridge* Find(void* storage) noexcept {
        auto lock = ::tye::detail::LockSystemHostMutex(Mutex());
        const auto found = Records().find(ActiveKey(storage));
        return found == Records().end() ? nullptr : found->second.get();
    }

    static std::shared_ptr<CAbiCppObjectHostBridge> Take(
        void* storage) noexcept {
        std::shared_ptr<CAbiCppObjectHostBridge> bridge;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(Mutex());
            auto node = Records().extract(ActiveKey(storage));
            if (node.empty()) return {};
            bridge = node.mapped();
            const auto token = bridge->Retirement();
            if (!token || !token->Id) std::terminate();
            // Re-key the original tree node. Retirement allocates no container
            // storage, and a new object may reuse storage without replacing it.
            node.key() = RetiredKey(token->Id);
            auto inserted = Records().insert(std::move(node));
            if (!inserted.inserted) std::terminate(); // IDs are never reused.
        }
        bridge->DetachForRetirement();
        return bridge;
    }

private:
    using RetirementToken = CAbiCppObjectBridgeRetirementToken;
    using Key = std::pair<std::uintptr_t, std::uint64_t>;
    using Registry = std::map<Key, std::shared_ptr<CAbiCppObjectHostBridge>>;

    static Key ActiveKey(void* storage) noexcept {
        return {reinterpret_cast<std::uintptr_t>(storage), 0};
    }
    static Key RetiredKey(std::uint64_t id) noexcept { return {0, id}; }

    static std::uint64_t NextRetirementId() noexcept {
        static std::atomic<std::uint64_t> next{1};
        auto id = next.load(std::memory_order_relaxed);
        while (id) {
            const auto after = id == UINT64_MAX ? 0 : id + 1;
            if (next.compare_exchange_weak(id, after, std::memory_order_relaxed)) return id;
        }
        return 0;
    }

    static void ReapCallback(void*, std::uint64_t id) noexcept {
        TryReap(id);
    }

    static void TryReapCallback(void*, std::uint64_t id) noexcept {
        TryReap(id);
    }

    static void TryReap(std::uint64_t id) noexcept {
        typename Registry::node_type retired;
        {
            auto lock = ::tye::detail::LockSystemHostMutex(Mutex());
            const auto found = Records().find(RetiredKey(id));
            if (found == Records().end()) return;
            if (!found->second->CanReap()) return;
            retired = Records().extract(found);
        }
        ::tye::detail::ResourceHostLifetimeRegistry::Unregister(retired.mapped().get());
        // Destruction and its original release callbacks run outside the mutex.
    }

    static std::mutex& Mutex() noexcept {
        static std::mutex value;
        return value;
    }
    static Registry& Records() noexcept {
        static Registry value;
        return value;
    }
};

template <typename T, bool HostInjected>
std::uint32_t TYE_ABI_CALL ConstructCAbiObject(
    void*,
    void* storage,
    std::uint64_t storageSize,
    const TyeAbiObjectHostContext* host,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || storageSize < sizeof(T) ||
        reinterpret_cast<std::uintptr_t>(storage) % alignof(T) != 0) {
        SetCAbiModuleError(
            error,
            "runtime_module.object_storage_invalid",
            "Host storage does not satisfy the C ABI object layout.");
        return 0;
    }
    if constexpr (HostInjected) {
        if (host == nullptr || host->StructSize < sizeof(*host) ||
            host->Owner.Module.Index == TYE_ABI_INVALID_INDEX ||
            host->Owner.Module.Generation == 0 ||
            host->Owner.CodeGeneration == 0) {
            SetCAbiModuleError(
                error,
                "runtime_module.host_context_missing",
                "The C ABI object requires a complete Host context.");
            return 0;
        }
        if constexpr (!std::is_constructible_v<
                          T, const TyeAbiObjectHostContext&> &&
                      !std::is_constructible_v<T, const ObjectHostContext&>) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_constructor_missing",
                "The ABI 13 object does not accept the C Host context.");
            return 0;
        }
    }
    try {
        std::shared_ptr<CAbiCppObjectHostBridge> bridge;
        if (host != nullptr && host->StructSize >= sizeof(*host)) {
            bridge = std::make_shared<CAbiCppObjectHostBridge>(*host);
        }
        if constexpr (HostInjected) {
            if constexpr (std::is_constructible_v<
                              T, const TyeAbiObjectHostContext&>) {
                std::construct_at(static_cast<T*>(storage), *host);
            } else {
                if (bridge == nullptr) {
                    SetCAbiModuleError(
                        error,
                        "runtime_module.host_context_missing",
                        "The ABI 13 C++ adapter requires a complete Host context.");
                    return 0;
                }
                std::construct_at(
                    static_cast<T*>(storage), bridge->Context());
            }
        } else {
            std::construct_at(static_cast<T*>(storage));
        }
        if (bridge != nullptr &&
            !CAbiCppObjectHostRegistry<T>::Add(
                storage, bridge)) {
            std::destroy_at(static_cast<T*>(storage));
            SetCAbiModuleError(
                error,
                "runtime_module.host_context_tracking_failed",
                "The SDK could not retain the C Host adapter.");
            return 0;
        }
        return 1;
    } catch (const std::exception& exception) {
        SetCAbiModuleError(
            error,
            "runtime_module.object_construction_failed",
            exception.what());
    } catch (...) {
        SetCAbiModuleError(
            error,
            "runtime_module.object_construction_failed",
            "The C ABI object constructor failed.");
    }
    return 0;
}

template <typename T>
void TYE_ABI_CALL DestroyCAbiObject(void*, void* storage) noexcept {
    if (storage != nullptr) {
        auto bridge = CAbiCppObjectHostRegistry<T>::Take(storage);
        std::destroy_at(static_cast<T*>(storage));
    }
}

template <typename T>
std::uint32_t TYE_ABI_CALL BindCAbiObject(
    void*,
    void* storage,
    const TyeAbiObjectHostContext* host,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || host == nullptr) return 0;
    if constexpr (requires(
                      T& value,
                      const TyeAbiObjectHostContext& context,
                      TyeAbiModuleError* outError) {
                      { value.BindCAbi(context, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->BindCAbi(*host, error);
    } else if constexpr (HasControlBind<T>) {
        const auto* bridge = CAbiCppObjectHostRegistry<T>::Find(storage);
        ControlBindContext context{};
        context.StructSize = sizeof(context);
        context.World = WorldFromCAbi(host->World);
        context.Scope = context.World.IsValid() ? ObjectScope::World
                                                : ObjectScope::Static;
        if (bridge != nullptr) {
            context.Controls = bridge->Context().Controls;
        }
        ModuleError convertedError{};
        const auto accepted = static_cast<T*>(storage)->BindControl(
            context, &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    }
    return 1;
}

template <typename T>
std::uint32_t TYE_ABI_CALL GetCAbiPlanSource(
    void* storage,
    TyeObjectPlanSourceV1* host,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || host == nullptr) return 0;
    if constexpr (requires(
                      T& value,
                      TyeObjectPlanSourceV1& outHost,
                      TyeAbiModuleError* outError) {
                      { value.GetPlanSourceCAbi(outHost, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->GetPlanSourceCAbi(*host, error);
    } else if constexpr (HasControlSystemHost<T>) {
        auto* bridge = CAbiCppObjectHostRegistry<T>::Find(storage);
        if (bridge == nullptr) {
            SetCAbiModuleError(
                error,
                "runtime_module.c_abi_system_host_bridge_missing",
                "The ABI 13 C++ SystemHost adapter is unavailable.");
            return 0;
        }
        return bridge->ExportSystemHost(
            static_cast<T*>(storage)->GetSystemHost(), *host, error);
    }
    return 0;
}

template<class T> inline constexpr std::uint64_t CAbiLocationRole = [] {
    if constexpr (requires { T::ExecutionLocationRole; }) return std::uint64_t(T::ExecutionLocationRole);
    else return std::uint64_t(0);
}();
template<class T> inline constexpr bool HasExplicitLocationSource = requires(T& value,
    TyeLocationPlanSourceV1& source, TyeAbiModuleError* error) {
    { value.GetLocationPlanSourceCAbi(source, error) } noexcept -> std::same_as<std::uint32_t>;
};
template<class T> inline constexpr bool HasCAbiLocationSource = HasExplicitLocationSource<T> ||
    (HasControlSystemHost<T> && CAbiLocationRole<T> != 0);
template<class T>
std::uint32_t TYE_ABI_CALL GetCAbiLocationPlanSource(void* storage,
    TyeLocationPlanSourceV1* output, TyeAbiModuleError* error) noexcept {
    if (!storage || !output) return 0;
    if constexpr (HasExplicitLocationSource<T>) {
        return static_cast<T*>(storage)->GetLocationPlanSourceCAbi(*output, error);
    } else if constexpr (HasControlSystemHost<T> && CAbiLocationRole<T> != 0) {
        auto* bridge = CAbiCppObjectHostRegistry<T>::Find(storage);
        return bridge ? bridge->ExportLocationSystemHost(static_cast<T*>(storage)->GetSystemHost(),
            CAbiLocationRole<T>, *output, error) : 0;
    }
    return 0;
}

template <typename T>
std::uint32_t TYE_ABI_CALL PrepareCAbiQuiesce(
    void*,
    void* storage,
    const TyeAbiObjectQuiesceContext* context,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || context == nullptr ||
        context->Transaction.Provider == 0) {
        return 0;
    }
    if constexpr (requires(
                      T& value,
                      const TyeAbiObjectQuiesceContext& quiesce,
                      TyeAbiModuleError* outError) {
                      { value.PrepareQuiesceCAbi(quiesce, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->PrepareQuiesceCAbi(
            *context, error);
    } else if constexpr (HasTransactionalQuiesce<T>) {
        ObjectQuiesceContext converted{};
        converted.StructSize = sizeof(converted);
        converted.Reason = static_cast<ObjectQuiesceReason>(context->Reason);
        converted.Transaction = QuiesceHandleFromWire(context->Transaction);
        converted.Owner = FromCAbi(context->Owner);
        converted.World = WorldFromCAbi(context->World);
        ModuleError convertedError{};
        const auto accepted = static_cast<T*>(storage)->PrepareQuiesce(
            converted, &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    }
    return 1;
}

template <typename T>
std::uint32_t TYE_ABI_CALL CommitCAbiQuiesce(
    void*,
    void* storage,
    TyeAbiOpaqueHandle transaction,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || transaction.Provider == 0) return 0;
    if constexpr (requires(
                      T& value,
                      TyeAbiOpaqueHandle token,
                      TyeAbiModuleError* outError) {
                      { value.CommitQuiesceCAbi(token, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->CommitQuiesceCAbi(
            transaction, error);
    } else if constexpr (HasTransactionalQuiesce<T>) {
        ModuleError convertedError{};
        const auto accepted = static_cast<T*>(storage)->CommitQuiesce(
            QuiesceHandleFromWire(transaction),
            &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    }
    return 1;
}

template <typename T>
std::uint32_t TYE_ABI_CALL AbortCAbiQuiesce(
    void*,
    void* storage,
    TyeAbiOpaqueHandle transaction,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || transaction.Provider == 0) return 0;
    if constexpr (requires(
                      T& value,
                      TyeAbiOpaqueHandle token,
                      TyeAbiModuleError* outError) {
                      { value.AbortQuiesceCAbi(token, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->AbortQuiesceCAbi(
            transaction, error);
    } else if constexpr (HasTransactionalQuiesce<T>) {
        ModuleError convertedError{};
        const auto accepted = static_cast<T*>(storage)->AbortQuiesce(
            QuiesceHandleFromWire(transaction),
            &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    }
    return 1;
}

template <typename T>
std::uint32_t TYE_ABI_CALL CaptureCAbiObject(
    void*,
    const void* storage,
    TyeAbiStateWriter* writer,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || writer == nullptr || writer->Write == nullptr) {
        return 0;
    }
    if constexpr (requires(
                      const T& value,
                      TyeAbiStateWriter& stateWriter,
                      TyeAbiModuleError* outError) {
                      { value.CaptureStateCAbi(stateWriter, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<const T*>(storage)->CaptureStateCAbi(
            *writer, error);
    } else if constexpr (requires(
                             const T& value,
                             ObjectStateWriter& stateWriter,
                             ModuleError* outError) {
                             { value.CaptureState(stateWriter, outError) } noexcept
                                 -> std::same_as<std::uint32_t>;
                         }) {
        ObjectStateWriter converted{
            writer,
            [](void* opaque, const void* data, std::size_t size) noexcept {
                auto* output = static_cast<TyeAbiStateWriter*>(opaque);
                return output->Write(output->Context, data, size);
            }};
        ModuleError convertedError{};
        const auto accepted = static_cast<const T*>(storage)->CaptureState(
            converted, &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    } else if constexpr (std::is_trivially_copyable_v<T>) {
        return writer->Write(writer->Context, storage, sizeof(T));
    }
    return 1;
}

template <typename T>
std::uint32_t TYE_ABI_CALL RestoreCAbiObject(
    void*,
    void* storage,
    const TyeAbiStateReader* reader,
    TyeAbiModuleError* error) noexcept {
    if (storage == nullptr || reader == nullptr) return 0;
    if constexpr (requires(
                      T& value,
                      const TyeAbiStateReader& stateReader,
                      TyeAbiModuleError* outError) {
                      { value.RestoreStateCAbi(stateReader, outError) } noexcept
                          -> std::same_as<std::uint32_t>;
                  }) {
        return static_cast<T*>(storage)->RestoreStateCAbi(*reader, error);
    } else if constexpr (requires(
                             T& value,
                             const ObjectStateReader& stateReader,
                             ModuleError* outError) {
                             { value.RestoreState(stateReader, outError) } noexcept
                                 -> std::same_as<std::uint32_t>;
                         }) {
        const ObjectStateReader converted{reader->Data, reader->Size};
        ModuleError convertedError{};
        const auto accepted = static_cast<T*>(storage)->RestoreState(
            converted, &convertedError);
        SetCAbiModuleError(error, convertedError.Code, convertedError.Message);
        return accepted;
    } else if constexpr (std::is_trivially_copyable_v<T>) {
        if (reader->Size == 0) return 1;
        if (reader->Data == nullptr || reader->Size != sizeof(T)) return 0;
        std::memcpy(storage, reader->Data, sizeof(T));
        return 1;
    }
    return reader->Size == 0 ? 1u : 0u;
}

template <typename T>
inline constexpr bool HasCAbiPlanSource = HasControlSystemHost<T> || requires(
        T& value,
        TyeObjectPlanSourceV1& host,
        TyeAbiModuleError* error) {
        { value.GetPlanSourceCAbi(host, error) } noexcept
            -> std::same_as<std::uint32_t>;
    };

template <typename T, bool HostInjected>
[[nodiscard]] constexpr TyeObjectLifecycleV2 MakeCAbiLifecycle() noexcept {
    return TyeObjectLifecycleV2{
        sizeof(TyeObjectLifecycleV2),
        2,
        TYE_OBJECT_LIFECYCLE_V2_HASH,
        nullptr,
        &ConstructCAbiObject<T, HostInjected>,
        &DestroyCAbiObject<T>,
        &BindCAbiObject<T>,
        &PrepareCAbiQuiesce<T>,
        &CommitCAbiQuiesce<T>,
        &AbortCAbiQuiesce<T>,
        &CaptureCAbiObject<T>,
        &RestoreCAbiObject<T>,
        {},
    };
}

template <typename T>
[[nodiscard]] constexpr ControlDescriptor MakeControlDescriptor(TypeId type, StringView name,
                                                                std::uint64_t contractHash) noexcept
{
    return ControlDescriptor{
        .Type = type,
        .Name = name,
        .Construction = ObjectConstructionKind::Default,
        .Size = static_cast<std::uint32_t>(sizeof(T)),
        .Alignment = static_cast<std::uint32_t>(alignof(T)),
        .ContractHash = contractHash,
        .Construct = &DefaultConstructObject<T>,
        .Destroy = &DestroyObject<T>,
        .BindControl = ControlBindAccessor<T>(),
        .GetSystemHost = ControlSystemHostAccessor<T>(),
        .PrepareQuiesce = PrepareQuiesceAccessor<T>(),
        .CommitQuiesce = CommitQuiesceAccessor<T>(),
        .AbortQuiesce = AbortQuiesceAccessor<T>(),
        .CaptureState = &CaptureObjectState<T>,
        .RestoreState = &RestoreObjectState<T>,
        .CAbiLifecycle = MakeCAbiLifecycle<T, false>(),
        .PlanRole = HasCAbiPlanSource<T> || HasCAbiLocationSource<T> ? TYE_PLAN_ROLE_PLAN : TYE_PLAN_ROLE_NONE,
        .GetPlanSource = HasCAbiPlanSource<T> && !HasCAbiLocationSource<T> ? &GetCAbiPlanSource<T> : nullptr,
        .ExecutionLocationRole = CAbiLocationRole<T>,
        .GetLocationPlanSource = HasCAbiLocationSource<T> ? &GetCAbiLocationPlanSource<T> : nullptr,
    };
}

template <typename T>
[[nodiscard]] constexpr ControlDescriptor MakeHostInjectedControlDescriptor(
    TypeId type, StringView name, std::uint64_t contractHash) noexcept
{
    return ControlDescriptor{
        .Type = type,
        .Name = name,
        .Construction = ObjectConstructionKind::HostInjected,
        .Size = static_cast<std::uint32_t>(sizeof(T)),
        .Alignment = static_cast<std::uint32_t>(alignof(T)),
        .ContractHash = contractHash,
        .ConstructWithHost = &HostConstructObject<T>,
        .Destroy = &DestroyObject<T>,
        .BindControl = ControlBindAccessor<T>(),
        .GetSystemHost = ControlSystemHostAccessor<T>(),
        .PrepareQuiesce = PrepareQuiesceAccessor<T>(),
        .CommitQuiesce = CommitQuiesceAccessor<T>(),
        .AbortQuiesce = AbortQuiesceAccessor<T>(),
        .CaptureState = &CaptureObjectState<T>,
        .RestoreState = &RestoreObjectState<T>,
        .CAbiLifecycle = MakeCAbiLifecycle<T, true>(),
        .PlanRole = HasCAbiPlanSource<T> || HasCAbiLocationSource<T> ? TYE_PLAN_ROLE_PLAN : TYE_PLAN_ROLE_NONE,
        .GetPlanSource = HasCAbiPlanSource<T> && !HasCAbiLocationSource<T> ? &GetCAbiPlanSource<T> : nullptr,
        .ExecutionLocationRole = CAbiLocationRole<T>,
        .GetLocationPlanSource = HasCAbiLocationSource<T> ? &GetCAbiLocationPlanSource<T> : nullptr,
    };
}

template <typename T>
[[nodiscard]] constexpr ControlDescriptor MakeTypedControlDescriptor(
    TypeId type,
    StringView name,
    ObjectScope scope,
    std::uint8_t allowedAccess,
    std::uint32_t interfaceVersion,
    std::uint32_t interfaceSize,
    std::uint64_t contractHash,
    const void* interface) noexcept {
    auto result = MakeControlDescriptor<T>(type, name, contractHash);
    result.Scope = scope;
    result.AllowedAccess = allowedAccess;
    result.InterfaceVersion = interfaceVersion;
    result.InterfaceSize = interfaceSize;
    result.Interface = interface;
    return result;
}

template <typename T>
[[nodiscard]] constexpr ControlDescriptor MakeHostInjectedTypedControlDescriptor(
    TypeId type,
    StringView name,
    ObjectScope scope,
    std::uint8_t allowedAccess,
    std::uint32_t interfaceVersion,
    std::uint32_t interfaceSize,
    std::uint64_t contractHash,
    const void* interface) noexcept {
    auto result = MakeHostInjectedControlDescriptor<T>(type, name, contractHash);
    result.Scope = scope;
    result.AllowedAccess = allowedAccess;
    result.InterfaceVersion = interfaceVersion;
    result.InterfaceSize = interfaceSize;
    result.Interface = interface;
    return result;
}

template <typename T>
std::uint32_t BindSystemObject(void* storage, const SystemBindContext* context,
                               ModuleError* outError) noexcept
{
    if (storage == nullptr || context == nullptr ||
        context->StructSize < sizeof(SystemBindContext) ||
        context->Reserved != 0 || context->Reserved0 != 0 ||
        context->Reserved1 != 0 ||
        static_cast<std::uint8_t>(context->Scope) >
            static_cast<std::uint8_t>(ObjectScope::Static) ||
        (context->Scope == ObjectScope::World) != context->World.IsValid() ||
        !IsValidControlAccessHostApi(context->Controls))
    {
        SetModuleError(outError, "runtime_module.system_bind_context_missing",
                       "Core did not provide a complete System bind context.");
        return 0;
    }
    if constexpr (requires(T& value, const SystemBindContext& bindContext, ModuleError* error) {
                      {
                          value.BindWorld(bindContext, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<T*>(storage)->BindWorld(*context, outError);
    }
    else
    {
        return 1;
    }
}

template <typename T> ISystemHost* GetSystemObjectHost(void* storage) noexcept
{
    if constexpr (std::derived_from<T, ISystemHostProvider>)
    {
        return storage == nullptr ? nullptr : &static_cast<T*>(storage)->GetSystemHost();
    }
    else
    {
        return nullptr;
    }
}

template <typename T>
std::uint32_t CaptureSystemObjectState(const void* storage, SystemStateWriter* writer,
                                       ModuleError* outError) noexcept
{
    if (storage == nullptr || writer == nullptr)
    {
        SetModuleError(outError, "runtime_module.system_state_writer_missing",
                       "Core did not provide a System state writer.");
        return 0;
    }
    if constexpr (requires(const T& value, SystemStateWriter& stateWriter, ModuleError* error) {
                      {
                          value.CaptureState(stateWriter, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<const T*>(storage)->CaptureState(*writer, outError);
    }
    else
    {
        return 1;
    }
}

template <typename T>
std::uint32_t RestoreSystemObjectState(void* storage, const SystemStateReader* reader,
                                       ModuleError* outError) noexcept
{
    if (storage == nullptr || reader == nullptr)
    {
        SetModuleError(outError, "runtime_module.system_state_reader_missing",
                       "Core did not provide a System state reader.");
        return 0;
    }
    if constexpr (requires(T& value, const SystemStateReader& stateReader, ModuleError* error) {
                      {
                          value.RestoreState(stateReader, error)
                      } -> std::same_as<std::uint32_t>;
                  })
    {
        return static_cast<T*>(storage)->RestoreState(*reader, outError);
    }
    else
    {
        return reader->Size == 0 ? 1u : 0u;
    }
}

template <typename T>
[[nodiscard]] constexpr SystemDescriptor MakeSystemDescriptor(TypeId type, StringView name,
                                                              std::uint64_t contractHash) noexcept
{
    return SystemDescriptor{
        .Type = type,
        .Name = name,
        .Construction = ObjectConstructionKind::Default,
        .Size = static_cast<std::uint32_t>(sizeof(T)),
        .Alignment = static_cast<std::uint32_t>(alignof(T)),
        .ContractHash = contractHash,
        .Construct = &DefaultConstructObject<T>,
        .Destroy = &DestroyObject<T>,
        .BindWorld = &BindSystemObject<T>,
        .GetSystemHost = &GetSystemObjectHost<T>,
        .PrepareQuiesce = PrepareQuiesceAccessor<T>(),
        .CommitQuiesce = CommitQuiesceAccessor<T>(),
        .AbortQuiesce = AbortQuiesceAccessor<T>(),
        .CaptureState = &CaptureSystemObjectState<T>,
        .RestoreState = &RestoreSystemObjectState<T>,
        .CAbiLifecycle = MakeCAbiLifecycle<T, false>(),
        .PlanRole = TYE_PLAN_ROLE_PLAN,
        .GetPlanSource = !HasCAbiLocationSource<T> ? &GetCAbiPlanSource<T> : nullptr,
        .ExecutionLocationRole = CAbiLocationRole<T>,
        .GetLocationPlanSource = HasCAbiLocationSource<T> ? &GetCAbiLocationPlanSource<T> : nullptr,
    };
}

template <typename T>
[[nodiscard]] constexpr SystemDescriptor MakeHostInjectedSystemDescriptor(
    TypeId type, StringView name, std::uint64_t contractHash) noexcept
{
    return SystemDescriptor{
        .Type = type,
        .Name = name,
        .Construction = ObjectConstructionKind::HostInjected,
        .Size = static_cast<std::uint32_t>(sizeof(T)),
        .Alignment = static_cast<std::uint32_t>(alignof(T)),
        .ContractHash = contractHash,
        .ConstructWithHost = &HostConstructObject<T>,
        .Destroy = &DestroyObject<T>,
        .BindWorld = &BindSystemObject<T>,
        .GetSystemHost = &GetSystemObjectHost<T>,
        .PrepareQuiesce = PrepareQuiesceAccessor<T>(),
        .CommitQuiesce = CommitQuiesceAccessor<T>(),
        .AbortQuiesce = AbortQuiesceAccessor<T>(),
        .CaptureState = &CaptureSystemObjectState<T>,
        .RestoreState = &RestoreSystemObjectState<T>,
        .CAbiLifecycle = MakeCAbiLifecycle<T, true>(),
        .PlanRole = TYE_PLAN_ROLE_PLAN,
        .GetPlanSource = !HasCAbiLocationSource<T> ? &GetCAbiPlanSource<T> : nullptr,
        .ExecutionLocationRole = CAbiLocationRole<T>,
        .GetLocationPlanSource = HasCAbiLocationSource<T> ? &GetCAbiLocationPlanSource<T> : nullptr,
    };
}

template <typename T>
[[nodiscard]] constexpr LauncherDescriptor MakeLauncherDescriptor(
    TypeId launcher,
    TypeId control,
    TypeId requiredPort,
    StringView name,
    std::uint32_t descriptorVersion,
    std::uint32_t bindingContractVersion,
    std::uint64_t descriptorHash,
    std::uint64_t bindingContractHash,
    LauncherActivation activation = LauncherActivation::OnDemand) noexcept
{
    static_assert(HasCAbiPlanSource<T> || HasCAbiLocationSource<T>,
        "Launcher requires an explicit Source or a supported SystemHost author.");
    return LauncherDescriptor{
        .Launcher = launcher,
        .Control = control,
        .Name = name,
        .DescriptorVersion = descriptorVersion,
        .BindingContractVersion = bindingContractVersion,
        .DescriptorHash = descriptorHash,
        .BindingContractHash = bindingContractHash,
        .RequiredPort = requiredPort,
        .Activation = activation,
        .Construction = ObjectConstructionKind::HostInjected,
        .Size = static_cast<std::uint32_t>(sizeof(T)),
        .Alignment = static_cast<std::uint32_t>(alignof(T)),
        .ConstructWithHost = &HostConstructObject<T>,
        .Destroy = &DestroyObject<T>,
        .GetSystemHost = &GetSystemObjectHost<T>,
        .PrepareQuiesce = PrepareQuiesceAccessor<T>(),
        .CommitQuiesce = CommitQuiesceAccessor<T>(),
        .AbortQuiesce = AbortQuiesceAccessor<T>(),
        .CaptureState = &CaptureSystemObjectState<T>,
        .RestoreState = &RestoreSystemObjectState<T>,
        .CAbiLifecycle = MakeCAbiLifecycle<T, true>(),
        .PlanRole = TYE_PLAN_ROLE_PLAN,
        .GetPlanSource = !HasCAbiLocationSource<T> ? &GetCAbiPlanSource<T> : nullptr,
        .ExecutionLocationRole = CAbiLocationRole<T>,
        .GetLocationPlanSource = HasCAbiLocationSource<T> ? &GetCAbiLocationPlanSource<T> : nullptr,
    };
}

class RuntimeModuleCExportState final {
public:
    explicit RuntimeModuleCExportState(
        const RuntimeModuleDescriptor& source) : _source(source) {
        Build(source);
    }

    [[nodiscard]] const TyeRuntimeMetadataV2& Descriptor()
        const noexcept {
        return _descriptor;
    }

    [[nodiscard]] const TyeModuleProtocolEntryV1* Protocols() const noexcept {
        return _protocols.data();
    }
    [[nodiscard]] std::uint32_t ProtocolCount() const noexcept {
        return 1u + (_hasPlan ? 1u : 0u) + (_hasLocation ? 1u : 0u);
    }

private:
    static std::uint32_t TYE_ABI_CALL GetSource(
        void* opaque, std::uint32_t kind, std::uint64_t id, void* object,
        const TyeAbiHostExtensionRequest* request, void* output,
        std::uint32_t capacity, TyeAbiModuleError* error) noexcept {
        if (!opaque || !object ||
            !TyeValidatePlanSourceRequestV1(request, output, capacity)) return 0;
        auto& self = *static_cast<RuntimeModuleCExportState*>(opaque);
        const auto find = [&](const auto* records, std::uint32_t count, auto identity) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& record = records[i];
                if (identity(record) != id) continue;
                if constexpr (requires { record.GetLocationPlanSource; }) {
                    if (record.GetLocationPlanSource) return 0u;
                }
                if (record.PlanRole != TYE_PLAN_ROLE_PLAN || !record.GetPlanSource) return 0u;
                TyeObjectPlanSourceV1 source{};
                if (!record.GetPlanSource(object, &source, error) ||
                    !TyeValidateObjectPlanSourceV1(&source)) return 0u;
                std::memcpy(output, &source, sizeof(source));
                return 1u;
            }
            return 0u;
        };
        if (kind == TYE_PLAN_OBJECT_CONTROL)
            return find(self._source.Controls, self._source.ControlCount,
                [](const auto& value) { return value.Type; });
        if (kind == TYE_PLAN_OBJECT_SYSTEM)
            return find(self._source.Systems, self._source.SystemCount,
                [](const auto& value) { return value.Type; });
        if (kind == TYE_PLAN_OBJECT_LAUNCHER)
            return find(self._source.Launchers, self._source.LauncherCount,
                [](const auto& value) { return value.Launcher; });
        return 0;
    }
    static std::uint32_t TYE_ABI_CALL GetLocationSource(void* opaque, std::uint32_t kind,
        std::uint64_t id, void* object, const TyeAbiHostExtensionRequest* request,
        void* output, std::uint32_t capacity, TyeAbiModuleError* error) noexcept {
        if (!opaque || !object || !TyeValidateLocationSourceRequestV1(request, output, capacity)) return 0;
        auto& self = *static_cast<RuntimeModuleCExportState*>(opaque);
        const auto find = [&](const auto* records, std::uint32_t count, auto identity) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& record = records[i];
                if (identity(record) != id) continue;
                if (record.PlanRole != TYE_PLAN_ROLE_PLAN || !record.GetLocationPlanSource) return 0u;
                TyeLocationPlanSourceV1 source{};
                if (!record.GetLocationPlanSource(object, &source, error) || !TyeValidateLocationPlanSourceV1(&source)) return 0u;
                std::memcpy(output, &source, sizeof(source)); return 1u;
            }
            return 0u;
        };
        if (kind == TYE_PLAN_OBJECT_CONTROL) return find(self._source.Controls, self._source.ControlCount,
            [](const auto& value) { return value.Type; });
        if (kind == TYE_PLAN_OBJECT_SYSTEM) return find(self._source.Systems, self._source.SystemCount,
            [](const auto& value) { return value.Type; });
        if (kind == TYE_PLAN_OBJECT_LAUNCHER) return find(self._source.Launchers, self._source.LauncherCount,
            [](const auto& value) { return value.Launcher; });
        return 0;
    }
    static TyeAbiStringView Convert(StringView value) noexcept {
        return TyeAbiStringView{
            value.Data,
            static_cast<std::uint64_t>(value.Size),
        };
    }

    static TyeObjectDescriptorV2 Convert(
        const ControlDescriptor& source) noexcept {
        TyeObjectDescriptorV2 result{};
        result.StructSize = sizeof(result);
        result.DescriptorVersion = 2;
        result.ContractHash = source.ContractHash;
        result.Type = source.Type;
        result.Name = Convert(source.Name);
        result.Construction = static_cast<std::uint8_t>(source.Construction);
        result.Scope = static_cast<std::uint8_t>(source.Scope);
        result.AllowedAccess = source.AllowedAccess;
        result.Size = source.Size;
        result.Alignment = source.Alignment;
        result.InterfaceVersion = source.InterfaceVersion;
        result.InterfaceSize = source.InterfaceSize;
        result.Interface = source.Interface;
        result.Lifecycle = source.CAbiLifecycle;
        result.PlanRole = source.PlanRole;
        return result;
    }

    static TyeObjectDescriptorV2 Convert(
        const SystemDescriptor& source) noexcept {
        TyeObjectDescriptorV2 result{};
        result.StructSize = sizeof(result);
        result.DescriptorVersion = 2;
        result.ContractHash = source.ContractHash;
        result.Type = source.Type;
        result.Name = Convert(source.Name);
        result.Construction = static_cast<std::uint8_t>(source.Construction);
        result.Scope = TYE_ABI_OBJECT_SCOPE_WORLD;
        result.Size = source.Size;
        result.Alignment = source.Alignment;
        result.Lifecycle = source.CAbiLifecycle;
        result.PlanRole = source.PlanRole;
        return result;
    }

    void Build(const RuntimeModuleDescriptor& source) {
        _dependencies.reserve(source.DependencyCount);
        for (std::uint32_t index = 0; index < source.DependencyCount;
             ++index) {
            TyeAbiDependencyDescriptor dependency{};
            dependency.StructSize = sizeof(dependency);
            dependency.ModuleId = Convert(source.Dependencies[index].ModuleId);
            dependency.MinInclusive =
                Convert(source.Dependencies[index].MinInclusive);
            dependency.MaxExclusive =
                Convert(source.Dependencies[index].MaxExclusive);
            _dependencies.push_back(dependency);
        }
        _hostServices.reserve(source.HostServiceCount);
        for (std::uint32_t index = 0; index < source.HostServiceCount;
             ++index) {
            _hostServices.push_back(Convert(source.HostServices[index]));
        }

        _fieldStorage.reserve(source.DataTypeCount);
        _dataTypes.reserve(source.DataTypeCount);
        for (std::uint32_t index = 0; index < source.DataTypeCount; ++index) {
            const auto& data = source.DataTypes[index];
            auto& fields = _fieldStorage.emplace_back();
            fields.reserve(data.FieldCount);
            for (std::uint32_t fieldIndex = 0;
                 fieldIndex < data.FieldCount; ++fieldIndex) {
                const auto& field = data.Fields[fieldIndex];
                TyeAbiFieldDescriptor converted{};
                converted.StructSize = sizeof(converted);
                converted.Name = Convert(field.Name);
                converted.Type = field.Type;
                converted.Offset = field.Offset;
                converted.Size = field.Size;
                converted.ArrayExtent = field.ArrayExtent;
                fields.push_back(converted);
            }
            TyeAbiDataTypeDescriptor converted{};
            converted.StructSize = sizeof(converted);
            converted.DescriptorVersion = 1;
            converted.ContractHash = data.LayoutHash;
            converted.Type = data.Type;
            converted.Name = Convert(data.Name);
            converted.SchemaVersion = data.SchemaVersion;
            converted.Size = data.Size;
            converted.Alignment = data.Alignment;
            converted.Flags = data.Flags;
            converted.LayoutHash = data.LayoutHash;
            converted.Fields = fields.empty() ? nullptr : fields.data();
            converted.FieldCount = static_cast<std::uint32_t>(fields.size());
            _dataTypes.push_back(converted);
        }

        _controls.reserve(source.ControlCount);
        for (std::uint32_t index = 0; index < source.ControlCount; ++index) {
            _controls.push_back(Convert(source.Controls[index]));
        }
        _systems.reserve(source.SystemCount);
        for (std::uint32_t index = 0; index < source.SystemCount; ++index) {
            _systems.push_back(Convert(source.Systems[index]));
        }
        _hostPorts.reserve(source.HostPortCount);
        for (std::uint32_t index = 0; index < source.HostPortCount; ++index) {
            const auto& port = source.HostPorts[index];
            TyeAbiHostPortDescriptor converted{};
            converted.StructSize = sizeof(converted);
            converted.DescriptorVersion = 1;
            converted.ContractHash = port.ContractHash;
            converted.Port = port.Port;
            converted.Name = Convert(port.Name);
            converted.ProviderObject = port.ProviderObject;
            converted.Scope = static_cast<std::uint8_t>(port.Scope);
            converted.Multiplicity =
                static_cast<std::uint8_t>(port.Multiplicity);
            converted.ContractVersion = port.ContractVersion;
            converted.CommandFormatVersion = port.CommandFormatVersion;
            converted.CommandFormatHash = port.CommandFormatHash;
            _hostPorts.push_back(converted);
        }
        _requiredHostPorts.reserve(source.RequiredHostPortCount);
        for (std::uint32_t index = 0;
             index < source.RequiredHostPortCount; ++index) {
            const auto& port = source.RequiredHostPorts[index];
            TyeAbiHostPortRequirementDescriptor converted{};
            converted.StructSize = sizeof(converted);
            converted.DescriptorVersion = 1;
            converted.ContractHash = port.ContractHash;
            converted.Port = port.Port;
            converted.Name = Convert(port.Name);
            converted.ConsumerObject = port.ConsumerObject;
            converted.Scope = static_cast<std::uint8_t>(port.Scope);
            converted.Policy = static_cast<std::uint8_t>(port.Policy);
            converted.ContractVersion = port.ContractVersion;
            converted.CommandFormatVersion = port.CommandFormatVersion;
            converted.CommandFormatHash = port.CommandFormatHash;
            _requiredHostPorts.push_back(converted);
        }
        _launchers.reserve(source.LauncherCount);
        for (std::uint32_t index = 0; index < source.LauncherCount; ++index) {
            const auto& launcher = source.Launchers[index];
            TyeLauncherDescriptorV2 converted{};
            converted.StructSize = sizeof(converted);
            converted.DescriptorVersion = launcher.DescriptorVersion;
            converted.DescriptorHash = launcher.DescriptorHash;
            converted.Launcher = launcher.Launcher;
            converted.Control = launcher.Control;
            converted.Name = Convert(launcher.Name);
            converted.BindingContractVersion =
                launcher.BindingContractVersion;
            converted.Execution =
                static_cast<std::uint32_t>(launcher.Execution);
            converted.BindingContractHash = launcher.BindingContractHash;
            converted.RequiredPort = launcher.RequiredPort;
            converted.Activation =
                static_cast<std::uint8_t>(launcher.Activation);
            converted.Construction =
                static_cast<std::uint8_t>(launcher.Construction);
            converted.Size = launcher.Size;
            converted.Alignment = launcher.Alignment;
            converted.Lifecycle = launcher.CAbiLifecycle;
            converted.PlanRole = launcher.PlanRole;
            _launchers.push_back(converted);
        }
        _resourceLoaders.reserve(source.ResourceLoaderCount);
        for (std::uint32_t index = 0;
             index < source.ResourceLoaderCount; ++index) {
            const auto& loader = source.ResourceLoaders[index];
            TyeAbiResourceLoaderDescriptor converted{};
            converted.StructSize = sizeof(converted);
            converted.ContractHash = loader.ContractHash;
            converted.Priority = loader.Priority;
            converted.Loader = loader.Loader;
            converted.ResourceType = loader.ResourceType;
            converted.Name = Convert(loader.Name);
            _resourceLoaders.push_back(converted);
        }
        _capabilities.reserve(source.CapabilityCount);
        for (std::uint32_t index = 0; index < source.CapabilityCount;
             ++index) {
            const auto& capability = source.Capabilities[index];
            TyeAbiCapabilityDescriptor converted{};
            converted.StructSize = sizeof(converted);
            converted.Version = capability.Version;
            converted.ContractHash = capability.ContractHash;
            converted.Capability = capability.Capability;
            converted.Name = Convert(capability.Name);
            converted.InterfaceSize = capability.InterfaceSize;
            converted.Interface = capability.Interface;
            _capabilities.push_back(converted);
        }
        _requiredFeatures.reserve(source.Async.RequiredFeatureCount);
        for (std::uint32_t index = 0;
             index < source.Async.RequiredFeatureCount; ++index) {
            _requiredFeatures.push_back(
                Convert(source.Async.RequiredFeatures[index]));
        }
        _optionalFeatures.reserve(source.Async.OptionalFeatureCount);
        for (std::uint32_t index = 0;
             index < source.Async.OptionalFeatureCount; ++index) {
            _optionalFeatures.push_back(
                Convert(source.Async.OptionalFeatures[index]));
        }

        _descriptor = {};
        _descriptor.StructSize = sizeof(_descriptor);
        _descriptor.InterfaceVersion = TYE_MODULE_METADATA_VERSION;
        _descriptor.ContractHash = TYE_RUNTIME_METADATA_HASH;
        _descriptor.Kind = static_cast<std::uint8_t>(source.Kind);
        _descriptor.HostRequests = source.HostRequests;
        _descriptor.HostRequestCount = source.HostRequestCount;
        _descriptor.ModuleId = Convert(source.ModuleId);
        _descriptor.DisplayName = Convert(source.DisplayName);
        _descriptor.Version = Convert(source.Version);
        _descriptor.Dependencies =
            _dependencies.empty() ? nullptr : _dependencies.data();
        _descriptor.DependencyCount =
            static_cast<std::uint32_t>(_dependencies.size());
        _descriptor.HostServices =
            _hostServices.empty() ? nullptr : _hostServices.data();
        _descriptor.HostServiceCount =
            static_cast<std::uint32_t>(_hostServices.size());
        _descriptor.DataTypes = _dataTypes.empty() ? nullptr : _dataTypes.data();
        _descriptor.DataTypeCount =
            static_cast<std::uint32_t>(_dataTypes.size());
        _descriptor.Controls = _controls.empty() ? nullptr : _controls.data();
        _descriptor.ControlCount =
            static_cast<std::uint32_t>(_controls.size());
        _descriptor.Systems = _systems.empty() ? nullptr : _systems.data();
        _descriptor.SystemCount = static_cast<std::uint32_t>(_systems.size());
        _descriptor.HostPorts =
            _hostPorts.empty() ? nullptr : _hostPorts.data();
        _descriptor.HostPortCount =
            static_cast<std::uint32_t>(_hostPorts.size());
        _descriptor.RequiredHostPorts =
            _requiredHostPorts.empty() ? nullptr : _requiredHostPorts.data();
        _descriptor.RequiredHostPortCount =
            static_cast<std::uint32_t>(_requiredHostPorts.size());
        _descriptor.Launchers =
            _launchers.empty() ? nullptr : _launchers.data();
        _descriptor.LauncherCount =
            static_cast<std::uint32_t>(_launchers.size());
        _descriptor.ResourceLoaders =
            _resourceLoaders.empty() ? nullptr : _resourceLoaders.data();
        _descriptor.ResourceLoaderCount =
            static_cast<std::uint32_t>(_resourceLoaders.size());
        _descriptor.Capabilities =
            _capabilities.empty() ? nullptr : _capabilities.data();
        _descriptor.CapabilityCount =
            static_cast<std::uint32_t>(_capabilities.size());
        _descriptor.Async.StructSize = sizeof(_descriptor.Async);
        _descriptor.Async.Version = 1;
        _descriptor.Async.ContractHash = TYE_ASYNC_REQUIREMENTS_HASH;
        _descriptor.Async.SynchronousFallback =
            source.Async.SynchronousFallback;
        _descriptor.Async.QueueDepth = source.Async.QueueDepth;
        _descriptor.Async.MaxAdmittedTasks = source.Async.MaxAdmittedTasks;
        _descriptor.Async.MaxExecutingTasks = source.Async.MaxExecutingTasks;
        _descriptor.Async.MaxNestedDepth = source.Async.MaxNestedDepth;
        _descriptor.Async.WorkBudgetBytes = source.Async.WorkBudgetBytes;
        _descriptor.Async.ResultBudgetBytes = source.Async.ResultBudgetBytes;
        _descriptor.PackageRevision = source.PackageRevision;
        _descriptor.Async.RequiredFeatures =
            _requiredFeatures.empty() ? nullptr : _requiredFeatures.data();
        _descriptor.Async.RequiredFeatureCount =
            static_cast<std::uint32_t>(_requiredFeatures.size());
        _descriptor.Async.OptionalFeatures =
            _optionalFeatures.empty() ? nullptr : _optionalFeatures.data();
        _descriptor.Async.OptionalFeatureCount =
            static_cast<std::uint32_t>(_optionalFeatures.size());
        _descriptor.ReservedManifestFingerprint =
            source.ReservedManifestFingerprint;
        _descriptor.AsyncPresent = source.AsyncPresent;
        if (source.AsyncPresent > 1 || (!source.AsyncPresent && !IsEmptyAsyncRequirement(source.Async)))
            throw std::invalid_argument("Absent Async must have an empty requirement record");
        if (!_descriptor.AsyncPresent) _descriptor.Async = {};

        _descriptor.Contracts.StructSize = sizeof(_descriptor.Contracts);
        _descriptor.Contracts.SummaryVersion = 1;
        _descriptor.Contracts.ContractHash =
            TYE_ABI_RUNTIME_MODULE_CONTRACT_HASH;
        _descriptor.Contracts.ExportedControlCount =
            source.Contracts.ExportedControlCount;
        _descriptor.Contracts.ExportedSystemCount =
            source.Contracts.ExportedSystemCount;
        _descriptor.Contracts.ExportedHostPortCount =
            source.Contracts.ExportedHostPortCount;
        _descriptor.Contracts.RequiredHostPortCount =
            source.Contracts.RequiredHostPortCount;
        _descriptor.Contracts.LauncherPairingCount =
            source.Contracts.LauncherPairingCount;
        _descriptor.Contracts.ExportedControlHash =
            source.Contracts.ExportedControlHash;
        _descriptor.Contracts.ExportedSystemHash =
            source.Contracts.ExportedSystemHash;
        _descriptor.Contracts.ExportedHostPortHash =
            source.Contracts.ExportedHostPortHash;
        _descriptor.Contracts.RequiredHostPortHash =
            source.Contracts.RequiredHostPortHash;
        _descriptor.Contracts.LauncherPairingHash =
            source.Contracts.LauncherPairingHash;
        const auto gather = [&](const auto* records, std::uint32_t count, std::uint32_t kind, auto identity) {
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto& object = records[i];
                if (object.ExecutionLocationRole)
                    _locationObjects.push_back({kind, 0, identity(object), object.ExecutionLocationRole});
                if (object.PlanRole == TYE_PLAN_ROLE_NONE) continue;
                if (object.GetLocationPlanSource) {
                    _locationSources.push_back({kind, 0, identity(object)});
                } else {
                    if (object.PlanRole == TYE_PLAN_ROLE_PLAN) _hasPlan = true;
                }
            }
        };
        gather(source.Controls, source.ControlCount, TYE_PLAN_OBJECT_CONTROL, [](const auto& value) { return value.Type; });
        gather(source.Systems, source.SystemCount, TYE_PLAN_OBJECT_SYSTEM, [](const auto& value) { return value.Type; });
        gather(source.Launchers, source.LauncherCount, TYE_PLAN_OBJECT_LAUNCHER, [](const auto& value) { return value.Launcher; });
        _hasLocation = !_locationSources.empty() || !_locationObjects.empty();
        if ((!_locationSources.empty()) != (source.LocationSourceDeclaration != nullptr) ||
            (!_locationSources.empty() && !TyeValidateLocationSourceDeclarationV1(source.LocationSourceDeclaration)))
            throw std::invalid_argument("Location Source requires its independent valid budget declaration");
        _metadata = {{sizeof(_metadata), TYE_MODULE_METADATA_VERSION, TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH,
            TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, nullptr},
            &_descriptor};
        _planDeclaration = {sizeof(_planDeclaration), 1, TYE_PLAN_DECLARATION_HASH,
            1, sizeof(TyePlanViewV1), TYE_PLAN_VIEW_HASH, 0, 0, 0, 0};
        if (_hasPlan && _hasLocation) {
            // The Host reserves both Source floors before admitting a mixed
            // generation; a zero ordinary-Plan floor is not a valid input.
            _planDeclaration.MinSourceSnapshotBytes = 1024;
            _planDeclaration.MinGenerationPlanBytes = 8192;
            _planDeclaration.MinSourceRecords = 4;
            _planDeclaration.MinGenerationRecords = 32;
        }
        _plan = {{sizeof(_plan), 1, TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH,
            TYE_ABI_HOST_SCOPE_OBJECT, TYE_PROTOCOL_LIFETIME_GENERATION, this},
            &_planDeclaration, &GetSource};
        _protocols[0] = {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
            TYE_MODULE_METADATA_ID, TYE_MODULE_METADATA_HASH, TYE_MODULE_METADATA_VERSION,
            sizeof(_metadata), sizeof(_metadata), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
            TYE_PROTOCOL_LIFETIME_GENERATION, 0, &_metadata};
        _protocols[1] = {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
            TYE_MODULE_PLAN_ID, TYE_MODULE_PLAN_HASH, 1,
            sizeof(_plan), sizeof(_plan), TYE_ABI_HOST_SCOPE_OBJECT,
            TYE_PROTOCOL_LIFETIME_GENERATION, 0, &_plan};
        if (_hasLocation) {
            if (_locationObjects.size() > UINT32_MAX || _locationSources.size() > UINT32_MAX ||
                _locationObjects.size() > UINT32_MAX - _locationSources.size())
                throw std::length_error("Location declaration record count overflows");
            const auto less = [](const auto& a, const auto& b) {
                return a.ObjectKind < b.ObjectKind || (a.ObjectKind == b.ObjectKind && a.ObjectType < b.ObjectType);
            };
            std::sort(_locationObjects.begin(), _locationObjects.end(), less);
            std::sort(_locationSources.begin(), _locationSources.end(), less);
            if (source.LocationSourceDeclaration) _locationDeclaration = *source.LocationSourceDeclaration;
            _location = {{sizeof(_location), 1, TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH,
                TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, this},
                source.LocationSourceDeclaration ? &_locationDeclaration : nullptr,
                _locationObjects.data(), static_cast<std::uint32_t>(_locationObjects.size()),
                static_cast<std::uint32_t>(_locationSources.size()), _locationSources.data(), 0,
                _locationSources.empty() ? nullptr : &GetLocationSource};
            _location.DeclarationFingerprint = TyeLocationDeclarationFingerprintV1(&_location);
            if (!TyeValidateLocationRequirementsV1(&_location, &_descriptor,
                    static_cast<std::uint32_t>(_locationObjects.size() + _locationSources.size())))
                throw std::invalid_argument("Location Source object declarations do not match metadata");
            _protocols[_hasPlan ? 2 : 1] = {sizeof(TyeModuleProtocolEntryV1), TYE_PROTOCOL_REQUIRED,
                TYE_LOCATION_REQUIREMENTS_ID, TYE_LOCATION_REQUIREMENTS_HASH, 1, sizeof(_location), sizeof(_location),
                TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_PROTOCOL_LIFETIME_GENERATION, 0, &_location};
        }
        std::size_t scratchBytes = 0;
        if (!TyeModuleDeclarationScratchBytesV2(&_descriptor, ProtocolCount(), &scratchBytes))
            throw std::length_error("Module declaration scratch size overflows.");
        std::vector<std::uint32_t> scratch(scratchBytes / sizeof(std::uint32_t));
        if (!TyeComputeModuleDeclarationV2(&_descriptor, _protocols.data(), ProtocolCount(),
                _hasPlan ? &_planDeclaration : nullptr, scratch.data(), scratchBytes, &_descriptor.DeclarationHash)) {
            throw std::invalid_argument("The module declaration contains duplicate canonical keys.");
        }
        _descriptor.PlanInputFingerprint = TyeComputeModulePlanInputV2(_descriptor.DeclarationHash);
    }

    TyeRuntimeMetadataV2 _descriptor{};
    const RuntimeModuleDescriptor& _source;
    bool _hasPlan = false;
    bool _hasLocation = false;
    TyeLocationSourceDeclarationV1 _locationDeclaration{};
    TyeLocationRequirementsV1 _location{};
    std::vector<TyeLocationObjectRuleV1> _locationObjects;
    std::vector<TyeLocationSourceObjectV1> _locationSources;
    TyeMetadataProtocolV2 _metadata{};
    TyePlanDeclarationV1 _planDeclaration{};
    TyeObjectPlanProtocolV1 _plan{};
    std::array<TyeModuleProtocolEntryV1, 3> _protocols{};
    std::vector<TyeAbiDependencyDescriptor> _dependencies;
    std::vector<TyeAbiStringView> _hostServices;
    std::vector<std::vector<TyeAbiFieldDescriptor>> _fieldStorage;
    std::vector<TyeAbiDataTypeDescriptor> _dataTypes;
    std::vector<TyeObjectDescriptorV2> _controls;
    std::vector<TyeObjectDescriptorV2> _systems;
    std::vector<TyeAbiHostPortDescriptor> _hostPorts;
    std::vector<TyeAbiHostPortRequirementDescriptor> _requiredHostPorts;
    std::vector<TyeLauncherDescriptorV2> _launchers;
    std::vector<TyeAbiResourceLoaderDescriptor> _resourceLoaders;
    std::vector<TyeAbiCapabilityDescriptor> _capabilities;
    std::vector<TyeAbiStringView> _requiredFeatures;
    std::vector<TyeAbiStringView> _optionalFeatures;
};

inline std::uint32_t ExportRuntimeModuleC(
    const TyeModuleBootstrapV1* bootstrap,
    TyeModuleRootV15* module,
    std::uint32_t outputBytes,
    TyeAbiModuleError* error,
    const RuntimeModuleDescriptor& descriptor,
    std::uint64_t buildId) noexcept {
    if (!TyeValidateModuleBootstrapV1(bootstrap, module, outputBytes)) return 0;
    TyeModuleLoadServicesV1 services{};
    const TyeAbiHostExtensionRequest request{
        sizeof(request), 1, sizeof(services), TYE_ABI_HOST_SCOPE_MODULE_LOAD,
        TYE_MODULE_LOAD_SERVICES_ID, TYE_MODULE_LOAD_SERVICES_HASH, {}};
    if (!bootstrap->QueryHostProtocol(bootstrap->Header.Context, &request,
            &services, sizeof(services), error) ||
        services.Header.StructSize != sizeof(services) ||
        services.Header.InterfaceVersion != 1 ||
        services.Header.InterfaceId != TYE_MODULE_LOAD_SERVICES_ID ||
        services.Header.ContractHash != TYE_MODULE_LOAD_SERVICES_HASH ||
        services.Header.Scope != TYE_ABI_HOST_SCOPE_MODULE_LOAD ||
        services.Header.Lifetime != TYE_PROTOCOL_LIFETIME_GENERATION ||
        !services.Services) return 0;
    const auto* host = services.Services;
    const auto emptyService = [](const auto& value) noexcept {
        using Value = std::remove_cvref_t<decltype(value)>;
        const Value empty{};
        return std::memcmp(&value, &empty, sizeof(Value)) == 0;
    };
    const auto validDiagnostic = [](const TyeAbiDiagnosticHostApi& value) noexcept {
        return value.StructSize >= sizeof(value) &&
               value.InterfaceVersion == 1 && value.ContractHash != 0 &&
               value.Context != nullptr && value.Emit != nullptr &&
               std::all_of(
                   std::begin(value.Reserved), std::end(value.Reserved),
                   [](std::uint64_t item) { return item == 0; });
    };
    const auto validControls = [](const TyeAbiControlAccessHostApi& value) noexcept {
        return value.StructSize >= sizeof(value) &&
               value.InterfaceVersion == 1 && value.ContractHash != 0 &&
               value.ProviderIdentity != 0 && value.Context != nullptr &&
               value.Declare != nullptr && value.Resolve != nullptr &&
               value.Release != nullptr && value.QueryOwner != nullptr &&
               value.EndExecution != nullptr &&
               std::all_of(
                   std::begin(value.Reserved), std::end(value.Reserved),
                   [](std::uint64_t item) { return item == 0; });
    };
    const auto validPorts = [](const TyeAbiHostPortHostApi& value) noexcept {
        return value.StructSize >= sizeof(value) &&
               value.InterfaceVersion == 1 && value.ContractHash != 0 &&
               value.Context != nullptr && value.Register != nullptr &&
               value.Unregister != nullptr && value.Connect != nullptr &&
               value.Disconnect != nullptr &&
               std::all_of(
                   std::begin(value.Reserved), std::end(value.Reserved),
                   [](std::uint64_t item) { return item == 0; });
    };
    const auto validResources = [&](const TyeAbiResourceHostApi& value) noexcept {
        return value.StructSize >= sizeof(value) &&
               value.InterfaceVersion == 1 && value.ContractHash != 0 &&
               value.ProviderIdentity != 0 && value.Context != nullptr &&
               value.Allocate != nullptr && value.Release != nullptr &&
               value.RetainForReload != nullptr && value.IsActive != nullptr &&
               value.Declare != nullptr && value.Borrow != nullptr &&
               value.ReleaseBorrow != nullptr && value.QueryBorrow != nullptr &&
               value.EndExecution != nullptr &&
               std::all_of(
                   std::begin(value.Reserved), std::end(value.Reserved),
                   [](std::uint64_t item) { return item == 0; });
    };
    const auto validExtensions = [&](const TyeAbiHostExtensionQueryApi& value) noexcept {
        return value.StructSize >= sizeof(value) &&
               value.InterfaceVersion == TYE_ABI_HOST_EXTENSION_QUERY_VERSION &&
               value.InterfaceId == TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID &&
               value.ContractHash == TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH &&
               value.Scope == TYE_ABI_HOST_SCOPE_MODULE_LOAD &&
               value.Lifetime == TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK &&
               value.Context != nullptr && value.QueryExtension != nullptr &&
               std::all_of(
                   std::begin(value.Reserved), std::end(value.Reserved),
                   [](std::uint64_t item) { return item == 0; });
    };
    const auto validOptional = [&](const auto& value, const auto& validator) noexcept {
        return emptyService(value) || validator(value);
    };
    if (module != nullptr) *module = {};
    if (error != nullptr) *error = {};
    if (host == nullptr || module == nullptr ||
        host->StructSize < sizeof(*host) ||
        host->AbiVersion != TYE_MODULE_ABI_VERSION ||
        host->ContractHash != TYE_ABI_MODULE_HOST_CONTRACT_HASH ||
        host->Owner.Module.Index == TYE_ABI_INVALID_INDEX ||
        host->Owner.Module.Generation == 0 || host->Owner.CodeGeneration == 0 ||
        !std::all_of(
            std::begin(host->Reserved), std::end(host->Reserved),
            [](std::uint64_t item) { return item == 0; }) ||
        !validOptional(host->Resources, validResources) ||
        !validOptional(host->Controls, validControls) ||
        !validOptional(host->Ports, validPorts) ||
        !validExtensions(host->Extensions) ||
        !validOptional(host->Diagnostics, validDiagnostic) ||
        descriptor.StructSize < sizeof(descriptor)) {
        SetCAbiModuleError(
            error,
            "runtime_module.host_abi_mismatch",
            "The module requires the complete ABI 13 C Host contract.");
        return 0;
    }
    try {
        static const RuntimeModuleDescriptor* exportedSource = nullptr;
        static std::unique_ptr<RuntimeModuleCExportState> exported;
        if (exported == nullptr) {
            exported = std::make_unique<RuntimeModuleCExportState>(descriptor);
            exportedSource = &descriptor;
        } else if (exportedSource != &descriptor) {
            SetCAbiModuleError(
                error,
                "runtime_module.multiple_descriptors",
                "One DSO may export only one runtime module descriptor.");
            return 0;
        }
        module->StructSize = sizeof(*module);
        module->AbiVersion = TYE_MODULE_ROOT_VERSION;
        module->ContractHash = TYE_MODULE_ROOT_HASH;
        module->BuildId = buildId;
        module->Protocols = exported->Protocols();
        module->ProtocolCount = exported->ProtocolCount();
        return 1;
    } catch (...) {
        SetCAbiModuleError(
            error,
            "runtime_module.descriptor_allocation_failed",
            "The module could not materialize its ABI 13 C descriptor.");
        return 0;
    }
}

} // namespace tye::abi

#ifndef TYE_RUNTIME_MODULE_BUILD_ID
#define TYE_RUNTIME_MODULE_BUILD_ID 1ULL
#endif

#define TYE_DEFINE_RUNTIME_MODULE(DESCRIPTOR_VALUE)                                                \
    TYE_RUNTIME_MODULE_EXPORT std::uint32_t TYE_ABI_CALL TYE_LoadModuleBootstrap_v1(                \
        const ::TyeModuleBootstrapV1* host, ::TyeModuleRootV15* outApi, std::uint32_t outBytes,       \
        ::TyeAbiModuleError* outError)                                                              \
    {                                                                                              \
        if (!::TyeValidateModuleBootstrapV1(host, outApi, outBytes)) return 0;                       \
        return ::tye::abi::ExportRuntimeModuleC(                                                    \
            host, outApi, outBytes, outError, (DESCRIPTOR_VALUE), TYE_RUNTIME_MODULE_BUILD_ID);    \
    }

#endif // TYE_CORE_MODULE_MANAGER_BASE_RUNTIME_MODULE_EXPORT_HPP
