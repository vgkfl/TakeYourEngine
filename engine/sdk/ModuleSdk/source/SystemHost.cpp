#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

#include "internal/SystemHostTestHooks.hpp"

namespace tye {

namespace {

std::atomic<SystemHostId> NextHostId{1};
std::atomic<system_host_test::CommitHook> CommitHookForTesting{nullptr};
std::atomic<system_host_test::MutexHook> MutexHookForTesting{nullptr};

std::shared_ptr<HostPlan> CreateHostPlan() {
    return std::shared_ptr<HostPlan>(new HostPlan, [](HostPlan* value) noexcept {
        auto lifetime = std::atomic_exchange_explicit(&value->CodeLifetime,
            std::shared_ptr<const void>{}, std::memory_order_acq_rel);
        delete value;
    });
}

[[noreturn]] void FailSystemHostSynchronization() noexcept {
    std::fputs("Host SystemHost synchronization failed\n", stderr);
    std::abort();
}

void NotifyCommitForTest(system_host_test::CommitPhase phase) noexcept {
    if (const auto hook = CommitHookForTesting.load(std::memory_order_acquire);
        hook != nullptr) {
        hook(phase);
    }
}

bool SameCheckPointDeclarations(
    const std::vector<HostCheckPointDeclaration>& left,
    const std::vector<HostCheckPointDeclaration>& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].Point != right[index].Point ||
            left[index].Before != right[index].Before ||
            left[index].After != right[index].After) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::unique_lock<std::mutex> detail::LockSystemHostMutex(std::mutex& mutex, bool tryOnly) {
    try {
        if (const auto hook = MutexHookForTesting.load(std::memory_order_acquire)) hook(&mutex, tryOnly);
        if (tryOnly) return std::unique_lock<std::mutex>(mutex, std::try_to_lock);
        return std::unique_lock<std::mutex>(mutex);
    } catch (const std::system_error&) {
        FailSystemHostSynchronization();
    }
}
std::scoped_lock<std::mutex, std::mutex> detail::LockSystemHostMutexes(
    std::mutex& first, std::mutex& second) {
    try {
        if (const auto hook = MutexHookForTesting.load(std::memory_order_acquire)) {
            hook(&first, false); hook(&second, false);
        }
        return std::scoped_lock<std::mutex, std::mutex>(first, second);
    } catch (const std::system_error&) {
        FailSystemHostSynchronization();
    }
}

struct SystemHostConnectionToken::State final {
    enum class Status : std::uint8_t {
        Prepared,
        Claimed,
        Cancelled,
        Committed,
    };

    ISystemHost* Host = nullptr;
    ISystemHost* Parent = nullptr;
    std::atomic<Status> Current{Status::Prepared};
};

struct ISystemHost::PreparedChildRegistry final {
    struct Entry final {
        ISystemHost* Child = nullptr;
        std::shared_ptr<SystemHostConnectionToken::State> TokenState;
    };

