#ifndef TYE_ECS_SCRIPT_AUTHOR_HPP
#define TYE_ECS_SCRIPT_AUTHOR_HPP
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptControlApi.hpp>
#include <EcsScript/include/Support/tye/ecs_script/ComponentHandle.hpp>
#include <ModuleManager/include/Support/tye/module/Capability.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

// Build-time declarations. The discovery preprocessor substitutes sentinels;
// normal compilation has no registration side effects or per-script globals.
#ifndef TYE_ECS_SCRIPT
#define TYE_ECS_SCRIPT(Type, StableName, Version, ...)
#endif
#ifndef TYE_ECS_SCRIPT_READONLY
#define TYE_ECS_SCRIPT_READONLY(Type, ...)
#endif
#ifndef TYE_ECS_SCRIPT_TRANSIENT
#define TYE_ECS_SCRIPT_TRANSIENT(Type, ...)
#endif

namespace tye::ecs_script {
using EntityRef = TyeEcsEntityRefV1;
struct Vec3 { float X = 0, Y = 0, Z = 0; };
class EntityManager final {
public:
    explicit EntityManager(const TyeEcsScriptFrameV1& frame) : _frame(frame) {}
    template<class T> ComponentHandle<T> GetComponent(TyeEcsEntityV1 entity) const noexcept {
        EntityRef reference{};
        if (!_frame.EntityRefs || !_frame.EntityRefs->Get ||
            _frame.EntityRefs->Get(_frame.EcsWorld, entity, &reference) != TYE_ECS_OK_V1)
            return {};
        auto result = ComponentHandle<T>::FromReference(reference);
        (void)static_cast<bool>(result); // Bind once while the current scope is live.
        return result;
    }
    template<class T> ComponentHandle<T> GetComponent(EntityRef entity) const noexcept {
        auto result = ComponentHandle<T>::FromReference(entity);
        (void)static_cast<bool>(result);
        return result;
    }
private:
    const TyeEcsScriptFrameV1& _frame;
};
// The Command supplies entity-specific services for a batch. Resolver and
// returned pointers expire at the enclosing RunGroup return.
struct EntityScriptServices final {
    static constexpr auto Id = MakeTypeId("tye.ecs.script.entity-services");
    static constexpr auto Hash = MakeTypeId("tye.ecs.script.entity-services.v1");
    void* Context = nullptr;
    void* (*Resolve)(void*, TyeEcsEntityV1, std::uint64_t, std::uint64_t) = nullptr;
    TyeScriptServicesV1 Services() noexcept { return {Id, Hash, this}; }
};
class ScriptContext final {
public:
    explicit ScriptContext(const TyeEcsScriptFrameV1& frame) : _frame(frame) {}
    TyeEcsEntityV1 Entity() const noexcept { return _frame.Entity; }
    EntityManager Entities() const noexcept { return EntityManager(_frame); }
    template<class T> T* Services() const {
        const auto* value = _frame.Services;
        if (value && value->TypeId == EntityScriptServices::Id &&
            value->ContractHash == EntityScriptServices::Hash && value->Data) {
            auto& resolver = *static_cast<EntityScriptServices*>(value->Data);
            return resolver.Resolve ? static_cast<T*>(resolver.Resolve(resolver.Context,
                Entity(), T::TyeScriptServiceId, T::TyeScriptServiceHash)) : nullptr;
        }
        return value && value->TypeId == T::TyeScriptServiceId &&
               value->ContractHash == T::TyeScriptServiceHash
            ? static_cast<T*>(value->Data) : nullptr;
    }
    bool Resolve(EntityRef reference, TyeEcsEntityV1& entity) const noexcept {
        return _frame.EntityRefs && _frame.EntityRefs->Resolve &&
            _frame.EntityRefs->Resolve(_frame.EcsWorld, reference, &entity) == TYE_ECS_OK_V1;
    }
    const TyeEcsScriptFrameV1& Frame() const noexcept { return _frame; }
private: const TyeEcsScriptFrameV1& _frame;
};

// Definitions are generated from source declarations and the actual Data fields.
template<class T> struct ScriptDefinition;
template<class T> bool ReadScriptValue(const T& data, TyeScriptValueV1& out,
                                      std::uint64_t componentTypeId = 0) noexcept {
    out = {};
    if constexpr(std::is_same_v<T, bool>) { out.Kind = TYE_SCRIPT_BOOL; out.Unsigned = data; }
    else if constexpr(std::is_same_v<T, std::int32_t>) { out.Kind = TYE_SCRIPT_INT32; out.Integer = data; }
    else if constexpr(std::is_same_v<T, std::uint32_t>) { out.Kind = TYE_SCRIPT_UINT32; out.Unsigned = data; }
    else if constexpr(std::is_same_v<T, std::uint64_t>) { out.Kind = TYE_SCRIPT_UINT64; out.Unsigned = data; }
    else if constexpr(std::is_same_v<T, float>) { out.Kind = TYE_SCRIPT_FLOAT; out.Vector[0] = data; if (!std::isfinite(data)) return false; }
    else if constexpr(std::is_same_v<T, Vec3>) { out.Kind = TYE_SCRIPT_VEC3; out.Vector[0]=data.X; out.Vector[1]=data.Y; out.Vector[2]=data.Z; for(float v:out.Vector) if(!std::isfinite(v)) return false; }
    else if constexpr(std::is_same_v<T, float[3]>) { out.Kind=TYE_SCRIPT_VEC3; std::copy_n(data,3,out.Vector); for(float v:out.Vector) if(!std::isfinite(v)) return false; }
    else if constexpr(std::is_same_v<T, EntityRef>) { out.Kind = TYE_SCRIPT_ENTITY; out.Entity=data; if ((!data.High)!=(!data.Low)) return false; }
    else if constexpr(IsComponentHandle<T>::value) {
        out.Kind = TYE_SCRIPT_COMPONENT;
        out.Entity = data.Reference();
        out.Unsigned = componentTypeId;
        if (!componentTypeId || (!out.Entity.High) != (!out.Entity.Low)) return false;
    }
    else if constexpr(std::is_same_v<T, std::string>) { if(data.size()>TYE_SCRIPT_TEXT_BYTES || data.find('\0')!=std::string::npos) return false; out.Kind=TYE_SCRIPT_TEXT; out.TextSize=data.size(); std::memcpy(out.Text,data.data(),data.size()); }
    else static_assert(!sizeof(T), "Unsupported script Data field.");
    return true;
}
template<class T> bool WriteScriptValue(T& data, const TyeScriptValueV1& value,
                                       std::uint64_t componentTypeId = 0) {
    TyeScriptValueV1 current{};
    if (!ReadScriptValue(T{}, current, componentTypeId) || value.Kind!=current.Kind) return false;
    if constexpr(std::is_same_v<T,bool>) { if(value.Unsigned>1) return false; data=value.Unsigned; }
    else if constexpr(std::is_same_v<T,std::int32_t>) data=value.Integer;
    else if constexpr(std::is_same_v<T,std::uint32_t>) { if(value.Unsigned>UINT32_MAX) return false; data=value.Unsigned; }
    else if constexpr(std::is_same_v<T,std::uint64_t>) data=value.Unsigned;
    else if constexpr(std::is_same_v<T,float>) { if(!std::isfinite(value.Vector[0])) return false; data=value.Vector[0]; }
    else if constexpr(std::is_same_v<T,Vec3>) { for(float v:value.Vector) if(!std::isfinite(v)) return false; data={value.Vector[0],value.Vector[1],value.Vector[2]}; }
    else if constexpr(std::is_same_v<T,float[3]>) { for(float v:value.Vector) if(!std::isfinite(v)) return false; std::copy_n(value.Vector,3,data); }
    else if constexpr(std::is_same_v<T,EntityRef>) { if((!value.Entity.High)!=(!value.Entity.Low)) return false; data=value.Entity; }
    else if constexpr(IsComponentHandle<T>::value) {
        if (value.Unsigned != current.Unsigned || (!value.Entity.High) != (!value.Entity.Low)) return false;
        data = T::FromReference(value.Entity); // Runtime identity/cache is intentionally rebuilt.
    }
    else if constexpr(std::is_same_v<T,std::string>) { if(value.TextSize>TYE_SCRIPT_TEXT_BYTES || std::memchr(value.Text,0,value.TextSize)) return false; data.assign(value.Text,value.TextSize); }
    return true;
}

struct ScriptCatalogApi final {
    static constexpr TypeId TyeCapabilityId = MakeTypeId("tye.ecs.script.project.catalog");
    static constexpr std::uint32_t TyeCapabilityVersion = 4;
    static constexpr std::uint64_t TyeCapabilityContractHash = MakeTypeId("tye.ecs.script.catalog.v4;recursive-fields-transient");
    std::uint32_t (*Count)() noexcept;
    std::uint32_t (*Read)(std::uint32_t, TyeEcsScriptTypeV1*) noexcept;
};

inline Result<void> SynchronizeScriptCatalog(const CapabilityLeaseData& lease,
    const EcsScriptControlApi& scripts, void* world, const TyeEcsReadApiV1& ecs,
    const TyeEcsEntityRefApiV1& refs, const void* ecsWorld) {
    struct CodePin {
        std::atomic_uint32_t References{1};
        std::shared_ptr<const void> Lifetime;
        static std::uint32_t Retain(void* raw) {
            static_cast<CodePin*>(raw)->References.fetch_add(1);
            return 1;
        }
        static void Release(void* raw) {
            auto* pin = static_cast<CodePin*>(raw);
            if (pin->References.fetch_sub(1) == 1) delete pin;
        }
    };
    if (!lease.Owner.IsValid() || !lease.Interface || !lease.Lifetime ||
        lease.InterfaceSize < sizeof(ScriptCatalogApi) ||
        lease.ContractHash != ScriptCatalogApi::TyeCapabilityContractHash)
        return Result<void>::Failure("ecs_script.catalog_invalid", "Invalid project script catalog lease.");
    const auto& catalog = *static_cast<const ScriptCatalogApi*>(lease.Interface);
    if (!catalog.Count || !catalog.Read || !scripts.Authoring.SynchronizeTypes)
        return Result<void>::Failure("ecs_script.catalog_invalid", "Incomplete project script catalog or World owner.");
    const auto count = catalog.Count();
    if (count > 256)
        return Result<void>::Failure("ecs_script.catalog_invalid", "Project script catalog exceeds its type capacity.");
    std::vector<TyeEcsScriptTypeV1> types;
    std::vector<std::shared_ptr<CodePin>> pins;
    types.reserve(count);
    pins.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        TyeEcsScriptTypeV1 type{};
        if (!catalog.Read(index, &type))
            return Result<void>::Failure("ecs_script.catalog_read_failed", "Cannot read a project script type.");
        auto pin = std::shared_ptr<CodePin>(new CodePin, &CodePin::Release);
        pin->Lifetime = lease.Lifetime;
        type.OwnerModuleIndex = lease.Owner.Module.Index;
        type.OwnerModuleGeneration = lease.Owner.Module.Generation;
        type.OwnerCodeGeneration = lease.Owner.CodeGeneration;
        type.CodeContext = pin.get();
        type.RetainCode = &CodePin::Retain;
        type.ReleaseCode = &CodePin::Release;
        types.push_back(type);
        pins.push_back(std::move(pin));
    }
    if (scripts.Authoring.SynchronizeTypes(world, types.data(), count, &ecs, &refs, ecsWorld) != TYE_ECS_SCRIPT_OK_V1)
        return Result<void>::Failure("ecs_script.catalog_migration_failed",
            "Script schema or owner migration rejected. Previous instances retained.");
    return Result<void>::Success();
}

