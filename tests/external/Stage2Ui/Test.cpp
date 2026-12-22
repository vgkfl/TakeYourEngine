#include <Ui/base/UiWorld.hpp>

#include <cmath>
#include <array>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

using namespace tye::ui;

constexpr tye::WorldHandle WorldId{7, 3};
constexpr tye::ModuleGenerationOwner OwnerId{{5, 2}, 11};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

NodeDesc Desc(float x, float y, float width, float height,
              bool focusable = false) {
    return {{x, y, width, height}, true, true, focusable};
}

std::vector<NodeSnapshot> Read(World& world, SnapshotInfo& info) {
    Check(world.Describe(&info) == Ok, "Ui describe failed");
    std::vector<NodeSnapshot> nodes(info.Count);
    Check(world.Read(nodes.data(), static_cast<std::uint32_t>(nodes.size()),
                     &info) == Ok,
          "Ui read failed");
    return nodes;
}

void TestTreeLayoutHitAndFocus() {
    World world(WorldId, OwnerId);
    const auto rootDesc = Desc(2, 3, 100, 100, true);
    const auto childDesc = Desc(10, 20, 50, 50);
    const auto leafDesc = Desc(5, 5, 20, 20, true);
    NodeHandle root{}, child{}, leaf{};
    Check(world.Create({}, &rootDesc, &root) == Ok &&
          world.Create(root, &childDesc, &child) == Ok &&
          world.Create(child, &leafDesc, &leaf) == Ok,
          "Ui tree creation failed");
    SnapshotInfo info{};
    auto nodes = Read(world, info);
    Check(nodes.size() == 3 && nodes[0].Absolute.X == 2 &&
          nodes[1].Absolute.X == 12 && nodes[1].Absolute.Y == 23 &&
          nodes[2].Absolute.X == 17 && nodes[2].Absolute.Y == 28,
          "parent-relative layout changed");
    NodeHandle hit{};
    Check(world.Hit(18, 29, &hit) == Ok && hit == leaf,
          "deepest visible child was not hit");
    PointerResult intent{};
    Check(world.PointerDown(18, 29, &intent) == Ok &&
          intent.Hit == leaf && intent.Focus == leaf &&
          intent.Revision == info.Revision + 1,
          "pointer intent did not focus hit node");
    Check(world.PointerDown(60, 60, &intent) == Ok &&
          intent.Hit == child && intent.Focus == root,
          "nonfocusable hit did not resolve focusable ancestor");
    Check(world.Focus(leaf) == Ok &&
          world.Describe(&info) == Ok && info.Focus == leaf,
          "explicit focus failed");

    auto moved = rootDesc;
    moved.Local.X = 20;
    Check(world.Update(root, &moved) == Ok,
          "Ui parent movement failed");
    nodes = Read(world, info);
    Check(nodes[2].Absolute.X == 35 && info.Focus == leaf &&
          world.Hit(18, 29, &hit) == Ok && hit == NodeHandle{} &&
          world.Hit(36, 29, &hit) == Ok && hit == leaf,
          "descendant layout or focus did not track parent update");
    moved.Visible = false;
    Check(world.Update(root, &moved) == Ok &&
          world.Describe(&info) == Ok && info.Focus == NodeHandle{} &&
          world.Hit(36, 29, &hit) == Ok && hit == NodeHandle{},
          "hidden ancestor retained focus or hit");
}

void TestClippingStackAndSubtreeRetirement() {
    World world(WorldId, OwnerId);
    const auto rootDesc = Desc(0, 0, 100, 100);
    const auto clippedDesc = Desc(90, 90, 30, 30, true);
    const auto topDesc = Desc(90, 90, 5, 5, true);
    NodeHandle root{}, clipped{}, top{};
    Check(world.Create({}, &rootDesc, &root) == Ok &&
          world.Create(root, &clippedDesc, &clipped) == Ok &&
          world.Create(root, &topDesc, &top) == Ok,
          "Ui clipping fixture failed");
    SnapshotInfo info{};
    auto nodes = Read(world, info);
    Check(nodes[1].Clip.X == 90 && nodes[1].Clip.Width == 10 &&
          nodes[1].Clip.Height == 10,
          "child rectangle was not clipped to parent");
    NodeHandle hit{};
    Check(world.Hit(92, 92, &hit) == Ok && hit == top &&
          world.Hit(98, 98, &hit) == Ok && hit == clipped &&
          world.Hit(105, 95, &hit) == Ok && hit == NodeHandle{},
          "overlap order or parent clipping changed");
    Check(world.Focus(clipped) == Ok && world.Destroy(root) == Ok &&
          world.Describe(&info) == Ok && info.Count == 0 &&
          info.Focus == NodeHandle{},
          "subtree destruction left nodes or focus alive");
    Check(world.Destroy(clipped) == Missing &&
          world.Create({}, &rootDesc, &root) == Ok &&
          root.Serial > top.Serial,
          "retired node handle was reused");
    Check(world.Describe(&info) == Ok, "pre-reset revision unavailable");
    const auto beforeReset = info.Revision;
    world.Reset();
    Check(world.Describe(&info) == Ok && info.Revision > beforeReset &&
          info.Count == 0, "reset reused an earlier snapshot revision");
    const auto afterReset = info.Revision;
    NodeHandle fresh{};
    Check(world.Create({}, &rootDesc, &fresh) == Ok &&
          world.Describe(&info) == Ok && info.Revision > afterReset &&
          fresh.Serial > root.Serial &&
          world.Update(root, &rootDesc) == Missing,
          "reset reused a stale node identity");
}

