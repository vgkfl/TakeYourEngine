#ifndef TYE_ECS_SCRIPT_COMPONENT_HANDLE_HPP
#define TYE_ECS_SCRIPT_COMPONENT_HANDLE_HPP

#include <EcsScript/include/Interface/tye/ecs_script/EcsScriptApi.h>
#include <cstdint>
#include <atomic>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tye::ecs_script {
namespace detail {
template<class T> inline const unsigned char ComponentTypeKey = 0;
struct ComponentScope final {
    const TyeEcsScriptFrameV1* Frame;
    mutable std::uint64_t Stamp;
};
inline thread_local const ComponentScope* CurrentComponentScope = nullptr;
inline std::atomic<std::uint64_t> ComponentScopeSequence{0};
inline std::uint64_t NextComponentScopeStamp() noexcept {
    auto previous = ComponentScopeSequence.load(std::memory_order_relaxed);
    do {
        if (previous == std::numeric_limits<std::uint64_t>::max()) return 0;
    } while (!ComponentScopeSequence.compare_exchange_weak(previous, previous + 1,
                std::memory_order_relaxed));
    return previous + 1;
}

class ScopedComponents final {
public:
    explicit ScopedComponents(const TyeEcsScriptFrameV1& frame) noexcept
        : _previous(CurrentComponentScope), _scope{&frame, 0} {
        CurrentComponentScope = &_scope;
    }
    ~ScopedComponents() { CurrentComponentScope = _previous; }
    ScopedComponents(const ScopedComponents&) = delete;
    ScopedComponents& operator=(const ScopedComponents&) = delete;
private:
    const ComponentScope* _previous;
    ComponentScope _scope;
};
} // namespace detail

// T is the script class; -> accesses its Data, never its lifecycle/object.
// No World pointer, API pointer or code callback is retained by this handle.
template<class T> class ComponentHandle final {
public:
    ComponentHandle() = default;
    static ComponentHandle FromReference(TyeEcsEntityRefV1 entity) noexcept {
        ComponentHandle result;
        result._entity = entity;
        return result;
    }
    TyeEcsEntityRefV1 Reference() const noexcept { return _entity; }
    // Captured identity only; resolving a pointer still requires a live scope.
    TyeEcsScriptInstanceV1 Identity() const noexcept { return _runtime; }
    void Reset() noexcept { *this = {}; }
    auto TryGet() const noexcept {
        using Data = std::remove_reference_t<decltype((std::declval<T&>().Data))>;
        return static_cast<Data*>(Resolve());
    }
    explicit operator bool() const noexcept { return Resolve() != nullptr; }
    auto operator->() const {
        auto* value = TryGet();
        if (!value) throw std::runtime_error("Missing or stale script component");
        return value;
    }
    auto& operator*() const { return *operator->(); }

private:
    void* Resolve() const noexcept {
        const auto* scope = detail::CurrentComponentScope;
        if (!scope || !_entity.High || !_entity.Low) return nullptr;
        if (!scope->Stamp) scope->Stamp = detail::NextComponentScopeStamp();
        if (!scope->Stamp) return nullptr;
        if (_scopeOwner == &detail::ComponentScopeSequence && _scopeStamp == scope->Stamp) return _pointer;
        _scopeOwner = &detail::ComponentScopeSequence;
        _scopeStamp = scope->Stamp;
        _pointer = nullptr;
        const auto& frame = *scope->Frame;
        if (!frame.Components || !frame.Components->Acquire || !frame.Components->Resolve)
            return nullptr;
        const TyeScriptComponentRequestV1 request{_entity, &detail::ComponentTypeKey<std::remove_const_t<T>>};
        if (_runtime.Generation) {
            // A runtime handle belongs to one World incarnation.
            if (_runtime.WorldIndex != frame.Entity.WorldIndex ||
                _runtime.WorldGeneration != frame.Entity.WorldGeneration) return nullptr;
            if (frame.Components->Resolve(frame.Components->Context, &request, _runtime, &_pointer) != TYE_ECS_SCRIPT_OK_V1)
                _pointer = nullptr;
        } else {
            // The acquired generation also records that this handle is bound.
            if (frame.Components->Acquire(frame.Components->Context, &request,
                    &_runtime, &_pointer) != TYE_ECS_SCRIPT_OK_V1) _pointer = nullptr;
        }
        return _pointer;
    }
    TyeEcsEntityRefV1 _entity{};
    mutable TyeEcsScriptInstanceV1 _runtime{};
    mutable std::uint64_t _scopeStamp = 0;
    mutable const void* _scopeOwner = nullptr;
    mutable void* _pointer = nullptr; // Used only after matching the live callback stamp.
};

// Same identity and lifetime checks; only Data access is const-qualified.
template<class T> using ReadOnlyComponentHandle = ComponentHandle<const T>;

template<class T> struct IsComponentHandle : std::false_type {};
template<class T> struct IsComponentHandle<ComponentHandle<T>> : std::true_type {
    using Script = T;
};
} // namespace tye::ecs_script
#endif
