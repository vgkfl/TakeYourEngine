#include "LocalResourceCodecs.hpp"
#include "FakeImportAuthor.generated.hpp"
#include "tests/fixtures/resource_plugins/FakeFBX/core/FakeAnimationResourceData.hpp"

namespace tye::test {
std::span<const ResourceManager::LocalCodecSelection> LocalResourceCodecs() {
    using namespace generated_resource_data::tye_fake_primary_data;
    static const std::array codecs{
        ResourceManager::LocalCodecSelection::For<fake_data::Mesh>(
            std::make_shared<tye__fake_data__Mesh_ResourceData>()),
        ResourceManager::LocalCodecSelection::For<fake_data::Animation>(
            std::make_shared<fake_data::AnimationResourceData>())};
    return codecs;
}

Result<void> RegisterLocalResourceCodecs(ResourceManager& resources) {
    const auto codecs = LocalResourceCodecs();
    auto mesh = resources.RegisterLocalCodec<fake_data::Mesh>(codecs[0].Data);
    if (!mesh) return mesh;
    return resources.RegisterLocalCodec<fake_data::Animation>(codecs[1].Data);
}
}
