#ifndef TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_HPP
#define TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>

namespace tye {

template <typename T>
class ResourceRead final {
public:
    ResourceRead() noexcept = default;

    [[nodiscard]] Handle<T> GetHandle() const noexcept { return _handle; }

private:
    friend struct CommandAccessTraits<ResourceManager>;
    friend struct CommandAccessTokenTraits<ResourceRead<T>>;

    ResourceRead(
        ResourceManager& resources,
        Handle<T> handle,
        LogicalCommandId command) noexcept
        : _resources(&resources), _handle(handle), _command(command) {}

    ResourceManager* _resources = nullptr;
    Handle<T> _handle;
    LogicalCommandId _command;
};

template <typename T>
class ResourceWrite final {
public:
    ResourceWrite() noexcept = default;

    [[nodiscard]] Handle<T> GetHandle() const noexcept { return _handle; }

private:
    friend struct CommandAccessTraits<ResourceManager>;
    friend struct CommandAccessTokenTraits<ResourceWrite<T>>;

    ResourceWrite(
        ResourceManager& resources,
        Handle<T> handle,
        LogicalCommandId command) noexcept
        : _resources(&resources), _handle(handle), _command(command) {}

    ResourceManager* _resources = nullptr;
    Handle<T> _handle;
    LogicalCommandId _command;
};

template <>
struct CommandAccessTraits<ResourceManager> final {
    template <typename T, typename Key>
    static Result<ResourceRead<T>> BindRead(
        CommandBindContext& context,
        ResourceManager& resources,
        Key&& key) {
        auto handle = Resolve<T>(resources, std::forward<Key>(key));
        if (!handle) {
            return Result<ResourceRead<T>>::Failure(handle.GetError());
        }
        auto access = MakeAccess(resources, handle.Value());
        if (!access) {
            return Result<ResourceRead<T>>::Failure(access.GetError());
        }
        auto declared = context.DeclareHostVerifiedAccess(
            access.Value().Key,
            CommandAccessMode::Read,
            DebugName(key),
            access.Value().Layout);
        if (!declared) {
            return Result<ResourceRead<T>>::Failure(declared.GetError());
        }
        return Result<ResourceRead<T>>::Success(ResourceRead<T>(
            resources, handle.Value(), context.Command()));
    }

    template <typename T>
    static Result<ResourceRead<T>> BindRead(
        CommandBindContext& context,
        ResourceManager& resources,
        Handle<T> handle) {
        return BindRead<T, Handle<T>>(context, resources, std::move(handle));
    }

    template <typename T, typename Key>
    static Result<ResourceWrite<T>> BindWrite(
        CommandBindContext& context,
        ResourceManager& resources,
        Key&& key) {
        auto handle = Resolve<T>(resources, std::forward<Key>(key));
        if (!handle) {
            return Result<ResourceWrite<T>>::Failure(handle.GetError());
        }
        auto permission = resources.ValidatePayloadWriteAccess(StableTypeIdOf<T>(),
            ResourceSlotHandle{handle.Value().Index, handle.Value().Generation});
        if (!permission) return Result<ResourceWrite<T>>::Failure(permission.GetError());
        auto access = MakeAccess(resources, handle.Value());
        if (!access) {
            return Result<ResourceWrite<T>>::Failure(access.GetError());
        }
        auto declared = context.DeclareHostVerifiedAccess(
            access.Value().Key,
            CommandAccessMode::Write,
            DebugName(key),
            access.Value().Layout);
        if (!declared) {
            return Result<ResourceWrite<T>>::Failure(declared.GetError());
        }
        return Result<ResourceWrite<T>>::Success(ResourceWrite<T>(
            resources, handle.Value(), context.Command()));
    }

    template <typename T>
    static Result<ResourceWrite<T>> BindWrite(
        CommandBindContext& context,
        ResourceManager& resources,
        Handle<T> handle) {
        return BindWrite<T, Handle<T>>(
            context, resources, std::move(handle));
    }

private:
    struct BoundAccess final {
        CommandAccessKey Key;
        CommandAccessLayoutEvidence Layout;
    };

