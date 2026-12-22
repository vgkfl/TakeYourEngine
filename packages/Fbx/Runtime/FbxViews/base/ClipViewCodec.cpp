#include "ClipViewCodec.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::fbx_clip_view {
namespace {

static_assert(sizeof(TyeFbxClipInfoV1) == 48 && alignof(TyeFbxClipInfoV1) == 4);
static_assert(sizeof(TyeFbxClipTrackV1) == 12 && alignof(TyeFbxClipTrackV1) == 4);
static_assert(sizeof(TyeFbxClipSampleV1) == 44 && alignof(TyeFbxClipSampleV1) == 4);
static_assert(std::is_standard_layout_v<TyeFbxClipInfoV1> &&
              std::is_trivially_copyable_v<TyeFbxClipInfoV1>);
static_assert(std::is_standard_layout_v<TyeFbxClipTrackV1> &&
              std::is_trivially_copyable_v<TyeFbxClipTrackV1>);
static_assert(std::is_standard_layout_v<TyeFbxClipSampleV1> &&
              std::is_trivially_copyable_v<TyeFbxClipSampleV1>);

bool StorageValid(ResourceObjectStorage storage) noexcept {
    return storage.Data && storage.Size >= sizeof(Payload) &&
           storage.Alignment >= alignof(Payload) &&
           reinterpret_cast<std::uintptr_t>(storage.Data) % alignof(Payload) == 0;
}

int Axis(const std::string& value) noexcept {
    if (value == "+X") return 1;
    if (value == "-X") return -1;
    if (value == "+Y") return 2;
    if (value == "-Y") return -2;
    if (value == "+Z") return 3;
    if (value == "-Z") return -3;
    return 0;
}

std::shared_ptr<const ViewStorage> MakeView(fbx_data::Clip&& clip) {
    const int right = Axis(clip.AxisRight);
    const int up = Axis(clip.AxisUp);
    const int front = Axis(clip.AxisFront);
    if (!right || !up || !front ||
        std::abs(right) == std::abs(up) ||
        std::abs(right) == std::abs(front) ||
        std::abs(up) == std::abs(front))
        throw std::invalid_argument("Clip has an unsupported axis basis");

    std::uint64_t total = 0;
    for (const auto& track : clip.Tracks) {
        if (track.Samples.size() > UINT32_MAX - total)
            throw std::length_error("Clip view has too many samples");
        total += track.Samples.size();
    }

    auto view = std::make_shared<ViewStorage>();
    view->Info = {
        clip.DurationSeconds, clip.SampleRate, clip.BoneCount,
        clip.RootMotionBoneIndex, clip.SourceUnitMeters, clip.ImportScale,
        clip.CycleDelta.X, clip.CycleDelta.Y, clip.CycleDelta.Z,
        right, up, front,
    };
    view->Tracks.reserve(clip.Tracks.size());
    view->Samples.reserve(static_cast<std::size_t>(total));
    for (const auto& track : clip.Tracks) {
        view->Tracks.push_back({
            track.BoneIndex,
            static_cast<std::uint32_t>(view->Samples.size()),
            static_cast<std::uint32_t>(track.Samples.size()),
        });
        for (const auto& sample : track.Samples) {
            view->Samples.push_back({
                sample.TimeSeconds,
                {sample.Translation.X, sample.Translation.Y, sample.Translation.Z},
                {sample.Rotation.X, sample.Rotation.Y, sample.Rotation.Z, sample.Rotation.W},
                {sample.Scale.X, sample.Scale.Y, sample.Scale.Z},
            });
        }
    }
    for (auto& track : clip.Tracks)
        std::vector<fbx_data::Sample>().swap(track.Samples);
    view->Metadata = std::move(clip);
    return view;
}

using ViewGuard = std::shared_ptr<const ViewStorage>;

}  // namespace

TypeId ClipViewData::Type() const noexcept { return _encoding.Type(); }
ResourceSchemaView ClipViewData::Schema() const noexcept { return _encoding.Schema(); }
std::size_t ClipViewData::Size() const noexcept { return sizeof(Payload); }
std::size_t ClipViewData::Alignment() const noexcept { return alignof(Payload); }

std::uint32_t ClipViewData::Serialize(const void* object, ResourceWriter& writer,
                                      ResourceModuleError* error) const noexcept {
    if (!object) return 0;
    const auto& payload = *static_cast<const Payload*>(object);
    if (!payload.View) return 0;
    try {
        // Reconstruct only for portable encoding; steady-state payloads and
        // clones keep no second set of samples. The catalog owns the wire schema.
        auto clip = payload.View->Metadata;
        for (std::size_t index = 0; index < clip.Tracks.size(); ++index) {
            const auto& range = payload.View->Tracks[index];
            auto& samples = clip.Tracks[index].Samples;
            samples.reserve(range.SampleCount);
            for (std::uint32_t offset = 0; offset < range.SampleCount; ++offset) {
                const auto& sample = payload.View->Samples[range.FirstSample + offset];
                samples.push_back({sample.TimeSeconds,
                    {sample.Translation[0], sample.Translation[1], sample.Translation[2]},
                    {sample.Rotation[0], sample.Rotation[1], sample.Rotation[2], sample.Rotation[3]},
                    {sample.Scale[0], sample.Scale[1], sample.Scale[2]}});
            }
        }
        return _encoding.Serialize(&clip, writer, error);
    } catch (...) {
        SetResourceModuleError(error, "fbx.clip_view_encode_failed",
                               "Clip View portable encoding could not allocate its temporary samples.");
        return 0;
    }
}

