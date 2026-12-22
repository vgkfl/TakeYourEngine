#include <SceneDocument/base/SceneDocumentWorld.hpp>

#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

using namespace tye::scene_document;

void Check(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(std::string(message));
}

Node MakeNode(AuthoredId id, AuthoredId parent, const char* name) {
    Node result{};
    result.Id = id;
    result.Parent = parent;
    std::memcpy(result.Name, name, std::strlen(name));
    return result;
}

std::vector<std::uint8_t> Encode(World& world) {
    SnapshotInfo info{};
    Check(world.Describe(&info) == Ok, "document describe failed");
    std::vector<std::uint8_t> bytes(info.EncodedBytes);
    Check(world.Export(bytes.data(), static_cast<std::uint32_t>(bytes.size()),
                       &info) == Ok,
          "document export failed");
    return bytes;
}

void TestPortableRoundtripAndCanonicalOrder() {
    const AuthoredId document{11, 22};
    const AuthoredId root{1, 1};
    const AuthoredId child{1, 2};
    const std::array nodes{MakeNode(child, root, "Child"),
                           MakeNode(root, {}, "Root")};
    const std::uint8_t position[]{1, 2, 3, 4};
    const std::array records{
        RecordInput{child, 31, 2, position, 4},
        RecordInput{root, 9, 1, nullptr, 0}};
    const std::array references{Reference{child, root, 1},
                                Reference{root, {8, 8}, 0}};
    const DocumentInput input{document, Prefab, nodes.data(), 2,
                              records.data(), 2, references.data(), 2};

    World first;
    Check(first.Replace(&input) == Ok, "valid prefab replace failed");
    SnapshotInfo firstInfo{};
    Check(first.Describe(&firstInfo) == Ok && firstInfo.Id == document &&
          firstInfo.Kind == Prefab && firstInfo.Revision == 1 &&
          firstInfo.NodeCount == 2 && firstInfo.RecordCount == 2 &&
          firstInfo.ReferenceCount == 2,
          "prefab snapshot metadata wrong");
    const auto encoded = Encode(first);

    World restarted;
    Check(restarted.Import(encoded.data(), static_cast<std::uint32_t>(encoded.size())) == Ok,
          "cross-instance import failed");
    Check(Encode(restarted) == encoded,
          "restarted document changed portable encoding");
    const std::array reversedNodes{nodes[1], nodes[0]};
    const std::array reversedRecords{records[1], records[0]};
    const std::array reversedReferences{references[1], references[0]};
    const DocumentInput reordered{document, Prefab, reversedNodes.data(), 2,
                                  reversedRecords.data(), 2,
                                  reversedReferences.data(), 2};
    Check(restarted.Replace(&reordered) == Ok && Encode(restarted) == encoded,
          "input ordering changed canonical encoding");
}

void TestRejectWithoutMutation() {
    const AuthoredId root{1, 1};
    const AuthoredId child{1, 2};
    const std::array nodes{MakeNode(root, {}, "Root"),
                           MakeNode(child, root, "Child")};
    DocumentInput input{{4, 5}, Scene, nodes.data(), 2, nullptr, 0, nullptr, 0};
    World world;
    Check(world.Replace(&input) == Ok, "scene fixture failed");
    const auto baseline = Encode(world);
    SnapshotInfo before{};
    Check(world.Describe(&before) == Ok, "fixture describe failed");

    auto invalidNodes = nodes;
    invalidNodes[0].Parent = child;
    input.Nodes = invalidNodes.data();
    Check(world.Replace(&input) == Invalid, "parent cycle accepted");
    invalidNodes[0].Parent = {99, 99};
    Check(world.Replace(&input) == Invalid, "missing parent accepted");
    invalidNodes[0].Parent = {};
    invalidNodes[1].Id = root;
    Check(world.Replace(&input) == Invalid, "duplicate authored ID accepted");
    invalidNodes = nodes;
    invalidNodes[0].Name[0] = static_cast<char>(0xc0);
    Check(world.Replace(&input) == Invalid, "invalid UTF-8 accepted");

    input.Nodes = nodes.data();
    const Reference dangling{root, {99, 99}, 1};
    input.References = &dangling;
    input.ReferenceCount = 1;
    Check(world.Replace(&input) == Invalid,
          "dangling required reference accepted");
    input.References = nullptr;
    input.ReferenceCount = 0;
    const std::uint8_t byte = 9;
    const RecordInput badRecord{root, 3, 1, &byte, MaxRecordBytes + 1};
    input.Records = &badRecord;
    input.RecordCount = 1;
    Check(world.Replace(&input) == Invalid,
          "oversized record accepted before byte access");

    SnapshotInfo untouched{{8, 8}, Prefab, 77, 33, 44, 55, 66};
    std::uint8_t sentinel = 0xa5;
    Check(world.Export(&sentinel, 1, &untouched) == Full &&
          sentinel == 0xa5 && untouched.Revision == 77,
          "short export changed caller memory");

    auto malformed = baseline;
    malformed[0] = 'X';
    Check(world.Import(malformed.data(), static_cast<std::uint32_t>(malformed.size())) == Invalid,
          "invalid magic accepted");
    malformed = baseline;
    malformed.pop_back();
    Check(world.Import(malformed.data(), static_cast<std::uint32_t>(malformed.size())) == Invalid,
          "truncated scene accepted");
    malformed = baseline;
    malformed.push_back(0);
    Check(world.Import(malformed.data(), static_cast<std::uint32_t>(malformed.size())) == Invalid,
          "trailing bytes accepted");

    SnapshotInfo after{};
    Check(world.Describe(&after) == Ok && after.Revision == before.Revision &&
          Encode(world) == baseline,
          "rejected candidate mutated active scene");
    World other;
    SnapshotInfo absent{};
    Check(other.Describe(&absent) == Missing &&
          other.Import(baseline.data(), static_cast<std::uint32_t>(baseline.size())) == Ok &&
          Encode(other) == baseline,
          "isolated World failed to load scene");
    world.Reset();
    Check(world.Describe(&absent) == Missing && Encode(other) == baseline,
          "retiring one World changed another");
}

} // namespace

int main() {
    TestPortableRoundtripAndCanonicalOrder();
    TestRejectWithoutMutation();
}
