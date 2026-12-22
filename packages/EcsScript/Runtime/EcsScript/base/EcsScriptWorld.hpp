#ifndef TYE_ECS_SCRIPT_PRIVATE_WORLD_HPP
#define TYE_ECS_SCRIPT_PRIVATE_WORLD_HPP

#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>
#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptAuthoringApi.h>

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <array>
#include <map>
#include <mutex>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace tye::ecs_script {

class World final {
public:
    World(std::uint32_t index, std::uint32_t generation);
    ~World();
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    std::uint32_t RegisterType(const TyeEcsScriptTypeV1* type) noexcept;
    std::uint32_t UnregisterType(std::uint64_t typeId) noexcept;
    std::uint32_t Attach(const TyeEcsReadApiV1* ecs, const void* ecsWorld,
                         std::uint64_t typeId, TyeEcsEntityV1 entity,
                         TyeEcsScriptInstanceV1* out) noexcept;
    std::uint32_t Detach(TyeEcsScriptInstanceV1 instance) noexcept;
    std::uint32_t Alive(TyeEcsScriptInstanceV1 instance) const noexcept;
    std::uint32_t Count() const noexcept;
    std::uint32_t Tick(const TyeEcsReadApiV1& ecsRead,
                          const TyeEcsWriteApiV1& ecsWrite,
                          void* ecsWorld, const TyeEcsEntityRefApiV1* refs = nullptr,
                          std::uint64_t group = 0,
                          const TyeScriptServicesV1* services = nullptr,
                          bool advance = true) noexcept;
    std::uint32_t AttachReferenced(const TyeEcsReadApiV1*, const TyeEcsEntityRefApiV1*, const void*, std::uint64_t, TyeEcsEntityV1, TyeEcsScriptInstanceV1*) noexcept;
    std::uint32_t TypeCount() const noexcept;
    std::uint32_t ReadType(std::uint32_t, TyeScriptTypeInfoV1*) const noexcept;
    std::uint32_t ReadField(std::uint64_t, std::uint32_t, TyeScriptFieldV1*) const noexcept;
    std::uint32_t ReadInstance(std::uint32_t, TyeScriptInstanceInfoV1*) const noexcept;
    std::uint32_t ReadValue(TyeEcsScriptInstanceV1, std::uint64_t, TyeScriptValueV1*) const noexcept;
    std::uint32_t WriteValue(TyeEcsScriptInstanceV1, std::uint64_t, const TyeScriptValueV1*) noexcept;
    std::uint32_t SetEnabled(TyeEcsScriptInstanceV1, std::uint32_t) noexcept;
    std::uint32_t DescribeExecution(TyeScriptExecutionInfoV1*) const noexcept;
    std::uint32_t ReadExecutionType(std::uint64_t, std::uint32_t, TyeScriptExecutionTypeV1*) const noexcept;
    std::uint32_t SetExecutionOrder(std::uint64_t, const std::uint64_t*, std::uint32_t) noexcept;
    std::vector<std::uint8_t> ExportDocument() const;
    std::uint32_t ImportDocument(const TyeEcsReadApiV1*, const TyeEcsEntityRefApiV1*, const void*, const void*, std::uint32_t) noexcept;
    std::uint32_t SynchronizeTypes(std::span<const TyeEcsScriptTypeV1>, const TyeEcsReadApiV1*, const TyeEcsEntityRefApiV1*, const void*) noexcept;
    std::vector<std::uint8_t> Capture() const;
    std::uint32_t Restore(const void* data, std::size_t bytes) noexcept;
    std::uint32_t PrepareAuthoring(const TyeEcsAuthoringApiV1*,const void*,TyeEcsAuthoringTokenV1,
        const TyeEcsEntityV1*,std::uint32_t,const TyeScriptAuthoringInstanceV1*,std::uint32_t,
        const TyeScriptAuthoringRemovalV1*,std::uint32_t,
        TyeScriptAuthoringTokenV1*) noexcept;
    std::uint32_t ReadyAuthoring(TyeScriptAuthoringTokenV1) const noexcept;
    std::uint32_t AdoptAuthoring(TyeScriptAuthoringTokenV1) noexcept;
    std::uint32_t AbortAuthoring(TyeScriptAuthoringTokenV1) noexcept;
    std::uint32_t FinishAuthoring(TyeScriptAuthoringTokenV1) noexcept;
    std::uint32_t ReadScope(const TyeEcsEntityV1*,std::uint32_t,TyeScriptInstanceInfoV1*,std::uint32_t,std::uint32_t*) const noexcept;

private:
    struct Instance {
        std::uint32_t Generation = 1;
        std::uint64_t TypeId = 0;
        TyeEcsEntityV1 Entity{};
        void* State = nullptr;
        TyeEcsEntityRefV1 Reference{};
        bool Enabled = true;
        const TyeEcsScriptTypeV1* Type = nullptr;
        void* Component = nullptr;
    };
    struct AuthoringBatch {
        std::vector<Instance> Next;
        std::vector<std::uint32_t> Created,Removed,RunOrder,Live;
        std::uint64_t Identity=0;
        bool Adopted=false;
    };
    void CleanupAuthoring(AuthoringBatch&) noexcept;
    bool MatchesAuthoring(TyeScriptAuthoringTokenV1) const noexcept;

