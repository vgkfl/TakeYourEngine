#include "packages/Fbx/Runtime/FbxViews/base/ClipViewCodec.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <span>
#include <stdexcept>
#include <thread>

namespace {
void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Writer final : tye::ResourceWriter {
    std::vector<std::uint8_t> Bytes;
    bool Fail = false;
    bool WriteBytes(const void* input, std::size_t count) noexcept override {
        if (Fail) return false;
        try {
            const auto* first = static_cast<const std::uint8_t*>(input);
            if (count) Bytes.insert(Bytes.end(), first, first + count);
            return true;
        } catch (...) { return false; }
    }
};
struct Reader final : tye::ResourceReader {
    std::span<const std::uint8_t> Bytes;
    std::size_t At = 0;
    explicit Reader(std::span<const std::uint8_t> bytes) : Bytes(bytes) {}
    bool ReadBytes(void* output, std::size_t count) noexcept override {
        if (count > Remaining()) return false;
        if (count) std::memcpy(output, Bytes.data() + At, count);
        At += count;
        return true;
    }
    std::size_t Remaining() const noexcept override { return Bytes.size() - At; }
    std::uint32_t SourceSchemaVersion() const noexcept override { return 1; }
};

using Payload = tye::fbx_clip_view::Payload;
struct Storage final {
    alignas(Payload) std::array<std::byte, sizeof(Payload)> Bytes{};
    bool Live = false;
    ~Storage() { Reset(); }
    tye::ResourceObjectStorage View() { return {Bytes.data(), Bytes.size(), alignof(Payload)}; }
    Payload* Object() { return reinterpret_cast<Payload*>(Bytes.data()); }
    void Reset() {
        if (Live) std::destroy_at(Object());
        Live = false;
    }
};

void Run() {
    tye::fbx_data::Clip clip;
    clip.Label = "动作_Clip";
    clip.DurationSeconds = 1.25f;
    clip.SampleRate = 2;
    clip.BoneCount = 3;
    clip.RootMotionBoneIndex = 2;
    clip.RootMotionBoneName = "根";
    clip.SourceUnitMeters = 0.01f;
    clip.ImportScale = 0.02f;
    clip.AxisRight = "-X"; clip.AxisUp = "+Y"; clip.AxisFront = "-Z";
    clip.CycleDelta = {3, 4, 5};
    // Keep sparse, non-sorted track order and all portable metadata verbatim.
    for (std::uint32_t bone : {2u, 0u}) {
        tye::fbx_data::Track track;
        track.BoneIndex = bone;
        for (float time : {0.f, 0.75f, 1.25f})
            track.Samples.push_back({time, {float(bone) + time, -0.f, -time},
                                     {0, 0.5f, 0, 1}, {1, 2, 3}});
        clip.Tracks.push_back(std::move(track));
    }
    tye::ResourceModuleError error{};
    Writer encoded;
    Check(tye::fbx_data::ClipResourceData{}.Serialize(&clip, encoded, &error) != 0,
          "Encode portable Clip fixture");
    tye::fbx_clip_view::ClipViewData codec;
    Storage original, clone, moved, rejected;
    Reader reader(encoded.Bytes);
    original.Live = codec.Deserialize(reader, original.View(), &error) != 0;
    Check(original.Live && reader.Remaining() == 0, "Decode Clip View fixture");
    const auto* backing = original.Object()->View.get();
    Check(backing && backing->Samples.size() == 6 &&
          std::all_of(backing->Metadata.Tracks.begin(), backing->Metadata.Tracks.end(),
              [](const auto& track) { return track.Samples.empty() && track.Samples.capacity() == 0; }),
          "Clip View retained a second resident sample allocation");
    clone.Live = codec.CopyConstruct(original.Object(), clone.View(), &error) != 0;
    Check(clone.Live && clone.Object()->View.get() == backing,
          "Clone copied the immutable Clip View backing");
    moved.Live = codec.MoveConstruct(clone.Object(), moved.View(), &error) != 0;
    Check(moved.Live && moved.Object()->View.get() == backing && !clone.Object()->View,
          "Move did not transfer shared backing ownership");
    Writer reencoded;
    Check(codec.Serialize(moved.Object(), reencoded, &error) != 0 && reencoded.Bytes == encoded.Bytes,
          "Shared-backing roundtrip changed portable metadata, order or samples");
    Writer failed;
    failed.Fail = true;
    Check(!codec.Serialize(original.Object(), failed, &error), "Writer failure was ignored");
    Writer retry;
    Check(codec.Serialize(original.Object(), retry, &error) != 0 && retry.Bytes == encoded.Bytes,
          "Rejected encoding damaged resident samples");

    std::atomic<bool> parallelOk{true};
    std::array<std::thread, 4> readers;
    for (auto& thread : readers) thread = std::thread([&] {
        for (int iteration = 0; iteration < 16; ++iteration) {
            Storage copy;
            tye::ResourceModuleError localError{};
            copy.Live = codec.CopyConstruct(original.Object(), copy.View(), &localError) != 0;
            Writer output;
            if (!copy.Live || copy.Object()->View.get() != backing ||
                !codec.Serialize(copy.Object(), output, &localError) || output.Bytes != encoded.Bytes)
                parallelOk.store(false, std::memory_order_relaxed);
        }
    });
    for (auto& thread : readers) thread.join();
    Check(parallelOk.load(), "Concurrent clones or encoders mutated shared samples");

    auto truncated = encoded.Bytes;
    truncated.pop_back();
    Reader invalid(truncated);
    rejected.Live = codec.Deserialize(invalid, rejected.View(), &error) != 0;
    Check(!rejected.Live && original.Object()->View.get() == backing,
          "Malformed replacement changed the previous backing");
    const auto contract = tye::fbx_clip_view::ClipViewContract();
    TyeResourceViewExportV1 view{};
    view.StructSize = sizeof(view);
    Check(contract.Export(nullptr, original.Object(), &view, &error) != 0 &&
          view.Arrays[2].Data == backing->Samples.data(),
          "Export did not borrow the one shared sample array");
    original.Reset(); clone.Reset(); moved.Reset();
    const auto& info = *static_cast<const TyeFbxClipInfoV1*>(view.Arrays[0].Data);
    const auto* tracks = static_cast<const TyeFbxClipTrackV1*>(view.Arrays[1].Data);
    const auto* samples = static_cast<const TyeFbxClipSampleV1*>(view.Arrays[2].Data);
    Check(info.BoneCount == 3 && info.AxisRight == -1 && info.AxisFront == -3 &&
          tracks[0].BoneIndex == 2 && tracks[1].FirstSample == 3 &&
          samples[0].Translation[0] == 2 && samples[5].TimeSeconds == 1.25f &&
          view.Arrays[2].ExtentBytes == 6 * sizeof(TyeFbxClipSampleV1),
          "Guard did not preserve arrays after all payloads retired");
    contract.ReleaseGuard(nullptr, view.Guard);
}
}

int main() {
    Run();
    std::puts("clip_view_codec: single_resident_samples shared_clone guarded_retirement portable_roundtrip=ok");
}
