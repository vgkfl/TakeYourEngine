#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>

#include <cstdio>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Library {
    void* Handle = nullptr;
    explicit Library(const char* path) {
        Handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!Handle) throw std::runtime_error(dlerror());
    }
    ~Library() { Close(); }
    void Close() { if (Handle) { dlclose(Handle); Handle = nullptr; } }
    template <typename T>
    T Symbol(const char* name) const {
        auto* value = dlsym(Handle, name);
        if (!value) throw std::runtime_error(name);
        return reinterpret_cast<T>(value);
    }
};

struct CodeLease {
    std::string Path;
    std::vector<void*> Handles;
    explicit CodeLease(const char* path) : Path(path) {}
    ~CodeLease() { for (auto* handle : Handles) dlclose(handle); }
    static uint32_t Retain(void* opaque) {
        auto& self = *static_cast<CodeLease*>(opaque);
        auto* handle = dlopen(self.Path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) return 0;
        try { self.Handles.push_back(handle); }
        catch (...) { dlclose(handle); return 0; }
        return 1;
    }
    static void Release(void* opaque) {
        auto& self = *static_cast<CodeLease*>(opaque);
        Check(!self.Handles.empty(), "script code lease released too often");
        auto* handle = self.Handles.back();
        self.Handles.pop_back();
        dlclose(handle);
    }
};

struct Domain {
    Library Binary;
    const TyeEcsReadApiV1& EcsRead;
    const TyeEcsWriteApiV1& EcsWrite;
    const TyeEcsEntityRefApiV1& EntityRefs;
    const TyeEcsScriptWorldApiV1& Scripts;
    void* (*Create)(uint32_t, uint32_t);
    void (*Destroy)(void*);
    void* (*EcsWorld)(void*);
    void* (*ScriptWorld)(void*);
    uint32_t (*Commit)(void*);
    uint32_t (*Tick)(void*);
    uint32_t (*Capture)(void*, void*, uint32_t);
    uint32_t (*Restore)(void*, const void*, uint32_t);
    explicit Domain(const char* path)
        : Binary(path),
          EcsRead(*Binary.Symbol<const TyeEcsReadApiV1* (*)()>(
              "Stage2ScriptEcsReadApi")()),
          EcsWrite(*Binary.Symbol<const TyeEcsWriteApiV1* (*)()>(
              "Stage2ScriptEcsWriteApi")()),
          EntityRefs(*Binary.Symbol<const TyeEcsEntityRefApiV1* (*)()>("Stage2ScriptEntityRefApi")()),
          Scripts(*Binary.Symbol<const TyeEcsScriptWorldApiV1* (*)()>("Stage2ScriptApi")()),
          Create(Binary.Symbol<void* (*)(uint32_t, uint32_t)>("Stage2ScriptCreateWorld")),
          Destroy(Binary.Symbol<void (*)(void*)>("Stage2ScriptDestroyWorld")),
          EcsWorld(Binary.Symbol<void* (*)(void*)>("Stage2ScriptEcsWorld")),
          ScriptWorld(Binary.Symbol<void* (*)(void*)>("Stage2ScriptScriptWorld")),
          Commit(Binary.Symbol<uint32_t (*)(void*)>("Stage2ScriptCommit")),
          Tick(Binary.Symbol<uint32_t (*)(void*)>("Stage2ScriptTick")),
          Capture(Binary.Symbol<uint32_t (*)(void*, void*, uint32_t)>("Stage2ScriptCapture")),
          Restore(Binary.Symbol<uint32_t (*)(void*, const void*, uint32_t)>("Stage2ScriptRestore")) {
        Check(EcsRead.StructSize == sizeof(EcsRead) && EcsRead.Version == 1 &&
                  EcsWrite.StructSize == sizeof(EcsWrite) &&
                  EcsWrite.Version == 1 &&
                  Scripts.StructSize == sizeof(Scripts) && Scripts.Version == 7,
              "ECS Script DSO API is incomplete");
    }
};

