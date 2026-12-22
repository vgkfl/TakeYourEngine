#ifndef TYE_STAGE2_FBX_CLIP_READER_TEST_ADAPTER_HPP
#define TYE_STAGE2_FBX_CLIP_READER_TEST_ADAPTER_HPP

#include <Animation/include/Interface/tye/animation/AnimationTypes.hpp>
#include <FBX/include/Data/tye/fbx/FbxData.hpp>

#include <vector>

namespace tye::animation_test {

struct FbxClipReader final {
    animation::ClipInfo Info;
    std::vector<animation::Track> Tracks;
    std::vector<animation::Sample> Samples;

    explicit FbxClipReader(const fbx_data::Clip& clip)
        : Info{clip.DurationSeconds, clip.BoneCount,
               clip.RootMotionBoneIndex,
               {clip.CycleDelta.X, clip.CycleDelta.Y, clip.CycleDelta.Z}} {
        for (const auto& track : clip.Tracks) {
            Tracks.push_back({track.BoneIndex,
                              static_cast<std::uint32_t>(Samples.size()),
                              static_cast<std::uint32_t>(track.Samples.size())});
            for (const auto& sample : track.Samples) {
                Samples.push_back({sample.TimeSeconds,
                    {sample.Translation.X, sample.Translation.Y, sample.Translation.Z},
                    {sample.Rotation.X, sample.Rotation.Y,
                     sample.Rotation.Z, sample.Rotation.W},
                    {sample.Scale.X, sample.Scale.Y, sample.Scale.Z}});
            }
        }
    }

    animation::ClipReader Reader() noexcept {
        return {Info, Tracks.size(), Samples.size(), this,
            [](void* context, std::uint64_t index,
               animation::Track* output) noexcept -> bool {
                auto& self = *static_cast<FbxClipReader*>(context);
                if (!output || index >= self.Tracks.size()) return false;
                *output = self.Tracks[static_cast<std::size_t>(index)];
                return true;
            },
            [](void* context, std::uint64_t index,
               animation::Sample* output) noexcept -> bool {
                auto& self = *static_cast<FbxClipReader*>(context);
                if (!output || index >= self.Samples.size()) return false;
                *output = self.Samples[static_cast<std::size_t>(index)];
                return true;
            }};
    }
};

}  // namespace tye::animation_test

#endif