    template <typename T, typename Key>
    static Result<Handle<T>> Resolve(ResourceManager& resources, Key&& key) {
        if constexpr (std::same_as<std::remove_cvref_t<Key>, Handle<T>>) {
            if (!resources.IsActive(key)) {
                return Result<Handle<T>>::Failure(
                    "resource.invalid_handle",
                    "A command cannot bind a stale Resource Handle.");
            }
            return Result<Handle<T>>::Success(key);
        } else {
            return resources.LoadManaged<T>(
                ResourceAddress(std::forward<Key>(key)));
        }
    }

    template <typename T>
    static Result<BoundAccess> MakeAccess(
        ResourceManager& resources,
        Handle<T> handle) {
        auto proof = resources.CaptureLayoutProof(handle);
        if (!proof) {
            return Result<BoundAccess>::Failure(proof.GetError());
        }
        const auto& identity = proof.Value().Identity;
        const auto provider = resources.PayloadLeaseHostApi().ProviderIdentity;
        const auto object =
            (static_cast<std::uint64_t>(handle.Index) << 32u) |
            static_cast<std::uint64_t>(handle.Generation);
        const auto key = CommandAccessKey{
            ResourceCommandAccessDomain,
            provider,
            object,
            identity.StableType,
        };
        const auto revision = MakeResourceLayoutRevision(identity);
        auto lifetime = std::shared_ptr<const void>(
            proof.Value().Lifetime,
            static_cast<const void*>(proof.Value().Lifetime.get()));
        return Result<BoundAccess>::Success(BoundAccess{
            key,
            CommandAccessLayoutEvidence{
                revision,
                proof.Value().Lifetime.get(),
                [](const void* context,
                   CommandAccessKey expected,
                   std::uint64_t expectedRevision) noexcept {
                    if (context == nullptr ||
                        expected.Domain != ResourceCommandAccessDomain ||
                        expected.Type == 0) {
                        return false;
                    }
                    return static_cast<
                               const detail::ResourceLayoutProofState*>(context)
                               ->Revision.load(std::memory_order_acquire) ==
                           expectedRevision;
                },
                [](const void* context,
                   CommandAccessKey expected,
                   std::uint64_t expectedRevision) noexcept {
                    if (context == nullptr || !expected.IsValid() ||
                        expected.Type == 0) {
                        return false;
                    }
                    return const_cast<detail::ResourceLayoutProofState*>(
                               static_cast<
                                   const detail::ResourceLayoutProofState*>(context))
                        ->TryClaim(expectedRevision);
                },
                [](const void* context) noexcept {
                    const_cast<detail::ResourceLayoutProofState*>(
                        static_cast<
                            const detail::ResourceLayoutProofState*>(context))
                        ->ReleaseClaim();
                },
                std::move(lifetime),
            },
        });
    }

    template <typename Key>
    static std::string DebugName(const Key& key) {
        if constexpr (std::same_as<std::remove_cvref_t<Key>, ResourceAddress>) {
            return key.Value();
        } else if constexpr (
            std::is_convertible_v<Key, std::string_view> &&
            !requires { key.Index; key.Generation; }) {
            return std::string(std::string_view(key));
        } else {
            return "managed-resource";
        }
    }
};

template <typename T>
struct CommandAccessTokenTraits<ResourceRead<T>> final {
    static Result<LockedResourceRead<T>> Read(
        CommandRunContext& context,
        ResourceRead<T>& token) {
        if (token._resources == nullptr || token._command != context.Command()) {
            return Result<LockedResourceRead<T>>::Failure(
                "scheduler.command_access_token_mismatch",
                "A ResourceRead token belongs to another command.");
        }
        return token._resources->Read(token._handle);
    }
};

template <typename T>
struct CommandAccessTokenTraits<ResourceWrite<T>> final {
    static Result<LockedResourceWrite<T>> Write(
        CommandRunContext& context,
        ResourceWrite<T>& token) {
        return Write(context, token, ResourceWriteIntent::RuntimeOnly);
    }

    static Result<LockedResourceWrite<T>> Write(
        CommandRunContext& context,
        ResourceWrite<T>& token,
        ResourceWriteIntent intent) {
        if (token._resources == nullptr || token._command != context.Command()) {
            return Result<LockedResourceWrite<T>>::Failure(
                "scheduler.command_access_token_mismatch",
                "A ResourceWrite token belongs to another command.");
        }
        return token._resources->Write(token._handle, intent);
    }
};

}  // namespace tye

#endif  // TYE_CORE_RESOURCE_MANAGER_BASE_RESOURCE_COMMAND_ACCESS_HPP