struct World {
    Domain& Api;
    void* Value;
    World(Domain& api, uint32_t index, uint32_t generation)
        : Api(api), Value(api.Create(index, generation)) {
        Check(Value != nullptr, "ECS Script World construction failed");
    }
    ~World() { Api.Destroy(Value); }
};

TyeEcsEntityV1 CreateEntity(Domain& domain, World& world) {
    TyeEcsEntityV1 entity{};
    Check(domain.EcsWrite.QueueCreate(domain.EcsWorld(world.Value), {}, &entity) ==
              TYE_ECS_OK_V1 &&
              domain.Commit(world.Value) == TYE_ECS_OK_V1,
          "ECS entity creation failed");
    return entity;
}

void Test(const char* domainPath, const char* ownerPath) {
    Domain domain(domainPath);
    World one(domain, 7, 1);
    World two(domain, 8, 1);
    auto entity = CreateEntity(domain, one);
    auto other = CreateEntity(domain, two);
    Library owner(ownerPath);
    CodeLease lease(ownerPath);
    TyeEcsScriptTypeV1 type{};
    Check(owner.Symbol<uint32_t (*)(TyeEcsScriptTypeV1*, uint32_t)>(
              "Stage2ScriptOwnerType")(&type, sizeof(type)) != 0,
          "script owner DSO table missing");
    type.CodeContext = &lease;
    type.RetainCode = &CodeLease::Retain;
    type.ReleaseCode = &CodeLease::Release;
    auto creates = owner.Symbol<uint32_t (*)()>("Stage2ScriptOwnerCreates");
    auto destroys = owner.Symbol<uint32_t (*)()>("Stage2ScriptOwnerDestroys");
    auto ticks = owner.Symbol<uint32_t (*)()>("Stage2ScriptOwnerTicks");
    auto lastTick = owner.Symbol<uint64_t (*)()>("Stage2ScriptOwnerLastTick");
    auto* scriptsOne = domain.ScriptWorld(one.Value);
    auto* scriptsTwo = domain.ScriptWorld(two.Value);
    auto* ecsOne = domain.EcsWorld(one.Value);
    auto* ecsTwo = domain.EcsWorld(two.Value);
    Check(domain.Scripts.RegisterType(scriptsOne, &type) == TYE_ECS_SCRIPT_OK_V1 &&
              domain.Scripts.RegisterType(scriptsTwo, &type) == TYE_ECS_SCRIPT_OK_V1 &&
              lease.Handles.size() == 2,
          "per-World script type did not retain project code");
    TyeEcsScriptInstanceV1 first{};
    Check(domain.Scripts.Attach(scriptsOne, &domain.EcsRead, ecsOne, type.TypeId,
                                other, &first) == TYE_ECS_SCRIPT_STALE_V1 &&
              domain.Scripts.Attach(scriptsOne, &domain.EcsRead, ecsOne, type.TypeId,
                                    entity, &first) == TYE_ECS_SCRIPT_OK_V1 &&
              domain.Scripts.Attach(scriptsOne, &domain.EcsRead, ecsOne, type.TypeId,
                                    entity, &first) == TYE_ECS_SCRIPT_INVALID_V1 &&
              domain.Scripts.Count(scriptsOne) == 1,
          "script attach accepted cross-World or duplicate entity");
    TyeEcsScriptInstanceV1 second{};
    Check(domain.Scripts.Attach(scriptsTwo, &domain.EcsRead, ecsTwo, type.TypeId,
                                other, &second) == TYE_ECS_SCRIPT_OK_V1 &&
              !domain.Scripts.Alive(scriptsTwo, first),
          "script instances crossed World identity");
    std::uint8_t snapshot[64]{};
    Check(domain.Capture(one.Value, snapshot, sizeof(snapshot)) == 0 &&
              domain.Scripts.UnregisterType(scriptsOne, type.TypeId) ==
                  TYE_ECS_SCRIPT_BUSY_V1,
          "live script was captured or owner unregistered");
    owner.Close();
    Check(lease.Handles.size() == 2 &&
              domain.Tick(one.Value) == TYE_ECS_SCRIPT_OK_V1 &&
              domain.Tick(two.Value) == TYE_ECS_SCRIPT_OK_V1 &&
              creates() == 2 && ticks() == 2 && lastTick() == 1,
          "retained project callbacks did not tick both Worlds");
    Check(domain.Scripts.Detach(scriptsOne, first) ==
              TYE_ECS_SCRIPT_OK_V1 &&
              !domain.Scripts.Alive(scriptsOne, first) && destroys() == 1,
          "explicit script detach did not retire state");
    TyeEcsScriptInstanceV1 replacement{};
    Check(domain.Scripts.Attach(scriptsOne, &domain.EcsRead, ecsOne, type.TypeId,
                                entity, &replacement) == TYE_ECS_SCRIPT_OK_V1 &&
              replacement.Slot == first.Slot &&
              replacement.Generation != first.Generation,
          "script slot reuse failed to invalidate old handle");
    Check(domain.EcsWrite.QueueDestroy(ecsOne, entity) == TYE_ECS_OK_V1 &&
              domain.Commit(one.Value) == TYE_ECS_OK_V1 &&
              domain.Tick(one.Value) == TYE_ECS_SCRIPT_OK_V1 &&
              domain.Scripts.Count(scriptsOne) == 0 && destroys() == 2,
          "ECS entity destruction did not retire attached script");
    Check(domain.Scripts.UnregisterType(scriptsOne, type.TypeId) ==
              TYE_ECS_SCRIPT_OK_V1 && lease.Handles.size() == 1,
          "empty script World did not release code");
    const auto snapshotBytes = domain.Capture(one.Value, snapshot, sizeof(snapshot));
    Check(snapshotBytes > 0,
          "empty script World did not release code and capture state");
    {
        World restored(domain, 7, 1);
        World wrongWorld(domain, 9, 1);
        Check(domain.Restore(restored.Value, snapshot, snapshotBytes) ==
                  TYE_ECS_SCRIPT_OK_V1 &&
                  domain.Restore(wrongWorld.Value, snapshot, snapshotBytes) ==
                      TYE_ECS_SCRIPT_LAYOUT_V1,
              "script snapshot crossed a World boundary");
        auto restoredEntity = CreateEntity(domain, restored);
        auto* restoredScripts = domain.ScriptWorld(restored.Value);
        Check(domain.Scripts.RegisterType(restoredScripts, &type) ==
                  TYE_ECS_SCRIPT_OK_V1,
              "restored World could not register script type");
        TyeEcsScriptInstanceV1 later{};
        Check(domain.Scripts.Attach(restoredScripts, &domain.EcsRead,
                                    domain.EcsWorld(restored.Value), type.TypeId,
                                    restoredEntity, &later) == TYE_ECS_SCRIPT_OK_V1 &&
                  later.Slot == replacement.Slot &&
                  later.Generation != replacement.Generation &&
                  !domain.Scripts.Alive(restoredScripts, replacement),
              "restored script slot reused an old instance generation");
        Check(domain.Scripts.Detach(restoredScripts, later) ==
                  TYE_ECS_SCRIPT_OK_V1 &&
                  domain.Scripts.UnregisterType(restoredScripts, type.TypeId) ==
                      TYE_ECS_SCRIPT_OK_V1,
              "restored World did not release its script code lease");
    }
    auto incompatible = type;
    ++incompatible.ContractHash;
    Check(domain.Scripts.RegisterType(scriptsOne, &incompatible) ==
              TYE_ECS_SCRIPT_LAYOUT_V1,
          "incompatible script type layout replaced prior contract");
    incompatible = type;
    ++incompatible.Version;
    Check(domain.Scripts.RegisterType(scriptsOne, &incompatible) ==
              TYE_ECS_SCRIPT_LAYOUT_V1,
          "incompatible script type version replaced prior contract");
    const auto tickCount = ticks();
    Check(domain.Scripts.Detach(scriptsTwo, second) == TYE_ECS_SCRIPT_OK_V1 &&
              destroys() == 4 &&
              domain.Scripts.UnregisterType(scriptsTwo, type.TypeId) ==
                  TYE_ECS_SCRIPT_OK_V1 &&
              lease.Handles.empty(),
          "script owner lease remained after final retirement");
    std::printf("stage2_ecs_script: worlds=2 instances=4 ticks=%u retire=ok lease=ok\n",
                tickCount);
}

