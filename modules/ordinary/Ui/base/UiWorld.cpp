#include "UiWorld.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tye::ui {
namespace {

std::atomic<std::uint64_t> NextInstance{1};

bool ValidCoordinate(float value) noexcept {
    return std::isfinite(value) && std::abs(value) <= 1'000'000.f;
}

bool Valid(const NodeDesc* desc) noexcept {
    return desc && ValidCoordinate(desc->Local.X) &&
           ValidCoordinate(desc->Local.Y) &&
           ValidCoordinate(desc->Local.Width) &&
           ValidCoordinate(desc->Local.Height) &&
           desc->Local.Width >= 0 && desc->Local.Height >= 0;
}

Rect Intersect(Rect a, Rect b) noexcept {
    const float left = std::max(a.X, b.X);
    const float top = std::max(a.Y, b.Y);
    const float right = std::max(left, std::min(a.X + a.Width, b.X + b.Width));
    const float bottom = std::max(top, std::min(a.Y + a.Height, b.Y + b.Height));
    return {left, top, right - left, bottom - top};
}

bool HasPoint(Rect rect, float x, float y) noexcept {
    return rect.Width > 0 && rect.Height > 0 &&
           x >= rect.X && y >= rect.Y &&
           x < rect.X + rect.Width && y < rect.Y + rect.Height;
}

}  // namespace

World::World(WorldHandle world, ModuleGenerationOwner owner)
    : _world(world), _owner(owner) {
    if (!world.IsValid() || !owner.IsValid())
        throw std::invalid_argument("Ui requires a valid World and module generation");
    auto next = NextInstance.load(std::memory_order_relaxed);
    for (;;) {
        if (next == std::numeric_limits<std::uint64_t>::max())
            throw std::overflow_error("Ui instance identity exhausted");
        if (NextInstance.compare_exchange_weak(next, next + 1,
                                               std::memory_order_relaxed)) {
            _instance = next;
            break;
        }
    }
    _nodes.reserve(MaxNodes);
    _published.reserve(MaxNodes);
}

bool World::Owns(NodeHandle handle) const noexcept {
    return handle.World == _world && handle.Owner == _owner &&
           handle.Instance == _instance && handle.Serial != 0;
}

const World::Node* World::Find(NodeHandle handle) const noexcept {
    const auto found = std::find_if(_nodes.begin(), _nodes.end(),
                                    [handle](const Node& node) {
                                        return node.Handle == handle;
                                    });
    return found == _nodes.end() ? nullptr : &*found;
}

const NodeSnapshot* World::FindSnapshot(NodeHandle handle) const noexcept {
    const auto found = std::find_if(_published.begin(), _published.end(),
                                    [handle](const NodeSnapshot& node) {
                                        return node.Handle == handle;
                                    });
    return found == _published.end() ? nullptr : &*found;
}

void World::Publish() noexcept {
    _published.clear();
    for (const auto& node : _nodes) {
        NodeSnapshot snapshot{};
        snapshot.Handle = node.Handle;
        snapshot.Parent = node.Parent;
        snapshot.Absolute = node.Desc.Local;
        snapshot.Visible = node.Desc.Visible;
        snapshot.Enabled = node.Desc.Enabled;
        if (node.Parent != NodeHandle{}) {
            const auto* parent = &_published[node.ParentIndex];
            snapshot.Absolute.X += parent->Absolute.X;
            snapshot.Absolute.Y += parent->Absolute.Y;
            snapshot.Clip = Intersect(snapshot.Absolute, parent->Clip);
            snapshot.Visible = snapshot.Visible && parent->Visible;
            snapshot.Enabled = snapshot.Enabled && parent->Enabled;
        } else {
            snapshot.Clip = snapshot.Absolute;
        }
        snapshot.Focusable = node.Desc.Focusable && snapshot.Visible &&
                             snapshot.Enabled;
        _published.push_back(snapshot);
    }
    _info.Count = static_cast<std::uint32_t>(_published.size());
    if (_info.Focus != NodeHandle{}) {
        const auto* focused = FindSnapshot(_info.Focus);
        if (!focused || !focused->Focusable) _info.Focus = {};
    }
}

std::uint32_t World::Create(NodeHandle parent, const NodeDesc* desc,
                            NodeHandle* output) noexcept {
    if (!Valid(desc) || !output ||
        (parent != NodeHandle{} && !Owns(parent))) return Invalid;
    std::lock_guard lock(_mutex);
    const auto* parentNode = parent == NodeHandle{} ? nullptr : Find(parent);
    if (parent != NodeHandle{} && !parentNode) return Missing;
    if (parentNode && parentNode->Depth >= MaxDepth) return Full;
    if (_nodes.size() == MaxNodes) return Full;
    if (_nextSerial == std::numeric_limits<std::uint64_t>::max() ||
        _info.Revision >= std::numeric_limits<std::uint64_t>::max() - 1)
        return Exhausted;
    const NodeHandle handle{_world, _owner, _instance, _nextSerial++};
    _nodes.push_back(Node{handle, parent, *desc,
                          parentNode ? parentNode->Depth + 1 : 1,
                          parentNode ? static_cast<std::uint32_t>(parentNode - _nodes.data()) : MaxNodes});
    ++_info.Revision;
    Publish();
    *output = handle;
    return Ok;
}

