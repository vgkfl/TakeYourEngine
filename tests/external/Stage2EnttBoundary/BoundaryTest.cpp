#include "BoundaryAbi.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

constexpr uint64_t PositionType = 0x737461676532706full;
constexpr uint64_t VelocityType = 0x7374616765327665ull;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Library {
    void* Handle = nullptr;
    Stage2ComponentApi Api{};

    explicit Library(const char* path) {
        Handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!Handle) throw std::runtime_error(dlerror());
        auto* symbol = dlsym(Handle, "Stage2GetComponentApi");
        if (!symbol) throw std::runtime_error("component owner has no C ABI export");
        auto get = reinterpret_cast<Stage2GetComponentApiFunction>(symbol);
        Require(get(&Api, sizeof(Api)) != 0, "component owner rejected ABI query");
        Require(Api.StructSize == sizeof(Api) && Api.AbiVersion == 1 &&
                    Api.Contract.TypeId != 0 && Api.Contract.LayoutHash != 0 &&
                    Api.Contract.Version == 1 && Api.Contract.ElementSize != 0 &&
                    Api.Create && Api.Destroy && Api.Insert && Api.Count &&
                    Api.Revision && Api.TypedSum && Api.Enumerate && Api.ReadBatch,
                "component owner returned incomplete C ABI");
    }
    ~Library() { if (Handle) dlclose(Handle); }
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
};

struct Pool {
    std::shared_ptr<Library> Code;
    void* Instance = nullptr;

    explicit Pool(std::shared_ptr<Library> code) : Code(std::move(code)) {
        Instance = Code->Api.Create();
        Require(Instance != nullptr, "component owner could not create pool");
    }
    ~Pool() { Code->Api.Destroy(Instance); }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
};

class Registry {
public:
    bool Register(const std::shared_ptr<Library>& code) {
        const auto contract = code->Api.Contract;
        const auto expected = _contracts.find(contract.TypeId);
        if (expected != _contracts.end()) {
            const auto& established = expected->second;
            if (established.Version != contract.Version ||
                established.ElementSize != contract.ElementSize ||
                established.LayoutHash != contract.LayoutHash) return false;
        }
        if (_pools.contains(contract.TypeId)) return false;
        auto pool = std::make_shared<Pool>(code);
        _contracts.emplace(contract.TypeId, contract);
        _pools.emplace(contract.TypeId, std::move(pool));
        return true;
    }

    std::shared_ptr<Pool> Acquire(uint64_t type) const {
        const auto found = _pools.find(type);
        return found == _pools.end() ? nullptr : found->second;
    }

    void Retire(uint64_t type) { _pools.erase(type); }

private:
    std::map<uint64_t, Stage2ComponentContract> _contracts;
    std::map<uint64_t, std::shared_ptr<Pool>> _pools;
};

struct QueryResult {
    uint32_t Matches = 0;
    uint32_t Batches = 0;
    int64_t Sum = 0;
};

QueryResult QueryIntersection(const Pool& position, const Pool& velocity) {
    const auto& p = position.Code->Api;
    const auto& v = velocity.Code->Api;
    Require(p.Contract.TypeId == PositionType &&
                p.Contract.ElementSize == sizeof(Stage2PositionV1) &&
                v.Contract.TypeId == VelocityType &&
                v.Contract.ElementSize == sizeof(Stage2VelocityV1),
            "query contracts do not match the requested POD views");
    const auto pRevision = p.Revision(position.Instance);
    const auto vRevision = v.Revision(velocity.Instance);
    const auto count = p.Count(position.Instance);
    QueryResult result;
    for (uint32_t offset = 0; offset < count;) {
        std::array<uint32_t, STAGE2_BATCH_LIMIT + 1> entities{};
        std::array<Stage2PositionV1, STAGE2_BATCH_LIMIT> positions{};
        std::array<Stage2VelocityV1, STAGE2_BATCH_LIMIT> velocities{};
        std::array<uint8_t, STAGE2_BATCH_LIMIT + 1> present{};
        entities.back() = 0xdeadbeefu;
        present.back() = 0x7fu;
        uint32_t written = 0;
        Require(p.Enumerate(position.Instance, offset, STAGE2_BATCH_LIMIT,
                            entities.data(), positions.data(), sizeof(positions[0]),
                            &written) != 0 && written > 0 &&
                    written <= STAGE2_BATCH_LIMIT && entities.back() == 0xdeadbeefu,
                "bounded position enumeration failed");
        Require(v.ReadBatch(velocity.Instance, entities.data(), written,
                            present.data(), velocities.data(), sizeof(velocities[0])) != 0 &&
                    present.back() == 0x7fu,
                "bounded cross-owner read failed");
        for (uint32_t index = 0; index < written; ++index) {
            if (present[index]) {
                ++result.Matches;
                result.Sum += positions[index].X + positions[index].Y + velocities[index].X;
            }
        }
        ++result.Batches;
        offset += written;
    }
    Require(p.Revision(position.Instance) == pRevision &&
                v.Revision(velocity.Instance) == vRevision,
            "component structure changed during a cursor query");
    return result;
}

