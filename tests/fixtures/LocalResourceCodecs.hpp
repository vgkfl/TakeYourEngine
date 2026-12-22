#ifndef TYE_TEST_LOCAL_RESOURCE_CODECS_HPP
#define TYE_TEST_LOCAL_RESOURCE_CODECS_HPP
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>

namespace tye::test {
std::span<const ResourceManager::LocalCodecSelection> LocalResourceCodecs();
Result<void> RegisterLocalResourceCodecs(ResourceManager& resources);
}
#endif