    std::vector<Entry> Entries;
};

SystemHostConnectionToken::~SystemHostConnectionToken() noexcept {
    Reset();
}

SystemHostConnectionToken& SystemHostConnectionToken::operator=(
    SystemHostConnectionToken&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    Reset();
    _state = std::move(other._state);
    return *this;
}

bool SystemHostConnectionToken::IsValid() const noexcept {
    return _state != nullptr &&
        _state->Current.load(std::memory_order_acquire) ==
        State::Status::Prepared;
}

void SystemHostConnectionToken::Reset() noexcept {
    const auto state = _state;
    if (state != nullptr &&
        state->Current.load(std::memory_order_acquire) ==
            State::Status::Prepared &&
        state->Host != nullptr) {
        state->Host->CancelPreparedConnect(*this);
    }
    _state.reset();
}

namespace system_host_test {

std::mutex& Access::StateMutex(const ISystemHost& host) noexcept { return host._mutex; }
std::shared_ptr<const HostPlan> Access::Plan(const ISystemHost& host) { return host.Plan(); }
void SetMutexHook(MutexHook hook) noexcept { MutexHookForTesting.store(hook, std::memory_order_release); }

bool Access::SeedNextHostId(std::uint64_t next) noexcept {
    auto current = NextHostId.load(std::memory_order_relaxed);
    while (current && next >= current) {
        if (NextHostId.compare_exchange_weak(current, next, std::memory_order_relaxed)) return true;
    }
    return false;
}

bool Access::SeedSlots(ISystemHost& host, std::uint32_t commands, std::uint32_t groups) noexcept {
    auto lock = detail::LockSystemHostMutex(host._mutex);
    const auto oldCommands = host._nextCommandSlot.load(std::memory_order_relaxed);
    const auto oldGroups = host._nextGroupSlot.load(std::memory_order_relaxed);
    if (!oldCommands || !oldGroups || commands < oldCommands || groups < oldGroups) return false;
    host._nextCommandSlot.store(commands, std::memory_order_relaxed);
    host._nextGroupSlot.store(groups, std::memory_order_relaxed);
    return true;
}

bool Access::SeedRevisions(ISystemHost& host, std::uint64_t revision) noexcept {
    auto lock = detail::LockSystemHostMutex(host._mutex);
    if (!revision || revision < host._revision.load(std::memory_order_relaxed) ||
        revision < host._localRevision.load(std::memory_order_relaxed) ||
        revision < host._checkPointRevision.load(std::memory_order_relaxed)) return false;
    host._revision.store(revision, std::memory_order_relaxed);
    host._localRevision.store(revision, std::memory_order_relaxed);
    host._checkPointRevision.store(revision, std::memory_order_relaxed);
    return true;
}

void SetCommitHook(CommitHook hook) noexcept {
    CommitHookForTesting.store(hook, std::memory_order_release);
}

}  // namespace system_host_test

Result<void> HostBuildContext::PushCheckPointScope(
    SystemHostId host,
    std::span<const HostCheckPointDeclaration> declarations) {
    if (host == 0) {
        return Result<void>::Failure(
            "scheduler.invalid_check_point_scope",
            "A CheckPoint scope requires a valid SystemHost.");
    }
    try {
        std::map<TypeId, VisibleCheckPoint> scope;
        for (const auto& declaration : declarations) {
            const auto point = declaration.Point;
            if (point.IsNone() || point.StableName.empty() ||
                MakeTypeId(point.StableName) != point.Id) {
                return Result<void>::Failure(
                    "scheduler.invalid_check_point",
                    "A CheckPoint declaration requires a stable non-empty name.");
            }
            for (const auto& ancestor : _scopes) {
                if (ancestor.contains(point.Id)) {
                    return Result<void>::Failure(
                        "scheduler.check_point_scope_shadowed",
                        "A SystemHost cannot shadow a CheckPoint declared by an ancestor.");
                }
            }
            if (!scope.emplace(
                     point.Id,
                     VisibleCheckPoint{
                         ScopedCheckPoint{host, point.Id},
                         std::string(point.StableName)})
                     .second) {
                return Result<void>::Failure(
                    "scheduler.duplicate_check_point",
                    "A SystemHost declared the same CheckPoint more than once.");
            }
        }
        _scopes.push_back(std::move(scope));
        return Result<void>::Success();
    } catch (const std::exception& exception) {
        return Result<void>::Failure(
            "scheduler.check_point_scope_allocation_failed",
            exception.what());
    } catch (...) {
        return Result<void>::Failure(
            "scheduler.check_point_scope_allocation_failed",
            "Core could not allocate a CheckPoint scope.");
    }
}

void HostBuildContext::PopCheckPointScope() noexcept {
    if (!_scopes.empty()) {
        _scopes.pop_back();
    }
}

Result<ScopedCheckPoint> HostBuildContext::Resolve(CheckPoint point) const {
    if (point.IsNone() || point.StableName.empty() ||
        MakeTypeId(point.StableName) != point.Id) {
        return Result<ScopedCheckPoint>::Failure(
            "scheduler.invalid_check_point_reference",
            "A command references an invalid CheckPoint.");
    }
    for (auto scope = _scopes.rbegin(); scope != _scopes.rend(); ++scope) {
        const auto found = scope->find(point.Id);
        if (found == scope->end()) {
            continue;
        }
        if (found->second.StableName != point.StableName) {
            return Result<ScopedCheckPoint>::Failure(
                "scheduler.check_point_name_conflict",
                "A CheckPoint reference does not match the declared stable name.");
        }
        return Result<ScopedCheckPoint>::Success(found->second.Scoped);
    }
    return Result<ScopedCheckPoint>::Failure(
        "scheduler.unknown_check_point",
        "A command references a CheckPoint that is not declared by its SystemHost ancestry.");
}

std::uint64_t HostBuildContext::VisibleCheckPointFingerprint() const noexcept {
    constexpr std::uint64_t offset = 1469598103934665603ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = offset;
    const auto append = [&](std::uint64_t value) {
        for (std::size_t byte = 0; byte < sizeof(value); ++byte) {
            hash ^= (value >> (byte * 8u)) & 0xffu;
            hash *= prime;
        }
    };
    for (const auto& scope : _scopes) {
        for (const auto& [id, value] : scope) {
            static_cast<void>(id);
            append(value.Scoped.Host);
            append(value.Scoped.Point);
        }
    }
    return hash;
}

SystemHostId ISystemHost::NextSystemHostId(
    ModuleGenerationOwner owner) {
    const auto sequence = TakeIdentity(NextHostId);
    if (sequence == 0) throw std::overflow_error(
        "system_host.identity_exhausted: The SystemHost identity space is exhausted.");
    constexpr std::uint64_t offset = 1469598103934665603ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t result = offset;
    const auto append = [&](std::uint64_t value) noexcept {
        for (std::size_t byte = 0; byte < sizeof(value); ++byte) {
            result ^= (value >> (byte * 8u)) & 0xffu;
            result *= prime;
        }
    };
    append(owner.Module.Index);
    append(owner.Module.Generation);
    append(owner.CodeGeneration);
    append(sequence);
    return result == 0 ? 1 : result;
}

ISystemHost::ISystemHost(
    std::string name,
    ModuleGenerationOwner owner,
    ExecutionAffinity affinity)
    : _name(std::move(name)),
      _id(NextSystemHostId(owner)),
      _owner(owner),
      _affinity(affinity),
      _plan(CreateHostPlan()) {}

ISystemHost::~ISystemHost() {
    ClearPreparedConnect();
    Disconnect();
    ClearPreparedChildren();
    const auto children = Children();
    for (auto* child : children) {
        if (child != nullptr) {
            child->Disconnect();
        }
    }
}

std::uint64_t ISystemHost::Revision() const noexcept {
    return _revision.load(std::memory_order_acquire);
}

ISystemHost* ISystemHost::Parent() noexcept {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _parent;
}

const ISystemHost* ISystemHost::Parent() const noexcept {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _parent;
}

SystemHostConnectionSnapshot ISystemHost::ConnectionSnapshot() noexcept {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return SystemHostConnectionSnapshot{_parent, _boundary};
}

BoundaryContract ISystemHost::Boundary() const noexcept {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _boundary;
}

std::optional<SchedulerScopeId> ISystemHost::PrimaryScope() const noexcept {
    for (const auto* host = this; host != nullptr;) {
        const ISystemHost* parent = nullptr;
        auto lock = detail::LockSystemHostMutex(host->_mutex);
        if (host->_primaryScope) {
            return host->_primaryScope;
        }
        // Candidate graph binding runs after PrepareConnect and before the
        // topology transaction commits.  The staged parent is the effective
        // context chain for that window; ignoring it makes world-scoped
        // contexts disappear during real module binding.
        parent = host->_preparedParent != nullptr
            ? host->_preparedParent
            : host->_parent;
        host = parent;
    }
    return std::nullopt;
}

CommandScopeSet ISystemHost::EffectiveScopes() const {
    CommandScopeSet result;
    result.Primary = PrimaryScope();
    if (result.Primary) {
        result.Add(*result.Primary);
    }
    for (const auto* host = this; host != nullptr;) {
        const ISystemHost* parent = nullptr;
        auto lock = detail::LockSystemHostMutex(host->_mutex);
        if (host->_primaryScope) {
            result.Add(*host->_primaryScope);
        }
        for (const auto scope : host->_attachedScopes) {
            result.Add(scope);
        }
        parent = host->_preparedParent != nullptr
            ? host->_preparedParent
            : host->_parent;
        host = parent;
    }
    return result;
}

std::vector<std::array<std::uint64_t, 3>> ISystemHost::CaptureScopeBuildInputs() const {
    std::vector<std::array<std::uint64_t, 3>> result;
    for (auto* host = this; host != nullptr;) {
        auto lock = detail::LockSystemHostMutex(host->_mutex);
        result.push_back({host->_id, host->_localRevision.load(std::memory_order_acquire),
            host->_revision.load(std::memory_order_acquire)});
        host = host->_preparedParent != nullptr ? host->_preparedParent : host->_parent;
    }
    return result;
}

Result<SystemHostConnectionToken> ISystemHost::PrepareConnect(
    ISystemHost& parent,
    BoundaryContract boundary) {
    if (&parent == this) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.self_parent",
            "A SystemHost cannot parent itself.");
    }
    if (!parent.AcceptsInput(OutputFormat())) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.parent_format_rejected",
            "The parent SystemHost does not accept the child output command format.");
    }
    std::shared_ptr<SystemHostConnectionToken::State> tokenState;
    try {
        tokenState = std::make_shared<SystemHostConnectionToken::State>();
        tokenState->Host = this;
        tokenState->Parent = &parent;
    } catch (const std::exception& exception) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.prepare_connection_failed",
            exception.what());
    } catch (...) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.prepare_connection_failed",
            "Core could not allocate a staged SystemHost connection token.");
    }

    try {
        constexpr std::size_t MaxTopologyRetries = 32;
        for (std::size_t attempt = 0; attempt < MaxTopologyRetries; ++attempt) {
            std::vector<ISystemHost*> chain;
            for (auto* host = &parent; host != nullptr;) {
                if (host == this ||
                    std::find(chain.begin(), chain.end(), host) !=
                        chain.end()) {
                    return Result<SystemHostConnectionToken>::Failure(
                        "system_host.parent_cycle",
                        "A SystemHost connection would create a parent cycle.");
                }
                chain.push_back(host);
                auto hostLock = detail::LockSystemHostMutex(host->_mutex);
                host = host->_preparedParent != nullptr
                    ? host->_preparedParent
                    : host->_parent;
            }

            auto lockedHosts = chain;
            lockedHosts.push_back(this);
            std::sort(
                lockedHosts.begin(),
                lockedHosts.end(),
                std::less<ISystemHost*>{});
            lockedHosts.erase(
                std::unique(lockedHosts.begin(), lockedHosts.end()),
                lockedHosts.end());
            std::vector<std::unique_lock<std::mutex>> locks;
            locks.reserve(lockedHosts.size());
            for (auto* host : lockedHosts) {
                locks.emplace_back(detail::LockSystemHostMutex(host->_mutex));
            }

            bool chainChanged = false;
            for (std::size_t index = 0; index < chain.size(); ++index) {
                auto* expectedParent = index + 1 < chain.size()
                    ? chain[index + 1]
                    : nullptr;
                auto* currentParent = chain[index]->_preparedParent != nullptr
                    ? chain[index]->_preparedParent
                    : chain[index]->_parent;
                if (currentParent != expectedParent) {
                    chainChanged = true;
                    break;
                }
            }
            if (chainChanged) {
                continue;
            }
            if (_parent != nullptr || _preparedParent != nullptr) {
                return Result<SystemHostConnectionToken>::Failure(
                    "system_host.already_connected",
                    "A SystemHost must have exactly one parent connection.");
            }
            for (const auto* ancestor : chain)
                if (!CanAddRevision(ancestor->_revision.load(std::memory_order_relaxed), 1))
                    return Result<SystemHostConnectionToken>::Failure(
                        "system_host.revision_exhausted", "A connection ancestor revision is exhausted.");
            if (parent._preparedChildren == nullptr) {
                parent._preparedChildren =
                    std::make_unique<PreparedChildRegistry>();
            }
            parent._children.reserve(
                parent._children.size() +
                parent._preparedChildren->Entries.size() + 1);
            parent._preparedChildren->Entries.push_back(
                PreparedChildRegistry::Entry{this, tokenState});
            _preparedParent = &parent;
            _preparedBoundary = boundary;
            _preparedTokenState = tokenState;
            return Result<SystemHostConnectionToken>::Success(
                SystemHostConnectionToken{std::move(tokenState)});
        }
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.topology_busy",
            "The SystemHost topology kept changing during connection preparation.");
    } catch (const std::exception& exception) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.prepare_connection_failed",
            exception.what());
    } catch (...) {
        return Result<SystemHostConnectionToken>::Failure(
            "system_host.prepare_connection_failed",
            "Core could not validate the staged SystemHost topology.");
    }
}