    bool Matches(TyeEcsScriptInstanceV1 instance) const noexcept;
    void Retire(std::uint32_t slot) noexcept;
    const std::vector<std::uint32_t>& LiveSlots() const noexcept;
    void ReserveLiveSlots();
    const TyeScriptExecutionTypeV1* ExecutionCounts(std::uint64_t type) const noexcept;
    struct ReferenceRun;
    static std::uint32_t AcquireComponent(void*, const TyeScriptComponentRequestV1*,
                                          TyeEcsScriptInstanceV1*, void**) noexcept;
    static std::uint32_t ResolveComponent(void*, const TyeScriptComponentRequestV1*,
                                          TyeEcsScriptInstanceV1, void**) noexcept;
    std::vector<std::uint32_t> PrepareRunOrder(const std::vector<Instance>&,
                                             const std::vector<std::uint64_t>&) const;

    std::uint32_t _worldIndex;
    std::uint32_t _worldGeneration;
    std::uint64_t _tickIndex = 0;
    bool _busy = false;
    std::vector<std::uint8_t> _pendingDocument;
    std::map<std::uint64_t, TyeEcsScriptTypeV1> _types;
    std::map<std::uint64_t, std::pair<std::uint32_t, std::uint64_t>> _contracts;
    std::vector<Instance> _instances{1};
    // Derived index in the existing ascending slot order. Capacity is prepared
    // by writers, so rebuilding from const author reads never allocates.
    mutable std::vector<std::uint32_t> _liveSlots;
    mutable std::atomic_bool _liveSlotsDirty{true};
    mutable std::mutex _liveSlotsMutex;
    // Derived copied statistics, prepared once after an instance/catalog change.
    // Fixed storage keeps concurrent Read callbacks allocation-free.
    mutable std::array<TyeScriptExecutionTypeV1,256> _executionCounts{};
    mutable std::atomic_bool _executionCountsDirty{true};
    mutable std::mutex _executionCountsMutex;
    std::vector<std::uint64_t> _executionTypes;
    std::vector<std::uint32_t> _runOrder;
    std::uint64_t _executionRevision = 1;
    bool _runOrderDirty = true;
    std::map<std::pair<std::uint64_t, std::uint32_t>, std::uint32_t> _componentIndex;
    std::map<const void*, std::uint64_t> _componentTypes;
    bool _componentIndexDirty = true;
    std::unique_ptr<AuthoringBatch> _authorBatch;
    std::uint64_t _nextAuthoring=1;
};

const TyeEcsScriptWorldApiV1& Api() noexcept;
const TyeScriptAuthoringApiV1& AuthoringApi() noexcept;
bool ValidScriptDocument(const void*, std::size_t) noexcept;

}  // namespace tye::ecs_script

#endif
