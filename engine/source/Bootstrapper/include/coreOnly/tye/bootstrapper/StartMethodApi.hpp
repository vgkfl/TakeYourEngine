#ifndef TYE_BOOTSTRAPPER_CORE_START_METHOD_API_HPP
#define TYE_BOOTSTRAPPER_CORE_START_METHOD_API_HPP

// Internal infrastructure contract. This header is never installed for modules.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

struct TyeLocationFactoryV1;
namespace tye { class LocationDirectory; class BudgetLedger; }
namespace tye { struct HostCodeOwnerFactory; }

#if defined(_WIN32)
#define TYE_START_METHOD_CALL __cdecl
#define TYE_START_METHOD_EXPORT extern "C" __declspec(dllexport)
#else
#define TYE_START_METHOD_CALL
#define TYE_START_METHOD_EXPORT \
    extern "C" __attribute__((visibility("default")))
#endif

namespace tye::bootstrap {

class Bootstrapper;
struct StartMethodError;

struct HostRetainedRootToken final {
    std::uint32_t Index = UINT32_MAX;
    std::uint32_t Generation = 0;
    std::uint64_t PolicyRevision = 0;

    [[nodiscard]] bool IsValid() const noexcept {
        return Index != UINT32_MAX && Generation != 0 && PolicyRevision != 0;
    }
};

using ReapHostRetainedRootFunction = bool (*)(
    const std::shared_ptr<void>&) noexcept;
using FinalizeHostRetainedRootFunction = void (*)() noexcept;

struct HostRetainedRootServices final {
    void* Context = nullptr;
    std::uint32_t (*Reserve)(
        void*, HostRetainedRootToken*, StartMethodError*) noexcept = nullptr;
    std::uint32_t (*Retain)(
        void*,
        HostRetainedRootToken,
        std::shared_ptr<void>,
        ReapHostRetainedRootFunction,
        FinalizeHostRetainedRootFunction,
        std::shared_ptr<const void>,
        StartMethodError*) noexcept = nullptr;
    void (*Release)(void*, HostRetainedRootToken) noexcept = nullptr;
    void (*NotifyProgress)(void*) noexcept = nullptr;

    [[nodiscard]] bool IsValid() const noexcept {
        return Context != nullptr && Reserve != nullptr && Retain != nullptr &&
               Release != nullptr && NotifyProgress != nullptr;
    }
};

inline constexpr const char* StartMethodEntryPoint =
    "TYE_GetStartMethodInterface_v4";
inline constexpr std::uint32_t StartMethodRequestVersion = 4;

struct HostLocationServiceSpec final {
    const TyeLocationFactoryV1* Factory = nullptr;
    std::shared_ptr<const void> CodeLifetime;
    std::uint64_t Role = 0;
    std::uint64_t QueueBytes = 0;
    std::uint64_t MaxIdleSliceNs = 0;
    std::uint32_t QueueEntries = 0;
    std::uint32_t CleanupEntries = 0;
};

struct HostLocationAssemblyServices final {
    const tye::HostCodeOwnerFactory* Owners = nullptr;
    std::uint64_t (*TakeProvider)() noexcept = nullptr;
    const HostLocationServiceSpec* Services = nullptr;
    std::uint32_t ServiceCount = 0;
    bool IsValid() const noexcept {
        return Owners && TakeProvider && ServiceCount <= 64 &&
            (ServiceCount == 0 || Services != nullptr);
    }
};

// One Host-owned directory shared across DSOs, not a per-library singleton.
// Empty input requests default Host assembly; embedded input retains the exact
// original directory and its code until the StartMethod releases the borrow.
struct StartMethodLocationInput final {
    std::shared_ptr<const void> CodeLifetime;
    std::shared_ptr<tye::BudgetLedger> Budget;
    std::shared_ptr<tye::LocationDirectory> DirectoryOwner;
    std::uint64_t ReadyRole = 0;

    StartMethodLocationInput() = default;
    StartMethodLocationInput(const StartMethodLocationInput&) = default;
    StartMethodLocationInput(StartMethodLocationInput&& other) noexcept
        : CodeLifetime(std::move(other.CodeLifetime)),
          Budget(std::move(other.Budget)),
          DirectoryOwner(std::move(other.DirectoryOwner)),
          ReadyRole(std::exchange(other.ReadyRole, 0)) {}

    StartMethodLocationInput& operator=(StartMethodLocationInput other) noexcept {
        // Keep the outgoing root and its code pin together until both swaps
        // finish. Memberwise assignment could unload code before root cleanup.
        CodeLifetime.swap(other.CodeLifetime);
        Budget.swap(other.Budget);
        DirectoryOwner.swap(other.DirectoryOwner);
        std::swap(ReadyRole, other.ReadyRole);
        return *this;
    }

    [[nodiscard]] bool IsEmpty() const noexcept {
        return DirectoryOwner.use_count() == 0 && CodeLifetime.use_count() == 0 &&
            Budget.use_count() == 0 && !ReadyRole;
    }
    [[nodiscard]] bool IsComplete() const noexcept {
        return DirectoryOwner && CodeLifetime && Budget && ReadyRole;
    }
};

struct StartMethodError final {
    std::uint32_t StructSize = sizeof(StartMethodError);
    char Code[96]{};
    char Message[416]{};
};

struct StartMethodView final {
    std::uint32_t StructSize = sizeof(StartMethodView);
    const char* MethodId = nullptr;
    const char* BuildId = nullptr;
};

struct StartMethodRequest final {
    std::uint32_t StructSize = sizeof(StartMethodRequest);
    std::uint32_t Version = StartMethodRequestVersion;
    Bootstrapper* Bootstrap = nullptr;
    const char* ExecutablePath = nullptr;
    std::int32_t ArgumentCount = 0;
    const char* const* Arguments = nullptr;
    std::shared_ptr<const void> CodeLifetime;
    HostRetainedRootServices RetainedRoots;
    StartMethodLocationInput Locations;
    HostLocationAssemblyServices LocationAssembly;
};

[[nodiscard]] inline bool HasSupportedStartMethodContract(
    const StartMethodRequest& request) noexcept {
    return request.StructSize == sizeof(StartMethodRequest) &&
        request.Version == StartMethodRequestVersion &&
        (request.Locations.IsEmpty() || request.Locations.IsComplete());
}

class IStartMethod {
public:
    [[nodiscard]] virtual StartMethodView Describe() const noexcept = 0;
    virtual std::uint32_t Start(
        const StartMethodRequest& request,
        StartMethodError* error) noexcept = 0;
    virtual void Release() noexcept = 0;

protected:
    ~IStartMethod() = default;
};

using GetStartMethodInterfaceFunction = std::uint32_t(
    TYE_START_METHOD_CALL*)(
    IStartMethod** output,
    StartMethodError* error) noexcept;

}  // namespace tye::bootstrap

#endif  // TYE_BOOTSTRAPPER_CORE_START_METHOD_API_HPP