Result<void> ISystemHost::Connect(
    ISystemHost& parent,
    BoundaryContract boundary) {
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (_parent == &parent) {
            return Result<void>::Success();
        }
        if (_parent != nullptr) {
            return Result<void>::Failure(
                "system_host.already_connected",
                "A SystemHost must disconnect before changing its parent.");
        }
    }
    auto prepared = PrepareConnect(parent, boundary);
    if (!prepared) {
        return Result<void>::Failure(prepared.GetError());
    }
    auto token = std::move(prepared).Value();
    if (!CommitPreparedConnect(token)) {
        return Result<void>::Failure(
            "system_host.prepared_connection_superseded",
            "The staged SystemHost connection was cancelled before publication.");
    }
    return Result<void>::Success();
}

bool ISystemHost::CommitPreparedConnect(
    SystemHostConnectionToken& token) noexcept {
    return CommitPreparedConnect(token, true);
}

bool ISystemHost::CommitPreparedConnect(
    SystemHostConnectionToken& token,
    bool markChanged) noexcept {
    const auto state = token._state;
    if (state == nullptr || state->Host != this || state->Parent == nullptr) {
        return false;
    }
    auto expected = SystemHostConnectionToken::State::Status::Prepared;
    if (!state->Current.compare_exchange_strong(
            expected,
            SystemHostConnectionToken::State::Status::Claimed,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return false;
    }

    auto* parent = state->Parent;
    {
        auto hostLock = detail::LockSystemHostMutexes(_mutex, parent->_mutex);
        if (_preparedParent != parent ||
            _preparedTokenState.get() != state.get()) {
            state->Current.store(
                SystemHostConnectionToken::State::Status::Cancelled,
                std::memory_order_release);
            return false;
        }
        if (!parent->HasPreparedChildLocked(*this, *state) ||
            parent->_children.size() == parent->_children.capacity()) {
            state->Current.store(
                SystemHostConnectionToken::State::Status::Cancelled,
                std::memory_order_release);
            parent->RemovePreparedChildLocked(*this, *state);
            _preparedParent = nullptr;
            _preparedBoundary = {};
            _preparedTokenState.reset();
            return false;
        }
        parent->_children.push_back(this);
        parent->RemovePreparedChildLocked(*this, *state);
        _parent = parent;
        _boundary = _preparedBoundary;
        _preparedParent = nullptr;
        _preparedBoundary = {};
        _preparedTokenState.reset();
    }
    if (markChanged) {
        parent->MarkChanged();
    }
    state->Current.store(
        SystemHostConnectionToken::State::Status::Committed,
        std::memory_order_release);
    return true;
}

void ISystemHost::CancelPreparedConnect(
    SystemHostConnectionToken& token) noexcept {
    const auto state = token._state;
    CancelPreparedConnectState(state);
}

void ISystemHost::CancelPreparedConnectState(
    const std::shared_ptr<SystemHostConnectionToken::State>& state) noexcept {
    if (state == nullptr || state->Host != this || state->Parent == nullptr) {
        return;
    }
    auto expected = SystemHostConnectionToken::State::Status::Prepared;
    if (!state->Current.compare_exchange_strong(
            expected,
            SystemHostConnectionToken::State::Status::Cancelled,
            std::memory_order_acq_rel,
            std::memory_order_acquire)) {
        return;
    }
    auto* parent = state->Parent;
    auto hostLock = detail::LockSystemHostMutexes(_mutex, parent->_mutex);
    if (_preparedParent == parent &&
        _preparedTokenState.get() == state.get()) {
        parent->RemovePreparedChildLocked(*this, *state);
        _preparedParent = nullptr;
        _preparedBoundary = {};
        _preparedTokenState.reset();
    }
}

bool ISystemHost::HasPreparedChildLocked(
    const ISystemHost& child,
    const SystemHostConnectionToken::State& state) const noexcept {
    if (_preparedChildren == nullptr) {
        return false;
    }
    return std::any_of(
        _preparedChildren->Entries.begin(),
        _preparedChildren->Entries.end(),
        [&](const PreparedChildRegistry::Entry& entry) {
            return entry.Child == &child && entry.TokenState.get() == &state;
        });
}

void ISystemHost::RemovePreparedChildLocked(
    const ISystemHost& child,
    const SystemHostConnectionToken::State& state) noexcept {
    if (_preparedChildren == nullptr) {
        return;
    }
    auto& entries = _preparedChildren->Entries;
    entries.erase(
        std::remove_if(
            entries.begin(),
            entries.end(),
            [&](const PreparedChildRegistry::Entry& entry) {
                return entry.Child == &child &&
                    entry.TokenState.get() == &state;
            }),
        entries.end());
}

void ISystemHost::ClearPreparedConnect() noexcept {
    ISystemHost* parent = nullptr;
    std::shared_ptr<SystemHostConnectionToken::State> tokenState;
    {
        auto hostLock = detail::LockSystemHostMutex(_mutex);
        parent = _preparedParent;
        tokenState = _preparedTokenState;
    }
    if (parent == nullptr || tokenState == nullptr) {
        return;
    }
    NotifyCommitForTest(system_host_test::CommitPhase::PreparedParentCaptured);
    auto hostLock = detail::LockSystemHostMutexes(_mutex, parent->_mutex);
    if (_preparedParent == parent &&
        _preparedTokenState.get() == tokenState.get()) {
        auto current = tokenState->Current.load(std::memory_order_acquire);
        if (current == SystemHostConnectionToken::State::Status::Prepared) {
            static_cast<void>(tokenState->Current.compare_exchange_strong(
                current,
                SystemHostConnectionToken::State::Status::Cancelled,
                std::memory_order_acq_rel,
                std::memory_order_acquire));
            current = tokenState->Current.load(std::memory_order_acquire);
        }
        if (current != SystemHostConnectionToken::State::Status::Cancelled) {
            return;
        }
        parent->RemovePreparedChildLocked(*this, *tokenState);
        _preparedParent = nullptr;
        _preparedBoundary = {};
        _preparedTokenState.reset();
    }
}

void ISystemHost::ClearPreparedChildren() noexcept {
    std::vector<PreparedChildRegistry::Entry> prepared;
    {
        auto hostLock = detail::LockSystemHostMutex(_mutex);
        if (_preparedChildren == nullptr ||
            _preparedChildren->Entries.empty()) {
            return;
        }
        prepared = std::move(_preparedChildren->Entries);
    }
    for (auto& entry : prepared) {
        const auto& state = entry.TokenState;
        if (state == nullptr) {
            continue;
        }
        state->Current.store(
            SystemHostConnectionToken::State::Status::Cancelled,
            std::memory_order_release);
        auto* child = entry.Child;
        if (child == nullptr) {
            continue;
        }
        auto childLock = detail::LockSystemHostMutex(child->_mutex);
        if (child->_preparedParent == this &&
            child->_preparedTokenState.get() == state.get()) {
            child->_preparedParent = nullptr;
            child->_preparedBoundary = {};
            child->_preparedTokenState.reset();
        }
    }
}

void ISystemHost::Disconnect() noexcept {
    Disconnect(true);
}

void ISystemHost::Disconnect(bool markChanged) noexcept {
    ClearPreparedConnect();
    ISystemHost* parent = nullptr;
    for (;;) {
        {
            auto lock = detail::LockSystemHostMutex(_mutex);
            parent = _parent;
        }
        if (parent == nullptr) {
            return;
        }
        auto hostLock = detail::LockSystemHostMutexes(_mutex, parent->_mutex);
        if (_parent != parent) {
            continue;
        }
        auto& siblings = parent->_children;
        siblings.erase(
            std::remove(siblings.begin(), siblings.end(), this),
            siblings.end());
        _parent = nullptr;
        _boundary = {};
        break;
    }
    if (markChanged) {
        parent->MarkChanged();
    }
}

SystemHostUpdate ISystemHost::BeginUpdate() {
    auto candidate = CreateHostPlan();
    std::shared_ptr<const HostPlan> current;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        candidate->Revision = _revision.load(std::memory_order_relaxed);
        candidate->CodeLifetime = _codeLifetime;
        current = _plan;
    }
    candidate->Commands = current->Commands;
    candidate->Dependencies = current->Dependencies;
    candidate->Exports = current->Exports;
    candidate->CheckPoints = current->CheckPoints;
    candidate->Triggers = current->Triggers;
    candidate->Groups = current->Groups;
    candidate->GroupMemberships = current->GroupMemberships;
    return SystemHostUpdate(*this, std::move(candidate));
}