void TestBoundsAndFailClosed() {
    World world(WorldId, OwnerId);
    World otherInstance(WorldId, OwnerId);
    World nextWorld({7, 4}, OwnerId);
    World nextModule(WorldId, {{5, 2}, 12});
    const auto desc = Desc(0, 0, 10, 10, true);
    NodeHandle root{};
    Check(world.Create({}, &desc, &root) == Ok,
          "Ui bounds fixture failed");
    NodeHandle output = root;
    auto bad = desc;
    bad.Local.Width = std::numeric_limits<float>::infinity();
    SnapshotInfo before{};
    const auto nodes = Read(world, before);
    Check(world.Create({}, &bad, &output) == Invalid && output == root &&
          world.Update(root, &bad) == Invalid &&
          otherInstance.Update(root, &desc) == Invalid &&
          nextWorld.Destroy(root) == Invalid &&
          nextModule.Focus(root) == Invalid,
          "invalid descriptor or foreign handle was admitted");
    auto unknown = root;
    ++unknown.Serial;
    Check(world.Create(unknown, &desc, &output) == Missing &&
          world.Focus(unknown) == Missing &&
          world.Destroy(unknown) == Missing && output == root,
          "unknown handle changed Ui state or output");
    SnapshotInfo unchanged{91, 92, root};
    NodeSnapshot sentinel{};
    sentinel.Handle = root;
    Check(world.Read(&sentinel, 0, &unchanged) == Full &&
          unchanged.Revision == 91 && unchanged.Count == 92 &&
          unchanged.Focus == root && sentinel.Handle == root,
          "short snapshot read changed outputs");
    PointerResult pointer{root, root, 93};
    Check(world.PointerDown(std::numeric_limits<float>::quiet_NaN(), 0,
                            &pointer) == Invalid &&
          pointer.Revision == 93 && pointer.Hit == root &&
          world.Describe(&unchanged) == Ok &&
          unchanged.Revision == before.Revision &&
          unchanged.Count == nodes.size(),
          "rejected operation changed snapshot");

    NodeHandle parent = root;
    for (std::uint32_t depth = 1; depth < MaxDepth; ++depth)
        Check(world.Create(parent, &desc, &parent) == Ok,
              "depth fixture failed");
    output = parent;
    Check(world.Create(parent, &desc, &output) == Full && output == parent,
          "depth cap was exceeded");
    for (std::uint32_t count = MaxDepth; count < MaxNodes; ++count)
        Check(world.Create({}, &desc, &output) == Ok,
              "node cap under-admitted");
    const auto last = output;
    Check(world.Create({}, &desc, &output) == Full && output == last &&
          world.Describe(&unchanged) == Ok && unchanged.Count == MaxNodes,
          "node cap changed failed output or count");
}

void TestDenseTreeCompaction() {
    World world(WorldId, OwnerId);
    std::array<NodeHandle, MaxNodes> handles{};
    const auto desc = Desc(1, 2, 1000, 1000, true);
    for (std::uint32_t i = 0; i < handles.size(); ++i)
        Check(world.Create(i ? handles[(i - 1) / 2] : NodeHandle{},
                           &desc, &handles[i]) == Ok,
              "dense branching tree creation failed");
    Check(world.Focus(handles.back()) == Ok && world.Destroy(handles[2]) == Ok,
          "dense subtree deletion failed");
    SnapshotInfo info{};
    const auto before = Read(world, info);
    Check(info.Focus == handles.back() && before.size() == 257,
          "deleting an interleaved sibling removed surviving nodes or focus");
    for (const auto& node : before) {
        if (node.Parent == NodeHandle{}) continue;
        const auto parent = std::find_if(before.begin(), before.end(), [&](const auto& candidate) {
            return candidate.Handle == node.Parent;
        });
        Check(parent != before.end() && node.Absolute.X == parent->Absolute.X + 1 &&
              node.Absolute.Y == parent->Absolute.Y + 2,
              "compaction changed a surviving parent or layout");
    }
    auto moved = desc;
    moved.Local.X = 10;
    Check(world.Update(handles[0], &moved) == Ok, "compacted root update failed");
    const auto after = Read(world, info);
    for (std::size_t i = 0; i < after.size(); ++i)
        Check(after[i].Handle == before[i].Handle && after[i].Parent == before[i].Parent &&
              after[i].Absolute.X == before[i].Absolute.X + 9 &&
              after[i].Absolute.Y == before[i].Absolute.Y &&
              after[i].Clip.X == before[i].Clip.X + 9 &&
              after[i].Clip.Width == before[i].Clip.Width,
              "post-compaction publication used an obsolete parent index");
    NodeHandle nested{}, otherRoot{}, otherChild{};
    const auto other = Desc(2000, 2000, 100, 100, true);
    Check(world.Create(handles.back(), &desc, &nested) == Ok &&
          world.Create({}, &other, &otherRoot) == Ok &&
          world.Create(otherRoot, &desc, &otherChild) == Ok &&
          world.Destroy(handles[1]) == Ok,
          "new nodes after compaction could not be removed with their subtree");
    const auto remaining = Read(world, info);
    Check(remaining.size() == 3 && info.Focus == NodeHandle{} &&
          remaining[1].Handle == otherRoot && remaining[2].Handle == otherChild &&
          remaining[2].Parent == otherRoot && remaining[2].Absolute.X == 2001 &&
          world.Update(nested, &desc) == Missing && world.Update(handles.back(), &desc) == Missing,
          "second compaction damaged another root, retained focus or revived a deleted child");
    PointerResult pointer{};
    Check(world.PointerDown(2002, 2003, &pointer) == Ok &&
          pointer.Hit == otherChild && pointer.Focus == otherChild,
          "hit/focus changed after dense subtree remapping");
}

}  // namespace

int main() {
    TestTreeLayoutHitAndFocus();
    TestClippingStackAndSubtreeRetirement();
    TestBoundsAndFailClosed();
    TestDenseTreeCompaction();
}