namespace detail {
// This is private callback state, not a second copy of the script's Data.
// No borrowed World/API pointer survives a lifecycle callback.
template<class T> struct ScriptInstance final {
    enum class Phase { Created, Running, Faulted };
    T Object{};
    Phase State = Phase::Created;

    ~ScriptInstance() noexcept {
        // Unstarted candidates have no user-created runtime resources. A
        // partially failed Start still receives Destroy exactly once.
        if (State != Phase::Created) {
            try { Object.Destroy(); } catch (...) {}
        }
    }

    std::uint32_t Tick(const TyeEcsScriptFrameV1* frame) noexcept {
        if (!frame || frame->StructSize < sizeof(*frame) || frame->Reserved ||
            !frame->EcsRead || !frame->EcsWrite || !frame->EcsWorld ||
            State == Phase::Faulted) return 0;
        try {
            detail::ScopedComponents components(*frame);
            ScriptContext context(*frame);
            if (State == Phase::Created) {
                State = Phase::Running;
                Object.Start(context);
            }
            Object.Update(context);
            return 1;
        } catch (...) {
            State = Phase::Faulted;
            return 0;
        }
    }
};
} // namespace detail

template<class T> TyeEcsScriptTypeV1 ScriptType() {
    static_assert(!requires { T::TyeEditorScript; },
        "An EditorScript belongs to the project's EditorHost, not the ECS runtime script catalog.");
    using Definition=ScriptDefinition<T>;
    using Instance=detail::ScriptInstance<T>;
    static const TyeScriptAuthoringV1 authoring{sizeof(TyeScriptAuthoringV1),
        Definition::Fields.size(), Definition::Fields.data(), Definition::Name, Definition::Source,
        [](const void* state,std::uint64_t id,TyeScriptValueV1* out)->std::uint32_t {
            try { return state && out && Definition::Read(static_cast<const Instance*>(state)->Object.Data,id,*out); } catch(...) { return 0; } },
        [](void* state,std::uint64_t id,const TyeScriptValueV1* value)->std::uint32_t {
            try { return state && value && Definition::Write(static_cast<Instance*>(state)->Object.Data,id,*value); } catch(...) { return 0; } }};
    TyeEcsScriptTypeV1 result{};
    result.StructSize=sizeof(result); result.TypeId=Definition::Type;
    result.ContractHash=Definition::Hash; result.Version=Definition::Version;
    result.Create=[](TyeEcsEntityV1)->void* { try { return new Instance; } catch(...) { return nullptr; } };
    result.Destroy=[](void* state) { delete static_cast<Instance*>(state); };
    result.Tick=[](void* state,const TyeEcsScriptFrameV1* frame)->std::uint32_t {
        return state ? static_cast<Instance*>(state)->Tick(frame) : 0; };
    result.Authoring=&authoring;
    result.ComponentData=[](void* state)->void* { return state ? &static_cast<Instance*>(state)->Object.Data : nullptr; };
    result.ComponentTypeKey=&detail::ComponentTypeKey<T>;
    if constexpr (requires { T::ExecutionGroup; }) {
        result.ExecutionGroup = T::ExecutionGroup;
        result.ContractHash ^= result.ExecutionGroup;
    }
    return result;
}
} // namespace tye::ecs_script
#endif