Result<void> ISystemHost::SetPrimaryScope(SchedulerScopeId scope) {
    if (!scope.IsValid()) {
        return Result<void>::Failure(
            "system_host.invalid_primary_scope",
            "A SystemHost primary Scope must have a valid identity.");
    }
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (!CanAddRevision(_revision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_localRevision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_checkPointRevision.load(std::memory_order_relaxed), 1))
            return Result<void>::Failure("system_host.revision_exhausted", "The SystemHost revision space is exhausted.");
        _primaryScope = scope;
        // Sliced World/Static units inherit both checkpoint declarations and
        // scope membership through this existing declaration revision.
        AdvanceRevision(_checkPointRevision, std::memory_order_relaxed);
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
    return Result<void>::Success();
}

Result<void> ISystemHost::AttachScope(SchedulerScopeId scope) {
    if (!scope.IsValid()) {
        return Result<void>::Failure(
            "system_host.invalid_attached_scope",
            "A SystemHost attached Scope must have a valid identity.");
    }
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (std::find(
                _attachedScopes.begin(),
                _attachedScopes.end(),
                scope) != _attachedScopes.end()) {
            return Result<void>::Success();
        }
        if (!CanAddRevision(_revision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_localRevision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_checkPointRevision.load(std::memory_order_relaxed), 1))
            return Result<void>::Failure("system_host.revision_exhausted", "The SystemHost revision space is exhausted.");
        _attachedScopes.push_back(scope);
        AdvanceRevision(_checkPointRevision, std::memory_order_relaxed);
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
    return Result<void>::Success();
}