void TestTypedReferences(const char* domainPath,const char* ownerPath) {
    Domain domain(domainPath);Library owner(ownerPath);CodeLease lease(ownerPath);
    auto load=owner.Symbol<std::uint32_t (*)(std::uint32_t,TyeEcsScriptTypeV1*,std::uint32_t)>("Stage2ReferenceOwnerType");
    TyeEcsScriptTypeV1 damage{},health{};
    Check(load(0,&damage,sizeof(damage)) && load(1,&health,sizeof(health)),"Generated reference owner catalog");
    {
        World world(domain,29,3);
        const auto source=CreateEntity(domain,world),target=CreateEntity(domain,world);
        auto* scripts=domain.ScriptWorld(world.Value);auto* entities=domain.EcsWorld(world.Value);
        for(auto* type:{&damage,&health}){
            type->OwnerModuleIndex=17;type->OwnerModuleGeneration=1;type->OwnerCodeGeneration=1;
            type->CodeContext=&lease;type->RetainCode=&CodeLease::Retain;type->ReleaseCode=&CodeLease::Release;
            Check(domain.Scripts.RegisterType(scripts,type)==0,"Register typed script from owner DSO");
        }
        TyeEcsScriptInstanceV1 a{},b{};
        Check(domain.Scripts.AttachReferenced(scripts,&domain.EcsRead,&domain.EntityRefs,entities,damage.TypeId,source,&a)==0 &&
            domain.Scripts.AttachReferenced(scripts,&domain.EcsRead,&domain.EntityRefs,entities,health.TypeId,target,&b)==0,"Attach typed DSO instances");
        const auto& field=damage.Authoring->Fields[0];
        TyeScriptValueV1 value{};value.Kind=TYE_SCRIPT_COMPONENT;value.Unsigned=health.TypeId;
        Check(field.Kind==TYE_SCRIPT_COMPONENT && field.ComponentTypeId==health.TypeId &&
            domain.EntityRefs.Get(entities,target,&value.Entity)==0 && domain.Scripts.WriteValue(scripts,a,field.Id,&value)==0,"Write typed DSO reference");
        owner.Close();
        Check(lease.Handles.size()==2 && domain.Tick(world.Value)==0,"Owner code pinned across typed callbacks");
        Check(domain.Scripts.ReadValue(scripts,b,health.Authoring->Fields[0].Id,&value)==0 && value.Vector[0]==99,"Typed access works across owner/domain DSO boundary");
        Check(domain.Scripts.Detach(scripts,b)==0 &&
            domain.Scripts.AttachReferenced(scripts,&domain.EcsRead,&domain.EntityRefs,entities,health.TypeId,target,&b)==0 &&
            domain.Tick(world.Value)==0 && domain.Scripts.ReadValue(scripts,b,health.Authoring->Fields[0].Id,&value)==0 &&
            value.Vector[0]==100,"DSO typed reference rejects component reattachment");
    }
    Check(lease.Handles.empty(),"Typed DSO owner code released after World closure");
    std::puts("stage2_ecs_script_references_dso: owner_domain_boundary stable_fields invalidation code_pin=ok");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    try { Test(argv[1], argv[2]); TestTypedReferences(argv[1], argv[3]); return 0; }
    catch (const std::exception& error) {
        std::fprintf(stderr, "stage2_ecs_script: %s\n", error.what());
        return 1;
    }
}
