#include "../../fixtures/ExplicitResourceTestBudget.hpp"
#include <Audio/base/AudioWorld.hpp>
#include <WAV/include/Support/tye/wav/PcmDataCatalog.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManagerTestHooks.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdio>
#if defined(__APPLE__) || defined(__linux__)
#include <sys/stat.h>
#endif

extern "C" std::uint32_t TYE_GetResourceImporterV1(TyeResourceImporterV1*, TyeResourceError*) noexcept;
extern "C" std::uint32_t TYE_GetResourceCatalogV1(TyeResourceCatalogV1*, TyeResourceError*) noexcept;

namespace {
struct MetadataRace final {const char* Path;bool Fired=false,Failed=false;};
MetadataRace* ActiveMetadataRace=nullptr;
void ChangeImportMetadata(tye::resource_manager_test::PipelineLifecyclePhase phase)noexcept{
    if(!ActiveMetadataRace || ActiveMetadataRace->Fired || phase!=tye::resource_manager_test::PipelineLifecyclePhase::SourceImportHashStarted)return;
    auto& race=*ActiveMetadataRace;race.Fired=true;auto* file=std::fopen(race.Path,"w");if(!file){race.Failed=true;return;}
    constexpr char bytes[]=R"({"schemaVersion":1,"importSettings":{"schemaVersion":1,"importer":"tye.wav","values":{"gain":3}}})";
    race.Failed=std::fwrite(bytes,1,sizeof(bytes)-1,file)!=sizeof(bytes)-1;race.Failed=std::fclose(file)!=0 || race.Failed;
}
void Check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
template<class T> T Take(tye::Result<T> result) {
    if (!result) throw std::runtime_error(std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message()));
    return std::move(result).Value();
}
void Take(tye::Result<void> result) {
    if (!result) throw std::runtime_error(std::string(result.GetError().Code()) + ": " + std::string(result.GetError().Message()));
}
void Put(std::vector<std::uint8_t>& b, std::size_t offset, std::uint32_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) b[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::vector<std::uint8_t> Wave(unsigned bits, bool floating = false) {
    const unsigned channels = 2, samples = 4, bytes = samples * bits / 8;
    std::vector<std::uint8_t> b(44 + bytes);
    std::copy_n("RIFF", 4, b.begin());
    Put(b, 4, static_cast<std::uint32_t>(b.size() - 8), 4);
    std::copy_n("WAVEfmt ", 8, b.begin() + 8);
    Put(b, 16, 16, 4); Put(b, 20, floating ? 3 : 1, 2); Put(b, 22, channels, 2);
    Put(b, 24, 48000, 4); Put(b, 28, 48000 * channels * bits / 8, 4);
    Put(b, 32, channels * bits / 8, 2); Put(b, 34, bits, 2);
    std::copy_n("data", 4, b.begin() + 36); Put(b, 40, bytes, 4);
    for (unsigned i = 0; i < samples; ++i) {
        const float value = i % 2 ? -.5f : .5f;
        const auto raw = floating ? std::bit_cast<std::uint32_t>(value) :
            bits == 8 ? (i % 2 ? 64u : 192u) :
            i % 2 ? (0u - (1u << (bits - 2))) : (1u << (bits - 2));
        Put(b, 44 + i * bits / 8, raw, bits / 8);
    }
    return b;
}
void CheckImporter() {
    TyeResourceImporterV1 importer{}; importer.StructSize = sizeof(importer);
    TyeResourceCatalogV1 catalog{}; catalog.StructSize = sizeof(catalog);
    TyeResourceError error{};
    Check(TYE_GetResourceImporterV1(&importer, &error) && TYE_GetResourceCatalogV1(&catalog, &error),
          "WAV C tables unavailable");
    std::vector<std::uint8_t> encoded;
    TyeResourceImportSinkV1 sink{};
    sink.StructSize = sizeof(sink); sink.InterfaceVersion = TYE_RESOURCE_IMPORTER_VERSION; sink.Context = &encoded;
    sink.AddEncoded = [](void* context, const TyeResourceEncodedOutputV1* output, TyeResourceError*) -> std::uint32_t {
        const auto* bytes = static_cast<const std::uint8_t*>(output->Bytes.Data);
        static_cast<std::vector<std::uint8_t>*>(context)->assign(bytes, bytes + output->Bytes.Size);
        return 1;
    };
    TyeResourceImportRequestV1 request{};
    request.StructSize = sizeof(request); request.InterfaceVersion = TYE_RESOURCE_IMPORTER_VERSION;
    for (unsigned kind = 0; kind < 5; ++kind) {
        const unsigned bits = std::array{8u, 16u, 24u, 32u, 32u}[kind];
        auto bytes = Wave(bits, kind == 4);
        request.SourceContents = {bytes.data(), bytes.size()};
        encoded.clear();
        Check(importer.Import(importer.Context, &request, &sink, &error) && !encoded.empty(), "valid WAV did not import");
        void* object = nullptr;
        const auto& codec = catalog.Entries[0];
        Check(codec.Decode(codec.Context, {encoded.data(), encoded.size()}, 1, &object, &error) && object,
              "WAV portable payload did not decode");
        const auto& pcm = *static_cast<const tye::wav::Pcm*>(object);
        Check(pcm.Rate == 48000 && pcm.Channels == 2 && pcm.Frames == 2 &&
              pcm.Samples == std::vector<float>{.5f, -.5f, .5f, -.5f}, "WAV normalization/channel order changed");
        codec.Destroy(codec.Context, object);
        encoded.pop_back();
        object = reinterpret_cast<void*>(std::uintptr_t(1));
        Check(!codec.Decode(codec.Context, {encoded.data(), encoded.size()}, 1, &object, &error) &&
              object == nullptr, "truncated PCM did not clear the failed codec output");
        encoded.clear();
        bytes[40] = 0xff;
        Check(!importer.Import(importer.Context, &request, &sink, &error) && encoded.empty(),
              "out-of-bounds WAV published PCM");
    }
    auto bytes = Wave(32, true);
    Put(bytes, 44, 0x7fc00000, 4);
    request.SourceContents = {bytes.data(), bytes.size()};
    Check(!importer.Import(importer.Context, &request, &sink, &error), "NaN WAV sample accepted");
    request.IsCancellationRequested = [](void*) -> std::uint32_t { return 1; };
    Check(!importer.Import(importer.Context, &request, &sink, &error) &&
          std::string(error.Code) == "resource.import_cancelled", "cancelled WAV import published data");
    bytes = Wave(16);
    request.SourceContents = {bytes.data(), bytes.size()};
    unsigned cancellationCalls = 0;
    request.CancellationContext = &cancellationCalls;
    request.IsCancellationRequested = [](void* context) -> std::uint32_t {
        return ++*static_cast<unsigned*>(context) == 3;
    };
    encoded.clear();
    Check(!importer.Import(importer.Context, &request, &sink, &error) && encoded.empty() && cancellationCalls == 3 &&
          std::string(error.Code) == "resource.import_cancelled", "late cancellation published PCM to sink");
    importer.Release(importer.Context); catalog.Release(catalog.Context);
}

struct Directory final {
    std::filesystem::path Root;
    ~Directory() { std::error_code ignored; std::filesystem::remove_all(Root, ignored); }
};
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        CheckImporter();
        Directory directory{std::filesystem::temp_directory_path() /
            ("tye-wav-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
        std::filesystem::create_directories(directory.Root / "Assets");
        const auto source = Wave(16);
        {
            std::ofstream file(directory.Root / "Assets/tone.wav", std::ios::binary);
            file.write(reinterpret_cast<const char*>(source.data()), static_cast<std::streamsize>(source.size()));
            Check(bool(file), "WAV fixture file could not be written");
        }
        tye::EventLog events;
        tye::ResourceManager resources(events, tye::test::ExplicitResourceBudget());
        Take(resources.RegisterLocalCodec<tye::wav::Pcm>(std::make_shared<tye::wav::PcmResourceData>()));
        tye::ResourceManagerConfig config;
        config.AssetRoot = directory.Root / "Assets";
        config.CacheRoot = directory.Root / "Cache";
        config.Updates.Watch = false;
        config.DataCatalogs.push_back({"tye.wav.catalog", "tye-wav-pcm-1", argv[1]});
        config.Importers.push_back({"tye.wav", "tye-wav-import-1", "1.0.0", argv[1], {".wav"}});
        Take(resources.Configure(config));
        const auto handle = Take(resources.Load<tye::wav::Pcm>("tone.wav#PCM"));
        auto pcm = Take(resources.Copy(handle));
        Take(resources.Release(handle));
        // Host preparation copies imported PCM into the World. No resource or
        // caller pointer is retained by the audio module after CreatePcmClip.
        tye::audio::World audio({7, 1}, {{2, 1}, 1});
        tye::audio::ClipHandle clip{}; tye::audio::VoiceHandle voice{};
        Check(audio.CreatePcmClip(pcm.Samples.data(), pcm.Frames, pcm.Channels, pcm.Rate, &clip) == tye::audio::Ok &&
              audio.Play(clip, 1, &voice) == tye::audio::Ok, "imported WAV could not play");
        pcm.Samples.clear();
        std::array<float, 4> output{};
        Check(audio.MixStereo(output.data(), 2) == tye::audio::Ok && output == std::array{.5f, -.5f, .5f, -.5f},
              "resource-to-audio copied PCM changed");
        const auto again = Take(resources.Load<tye::wav::Pcm>("tone.wav#PCM"));
        Check(Take(resources.Copy(again)).Samples.size() == 4, "cached WAV payload could not reload");
        Take(resources.Release(again));
        const auto managed=Take(resources.LoadManaged<tye::wav::Pcm>("tone.wav#PCM"));const auto original=Take(resources.Copy(managed));
        const auto metadata=directory.Root/"Assets/tone.wav.tyemeta";
        const auto settings=[&](std::string_view gain){std::ofstream out(metadata,std::ios::binary|std::ios::trunc);out<<"{\"schemaVersion\":1,\"assetId\":\"00000000000000010000000000000002\",\"importSettings\":{\"schemaVersion\":1,\"importer\":\"tye.wav\",\"values\":{\"gain\":"<<gain<<"}}}";Check(bool(out),"write original import metadata");};
        settings("0.25");auto prepared=Take(resources.PrepareResourceUpdates());Check(prepared.Prepared==1,"metadata-only edit did not prepare the original source");
        Check(resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"metadata-only candidate failed original publication");resources.RetireCommittedResourceUpdates();
        Check(Take(resources.Copy(managed)).Samples==std::vector<float>{.125f,-.125f,.125f,-.125f} && original.Samples==std::vector<float>{.5f,-.5f,.5f,-.5f},"WAV metadata gain did not adopt or changed an earlier copied value");
        Check(Take(resources.InspectAsset("tone.wav")).State==tye::AssetState::Current,"inspection compared the raw source hash against a source-plus-metadata package");
        const auto oldTime=std::filesystem::last_write_time(metadata);settings("0.50");std::filesystem::last_write_time(metadata,oldTime);
        Check(Take(resources.PrepareResourceUpdates()).Prepared==1 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"preserved-timestamp metadata edit did not publish");resources.RetireCommittedResourceUpdates();
        Check(Take(resources.Copy(managed)).Samples[0]==.25f,"new WAV metadata did not change the accepted PCM value");
        settings("9");prepared=Take(resources.PrepareResourceUpdates());Check(prepared.Failed==1 && prepared.Prepared==0 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==0 && Take(resources.Copy(managed)).Samples[0]==.25f,"invalid import settings replaced accepted PCM");
#if defined(__APPLE__) || defined(__linux__)
        std::filesystem::remove(metadata);Check(::mkfifo(metadata.c_str(),0600)==0,"create owned metadata FIFO fixture");
        prepared=Take(resources.PrepareResourceUpdates());Check(prepared.Failed==1 && prepared.Prepared==0 && Take(resources.Copy(managed)).Samples[0]==.25f,"metadata FIFO blocked or replaced accepted PCM");std::filesystem::remove(metadata);
        const auto outside=directory.Root/"outside.tyemeta";{std::ofstream out(outside);out<<"{\"schemaVersion\":1}";}
        std::filesystem::create_symlink(outside,metadata);prepared=Take(resources.PrepareResourceUpdates());Check(prepared.Failed==1 && prepared.Prepared==0,"metadata followed a link outside the original asset root");std::filesystem::remove(metadata);
#endif
        settings("1");Check(Take(resources.PrepareResourceUpdates()).Prepared==1 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"valid import settings could not retry after failed metadata");resources.RetireCommittedResourceUpdates();
        Check(Take(resources.Copy(managed)).Samples==original.Samples,"default gain did not restore the accepted source value");
        {
            settings("0.50");const auto path=metadata.string();MetadataRace race{path.c_str()};ActiveMetadataRace=&race;
            struct Reset final {~Reset(){tye::resource_manager_test::SetPipelineLifecycleHook(nullptr);ActiveMetadataRace=nullptr;}} reset;
            tye::resource_manager_test::SetPipelineLifecycleHook(&ChangeImportMetadata);prepared=Take(resources.PrepareResourceUpdates());
            Check(race.Fired && !race.Failed && prepared.Failed==1 && prepared.Prepared==0 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==0 && Take(resources.Copy(managed)).Samples==original.Samples,"late import metadata replaced a newer source observation or accepted PCM");
        }
        Check(Take(resources.PrepareResourceUpdates()).Prepared==1 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"new metadata could not retry after a late source rejection");resources.RetireCommittedResourceUpdates();Check(Take(resources.Copy(managed)).Samples[0]==1,"new metadata did not reach actual gain/clamp consumption");
        settings("1");Check(Take(resources.PrepareResourceUpdates()).Prepared==1 && resources.TryCommitResourceUpdatesAtEpochBoundary().CommittedSources==1,"default metadata did not restore after late-input regression");resources.RetireCommittedResourceUpdates();
#if defined(__APPLE__) || defined(__linux__)
        std::filesystem::create_symlink(directory.Root/"Assets/tone.wav",directory.Root/"Assets/alias.wav");
        {std::ofstream out(directory.Root/"Assets/alias.wav.tyemeta");out<<"{\"schemaVersion\":1,\"importSettings\":{\"schemaVersion\":1,\"importer\":\"tye.wav\",\"values\":{\"gain\":2}}}";}
        const auto alias=Take(resources.LoadManaged<tye::wav::Pcm>("alias.wav#PCM"));Check(Take(resources.Copy(alias)).Samples[0]==1 && Take(resources.Copy(managed)).Samples[0]==.5f,"logical source alias used its target's import settings");Take(resources.Release(alias));
#endif
        Take(resources.Release(managed));
        std::cout << "WAV import/catalog/cache -> copied stereo Audio playback passed.\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