void ISystemHost::SetCodeLifetime(
    std::shared_ptr<const void> lifetime) noexcept {
    std::shared_ptr<const HostPlan> plan;
    std::shared_ptr<const void> retiredHost, retiredPlan;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        plan = _plan;
        retiredHost = std::exchange(_codeLifetime, lifetime);
        retiredPlan = std::atomic_exchange_explicit(&plan->CodeLifetime, lifetime, std::memory_order_acq_rel);
    }
    for (const auto& record : plan->Commands) {
        auto lock = detail::LockSystemHostMutex(record->BindingMutex);
        record->CodeLifetime = lifetime;
    }
    MarkLocalChanged();
}

std::shared_ptr<const HostPlan> ISystemHost::Plan() const {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _plan;
}

std::vector<ISystemHost*> ISystemHost::Children() const {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _children;
}

std::shared_ptr<const void> ISystemHost::CodeLifetime() const {
    auto lock = detail::LockSystemHostMutex(_mutex);
    return _codeLifetime;
}

Result<void> ISystemHost::ProvideContextUntyped(
    TypeId type,
    void* bind,
    void* run) {
    if (type == 0 || bind == nullptr || run == nullptr) {
        return Result<void>::Failure(
            "system_host.invalid_context",
            "A Command Context requires a stable type and Bind/Run objects.");
    }
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (_contextsFrozen) {
            return Result<void>::Failure(
                "system_host.contexts_frozen",
                "SystemHost Contexts cannot change after command graph binding.");
        }
        if (!CanAddRevision(_revision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_localRevision.load(std::memory_order_relaxed), 1))
            return Result<void>::Failure("system_host.revision_exhausted", "The SystemHost revision space is exhausted.");
        if (!_contexts.emplace(
                type,
                CommandContextObjects{bind, run}).second) {
            return Result<void>::Failure(
                "system_host.context_exists",
                "The SystemHost already provides this Context capability.");
        }
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
    return Result<void>::Success();
}