void Run(const char* positionPath, const char* velocityPath, const char* incompatiblePath) {
    Registry registry;
    auto positionCode = std::make_shared<Library>(positionPath);
    auto velocityCode = std::make_shared<Library>(velocityPath);
    Require(registry.Register(positionCode) && registry.Register(velocityCode),
            "two component owners could not register across DSOs");
    Require(!registry.Register(positionCode), "duplicate active owner was accepted");
    auto position = registry.Acquire(PositionType);
    auto velocity = registry.Acquire(VelocityType);
    Require(position && velocity, "registered component owner missing");

    uint64_t expectedPositionSum = 0;
    uint64_t expectedVelocitySum = 0;
    QueryResult expected;
    for (uint32_t entity = 1; entity <= 128; ++entity) {
        if (entity % 2 == 0) {
            const Stage2PositionV1 value{static_cast<int32_t>(entity),
                                          static_cast<int32_t>(entity * 2)};
            Require(position->Code->Api.Insert(position->Instance, entity,
                                               &value, sizeof(value)) != 0,
                    "position insert failed");
            expectedPositionSum += value.X + value.Y;
        }
        if (entity % 3 != 0) {
            const Stage2VelocityV1 value{static_cast<int32_t>(entity + 5)};
            Require(velocity->Code->Api.Insert(velocity->Instance, entity,
                                               &value, sizeof(value)) != 0,
                    "velocity insert failed");
            expectedVelocitySum += value.X;
        }
        if (entity % 2 == 0 && entity % 3 != 0) {
            ++expected.Matches;
            expected.Sum += entity + entity * 2 + entity + 5;
        }
    }
    Require(position->Code->Api.Count(position->Instance) == 64 &&
                velocity->Code->Api.Count(velocity->Instance) == 86,
            "EnTT typed pool membership differs from reference");
    Require(position->Code->Api.TypedSum(position->Instance) == expectedPositionSum &&
                velocity->Code->Api.TypedSum(velocity->Instance) == expectedVelocitySum,
            "owner-local EnTT typed iteration differs from reference");
    const Stage2PositionV1 duplicate{1, 2};
    Require(position->Code->Api.Insert(position->Instance, 2, &duplicate,
                                       sizeof(duplicate)) == 0,
            "duplicate structural insert was accepted");
    Require(position->Code->Api.Insert(position->Instance, 0, &duplicate,
                                       sizeof(duplicate)) == 0 &&
                position->Code->Api.Insert(position->Instance, 0xfffffu, &duplicate,
                                           sizeof(duplicate)) == 0,
            "reserved EnTT entity identity was accepted");
    std::array<uint32_t, STAGE2_BATCH_LIMIT + 1> invalidEntities{};
    std::array<Stage2PositionV1, STAGE2_BATCH_LIMIT + 1> invalidData{};
    uint32_t written = 91;
    Require(position->Code->Api.Enumerate(position->Instance, 0,
                                          STAGE2_BATCH_LIMIT + 1,
                                          invalidEntities.data(), invalidData.data(),
                                          sizeof(invalidData[0]), &written) == 0 &&
                written == 91,
            "component owner accepted an oversized batch");
    const auto actual = QueryIntersection(*position, *velocity);
    Require(actual.Matches == expected.Matches && actual.Sum == expected.Sum &&
                actual.Batches == 4,
            "cross-owner batch intersection differs from scalar reference");

    auto incompatible = std::make_shared<Library>(incompatiblePath);
    Require(incompatible->Api.Contract.TypeId == PositionType &&
                incompatible->Api.Contract.LayoutHash !=
                    positionCode->Api.Contract.LayoutHash &&
                incompatible->Api.Contract.ElementSize !=
                    positionCode->Api.Contract.ElementSize,
            "incompatible candidate did not change the component layout");
    Require(!registry.Register(incompatible),
            "same-type incompatible component layout was accepted");

    std::weak_ptr<Library> oldCode = positionCode;
    positionCode.reset();
    registry.Retire(PositionType);
    Require(!registry.Acquire(PositionType) && !oldCode.expired(),
            "retirement discarded a live old-DSO lease");
    Require(position->Code->Api.TypedSum(position->Instance) == expectedPositionSum,
            "old DSO stopped working before the last pool lease retired");
    Require(!registry.Register(incompatible),
            "retired type accepted an incompatible layout without migration");
    position.reset();
    Require(oldCode.expired(), "old DSO was retained after its last pool lease");

    velocity.reset();
    registry.Retire(VelocityType);
    velocityCode.reset();
    incompatible.reset();
    std::printf("stage2_entt_boundary: owners=2 typed=ok batch=%u matches=%u sum=%lld layout=reject retire=ok\n",
                actual.Batches, actual.Matches, static_cast<long long>(actual.Sum));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: stage2_entt_boundary_test position.dylib velocity.dylib incompatible.dylib\n");
        return 2;
    }
    try {
        Run(argv[1], argv[2], argv[3]);
        return 0;
    } catch (const std::exception& exception) {
        std::fprintf(stderr, "stage2_entt_boundary: %s\n", exception.what());
        return 1;
    }
}
