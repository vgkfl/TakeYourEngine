#include <FBX/include/Support/tye/fbx/FbxDataCatalogImplementation.inl>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <stdexcept>

namespace {
bool TrackAllocation = false;
std::size_t LargestAllocation = 0;
}

void* operator new(std::size_t size) {
    if (TrackAllocation) {
        LargestAllocation = std::max(LargestAllocation, size);
        if (size > 8 * 1024 * 1024) throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1)) return result;
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
using namespace tye::fbx_data;

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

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

struct Writer final : tye::ResourceWriter {
    std::vector<std::uint8_t> Bytes;
    bool WriteBytes(const void* input, std::size_t count) noexcept override {
        try {
            const auto* first = static_cast<const std::uint8_t*>(input);
            if (count) Bytes.insert(Bytes.end(), first, first + count);
            return true;
        } catch (...) { return false; }
    }
};

void Word(std::vector<std::uint8_t>& bytes, std::uint32_t word) {
    for (unsigned index = 0; index < 4; ++index)
        bytes.push_back(static_cast<std::uint8_t>(word >> (index * 8)));
}

void TestPublicMalformedMeshAdmission() {
    std::vector<std::uint8_t> bytes;
    Word(bytes, 0); // Empty label.
    Word(bytes, 16'000'000); // A vertex requires 64 portable bytes, not four.
    bytes.resize(8 + 64'000'000);
    Reader reader(bytes);
    alignas(Mesh) std::byte storage[sizeof(Mesh)];
    tye::ResourceModuleError error{};
    LargestAllocation = 0;
    TrackAllocation = true;
    const auto accepted = MeshResourceData{}.Deserialize(
        reader, {storage, sizeof(storage), alignof(Mesh)}, &error);
    TrackAllocation = false;
    Check(!accepted && reader.At == 8 && LargestAllocation == 0,
          "Malformed mesh allocated its claimed 1.024 GB vertex array");
}

template <typename T>
void TestTypedExtent() {
    std::vector<std::uint8_t> bytes;
    Word(bytes, 128);
    bytes.resize(4 + 128 * 4);
    Reader reader(bytes);
    std::vector<T> values;
    Archive<true> archive(reader);
    Check(!archive(values) && values.empty() && reader.At == 4,
          "Truncated typed array was resized before its extent was checked");
}

void TestAggregateBudget() {
    std::vector<std::uint8_t> bytes;
    Word(bytes, 2);
    for (unsigned index = 0; index < 2; ++index) {
        Word(bytes, index);
        Word(bytes, 2);
        bytes.resize(bytes.size() + 2 * 44);
    }
    const auto firstTrackBudget = 2 * sizeof(Track) + 2 * sizeof(Sample);
    Reader reader(bytes);
    std::vector<Track> tracks;
    Archive<true> limited(reader, firstTrackBudget);
    Check(!limited(tracks) && tracks.size() == 2 &&
          tracks[0].Samples.size() == 2 && tracks[1].Samples.empty() &&
          reader.At == 4 + 8 + 88 + 8,
          "Nested sample arrays did not share one allocation budget");

    Reader complete(bytes);
    std::vector<Track> accepted;
    Archive<true> exact(complete, firstTrackBudget + 2 * sizeof(Sample));
    Check(exact(accepted) && complete.Remaining() == 0 &&
          accepted[1].Samples.size() == 2,
          "Exact aggregate allocation budget rejected a complete array");
    Writer writer;
    Archive<false> encode(writer, firstTrackBudget);
    Check(!encode(accepted), "Encoder emitted an object outside the decode budget");

    std::vector<std::uint8_t> text;
    Word(text, 2);
    for (int index = 0; index < 2; ++index) {
        Word(text, 5);
        text.insert(text.end(), 5, 'x');
    }
    Reader names(text);
    std::vector<std::string> values;
    Archive<true> strings(names, 2 * sizeof(std::string) + 5);
    Check(!strings(values) && values[0] == "xxxxx" && values[1].empty(),
          "Nested text escaped the aggregate allocation budget");
}
}

int main() {
    TestPublicMalformedMeshAdmission();
    TestTypedExtent<Vertex>();
    TestTypedExtent<Sample>();
    TestTypedExtent<Mat4>();
    TestTypedExtent<Bone>();
    TestTypedExtent<Track>();
    TestTypedExtent<SubMesh>();
    TestTypedExtent<MaterialSlot>();
    TestAggregateBudget();
    std::puts("fbx_catalog: preallocation_extents aggregate_budget=ok");
}
