#ifndef TYE_CORE_WORLD_MANAGER_CORE_WORLD_SYSTEM_HOST_HPP
#define TYE_CORE_WORLD_MANAGER_CORE_WORLD_SYSTEM_HOST_HPP

// Public WorldManager contract, aggregated by TYE::ModuleSdk.

#include <stdexcept>
#include <string>
#include <utility>

#include <ResourceManager/include/Interface/tye/resource/ResourceCommandAccessDomain.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <WorldManager/include/Support/tye/world/WorldCommand.hpp>
#include <WorldManager/include/Interface/tye/world/WorldContext.hpp>
#include <WorldManager/include/Interface/tye/world/WorldBindingKey.hpp>
#include <WorldManager/include/Interface/tye/world/WorldInstanceContext.hpp>
#include <cstring>
#include <string_view>

namespace tye {

using WorldCommandSystemHost = SystemHost<WorldCommand>;

template <CommandDomain Domain>
class WorldDomainHost final : public WorldCommandSystemHost {
public:
    WorldDomainHost(std::string name, ModuleGenerationOwner owner)
        : WorldCommandSystemHost(std::move(name), owner) {
        this->SetCommandDomain(Domain);
    }
};

using EditorHost = WorldDomainHost<CommandDomain::Editor>;
using RuntimeHost = WorldDomainHost<CommandDomain::Runtime>;

class WorldSystemHost final : public WorldCommandSystemHost {
public:
    WorldSystemHost(
        std::string name,
        WorldContext context,
        SchedulerScopeId scope,std::string_view bindingKey={},bool transient=false,WorldHandle authorWorld={})
        : WorldCommandSystemHost(
              std::move(name), ModuleHandle{}),
          _context(std::move(context)),
          _scope(scope) {
        if (!_context.IsValid()) {
            throw std::invalid_argument(
                "WorldSystemHost requires a valid WorldContext.");
        }
        auto scoped = SetPrimaryScope(scope);
        if (!scoped) {
            throw std::invalid_argument(std::string(scoped.GetError().Message()));
        }
        auto hidden = HideAncestorContext<StaticContext>();
        if (!hidden) {
            throw std::runtime_error(std::string(hidden.GetError().Message()));
        }
        auto provided = ProvideContext<WorldContext>(_context);
        if (!provided) {
            throw std::runtime_error(std::string(provided.GetError().Message()));
        }
        if(bindingKey.size()>=sizeof(_bindingKey.Key) || bindingKey.find('\0')!=bindingKey.npos)
            throw std::invalid_argument("World binding key exceeds its copied context contract.");
        if(!bindingKey.empty()){
            _bindingKey.World=_context.GetWorld();std::memcpy(_bindingKey.Key,bindingKey.data(),bindingKey.size());
            auto keyProvided=ProvideContext(_bindingKey);
            if(!keyProvided)throw std::runtime_error(std::string(keyProvided.GetError().Message()));
        }
        if(transient){
            _instanceContext.World=_context.GetWorld();_instanceContext.AuthorWorld=authorWorld;_instanceContext.Transient=1;
            auto provided=ProvideContext(_instanceContext);if(!provided)throw std::runtime_error(std::string(provided.GetError().Message()));
        }
        RegisterInput<WorldCommand>(
            [this](const CommandPackage<WorldCommand>& input,
                   Builder& output,
                   HostBuildContext&) -> Result<void> {
                return output.TransformFrom(
                    input,
                    [this](const WorldCommand& source) {
                        auto command = source;
                        if (command.Scopes.Primary &&
                            *command.Scopes.Primary != _scope) {
                            return Result<WorldCommand>::Failure(
                                "world.command_scope_mismatch",
                                "A WorldCommand cannot cross its primary World Scope boundary.");
                        }
                        command.Scopes.Primary = _scope;
                        command.Scopes.Add(_scope);
                        return Result<WorldCommand>::Success(
                            std::move(command));
                    });
            });
    }

    [[nodiscard]] WorldContext& Context() noexcept { return _context; }
    [[nodiscard]] const WorldContext& Context() const noexcept {
        return _context;
    }
    [[nodiscard]] const WorldBindingKeyV1& BindingKey()const noexcept{return _bindingKey;}
    [[nodiscard]] const WorldInstanceContextV1& InstanceContext()const noexcept{return _instanceContext;}

protected:
    Result<void> TranslateLocal(
        HostBuildContext& context,
        Builder& output) const override {
        auto translated =
            WorldCommandSystemHost::TranslateLocal(context, output);
        if (!translated) {
            return translated;
        }
        auto resources = output.ConsumeAccessDomain(
            ResourceCommandAccessDomain, Id());
        if (!resources) return resources;
        return output.ConsumeAccessDomain(
            ControlCommandAccessDomain, Id());
    }

private:
    WorldContext _context;
    SchedulerScopeId _scope;
    WorldBindingKeyV1 _bindingKey;
    WorldInstanceContextV1 _instanceContext;
};

}  // namespace tye

#endif  // TYE_CORE_WORLD_MANAGER_CORE_WORLD_SYSTEM_HOST_HPP