std::uint32_t World::Update(NodeHandle handle, const NodeDesc* desc) noexcept {
    if (!Owns(handle) || !Valid(desc)) return Invalid;
    std::lock_guard lock(_mutex);
    const auto found = std::find_if(_nodes.begin(), _nodes.end(),
                                    [handle](const Node& node) {
                                        return node.Handle == handle;
                                    });
    if (found == _nodes.end()) return Missing;
    if (_info.Revision >= std::numeric_limits<std::uint64_t>::max() - 1)
        return Exhausted;
    found->Desc = *desc;
    ++_info.Revision;
    Publish();
    return Ok;
}

std::uint32_t World::Destroy(NodeHandle handle) noexcept {
    if (!Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    if (!Find(handle)) return Missing;
    if (_info.Revision >= std::numeric_limits<std::uint64_t>::max() - 1)
        return Exhausted;
    std::array<bool, MaxNodes> remove{};
    std::array<std::uint32_t, MaxNodes> remap{};
    std::uint32_t written = 0;
    for (std::size_t index = 0; index < _nodes.size(); ++index) {
        auto node = _nodes[index];
        remove[index] = node.Handle == handle ||
            (node.ParentIndex != MaxNodes && remove[node.ParentIndex]);
        if (remove[index]) continue;
        if (node.ParentIndex != MaxNodes) node.ParentIndex = remap[node.ParentIndex];
        remap[index] = written;
        _nodes[written++] = node;
    }
    _nodes.resize(written);
    ++_info.Revision;
    Publish();
    return Ok;
}

NodeHandle World::HitUnlocked(float x, float y) const noexcept {
    for (auto it = _published.rbegin(); it != _published.rend(); ++it)
        if (it->Visible && it->Enabled && HasPoint(it->Clip, x, y))
            return it->Handle;
    return {};
}

std::uint32_t World::Hit(float x, float y, NodeHandle* output) const noexcept {
    if (!output || !ValidCoordinate(x) || !ValidCoordinate(y)) return Invalid;
    std::lock_guard lock(_mutex);
    *output = HitUnlocked(x, y);
    return Ok;
}

std::uint32_t World::Focus(NodeHandle handle) noexcept {
    if (handle != NodeHandle{} && !Owns(handle)) return Invalid;
    std::lock_guard lock(_mutex);
    if (handle != NodeHandle{}) {
        const auto* node = FindSnapshot(handle);
        if (!node) return Missing;
        if (!node->Focusable) return Invalid;
    }
    if (_info.Focus == handle) return Ok;
    if (_info.Revision >= std::numeric_limits<std::uint64_t>::max() - 1)
        return Exhausted;
    _info.Focus = handle;
    ++_info.Revision;
    return Ok;
}

std::uint32_t World::PointerDown(float x, float y,
                                 PointerResult* output) noexcept {
    if (!output || !ValidCoordinate(x) || !ValidCoordinate(y)) return Invalid;
    std::lock_guard lock(_mutex);
    const auto hit = HitUnlocked(x, y);
    NodeHandle focus{};
    for (auto current = hit; current != NodeHandle{};) {
        const auto* node = FindSnapshot(current);
        if (node->Focusable) {
            focus = current;
            break;
        }
        current = node->Parent;
    }
    if (_info.Focus != focus) {
        if (_info.Revision >= std::numeric_limits<std::uint64_t>::max() - 1)
            return Exhausted;
        _info.Focus = focus;
        ++_info.Revision;
    }
    *output = PointerResult{hit, focus, _info.Revision};
    return Ok;
}

std::uint32_t World::Describe(SnapshotInfo* info) const noexcept {
    if (!info) return Invalid;
    std::lock_guard lock(_mutex);
    *info = _info;
    return Ok;
}

std::uint32_t World::Read(NodeSnapshot* output, std::uint32_t capacity,
                          SnapshotInfo* info) const noexcept {
    if (!info || (capacity && !output)) return Invalid;
    std::lock_guard lock(_mutex);
    if (capacity < _info.Count) return Full;
    if (_info.Count) std::copy(_published.begin(), _published.end(), output);
    *info = _info;
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    _nodes.clear();
    _published.clear();
    if (_info.Revision != std::numeric_limits<std::uint64_t>::max())
        ++_info.Revision;
    _info.Count = 0;
    _info.Focus = {};
}

}  // namespace tye::ui