Result<void> ISystemHost::HideAncestorContextUntyped(TypeId type) {
    if (type == 0) {
        return Result<void>::Failure(
            "system_host.invalid_hidden_context",
            "A hidden ancestor Context requires a stable type.");
    }
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (_contextsFrozen) {
            return Result<void>::Failure(
                "system_host.contexts_frozen",
                "SystemHost Context visibility cannot change after command graph binding.");
        }
        if (_hiddenAncestorContexts.contains(type)) return Result<void>::Success();
        if (!CanAddRevision(_revision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_localRevision.load(std::memory_order_relaxed), 1))
            return Result<void>::Failure("system_host.revision_exhausted", "The SystemHost revision space is exhausted.");
        if (!_hiddenAncestorContexts.insert(type).second) {
            return Result<void>::Success();
        }
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
    return Result<void>::Success();
}

std::shared_ptr<const CommandContextTable>
ISystemHost::CaptureCommandContexts() const {
    auto contexts = std::make_shared<CommandContextTable>();
    std::unordered_set<TypeId> hidden;
    for (auto* host = this; host != nullptr;) {
        ISystemHost* parent = nullptr;
        auto lock = detail::LockSystemHostMutex(host->_mutex);
        host->_contextsFrozen = true;
        for (const auto& [type, objects] : host->_contexts) {
            if (hidden.contains(type)) {
                continue;
            }
            contexts->Entries.try_emplace(type, objects);
        }
        hidden.insert(
            host->_hiddenAncestorContexts.begin(),
            host->_hiddenAncestorContexts.end());
        // Candidate graph binding runs after PrepareConnect and before the
        // topology transaction commits.  The staged parent is the effective
        // context chain for that window; ignoring it makes world-scoped
        // contexts disappear during real module binding.
        parent = host->_preparedParent != nullptr
            ? host->_preparedParent
            : host->_parent;
        host = parent;
    }
    return contexts;
}

Result<void> ISystemHost::TryPublishPlan(
    std::uint64_t expectedRevision,
    const std::shared_ptr<HostPlan>& plan) {
    NotifyCommitForTest(system_host_test::CommitPhase::BeforeLock);
    bool checkPointsChanged = false;
    ISystemHost* parent = nullptr;
    // Last Command/Context references can run module cleanup and reenter Host.
    std::shared_ptr<const HostPlan> retired;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        if (_revision.load(std::memory_order_relaxed) != expectedRevision) {
            return Result<void>::Failure(
                "system_host.update_conflict",
                "The SystemHost changed after this update began.");
        }
        NotifyCommitForTest(system_host_test::CommitPhase::Validated);
        checkPointsChanged = !SameCheckPointDeclarations(
            _plan->CheckPoints, plan->CheckPoints);
        if (!CanAddRevision(_revision.load(std::memory_order_relaxed), 1) ||
            !CanAddRevision(_localRevision.load(std::memory_order_relaxed), 1) ||
            (checkPointsChanged && !CanAddRevision(_checkPointRevision.load(std::memory_order_relaxed), 1)))
            return Result<void>::Failure("system_host.revision_exhausted", "The SystemHost revision space is exhausted.");
        retired = std::exchange(_plan, plan);
        if (checkPointsChanged) {
            AdvanceRevision(_checkPointRevision, std::memory_order_relaxed);
        }
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
    return Result<void>::Success();
}

std::uint32_t ISystemHost::AllocateCommandSlot() noexcept {
    return TakeIdentity(_nextCommandSlot);
}

