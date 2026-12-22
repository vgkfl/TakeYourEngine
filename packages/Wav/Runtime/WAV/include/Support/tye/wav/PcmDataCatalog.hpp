#pragma once
#include <WAV/include/Data/tye/wav/PcmData.hpp>
#include <ResourceManager/include/Interface/tye/resource/ResourceModuleApi.hpp>

namespace tye::wav {
bool Validate(const Pcm&, ResourceModuleError*) noexcept;
class PcmResourceData final : public IResourceData {
public:
    TypeId Type() const noexcept override;
    ResourceSchemaView Schema() const noexcept override;
    std::size_t Size() const noexcept override;
    std::size_t Alignment() const noexcept override;
    std::uint32_t Serialize(const void*, ResourceWriter&, ResourceModuleError*) const noexcept override;
    std::uint32_t Deserialize(ResourceReader&, ResourceObjectStorage, ResourceModuleError*) const noexcept override;
    std::uint32_t CopyConstruct(const void*, ResourceObjectStorage, ResourceModuleError*) const noexcept override;
    std::uint32_t MoveConstruct(void*, ResourceObjectStorage, ResourceModuleError*) const noexcept override;
    void Destroy(void*) const noexcept override;
};
} // namespace tye::wav
