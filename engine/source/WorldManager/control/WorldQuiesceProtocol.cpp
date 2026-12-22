#include "WorldManagerPrivate.hpp"

namespace tye {
const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const ControlDescriptorSnapshot& descriptor) noexcept {
    if (!IsNativeCAbiDescriptor(descriptor) ||
        descriptor.CAbiLifecycle.PrepareQuiesce == nullptr ||
        descriptor.CAbiLifecycle.CommitQuiesce == nullptr ||
        descriptor.CAbiLifecycle.AbortQuiesce == nullptr) {
        return nullptr;
    }
    return &descriptor.CAbiLifecycle;
}

const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const SystemDescriptorSnapshot& descriptor) noexcept {
    if (!IsNativeCAbiDescriptor(descriptor) ||
        descriptor.CAbiLifecycle.PrepareQuiesce == nullptr ||
        descriptor.CAbiLifecycle.CommitQuiesce == nullptr ||
        descriptor.CAbiLifecycle.AbortQuiesce == nullptr) {
        return nullptr;
    }
    return &descriptor.CAbiLifecycle;
}

const TyeObjectLifecycleV2* CAbiQuiesceLifecycle(
    const LauncherDescriptorSnapshot& descriptor) noexcept {
    if (!IsNativeCAbiDescriptor(descriptor) ||
        descriptor.CAbiLifecycle.PrepareQuiesce == nullptr ||
        descriptor.CAbiLifecycle.CommitQuiesce == nullptr ||
        descriptor.CAbiLifecycle.AbortQuiesce == nullptr) {
        return nullptr;
    }
    return &descriptor.CAbiLifecycle;
}

WorldQuiesceTransaction::~WorldQuiesceTransaction() {
    if (_state != nullptr && _state->Manager != nullptr &&
        _state->Phase.load(std::memory_order_acquire) ==
            WorldQuiescePhase::Prepared) {
        static_cast<void>(
            _state->Manager->AbortInstanceQuiescence(*this));
    }
}

WorldQuiesceTransaction::WorldQuiesceTransaction(
    WorldQuiesceTransaction&& other) noexcept
    : _state(std::move(other._state)) {}

WorldQuiesceTransaction& WorldQuiesceTransaction::operator=(
    WorldQuiesceTransaction&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    if (_state != nullptr && _state->Manager != nullptr &&
        _state->Phase.load(std::memory_order_acquire) ==
            WorldQuiescePhase::Prepared) {
        static_cast<void>(
            _state->Manager->AbortInstanceQuiescence(*this));
    }
    _state = std::move(other._state);
    return *this;
}

bool WorldQuiesceTransaction::IsValid() const noexcept {
    return _state != nullptr && _state->Manager != nullptr &&
           _state->Token.IsValid();
}

abi::QuiesceTransactionHandle
WorldQuiesceTransaction::Handle() const noexcept {
    return _state == nullptr ? abi::QuiesceTransactionHandle{}
                             : _state->Token;
}

ModuleGenerationOwner WorldQuiesceTransaction::Owner() const noexcept {
    return _state == nullptr ? ModuleGenerationOwner{} : _state->Owner;
}

WorldHandle WorldQuiesceTransaction::World() const noexcept {
    return _state == nullptr ? WorldHandle{} : _state->World;
}

WorldQuiescePhase WorldQuiesceTransaction::Phase() const noexcept {
    return _state == nullptr
               ? WorldQuiescePhase::Aborted
               : _state->Phase.load(std::memory_order_acquire);
}
} // namespace tye
