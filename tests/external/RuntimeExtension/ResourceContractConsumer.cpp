#include <cstdint>
#include <type_traits>

#include <ResourceManager/include/Support/tye/resource/ResourceClient.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceTypes.hpp>

namespace {

struct ConsumerResource final {
    static constexpr const char* TyeStableTypeName =
        "test.external.resource_contract";
};

static_assert(std::is_same_v<tye::Revision, std::uint64_t>);
static_assert(tye::HasStableTypeId<ConsumerResource>);
static_assert(tye::abi::ToResourceIdentity(
                  tye::Handle<ConsumerResource>{7, 3}) ==
              tye::abi::ResourceIdentity{7, 3});

}  // namespace

int main() {
    tye::abi::ResourceHostApi api{};
    tye::Handle<ConsumerResource> handle;
    std::uint64_t revision = 1;
    tye::abi::ResourceBindingView binding{};
    if (tye::abi::AllocateResource(api, handle) != 0 || handle.IsValid()) {
        return 1;
    }
    if (tye::abi::GetResourceRevision(api, handle, revision) != 0 ||
        revision != 0) {
        return 2;
    }
    if (tye::abi::ReadResourceBinding(api, handle, binding) != 0 ||
        binding.Present != 0) {
        return 3;
    }
    return 0;
}