std::uint32_t ISystemHost::AllocateGroupSlot() noexcept {
    return TakeIdentity(_nextGroupSlot);
}

void ISystemHost::MarkChanged() noexcept {
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        parent = _parent;
        AdvanceRevision(_revision, std::memory_order_release);
    }
    if (parent != nullptr) {
        parent->MarkChanged();
    }
}

ISystemHost* ISystemHost::MarkLocalChangedLocked() noexcept {
    AdvanceRevision(_localRevision, std::memory_order_relaxed);
    AdvanceRevision(_revision, std::memory_order_release);
    return _parent;
}

void ISystemHost::MarkLocalChanged() noexcept {
    ISystemHost* parent = nullptr;
    {
        auto lock = detail::LockSystemHostMutex(_mutex);
        parent = MarkLocalChangedLocked();
    }
    if (parent != nullptr) parent->MarkChanged();
}

bool SystemHostUpdate::Contains(LogicalCommandId command) const noexcept {
    return command.Host == _host->Id() &&
           std::any_of(
               _candidate->Commands.begin(),
               _candidate->Commands.end(),
               [&](const auto& record) { return record->Id == command; });
}

bool SystemHostUpdate::Contains(CommandGroupRef group) const noexcept {
    return group.Host == _host->Id() &&
           std::any_of(
               _candidate->Groups.begin(),
               _candidate->Groups.end(),
               [&](const auto& candidate) {
                   return candidate.Ref == group;
               });
}

Result<void> SystemHostUpdate::DeclareCheckPoint(CheckPointSpec spec) {
    if (_committed || spec.Point.IsNone() ||
        spec.Point.StableName.empty() ||
        MakeTypeId(spec.Point.StableName) != spec.Point.Id) {
        return Result<void>::Failure(
            "system_host.invalid_check_point",
            "A candidate CheckPoint requires a stable non-empty name.");
    }
    const auto validReference = [](CheckPoint point) {
        return !point.IsNone() && !point.StableName.empty() &&
               MakeTypeId(point.StableName) == point.Id;
    };
    for (const auto point : spec.Before) {
        if (!validReference(point) || point == spec.Point ||
            std::find(spec.After.begin(), spec.After.end(), point) !=
                spec.After.end()) {
            return Result<void>::Failure(
                "system_host.invalid_check_point_order",
                "A CheckPoint declaration contains an invalid or contradictory relation.");
        }
    }
    for (const auto point : spec.After) {
        if (!validReference(point) || point == spec.Point) {
            return Result<void>::Failure(
                "system_host.invalid_check_point_order",
                "A CheckPoint declaration contains an invalid self relation.");
        }
    }
    if (std::any_of(
            _candidate->CheckPoints.begin(),
            _candidate->CheckPoints.end(),
            [&](const auto& declaration) {
                return declaration.Point.Id == spec.Point.Id;
            })) {
        return Result<void>::Failure(
            "system_host.duplicate_check_point",
            "A SystemHost update cannot declare the same CheckPoint twice.");
    }
    try {
        _candidate->CheckPoints.push_back(HostCheckPointDeclaration{
            spec.Point,
            std::vector<CheckPoint>(spec.Before.begin(), spec.Before.end()),
            std::vector<CheckPoint>(spec.After.begin(), spec.After.end()),
        });
        return Result<void>::Success();
    } catch (const std::exception& exception) {
        return Result<void>::Failure(
            "system_host.check_point_allocation_failed",
            exception.what());
    }
}

Result<void> SystemHostUpdate::DeclareTrigger(TriggerSpec spec) {
    if (_committed || !spec.Trigger || !Contains(spec.Producer.Id) || spec.Targets.empty() ||
        spec.QueueDepth != 1 || spec.ReleasePoint.IsNone() || spec.ReleasePoint.StableName.empty() ||
        MakeTypeId(spec.ReleasePoint.StableName) != spec.ReleasePoint.Id)
        return Result<void>::Failure("system_host.invalid_trigger", "A Trigger needs a local Producer, named release point, Targets and single-flight depth.");
    for (std::size_t i = 0; i < spec.Targets.size(); ++i) {
        const auto& target = spec.Targets[i];
        if (!Contains(target.Command.Id) || target.Command.Id == spec.Producer.Id ||
            static_cast<unsigned>(target.Policy) > static_cast<unsigned>(TriggerTargetPolicy::ObserveTerminal))
            return Result<void>::Failure("system_host.invalid_trigger_target", "A Trigger requires distinct local Targets and an explicit terminal policy.");
        for (std::size_t j = 0; j < i; ++j) if (spec.Targets[j].Command.Id == target.Command.Id)
            return Result<void>::Failure("system_host.duplicate_trigger_target", "A Trigger cannot target the same occurrence twice.");
    }
    for (const auto& existing : _candidate->Triggers) if (existing.Trigger == spec.Trigger)
        return Result<void>::Failure("system_host.duplicate_trigger", "A source Host cannot declare a Trigger twice.");
    try {
        _candidate->Triggers.push_back(std::move(spec));
        return Result<void>::Success();
    } catch (const std::exception& exception) {
        return Result<void>::Failure("system_host.trigger_allocation_failed", exception.what());
    }
}

