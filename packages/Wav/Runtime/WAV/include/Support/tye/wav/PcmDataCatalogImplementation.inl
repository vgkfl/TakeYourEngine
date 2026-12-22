#pragma once
#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceCatalogAuthor.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <utility>

namespace tye::wav {
namespace {
constexpr auto Contract = "tye.audio.pcm.v1|rate:u32|channels:u32|frames:u32|samples:ieee754-f32-le-interleaved";
bool Storage(ResourceObjectStorage s) noexcept {
    return s.Data && s.Size >= sizeof(Pcm) && s.Alignment >= alignof(Pcm) &&
        reinterpret_cast<std::uintptr_t>(s.Data) % alignof(Pcm) == 0;
}
bool Write(ResourceWriter& writer, std::uint32_t value) noexcept {
    const std::array<std::uint8_t, 4> bytes{static_cast<std::uint8_t>(value),
        static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value >> 16),
        static_cast<std::uint8_t>(value >> 24)};
    return writer.WriteBytes(bytes.data(), bytes.size());
}
bool Read(ResourceReader& reader, std::uint32_t& value) noexcept {
    std::array<std::uint8_t, 4> b{};
    if (!reader.ReadBytes(b.data(), b.size())) return false;
    value = b[0] | (std::uint32_t(b[1]) << 8) | (std::uint32_t(b[2]) << 16) | (std::uint32_t(b[3]) << 24);
    return true;
}
} // namespace

bool Validate(const Pcm& pcm, ResourceModuleError* error) noexcept {
    bool valid = pcm.Rate >= 8000 && pcm.Rate <= 192000 && (pcm.Channels == 1 || pcm.Channels == 2) &&
        pcm.Frames > 0 && pcm.Frames <= MaxPcmFrames && pcm.Samples.size() == std::uint64_t(pcm.Frames) * pcm.Channels;
    if (valid) for (float sample : pcm.Samples)
        if (!std::isfinite(sample) || std::abs(sample) > 1) { valid = false; break; }
    if (!valid) SetResourceModuleError(error, "wav.pcm_invalid", "PCM rate, channel count, extent or sample is invalid.");
    return valid;
}
TypeId PcmResourceData::Type() const noexcept { return MakeTypeId(Pcm::TyeStableTypeName); }
ResourceSchemaView PcmResourceData::Schema() const noexcept {
    static const std::array<ResourceFieldSchema, 4> fields{{
        {{"Rate", 4}, MakeTypeId("uint32")}, {{"Channels", 8}, MakeTypeId("uint32")},
        {{"Frames", 6}, MakeTypeId("uint32")}, {{"Samples", 7}, MakeTypeId("float32_interleaved")}}};
    return {{Pcm::TyeStableTypeName, sizeof("tye.audio.pcm") - 1}, 1, MakeTypeId(Contract),
        fields.data(), static_cast<std::uint32_t>(fields.size()),
        {1, MakeTypeId(Contract), 0, ResourceSerializationPortability::Portable}};
}
std::size_t PcmResourceData::Size() const noexcept { return sizeof(Pcm); }
std::size_t PcmResourceData::Alignment() const noexcept { return alignof(Pcm); }
std::uint32_t PcmResourceData::Serialize(const void* object, ResourceWriter& writer, ResourceModuleError* error) const noexcept {
    if (!object || !Validate(*static_cast<const Pcm*>(object), error)) return 0;
    const auto& pcm = *static_cast<const Pcm*>(object);
    bool ok = Write(writer, pcm.Rate) && Write(writer, pcm.Channels) && Write(writer, pcm.Frames);
    for (float sample : pcm.Samples) {
        if (!ok) break;
        ok = Write(writer, std::bit_cast<std::uint32_t>(sample));
    }
    if (!ok) SetResourceModuleError(error, "wav.serialize_failed", "PCM encoding failed.");
    return ok ? 1 : 0;
}
std::uint32_t PcmResourceData::Deserialize(ResourceReader& reader, ResourceObjectStorage storage,
                                         ResourceModuleError* error) const noexcept {
    if (!Storage(storage) || reader.SourceSchemaVersion() != 1) {
        SetResourceModuleError(error, "wav.schema_invalid", "PCM storage or schema is incompatible.");
        return 0;
    }
    Pcm candidate;
    if (!Read(reader, candidate.Rate) || !Read(reader, candidate.Channels) || !Read(reader, candidate.Frames) ||
        candidate.Rate < 8000 || candidate.Rate > 192000 || (candidate.Channels != 1 && candidate.Channels != 2) ||
        !candidate.Frames || candidate.Frames > MaxPcmFrames ||
        reader.Remaining() != std::uint64_t(candidate.Frames) * candidate.Channels * sizeof(float)) {
        SetResourceModuleError(error, "wav.extent_invalid", "Encoded PCM extent is invalid.");
        return 0;
    }
    try {
        candidate.Samples.resize(std::size_t(candidate.Frames) * candidate.Channels);
        for (float& sample : candidate.Samples) {
            std::uint32_t bits = 0;
            if (!Read(reader, bits)) {
                SetResourceModuleError(error, "wav.decode_failed", "PCM sample data is truncated.");
                return 0;
            }
            sample = std::bit_cast<float>(bits);
        }
        if (!Validate(candidate, error)) return 0;
        std::construct_at(static_cast<Pcm*>(storage.Data), std::move(candidate));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "wav.decode_failed", "PCM allocation failed.");
        return 0;
    }
}
std::uint32_t PcmResourceData::CopyConstruct(const void* object, ResourceObjectStorage storage,
                                           ResourceModuleError* error) const noexcept {
    if (!object || !Storage(storage) || !Validate(*static_cast<const Pcm*>(object), error)) return 0;
    try { std::construct_at(static_cast<Pcm*>(storage.Data), *static_cast<const Pcm*>(object)); return 1; }
    catch (...) { SetResourceModuleError(error, "wav.copy_failed", "PCM copy failed."); return 0; }
}
std::uint32_t PcmResourceData::MoveConstruct(void* object, ResourceObjectStorage storage,
                                           ResourceModuleError* error) const noexcept {
    if (!object || !Storage(storage)) {
        SetResourceModuleError(error, "wav.storage_invalid", "PCM move storage is invalid."); return 0;
    }
    std::construct_at(static_cast<Pcm*>(storage.Data), std::move(*static_cast<Pcm*>(object)));
    return 1;
}
void PcmResourceData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Pcm*>(object));
}
} // namespace tye::wav
