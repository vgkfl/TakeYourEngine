#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_HPP

// Internal kernel contract. This header is never installed for modules.

#include <cstdint>

#include <Scheduler/include/Interface/tye/system/CommandContext.hpp>
#include <WorldManager/include/Interface/tye/world/StaticContext.hpp>
#include <WorldManager/include/coreOnly/tye/world/WorldCommandAccessDomain.hpp>
#include <WorldManager/include/Interface/tye/world/WorldContext.hpp>

namespace tye {

class WorldRead final {
public:
    WorldRead() noexcept = default;

private:
    friend struct CommandAccessTraits<StaticWorldTarget>;
    friend struct CommandAccessTokenTraits<WorldRead>;

    WorldRead(
        StaticContext& statics,
        WorldHandle world,
        LogicalCommandId command) noexcept
        : _statics(&statics), _world(world), _command(command) {}

    StaticContext* _statics = nullptr;
    WorldHandle _world;
    LogicalCommandId _command;
};

class WorldWrite final {
public:
    WorldWrite() noexcept = default;

private:
    friend struct CommandAccessTraits<StaticWorldTarget>;
    friend struct CommandAccessTokenTraits<WorldWrite>;

    WorldWrite(
        StaticContext& statics,
        WorldHandle world,
        LogicalCommandId command) noexcept
        : _statics(&statics), _world(world), _command(command) {}

    StaticContext* _statics = nullptr;
    WorldHandle _world;
    LogicalCommandId _command;
};

template <>
struct CommandAccessTraits<StaticWorldTarget> final {
    static Result<WorldRead> BindRead(
        CommandBindContext& context,
        StaticWorldTarget target) {
        auto valid = Validate(context, target, CommandAccessMode::Read);
        if (!valid) {
            return Result<WorldRead>::Failure(valid.GetError());
        }
        return Result<WorldRead>::Success(WorldRead(
            *target.Context, target.World, context.Command()));
    }

    static Result<WorldWrite> BindWrite(
        CommandBindContext& context,
        StaticWorldTarget target) {
        auto valid = Validate(context, target, CommandAccessMode::Write);
        if (!valid) {
            return Result<WorldWrite>::Failure(valid.GetError());
        }
        return Result<WorldWrite>::Success(WorldWrite(
            *target.Context, target.World, context.Command()));
    }

private:
    static Result<void> Validate(
        CommandBindContext& context,
        StaticWorldTarget target,
        CommandAccessMode mode) {
        if (target.Context == nullptr ||
            !target.Context->IsWorldActive(target.World)) {
            return Result<void>::Failure(
                "world.invalid_handle",
                "A command cannot bind an inactive World.");
        }
        const auto provider = static_cast<std::uint64_t>(
            reinterpret_cast<std::uintptr_t>(target.Context));
        const auto object =
            (static_cast<std::uint64_t>(target.World.Index) << 32u) |
            static_cast<std::uint64_t>(target.World.Generation);
        auto declared = context.DeclareAccess(
            CommandAccessKey{
                WorldCommandAccessDomain, provider, object, 0},
            mode,
            "world");
        if (!declared) {
            return declared;
        }
        return context.AssociateScope(target.Context->ScopeOf(target.World));
    }
};

template <>
struct CommandAccessTokenTraits<WorldRead> final {
    static Result<WorldContext> Read(
        CommandRunContext& context,
        WorldRead& token) {
        if (token._statics == nullptr || token._command != context.Command() ||
            !token._statics->IsWorldActive(token._world)) {
            return Result<WorldContext>::Failure(
                "scheduler.command_world_token_mismatch",
                "A WorldRead token is stale or belongs to another command.");
        }
        return Result<WorldContext>::Success(
            WorldContext(*token._statics, token._world));
    }
};

template <>
struct CommandAccessTokenTraits<WorldWrite> final {
    static Result<WorldContext> Write(
        CommandRunContext& context,
        WorldWrite& token) {
        if (token._statics == nullptr || token._command != context.Command() ||
            !token._statics->IsWorldActive(token._world)) {
            return Result<WorldContext>::Failure(
                "scheduler.command_world_token_mismatch",
                "A WorldWrite token is stale or belongs to another command.");
        }
        return Result<WorldContext>::Success(
            WorldContext(*token._statics, token._world));
    }
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_COMMAND_ACCESS_HPP