Result<CommandGroupRef> SystemHostUpdate::DeclareCommandGroup(
    CommandGroupSpec spec) {
    if (_committed || spec.Name.empty()) {
        return Result<CommandGroupRef>::Failure(
            "system_host.invalid_command_group",
            "A candidate CommandGroup requires a name.");
    }
    const auto valid = [](CheckPoint point) {
        return !point.IsNone() && !point.StableName.empty() &&
               MakeTypeId(point.StableName) == point.Id;
    };
    for (const auto point : spec.Before) {
        if (!valid(point) ||
            std::find(spec.After.begin(), spec.After.end(), point) !=
                spec.After.end()) {
            return Result<CommandGroupRef>::Failure(
                "system_host.invalid_command_group_order",
                "A CommandGroup contains an invalid or contradictory CheckPoint marker.");
        }
    }
    for (const auto point : spec.After) {
        if (!valid(point)) {
            return Result<CommandGroupRef>::Failure(
                "system_host.invalid_command_group_order",
                "A CommandGroup contains an invalid CheckPoint marker.");
        }
    }
    try {
        const CommandGroupRef group{
            _host->Id(), _host->AllocateGroupSlot(), 1};
        if (group.Slot == 0) return Result<CommandGroupRef>::Failure(
            "system_host.command_group_identity_exhausted",
            "The SystemHost CommandGroup slot identity space is exhausted.");
        _candidate->Groups.push_back(
            HostCommandGroup{group, std::move(spec)});
        return Result<CommandGroupRef>::Success(group);
    } catch (const std::exception& exception) {
        return Result<CommandGroupRef>::Failure(
            "system_host.command_group_allocation_failed",
            exception.what());
    }
}

Result<void> SystemHostUpdate::AddToGroup(
    CommandGroupRef group,
    CommandRef command) {
    if (_committed || !Contains(group) || !Contains(command.Id)) {
        return Result<void>::Failure(
            "system_host.invalid_command_group_membership",
            "A CommandGroup can contain only candidate commands from the same SystemHost.");
    }
    const HostCommandGroupMembership membership{group, command.Id};
    if (std::find_if(
            _candidate->GroupMemberships.begin(),
            _candidate->GroupMemberships.end(),
            [&](const auto& existing) {
                return existing.Group == group &&
                       existing.Command == command.Id;
            }) == _candidate->GroupMemberships.end()) {
        _candidate->GroupMemberships.push_back(membership);
    }
    return Result<void>::Success();
}

Result<void> SystemHostUpdate::DependsOn(
    CommandRef command,
    CommandRef dependency) {
    if (_committed || !Contains(command.Id) || !Contains(dependency.Id) ||
        command.Id == dependency.Id) {
        return Result<void>::Failure(
            "system_host.invalid_dependency_edge",
            "A local dependency requires two distinct candidate Commands.");
    }
    const HostCommandDependency edge{command.Id, dependency.Id};
    if (std::find_if(
            _candidate->Dependencies.begin(),
            _candidate->Dependencies.end(),
            [&](const auto& existing) {
                return existing.Command == edge.Command &&
                       existing.Dependency == edge.Dependency;
            }) == _candidate->Dependencies.end()) {
        _candidate->Dependencies.push_back(edge);
    }
    return Result<void>::Success();
}

Result<void> SystemHostUpdate::ExportUntyped(
    TypeId port,
    std::string name,
    CommandRef command) {
    if (_committed || port == 0 || !Contains(command.Id)) {
        return Result<void>::Failure(
            "system_host.invalid_command_export",
            "A command export requires a candidate Command and stable port.");
    }
    if (std::any_of(
            _candidate->Exports.begin(),
            _candidate->Exports.end(),
            [&](const auto& existing) { return existing.Port == port; })) {
        return Result<void>::Failure(
            "system_host.duplicate_command_export",
            "A SystemHost cannot export the same command port twice.");
    }
    _candidate->Exports.push_back(
        HostCommandExport{port, std::move(name), command.Id});
    return Result<void>::Success();
}

Result<void> SystemHostUpdate::Remove(CommandRef command) {
    if (_committed || !Contains(command.Id)) {
        return Result<void>::Failure(
            "system_host.invalid_remove_command",
            "A SystemHost update cannot remove an unavailable Command.");
    }
    std::erase_if(
        _candidate->Commands,
        [&](const auto& record) { return record->Id == command.Id; });
    std::erase_if(
        _candidate->Dependencies,
        [&](const auto& edge) {
            return edge.Command == command.Id || edge.Dependency == command.Id;
        });
    std::erase_if(
        _candidate->Exports,
        [&](const auto& exported) { return exported.Command == command.Id; });
    std::erase_if(
        _candidate->GroupMemberships,
        [&](const auto& membership) {
            return membership.Command == command.Id;
        });
    return Result<void>::Success();
}

Result<void> SystemHostUpdate::Remove(CommandGroupRef group) {
    if (_committed || !Contains(group)) {
        return Result<void>::Failure(
            "system_host.invalid_remove_command_group",
            "A SystemHost update cannot remove an unavailable CommandGroup.");
    }
    std::erase_if(
        _candidate->Groups,
        [&](const auto& candidate) { return candidate.Ref == group; });
    std::erase_if(
        _candidate->GroupMemberships,
        [&](const auto& membership) { return membership.Group == group; });
    return Result<void>::Success();
}

Result<void> SystemHostUpdate::Commit() {
    if (_committed) {
        return Result<void>::Failure(
            "system_host.update_already_committed",
            "A SystemHost update can be committed only once.");
    }
    auto published = _host->TryPublishPlan(
        _candidate->Revision, _candidate);
    if (!published) return published;
    _candidate.reset();
    _committed = true;
    return Result<void>::Success();
}

}  // namespace tye
