#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>

#include <bit>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

namespace {
using namespace tye;
std::uint32_t U32(const std::uint8_t* p) noexcept {
    return p[0] | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}
std::uint16_t U16(const std::uint8_t* p) noexcept { return p[0] | (std::uint16_t(p[1]) << 8); }
std::uint32_t Import(const TyeResourceImportRequestV1& request, const TyeResourceImportSinkV1& sink,
                      TyeResourceError* error) {
    const auto fail = [&](const char* reason) {
        SetResourceModuleError(error, "wav.source_invalid", reason);
        return 0u;
    };
    if (request.StructSize < sizeof(request) || request.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        sink.StructSize < sizeof(sink) || sink.InterfaceVersion != TYE_RESOURCE_IMPORTER_VERSION ||
        !request.SourceContents.Data || request.SourceContents.Size < 12 ||
        request.SourceContents.Size > 32ull * 1024 * 1024)
        return fail("WAV import request or source extent is invalid.");
    auto settings=resource_author::ImportSettings(request,"tye.wav",{"gain"});if(!settings){SetResourceModuleError(error,settings.GetError().Code(),settings.GetError().Message());return 0;}
    auto gain=resource_author::ImportNumber(settings.Value(),"gain",1,0,4);if(!gain){SetResourceModuleError(error,gain.GetError().Code(),gain.GetError().Message());return 0;}
    if (resource_author::Cancelled(request)) {
        SetResourceModuleError(error, "resource.import_cancelled", "WAV import was cancelled."); return 0;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(request.SourceContents.Data);
    const auto size = static_cast<std::size_t>(request.SourceContents.Size);
    if (std::memcmp(bytes, "RIFF", 4) || std::memcmp(bytes + 8, "WAVE", 4) || std::uint64_t(U32(bytes + 4)) + 8 != size)
        return fail("Only complete little-endian RIFF/WAVE sources are supported.");
    std::span<const std::uint8_t> format, data;
    bool sawFormat = false, sawData = false;
    for (std::size_t offset = 12; offset < size;) {
        if (size - offset < 8) return fail("WAV chunk header is truncated.");
        const auto length = U32(bytes + offset + 4);
        if (length > size - offset - 8) return fail("WAV chunk extends beyond its RIFF extent.");
        const std::span payload(bytes + offset + 8, length);
        if (!std::memcmp(bytes + offset, "fmt ", 4)) {
            if (sawFormat) return fail("Duplicate WAV format chunk.");
            sawFormat = true;
            format = payload;
        } else if (!std::memcmp(bytes + offset, "data", 4)) {
            if (sawData) return fail("Duplicate WAV data chunk.");
            sawData = true;
            data = payload;
        }
        const auto padded = std::uint64_t(length) + (length & 1u);
        if (padded > size - offset - 8) return fail("WAV chunk padding is missing.");
        offset += 8 + static_cast<std::size_t>(padded);
    }
    if (format.size() < 16 || data.empty()) return fail("WAV format/data chunk is missing.");
    const auto tag = U16(format.data()), channels = U16(format.data() + 2);
    const auto rate = U32(format.data() + 4), byteRate = U32(format.data() + 8);
    const auto alignment = U16(format.data() + 12), bits = U16(format.data() + 14);
    if ((channels != 1 && channels != 2) || rate < 8000 || rate > 192000 ||
        !((tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32)) ||
        alignment != channels * (bits / 8) || byteRate != rate * alignment || data.size() % alignment)
        return fail("Unsupported WAV encoding or inconsistent channel/sample alignment.");
    const auto frames = data.size() / alignment;
    if (!frames || frames > wav::MaxPcmFrames) return fail("WAV decoded frame capacity exceeded.");
    wav::Pcm pcm{rate, channels, static_cast<std::uint32_t>(frames), {}};
    pcm.Samples.resize(frames * channels);
    for (std::size_t i = 0; i < pcm.Samples.size(); ++i) {
        if (i % 16384 == 0 && resource_author::Cancelled(request)) {
            SetResourceModuleError(error, "resource.import_cancelled", "WAV import was cancelled."); return 0;
        }
        const auto* p = data.data() + i * (bits / 8);
        float value;
        if (tag == 3) value = std::bit_cast<float>(U32(p));
        else if (bits == 8) value = (int(p[0]) - 128) / 128.f;
        else if (bits == 16) value = std::bit_cast<std::int16_t>(U16(p)) / 32768.f;
        else if (bits == 24) {
            auto raw = std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16);
            if (raw & 0x800000) raw |= 0xff000000;
            value = std::bit_cast<std::int32_t>(raw) / 8388608.f;
        } else value = static_cast<float>(std::bit_cast<std::int32_t>(U32(p)) / 2147483648.0);
        if (!std::isfinite(value) || std::abs(value) > 1) return fail("WAV contains a non-finite or out-of-range sample.");
        pcm.Samples[i] = std::clamp(static_cast<float>(value*gain.Value()),-1.f,1.f);
    }
    if (resource_author::Cancelled(request)) {
        SetResourceModuleError(error, "resource.import_cancelled", "WAV import was cancelled before publication."); return 0;
    }
    return resource_author::AddEncoded(sink, "PCM", wav::PcmResourceData{}, &pcm, error);
}
} // namespace

TYE_RESOURCE_EXPORT std::uint32_t TYE_RESOURCE_CALL TYE_GetResourceImporterV1(
    TyeResourceImporterV1* output, TyeResourceError* error) noexcept {
    if (!output || output->StructSize < sizeof(*output)) {
        tye::SetResourceModuleError(error, "wav.host_invalid", "Importer output table is incomplete."); return 0;
    }
    static const TyeResourceString extensions[]{{".wav", 4}};
    *output = {sizeof(*output), TYE_RESOURCE_IMPORTER_VERSION, TYE_RESOURCE_IMPORTER_HASH,
        nullptr, {"tye.wav", 7}, {"tye-wav-import-1", 16}, {"1.0.0", 5}, extensions, 1, 0,
        [](void*, const TyeResourceImportRequestV1* request, const TyeResourceImportSinkV1* sink,
           TyeResourceError* diagnostic) -> std::uint32_t {
            if (!request || !sink) {
                tye::SetResourceModuleError(diagnostic, "wav.request_invalid", "WAV request or sink is null."); return 0;
            }
            try { return Import(*request, *sink, diagnostic); }
            catch (...) { tye::SetResourceModuleError(diagnostic, "wav.import_failed", "WAV import allocation failed."); return 0; }
        }, [](void*) {}};
    return 1;
}