std::uint32_t ClipViewData::Deserialize(ResourceReader& reader,
                                        ResourceObjectStorage storage,
                                        ResourceModuleError* error) const noexcept {
    if (!StorageValid(storage)) {
        SetResourceModuleError(error, "fbx.clip_view_storage_invalid",
                               "Clip view storage is invalid.");
        return 0;
    }
    alignas(fbx_data::Clip) std::byte rawClip[sizeof(fbx_data::Clip)];
    if (!_encoding.Deserialize(reader,
            {rawClip, sizeof(rawClip), alignof(fbx_data::Clip)}, error)) return 0;
    auto* clip = reinterpret_cast<fbx_data::Clip*>(rawClip);
    try {
        auto view = MakeView(std::move(*clip));
        std::construct_at(static_cast<Payload*>(storage.Data),
                          Payload{std::move(view)});
        std::destroy_at(clip);
        return 1;
    } catch (...) {
        std::destroy_at(clip);
        SetResourceModuleError(error, "fbx.clip_view_build_failed",
                               "Clip view could not be built from the decoded resource.");
        return 0;
    }
}

std::uint32_t ClipViewData::CopyConstruct(const void* object,
                                          ResourceObjectStorage storage,
                                          ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          *static_cast<const Payload*>(object));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.clip_view_copy_failed",
                               "Clip view payload copy failed.");
        return 0;
    }
}

std::uint32_t ClipViewData::MoveConstruct(void* object,
                                          ResourceObjectStorage storage,
                                          ResourceModuleError* error) const noexcept {
    if (!object || !StorageValid(storage)) return 0;
    try {
        std::construct_at(static_cast<Payload*>(storage.Data),
                          std::move(*static_cast<Payload*>(object)));
        return 1;
    } catch (...) {
        SetResourceModuleError(error, "fbx.clip_view_move_failed",
                               "Clip view payload move failed.");
        return 0;
    }
}

void ClipViewData::Destroy(void* object) const noexcept {
    if (object) std::destroy_at(static_cast<Payload*>(object));
}

TyeResourceViewContractV1 ClipViewContract() noexcept {
    TyeResourceViewContractV1 contract{};
    contract.StructSize = sizeof(contract);
    contract.ArrayCount = 3;
    contract.Key = {TYE_FBX_CLIP_VIEW_ID, TYE_FBX_CLIP_VIEW_LAYOUT_HASH,
                    TYE_FBX_CLIP_VIEW_VERSION, 0};
    contract.Arrays[0] = {TYE_FBX_CLIP_INFO_ARRAY_ID, TYE_FBX_CLIP_INFO_FORMAT,
                          sizeof(TyeFbxClipInfoV1), alignof(TyeFbxClipInfoV1)};
    contract.Arrays[1] = {TYE_FBX_CLIP_TRACK_ARRAY_ID, TYE_FBX_CLIP_TRACK_FORMAT,
                          sizeof(TyeFbxClipTrackV1), alignof(TyeFbxClipTrackV1)};
    contract.Arrays[2] = {TYE_FBX_CLIP_SAMPLE_ARRAY_ID, TYE_FBX_CLIP_SAMPLE_FORMAT,
                          sizeof(TyeFbxClipSampleV1), alignof(TyeFbxClipSampleV1)};
    contract.Export = [](void*, const void* object, TyeResourceViewExportV1* output,
                         TyeResourceError*) noexcept -> std::uint32_t {
        if (!object || !output || output->StructSize < sizeof(*output)) return 0;
        const auto& payload = *static_cast<const Payload*>(object);
        if (!payload.View || payload.View->Tracks.empty() ||
            payload.View->Samples.empty()) return 0;
        auto* guard = new (std::nothrow) ViewGuard(payload.View);
        if (!guard) return 0;
        const auto& view = **guard;
        *output = {};
        output->StructSize = sizeof(*output);
        output->ArrayCount = 3;
        output->Guard = guard;
        output->Arrays[0] = {{TYE_FBX_CLIP_INFO_ARRAY_ID, TYE_FBX_CLIP_INFO_FORMAT,
                              sizeof(TyeFbxClipInfoV1), alignof(TyeFbxClipInfoV1)},
                             &view.Info, sizeof(view.Info), 1, sizeof(view.Info)};
        output->Arrays[1] = {{TYE_FBX_CLIP_TRACK_ARRAY_ID, TYE_FBX_CLIP_TRACK_FORMAT,
                              sizeof(TyeFbxClipTrackV1), alignof(TyeFbxClipTrackV1)},
                             view.Tracks.data(),
                             view.Tracks.size() * sizeof(TyeFbxClipTrackV1),
                             view.Tracks.size(), sizeof(TyeFbxClipTrackV1)};
        output->Arrays[2] = {{TYE_FBX_CLIP_SAMPLE_ARRAY_ID, TYE_FBX_CLIP_SAMPLE_FORMAT,
                              sizeof(TyeFbxClipSampleV1), alignof(TyeFbxClipSampleV1)},
                             view.Samples.data(),
                             view.Samples.size() * sizeof(TyeFbxClipSampleV1),
                             view.Samples.size(), sizeof(TyeFbxClipSampleV1)};
        return 1;
    };
    contract.ReleaseGuard = [](void*, void* guard) noexcept {
        delete static_cast<ViewGuard*>(guard);
    };
    return contract;
}

}  // namespace tye::fbx_clip_view
