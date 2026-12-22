#include <common/include/coreOnly/tye/common/WorkLifecycle.hpp>
#include <ModuleManager/include/Interface/tye/module/TriggerOccurrenceCApi.h>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContext.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCAbiValidation.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncCommandContextTestHooks.hpp>
#include <Executor/include/coreOnly/tye/executor/AsyncHostExtensionRegistry.hpp>
#include <Executor/include/coreOnly/tye/execution/AsyncCAbiHostBridge.hpp>
#include <Executor/include/coreOnly/tye/execution/CommandRunContextHostAccess.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>

namespace tye {
Result<std::unique_ptr<HostNativeCommandInvocation>> HostNativeCommandInvocation::Create(
    std::shared_ptr<const HostCommandAccessGrantSet> set) {
    using Output = Result<std::unique_ptr<HostNativeCommandInvocation>>;
    if (!set || set->Entries().empty() || set->Entries().size() > 64)
        return Output::Failure("access.grant_set_missing", "A bounded compiled Host grant set is required.");
    auto reserved = set->_ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, sizeof(HostNativeCommandInvocation), set->_ledger->Config().GraphEstimateVersion,
        {CanonicalAccessDomain, set->Directory(), 1}});
    if (!reserved) return Output::Failure(reserved.GetError());
    auto recipeBudget = set->_ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, sizeof(HostNativeClaimRecipe) + 2 * sizeof(void*),
        set->_ledger->Config().GraphEstimateVersion, {CanonicalAccessDomain, set->Directory(), 1}});
    if (!recipeBudget) return Output::Failure(recipeBudget.GetError());
    try {
        auto result = std::unique_ptr<HostNativeCommandInvocation>(new HostNativeCommandInvocation);
        auto recipe = std::shared_ptr<HostNativeClaimRecipe>(new HostNativeClaimRecipe);
        recipe->Set = std::move(set);
        recipe->Budget = std::move(recipeBudget).Value();
        result->_budget = std::move(reserved).Value();
        // Merge once at compile time; runtime only checks fixed root counters.
        for (std::size_t i = 0; i < recipe->Set->Entries().size(); ++i) {
            const auto& entry = recipe->Set->Entries()[i];
            if (entry.AdmitGuard) {
                if (!entry.Admission.IsValid() || !entry.BorrowGuard || !entry.ReleaseGuard || !entry.NativeAdmissionValid || !entry.AccessCount ||
                    (entry.StableView && (!entry.BorrowViewGuard || !entry.QueryViewGuard ||
                        !entry.BorrowTaskViewGuard || !entry.QueryTaskViewGuard || entry.WriteMask)) ||
                    !entry.ReserveGuard || !entry.EndGuardOccupation || !entry.BorrowTaskGuard || !entry.ReleaseTaskGuard)
                    return Output::Failure("access.guard_bridge_unavailable", "The original owner guard route is incomplete.");
                auto end = recipe->Admissions.begin() + recipe->AdmissionCount;
                auto found = std::find_if(recipe->Admissions.begin(), end,
                    [&](const auto& route) { return route.Mutex == entry.Admission.Mutex; });
                if (found != end) {
                    if (!found->SameOwner(entry.Admission))
                        return Output::Failure("access.guard_bridge_unavailable", "One provider lock has inconsistent owner routes.");
                } else {
                    if (recipe->AdmissionCount == recipe->Admissions.size())
                        return Output::Failure("access.grant_limit", "The provider admission recipe is full.");
                    recipe->Admissions[recipe->AdmissionCount++] = entry.Admission;
                }
                continue;
            }
            if (entry.Admission.Pin || entry.Admission.Mutex || entry.Admission.Active)
                return Output::Failure("access.guard_bridge_unavailable", "A provider admission route requires its original guard bridge.");
            if (!entry.Grant || !entry.NativeAdmissionValid || !entry.AcquireNativeUse ||
                !entry.ReleaseNativeUse || !entry.NativeBase || !entry.AccessCount)
                return Output::Failure("access.native_bridge_unavailable", "Every entry requires the native root bridge.");
            auto found = std::find_if(recipe->Uses.begin(), recipe->Uses.begin() + recipe->UseCount,
                [&](const auto& use) { return recipe->Set->Entries()[use.Entry].Accesses[0].Key == entry.Accesses[0].Key; });
            if (found == recipe->Uses.begin() + recipe->UseCount) {
                found->Entry = i;
                ++recipe->UseCount;
            }
            found->Write |= entry.WriteMask;
            found->Read = (found->Read | entry.ReadMask) & ~found->Write;
        }
        std::sort(recipe->Admissions.begin(), recipe->Admissions.begin() + recipe->AdmissionCount,
            [](const auto& a, const auto& b) { return std::less<std::mutex*>{}(a.Mutex, b.Mutex); });
        auto committed = result->_budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        committed = recipe->Budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        result->_recipe = std::move(recipe);
        auto claim = HostNativeClaimOwner::Create(result->_recipe);
        if (!claim) return Output::Failure(claim.GetError());
        result->_claim = std::move(claim).Value();
        return Output::Success(std::move(result));
    } catch (...) { return Output::Failure("access.allocation_failed", "Native invocation storage preparation failed."); }
}

HostNativeCommandInvocation::~HostNativeCommandInvocation() { Finish(); }

Result<std::shared_ptr<HostNativeClaimOwner>> HostNativeClaimOwner::Create(
    std::shared_ptr<const HostNativeClaimRecipe> recipe) {
    using Output = Result<std::shared_ptr<HostNativeClaimOwner>>;
    const auto& set = recipe->Set;
    auto reserved = set->_ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, sizeof(HostNativeClaimOwner) + 2 * sizeof(void*),
        set->_ledger->Config().GraphEstimateVersion, {CanonicalAccessDomain, set->Directory(), 1}});
    if (!reserved) return Output::Failure(reserved.GetError());
    try {
        auto result = std::shared_ptr<HostNativeClaimOwner>(new HostNativeClaimOwner);
        result->_recipe = std::move(recipe);
        result->_budget = std::move(reserved).Value();
        auto committed = result->_budget.Commit();
        if (!committed) return Output::Failure(committed.GetError());
        return Output::Success(std::move(result));
    } catch (...) { return Output::Failure("access.allocation_failed", "Native claim owner preparation failed."); }
}

HostNativeClaimOwner::~HostNativeClaimOwner() { CloseCommand(); }

Result<void> HostNativeClaimOwner::Claim(LogicalCommandId command, ModuleGenerationOwner owner,
    AsyncScopeIdentity scope, std::uint64_t execution, std::uint64_t plan, std::uint64_t partition, std::uint64_t epoch) {
    const auto& set = _recipe->Set;
    if (command != set->Command() || owner != set->Owner() || scope != set->Scope() || !epoch)
        return Result<void>::Failure("access.invocation_identity_mismatch", "The callback must match its exact compiled Command and scope.");
    const auto& publication = set->_publicationOwner;
    if (!publication || !publication->Gate())
        return Result<void>::Failure("access.invocation_closed", "Native callback admission requires its original Host gate.");
    PublicationVisibilityGuard visibility(publication->Gate());
    if (_physicalHeld || _commandOpen)
        return Result<void>::Failure("access.invocation_identity_mismatch", "The admission still has physical users.");
    if (!publication->Validate(*set, publication->Gate().get()))
        return Result<void>::Failure("access.invocation_closed", "The current Host scope and provider closure must still admit this callback.");
    for (const auto& entry : set->Entries())
        if (!entry.NativeAdmissionValid(entry.Grant.get()))
            return Result<void>::Failure("access.invocation_closed", "Native provider admission closed before callback claim.");
    for (std::size_t i = 0; i < _recipe->UseCount; ++i) {
        const auto& use = _recipe->Uses[i]; const auto& entry = set->Entries()[use.Entry];
        if (!entry.AcquireNativeUse(entry.Grant.get(), use.Read, use.Write, false))
            return Result<void>::Failure("access.physical_busy", "The original native root has a conflicting physical user or exhausted count.");
    }
    const auto identity = AllocateHostInvocationIdentity();
    if (!identity) return Result<void>::Failure("access.invocation_identity_exhausted", "Callback identities are exhausted.");
    for (std::size_t i = 0; i < _recipe->UseCount; ++i) {
        const auto& use = _recipe->Uses[i]; const auto& entry = set->Entries()[use.Entry];
        // All roots were checked under this same gate; no external callback or
        // allocation intervenes before the complete acquisition.
        static_cast<void>(entry.AcquireNativeUse(entry.Grant.get(), use.Read, use.Write, true));
    }
    _execution = execution; _plan = plan; _partition = partition; _epoch = epoch;
    _invocation = identity; _nextUse = 1; _commandOpen = true; _physicalHeld = true;
    return Result<void>::Success();
}

void HostNativeClaimOwner::SettleLocked() noexcept {
    if (!_physicalHeld || _commandOpen ||
        std::any_of(_retainedUses.begin(), _retainedUses.end(), [](auto id) { return id != 0; })) return;
    for (std::size_t i = 0; i < _recipe->UseCount; ++i) {
        const auto& use = _recipe->Uses[i]; const auto& entry = _recipe->Set->Entries()[use.Entry];
        entry.ReleaseNativeUse(entry.Grant.get(), use.Read, use.Write);
    }
    _physicalHeld = false;
}

void HostNativeClaimOwner::CloseCommand() noexcept {
    if (!_recipe) return;
    PublicationVisibilityGuard visibility(_recipe->Set->_publicationOwner->Gate());
    _commandOpen = false;
    SettleLocked();
}

Result<HostNativeUseToken> HostNativeClaimOwner::RetainPhysicalUse() {
    using Output = Result<HostNativeUseToken>;
    PublicationVisibilityGuard visibility(_recipe->Set->_publicationOwner->Gate());
    if (!_commandOpen || !_physicalHeld)
        return Output::Failure("access.invocation_closed", "Only an open admission can retain new physical uses.");
    auto free = std::find(_retainedUses.begin(), _retainedUses.end(), 0);
    if (free == _retainedUses.end() || !_nextUse)
        return Output::Failure("access.use_capacity", "The bounded native physical-use ledger is exhausted.");
    *free = TakeIdentity(_nextUse);
    return Output::Success({_invocation, *free});
}

Result<void> HostNativeClaimOwner::ReleasePhysicalUse(HostNativeUseToken token) {
    PublicationVisibilityGuard visibility(_recipe->Set->_publicationOwner->Gate());
    if (token.Invocation != _invocation || !token.Sequence)
        return Result<void>::Failure("access.use_stale", "The physical use belongs to another admission.");
    auto found = std::find(_retainedUses.begin(), _retainedUses.end(), token.Sequence);
    if (found == _retainedUses.end())
        return Result<void>::Failure("access.use_stale", "The physical use was already settled.");
    *found = 0;
    SettleLocked();
    return Result<void>::Success();
}

bool HostNativeClaimOwner::AdmitsNewUses() const noexcept {
    const auto& set = _recipe->Set;
    return _physicalHeld && set->_publicationOwner->Validate(*set, Gate().get()) &&
        std::all_of(set->Entries().begin(), set->Entries().end(), [](const auto& entry) {
            return entry.NativeAdmissionValid(entry.Grant.get());
        });
}

bool HostNativeClaimOwner::Covers(const HostNativeGrantUse& use) const noexcept {
    if (use.Mode != CommandAccessMode::Read && use.Mode != CommandAccessMode::Write) return false;
    for (const auto& entry : _recipe->Set->Entries())
        if (entry.Grant == use.Grant) return use.Mode == CommandAccessMode::Read || (!entry.StableView && entry.WriteMask != 0);
    return false;
}

Result<HostResolvedGrant> HostNativeClaimOwner::ResolveGrant(TyeAbiOpaqueHandle handle) const {
    for (const auto& entry : _recipe->Set->Entries()) {
        if (handle.Provider && handle.Generation && handle.Provider == entry.Handle.Provider &&
            handle.Index == entry.Handle.Index && handle.Generation == entry.Handle.Generation) {
            return Result<HostResolvedGrant>::Success({
                {entry.Grant, entry.Mode ? CommandAccessMode::Write : CommandAccessMode::Read},
                entry.End - entry.Begin, entry.LayoutRevision, entry.Mode, entry.StableView});
        }
    }
    return Result<HostResolvedGrant>::Failure("access.grant_not_admitted", "The handle is not in this invocation's captured grants.");
}

bool HostNativeClaimOwner::Overlaps(const HostNativeGrantUse& a, const HostNativeGrantUse& b) const noexcept {
    const HostCommandAccessGrantSet::Entry *left = nullptr, *right = nullptr;
    for (const auto& entry : _recipe->Set->Entries()) {
        if (entry.Grant == a.Grant) left = &entry;
        if (entry.Grant == b.Grant) right = &entry;
    }
    return left && right && left->Accesses[0].Key == right->Accesses[0].Key &&
        ((left->ReadMask | left->WriteMask) & (right->ReadMask | right->WriteMask)) != 0;
}

Result<HostNativeBatchView> HostNativeClaimOwner::View(const HostNativeGrantUse& use,
    std::uint64_t offset, std::uint64_t bytes) const {
    using Output = Result<HostNativeBatchView>;
    if (!Covers(use)) return Output::Failure("access.mode_denied", "The original grant does not cover this access mode.");
    for (const auto& entry : _recipe->Set->Entries()) {
        if (entry.Grant != use.Grant) continue;
        if (entry.StableView) return Output::Failure("access.representation_mismatch", "View grants cannot expose native bytes.");
        if (entry.AdmitGuard) return Output::Failure("access.guard_required", "Resource bytes require the original guard.");
        const auto extent = entry.End - entry.Begin;
        if (!bytes || offset > extent || bytes > extent - offset)
            return Output::Failure("access.borrow_range_invalid", "The batch exceeds the immutable native grant.");
        const auto* data = entry.NativeBase + entry.Begin + offset;
        return Output::Success({{}, data, use.Mode == CommandAccessMode::Write ? const_cast<std::byte*>(data) : nullptr,
            bytes, entry.LayoutRevision});
    }
    return Output::Failure("access.grant_not_admitted", "The grant is not in this admission.");
}

Result<BudgetReservation> HostNativeClaimOwner::ReserveStorage(std::size_t bytes) const {
    const auto& set = _recipe->Set;
    auto reserved = set->_ledger->Reserve({BudgetSubsystem::Graph, BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated, bytes, set->_ledger->Config().GraphEstimateVersion,
        {CanonicalAccessDomain, set->Directory(), 1}});
    if (!reserved) return reserved;
    auto committed = reserved.Value().Commit();
    if (!committed) return Result<BudgetReservation>::Failure(committed.GetError());
    return reserved;
}

void HostGuardUseSet::Close() noexcept {
    for (auto& use : Uses) {
        if (use.Occupation) use.Entry.EndGuardOccupation(use.Occupation.get());
        use.Occupation.reset(); use.Route.reset();
    }
}

Result<std::shared_ptr<HostGuardUseSet>> HostNativeClaimOwner::PrepareGuardUses(std::span<const HostNativeGrantUse> uses) const {
    using Output = Result<std::shared_ptr<HostGuardUseSet>>;
    if (uses.size() > 64) return Output::Failure("access.use_capacity", "Resource delegation is bounded before allocation.");
    if (std::none_of(uses.begin(), uses.end(), [&](const auto& use) {
        return std::any_of(_recipe->Set->Entries().begin(), _recipe->Set->Entries().end(),
            [&](const auto& entry) { return entry.Grant == use.Grant && entry.AdmitGuard; });
    })) return Output::Success({});
    auto budget = ReserveStorage(sizeof(HostGuardUseSet) + uses.size() * sizeof(HostGuardUseSet::Use));
    if (!budget) return Output::Failure(budget.GetError());
    auto result = std::make_shared<HostGuardUseSet>(); result->Budget = std::move(budget).Value();
    result->Uses.reserve(uses.size());
    for (const auto& use : uses) {
        if (!Covers(use)) return Output::Failure("access.mode_denied", "Delegation exceeds the original grant.");
        const auto& entries = _recipe->Set->Entries();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            if (entry.Grant != use.Grant || !entry.AdmitGuard) continue;
            auto prior = std::find_if(result->Uses.begin(), result->Uses.end(),
                [&](const auto& own) { return own.Entry.Accesses[0].Key == entry.Accesses[0].Key; });
            // Preserve each grant's representation route, sharing only the
            // physical occupation. A writer alias must not replace ViewKey.
            if (prior != result->Uses.end()) {
                result->Uses.push_back({_guards[i], prior->Occupation, entry});
                continue;
            }
            auto selected = i;
            auto mode = use.Mode;
            for (const auto& other : uses) if (other.Mode == CommandAccessMode::Write && Overlaps(use, other)) {
                mode = CommandAccessMode::Write;
                for (std::size_t j = 0; j < entries.size(); ++j) if (entries[j].Grant == other.Grant) selected = j;
            }
            const auto& route = _guards[selected];
            if (!route) return Output::Failure("access.invocation_closed", "The original Resource route has ended.");
            const auto& set = _recipe->Set;
            const auto owner = set->Owner(); const auto scope = set->Scope(); const auto command = set->Command();
            const HostBorrowIdentity origin{_invocation, _execution, _plan, _partition, _epoch,
                command.Host, command.Slot, command.Generation, owner.Module.Index, owner.Module.Generation,
                owner.CodeGeneration, static_cast<std::uint32_t>(scope.Kind), scope.Identity, scope.Generation};
            auto occupation = entries[selected].ReserveGuard(route.get(), mode, origin);
            if (!occupation) return Output::Failure(occupation.GetError());
            result->Uses.push_back({_guards[i], std::move(occupation).Value(), entry});
        }
    }
    return Output::Success(std::move(result));
}

Result<HostNativeBatchView> HostNativeClaimOwner::BorrowTaskGuard(const HostNativeGrantUse& use,
    const std::shared_ptr<HostGuardUseSet>& guards, const HostBorrowIdentity& identity,
    std::uint64_t offset, std::uint64_t bytes, HostAccessGuardToken& token) const {
    using Output = Result<HostNativeBatchView>;
    for (const auto& entry : _recipe->Set->Entries()) {
        if (entry.Grant != use.Grant || !entry.AdmitGuard) continue;
        if (entry.StableView) return Output::Failure("access.representation_mismatch", "View grants cannot expose native Task bytes.");
        if (!Covers(use) || !guards || !bytes || offset > entry.End - entry.Begin || bytes > entry.End - entry.Begin - offset)
            return Output::Failure("access.borrow_range_invalid", "Task batch exceeds the admitted Resource grant.");
        for (const auto& original : guards->Uses) if (original.Entry.Grant == use.Grant && original.Occupation) {
            auto borrowed = original.Entry.BorrowTaskGuard(original.Route.get(), original.Occupation, identity, use.Mode);
            if (!borrowed) return Output::Failure(borrowed.GetError());
            const auto& view = borrowed.Value();
            if (!view.Data || offset > view.Bytes || bytes > view.Bytes - offset) {
                static_cast<void>(original.Entry.ReleaseTaskGuard(original.Route.get(), view.Token, identity));
                return Output::Failure("access.guard_layout_mismatch", "Original guard does not cover Task batch.");
            }
            token = view.Token;
            return Output::Success({{}, view.Data + offset, use.Mode == CommandAccessMode::Write ?
                const_cast<std::byte*>(view.Data + offset) : nullptr, bytes, entry.LayoutRevision});
        }
        return Output::Failure("access.invocation_closed", "Task Resource occupation ended.");
    }
    return View(use, offset, bytes);
}

Result<void> HostNativeClaimOwner::ReleaseTaskGuard(const HostNativeGrantUse& use,
    const std::shared_ptr<HostGuardUseSet>& guards, const HostBorrowIdentity& identity, HostAccessGuardToken token) const {
    if (!token.Id) return Result<void>::Success();
    if (guards) for (const auto& original : guards->Uses) {
        if (original.Entry.Grant == use.Grant && original.Route)
            return original.Entry.ReleaseTaskGuard(original.Route.get(), token, identity);
    }
    return Result<void>::Failure("access.borrow_stale", "The Task Resource route is no longer active.");
}

Result<TyeAbiResourceViewV1> HostNativeClaimOwner::BorrowTaskView(const HostNativeGrantUse& use,
    const std::shared_ptr<HostGuardUseSet>& guards, const HostBorrowIdentity& identity) const {
    if (Covers(use) && use.Mode == CommandAccessMode::Read && guards)
        for (const auto& original : guards->Uses)
            if (original.Entry.Grant == use.Grant && original.Entry.StableView && original.Route && original.Occupation)
                return original.Entry.BorrowTaskViewGuard(original.Route.get(), original.Occupation, identity);
    return Result<TyeAbiResourceViewV1>::Failure("access.representation_mismatch", "Task View requires its captured View grant and occupation.");
}

Result<TyeAbiResourceViewV1> HostNativeClaimOwner::QueryTaskView(const HostNativeGrantUse& use,
    const std::shared_ptr<HostGuardUseSet>& guards, const HostBorrowIdentity& identity, HostAccessGuardToken token) const {
    if (guards) for (const auto& original : guards->Uses)
        if (original.Entry.Grant == use.Grant && original.Entry.StableView && original.Route && original.Occupation)
            return original.Entry.QueryTaskViewGuard(original.Route.get(), token, identity);
    return Result<TyeAbiResourceViewV1>::Failure("access.borrow_stale", "Task View route has ended.");
}

namespace {
Result<TyeResourceBorrowViewV1> RestrictResourceQuery(Result<TyeResourceBorrowViewV1> result,
    CommandAccessMode mode, std::uint64_t offset, std::uint64_t bytes, std::uint64_t layout) {
    using Output = Result<TyeResourceBorrowViewV1>;
    if (!result) return result;
    auto view = result.Value();
    if (!view.ReadData || !bytes || offset > view.ByteExtent || bytes > view.ByteExtent - offset ||
        view.Mode != static_cast<std::uint32_t>(mode) ||
        (mode == CommandAccessMode::Write && !view.WriteData))
        return Output::Failure("access.guard_layout_mismatch", "Active Resource guard no longer covers the original borrow.");
    view.ReadData = static_cast<const std::byte*>(view.ReadData) + offset;
    view.WriteData = mode == CommandAccessMode::Write ? const_cast<void*>(view.ReadData) : nullptr;
    view.ByteExtent = bytes; view.LayoutRevision = layout;
    return Output::Success(view);
}
}

bool HostNativeClaimOwner::IsResourceNative(const HostNativeGrantUse& use) const noexcept {
    for (const auto& entry : _recipe->Set->Entries())
        if (entry.Grant == use.Grant) return !entry.StableView && entry.QueryTaskNativeGuard;
    return false;
}

Result<TyeResourceBorrowViewV1> HostNativeClaimOwner::QueryTaskResource(const HostNativeGrantUse& use,
    const std::shared_ptr<HostGuardUseSet>& guards, const HostBorrowIdentity& identity,
    HostAccessGuardToken token, std::uint64_t offset, std::uint64_t bytes) const {
    if (guards) for (const auto& original : guards->Uses) {
        const auto& entry = original.Entry;
        if (entry.Grant == use.Grant && !entry.StableView && entry.QueryTaskNativeGuard && original.Route && original.Occupation)
            return RestrictResourceQuery(entry.QueryTaskNativeGuard(original.Route.get(), token, identity),
                use.Mode, offset, bytes, entry.LayoutRevision);
    }
    return Result<TyeResourceBorrowViewV1>::Failure("access.borrow_stale", "The native Resource Task route has ended.");
}

Result<TyeResourceBorrowViewV1> HostNativeCommandInvocation::QueryResource(HostNativeBorrowToken token) {
    using Output = Result<TyeResourceBorrowViewV1>;
    if (!_active || token.Invocation != _invocation || !token.Sequence)
        return Output::Failure("access.borrow_stale", "The Resource borrow belongs to another or finished callback.");
    for (const auto& borrow : _borrows) if (borrow.Sequence == token.Sequence && !borrow.View) {
        const auto& entry = _recipe->Set->Entries()[borrow.Entry];
        if (entry.StableView || !entry.QueryNativeGuard || !borrow.Guard.Id || !_guards[borrow.Entry]) break;
        return RestrictResourceQuery(entry.QueryNativeGuard(_guards[borrow.Entry].get(), borrow.Guard),
            borrow.Mode, borrow.Offset, borrow.Bytes, entry.LayoutRevision);
    }
    return Output::Failure("access.borrow_stale", "Only the original live Resource native borrow is queryable.");
}

Result<void> HostNativeCommandInvocation::CheckDelegation(std::span<const HostNativeGrantUse> uses) const {
    if (!_active) return Result<void>::Failure("access.invocation_closed", "Native delegation requires the active callback.");
    if (uses.size() > 64) return Result<void>::Failure("access.use_capacity", "The immutable delegation is bounded to 64 grants.");
    for (const auto& use : uses) {
        if (!_claim->Covers(use)) return Result<void>::Failure("access.mode_denied", "A delegation exceeds the parent grant.");
        for (const auto& borrow : _borrows) {
            if (!borrow.Sequence) continue;
            const HostNativeGrantUse other{_recipe->Set->Entries()[borrow.Entry].Grant, borrow.Mode};
            if (_claim->Overlaps(use, other) && (use.Mode == CommandAccessMode::Write || other.Mode == CommandAccessMode::Write))
                return Result<void>::Failure("access.borrow_busy", "Release the conflicting parent batch before delegation.");
        }
    }
    return Result<void>::Success();
}

Result<void> HostNativeCommandInvocation::Claim(LogicalCommandId command, ModuleGenerationOwner owner,
    AsyncScopeIdentity scope, std::uint64_t execution, std::uint64_t plan, std::uint64_t partition, std::uint64_t epoch) {
    if (_active || command != _recipe->Set->Command() || owner != _recipe->Set->Owner() ||
        scope != _recipe->Set->Scope() || !epoch)
        return Result<void>::Failure("access.invocation_identity_mismatch", "The callback must match its exact compiled Command and scope.");
    // Reference count decides storage reuse only, never physical use exit.
    // A retained old owner remains unchanged even after its uses have settled.
    const bool reusable = _claim.use_count() == 1;
    auto next = _claim;
    if (!reusable) {
        auto prepared = HostNativeClaimOwner::Create(_recipe);
        if (!prepared) return Result<void>::Failure(prepared.GetError());
        next = std::move(prepared).Value();
    }
    // Prepare original-owner routes before exposing callback authority. Guard
    // route destruction and rollback run outside the publication gate.
    std::array<std::shared_ptr<void>, 64> preparedGuards;
    auto claimed = [&]() -> Result<void> {
        PublicationVisibilityGuard visibility(next->Gate());
        auto native = next->Claim(command, owner, scope, execution, plan, partition, epoch);
        if (!native) return native;
        for (std::size_t i = 0; i < _recipe->Set->Entries().size(); ++i) {
            const auto& entry = _recipe->Set->Entries()[i];
            if (!entry.AdmitGuard) continue;
            auto admitted = entry.AdmitGuard(entry.Grant.get(), execution, epoch);
            if (!admitted) { next->CloseCommand(); return Result<void>::Failure(admitted.GetError()); }
            preparedGuards[i] = std::move(admitted).Value();
        }
        return Result<void>::Success();
    }();
    if (!claimed) return claimed;
    _guards = std::move(preparedGuards);
    next->_guards = _guards;
    _claim = std::move(next); // old owner destructs outside publication gate
    _invocation = _claim->_invocation; _nextBorrow = 1; _active = true;
    return Result<void>::Success();
}

void HostNativeCommandInvocation::Finish() noexcept {
    if (!_active) return;
    _active = false; // module ReleaseGuard cannot reenter an ending invocation
    for (auto& borrow : _borrows) {
        if (borrow.Sequence && borrow.Guard.Id) {
            const auto& entry = _recipe->Set->Entries()[borrow.Entry];
            static_cast<void>(entry.ReleaseGuard(_guards[borrow.Entry].get(), borrow.Guard));
        }
    }
    for (auto& borrow : _borrows) borrow = {};
    _claim->CloseCommand();
    for (auto& guard : _claim->_guards) guard.reset();
    for (auto& guard : _guards) guard.reset();
    _invocation = 0;
}

Result<HostNativeBatchView> HostNativeCommandInvocation::Borrow(const void* grant, std::uint64_t offset,
    std::uint64_t bytes, CommandAccessMode mode) {
    using Output = Result<HostNativeBatchView>;
    if (!_active) return Output::Failure("access.invocation_closed", "Borrow requires the active callback.");
    const auto entries = _recipe->Set->Entries();
    const auto entry = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.Grant.get() == grant; });
    if (entry == entries.end()) return Output::Failure("access.grant_not_admitted", "This grant was not captured by the current invocation.");
    if (entry->StableView) return Output::Failure("access.representation_mismatch", "Stable View cannot be flattened into a byte batch.");
    if ((mode != CommandAccessMode::Read && mode != CommandAccessMode::Write) ||
        (mode == CommandAccessMode::Write && !entry->WriteMask))
        return Output::Failure("access.mode_denied", "Read authority cannot produce writable bytes.");
    const auto extent = entry->End - entry->Begin;
    if (!bytes || offset > extent || bytes > extent - offset)
        return Output::Failure("access.borrow_range_invalid", "The byte batch must remain within the captured grant.");
    for (const auto& borrow : _borrows) {
        if (!borrow.Sequence) continue;
        const auto& other = entries[borrow.Entry];
        if (other.Accesses[0].Key == entry->Accesses[0].Key &&
            ((other.ReadMask | other.WriteMask) & (entry->ReadMask | entry->WriteMask)) &&
            (borrow.Mode == CommandAccessMode::Write || mode == CommandAccessMode::Write))
            return Output::Failure("access.borrow_busy", "A conflicting batch in this invocation must be released first.");
    }
    auto free = std::find_if(_borrows.begin(), _borrows.end(), [](const auto& b) { return !b.Sequence; });
    if (free == _borrows.end() || !_nextBorrow)
        return Output::Failure("access.borrow_capacity", "The bounded callback borrow ledger is exhausted.");
    const auto index = static_cast<std::size_t>(entry - entries.begin());
    HostAccessGuardToken guard;
    const std::byte* data = nullptr;
    if (entry->AdmitGuard) {
        auto borrowed = entry->BorrowGuard(_guards[index].get(), mode);
        if (!borrowed) return Output::Failure(borrowed.GetError());
        guard = borrowed.Value().Token;
        if (!borrowed.Value().Data || offset > borrowed.Value().Bytes || bytes > borrowed.Value().Bytes - offset) {
            static_cast<void>(entry->ReleaseGuard(_guards[index].get(), guard));
            return Output::Failure("access.guard_layout_mismatch", "The original guard does not cover the compiled extent.");
        }
        data = borrowed.Value().Data + offset;
    } else data = entry->NativeBase + entry->Begin + offset;
    const auto sequence = TakeIdentity(_nextBorrow);
    *free = {index, sequence, mode, guard, false, offset, bytes};
    return Output::Success({{_invocation, sequence}, data,
        mode == CommandAccessMode::Write ? const_cast<std::byte*>(data) : nullptr, bytes, entry->LayoutRevision});
}

Result<void> HostNativeCommandInvocation::Release(HostNativeBorrowToken token) {
    if (!_active || token.Invocation != _invocation || !token.Sequence)
        return Result<void>::Failure("access.borrow_stale", "The borrow belongs to another or finished callback.");
    const auto found = std::find_if(_borrows.begin(), _borrows.end(), [&](const auto& b) { return b.Sequence == token.Sequence; });
    if (found == _borrows.end() || found->View) return Result<void>::Failure("access.borrow_stale", "The native batch was already released or belongs to a View.");
    if (found->Guard.Id) {
        const auto& entry = _recipe->Set->Entries()[found->Entry];
        auto released = entry.ReleaseGuard(_guards[found->Entry].get(), found->Guard);
        if (!released) return released;
    }
    *found = {};
    return Result<void>::Success();
}

Result<TyeAbiResourceViewV1> HostNativeCommandInvocation::BorrowView(const void* grant) {
    using Output = Result<TyeAbiResourceViewV1>;
    if (!_active) return Output::Failure("access.invocation_closed", "View requires the active callback.");
    const auto entries = _recipe->Set->Entries();
    const auto entry = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.Grant.get() == grant; });
    if (entry == entries.end() || !entry->StableView)
        return Output::Failure("access.representation_mismatch", "Only the captured Stable View grant can export arrays.");
    for (const auto& borrow : _borrows) if (borrow.Sequence && borrow.Mode == CommandAccessMode::Write &&
        entries[borrow.Entry].Accesses[0].Key == entry->Accesses[0].Key)
        return Output::Failure("access.borrow_busy", "The original resource has an active writer.");
    auto free = std::find_if(_borrows.begin(), _borrows.end(), [](const auto& b) { return !b.Sequence; });
    if (free == _borrows.end() || !_nextBorrow) return Output::Failure("access.borrow_capacity", "The callback ledger is full.");
    const auto index = static_cast<std::size_t>(entry - entries.begin());
    // Reserve the SAME ledger before calling module Export. No public Batch token
    // is minted; Sequence only marks this bounded slot occupied during preparation.
    *free = {index, TakeIdentity(_nextBorrow), CommandAccessMode::Read, {}, true};
    auto view = entry->BorrowViewGuard(_guards[index].get());
    if (!view) { *free = {}; return view; }
    free->Guard = {view.Value().Token.Id, view.Value().Token.Provider};
    return view;
}

Result<TyeAbiResourceViewV1> HostNativeCommandInvocation::QueryView(TyeAbiResourceViewTokenV1 token) {
    using Output = Result<TyeAbiResourceViewV1>;
    if (!_active || !token.Id) return Output::Failure("access.borrow_stale", "View callback has ended.");
    for (const auto& borrow : _borrows) if (borrow.Sequence && borrow.View &&
        borrow.Guard.Id == token.Id && borrow.Guard.Provider == token.Provider) {
        const auto& entry = _recipe->Set->Entries()[borrow.Entry];
        return entry.QueryViewGuard(_guards[borrow.Entry].get(), borrow.Guard);
    }
    return Output::Failure("access.borrow_stale", "The original View token was not borrowed by this invocation.");
}

Result<void> HostNativeCommandInvocation::ReleaseView(TyeAbiResourceViewTokenV1 token) {
    if (!_active || !token.Id) return Result<void>::Failure("access.borrow_stale", "View callback has ended.");
    for (auto& borrow : _borrows) if (borrow.Sequence && borrow.View &&
        borrow.Guard.Id == token.Id && borrow.Guard.Provider == token.Provider) {
        const auto& entry = _recipe->Set->Entries()[borrow.Entry];
        const auto guard = borrow.Guard;
        borrow.Guard = {}; // claim cleanup before calling module ReleaseGuard
        auto result = entry.ReleaseGuard(_guards[borrow.Entry].get(), guard);
        if (!result) { borrow.Guard = guard; return result; }
        borrow = {};
        return Result<void>::Success();
    }
    return Result<void>::Failure("access.borrow_stale", "The original View token is not active in this invocation.");
}

namespace {

struct InvocationState final {
    struct TriggerClaimEntry final {
        AsyncTriggerClaim Claim;
        AsyncTriggerOutcome Outcome;
    };

    CommandRunContext* Context = nullptr;
    AsyncCommandInvocationBinding Binding;
    std::vector<AsyncResultBorrow> Borrows;
    std::vector<TriggerClaimEntry> TriggerClaims;
    std::vector<AsyncLocalStateClaim> LocalClaims;
    std::vector<AsyncTaskGroupHandle> ChildGroups;
    bool NativeClaimed = false;
    bool InCallback = false;
    HostCallbackRequestWindow Requests;
    const HostCommandPlacementGrant* CallbackPlacement = nullptr;
    std::uint64_t TaskInvocationIdentity = 0;
    const HostCallbackExecutionScope* CallbackExecution = nullptr;

    static constexpr std::size_t MaximumBorrows = 256;
    static constexpr std::size_t MaximumTriggerClaims = 64;
    static constexpr std::size_t MaximumLocalClaims = 64;
};

thread_local InvocationState* ActiveInvocation = nullptr;
std::atomic<void (*)(void*) noexcept> ExternalArmAcceptedHook{nullptr};
std::atomic<void*> ExternalArmAcceptedHookContext{nullptr};
std::atomic<bool> FailNextCompletionPayloadCopyFlag{false};
std::atomic<bool> FailNextCallbackLedgerReservationFlag{false};
std::atomic<bool> FailNextTriggerClaimLedgerPublishFlag{false};
std::atomic<bool> FailNextResultBorrowLedgerPublishFlag{false};
std::atomic<bool> FailNextLocalClaimLedgerPublishFlag{false};
std::atomic<bool> FailNextChildGroupLedgerPublishFlag{false};

bool ConsumeFault(std::atomic<bool>& flag) noexcept {
    return flag.exchange(false, std::memory_order_acq_rel);
}

template <typename T>
bool LedgerHasCapacity(
    const std::vector<T>& ledger,
    std::size_t maximum,
    std::atomic<bool>& fault) noexcept {
    return !ConsumeFault(fault) && ledger.size() < maximum;
}

bool IsCurrentInvocation(const void* context) noexcept {
    return !AsyncTaskGroupRuntime::HasActiveTaskInvocation() && ActiveInvocation &&
        ActiveInvocation->Requests.IsOpen() && ActiveInvocation->Context == context &&
        ActiveInvocation->CallbackExecution && ActiveInvocation->CallbackExecution->IsCurrent();
}

Result<InvocationState*> FindInvocation(CommandRunContext& context) noexcept {
    if (!IsCurrentInvocation(&context)) {
        return Result<InvocationState*>::Failure(
            "async.command_context_unbound",
            "Async command operations require the currently executing Host callback.");
    }
    return Result<InvocationState*>::Success(ActiveInvocation);
}

void SetCError(
    TyeAbiModuleError* error,
    const char* code,
    const char* message) noexcept {
    if (error == nullptr) return;
    *error = {};
    const auto copy = [](char* target, std::size_t capacity,
                         const char* source) noexcept {
        if (target == nullptr || source == nullptr || capacity == 0) return;
        const auto size = std::min(std::strlen(source), capacity - 1);
        std::memcpy(target, source, size);
        target[size] = '\0';
    };
    copy(error->Code, TYE_ABI_MODULE_ERROR_CODE_CAPACITY, code);
    copy(error->Message, TYE_ABI_MODULE_ERROR_MESSAGE_CAPACITY, message);
}

void SetCError(TyeAbiModuleError* error, const Error& source) noexcept {
    if (error) source.WriteToBuffers(error->Code, error->Message);
}

AsyncWorkToken ToWork(TyeAbiOpaqueHandle value) noexcept {
    return AsyncWorkToken{value.Index, value.Generation, value.Provider};
}

TyeAbiOpaqueHandle FromWork(AsyncWorkToken value) noexcept {
    return TyeAbiOpaqueHandle{value.Index, value.Generation, value.Provider};
}

AsyncTriggerBindingHandle ToTrigger(TyeAbiOpaqueHandle value) noexcept {
    return AsyncTriggerBindingHandle{
        value.Index, value.Generation, value.Provider};
}

TyeAbiOpaqueHandle FromTrigger(AsyncTriggerBindingHandle value) noexcept {
    return TyeAbiOpaqueHandle{value.Index, value.Generation, value.Provider};
}

AsyncResultHandle ToResult(TyeAbiOpaqueHandle value) noexcept {
    return AsyncResultHandle{value.Index, value.Generation, value.Provider};
}

TyeAbiOpaqueHandle FromResult(AsyncResultHandle value) noexcept {
    return TyeAbiOpaqueHandle{value.Index, value.Generation, value.Provider};
}

AsyncLocalStateHandle ToLocal(TyeAbiOpaqueHandle value) noexcept {
    return AsyncLocalStateHandle{value.Index, value.Generation, value.Provider};
}

TyeAbiOpaqueHandle FromLocal(AsyncLocalStateHandle value) noexcept {
    return TyeAbiOpaqueHandle{value.Index, value.Generation, value.Provider};
}

AsyncTaskGroupHandle ToGroup(TyeAbiOpaqueHandle value) noexcept {
    return AsyncTaskGroupHandle{value.Index, value.Generation, value.Provider};
}

TyeAbiOpaqueHandle FromGroup(AsyncTaskGroupHandle value) noexcept {
    return TyeAbiOpaqueHandle{value.Index, value.Generation, value.Provider};
}

TyeAbiTaskHandle FromTask(AsyncTaskHandle value) noexcept {
    return TyeAbiTaskHandle{
        FromGroup(value.Group), value.Index, value.Generation};
}

Result<InvocationState*> FindInvocation(void* opaque) noexcept {
    const auto identity = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(opaque));
    if (identity == 0 || ActiveInvocation == nullptr ||
        ActiveInvocation->TaskInvocationIdentity != identity) {
        return Result<InvocationState*>::Failure("async.command_context_unbound",
            "The ABI callback has no active Command context.");
    }
    return FindInvocation(*ActiveInvocation->Context);
}

bool MatchesLocalExecution(
    const InvocationState& invocation,
    const AsyncLocalStateSnapshot& state) noexcept {
    return state.Owner == invocation.Binding.Owner &&
           state.World == invocation.Binding.World &&
           state.Command == invocation.Binding.Node.Origin &&
           state.ExecutionSet == invocation.Binding.ExecutionSet &&
           state.PlanGeneration == invocation.Binding.PlanGeneration &&
           state.Partition == invocation.Binding.Partition;
}

bool IsChildGroup(
    const InvocationState& invocation,
    AsyncTaskGroupHandle group) noexcept {
    return std::find(
               invocation.ChildGroups.begin(),
               invocation.ChildGroups.end(), group) !=
           invocation.ChildGroups.end();
}

bool AccessWithin(
    const AsyncAccessPartition& child,
    const AsyncAccessPartition& parent) noexcept {
    const bool modeWithin = child.Mode == CommandAccessMode::Read ||
                            parent.Mode == CommandAccessMode::Write;
    return child.Key == parent.Key && modeWithin &&
           child.Begin >= parent.Begin && child.End <= parent.End;
}

class CAbiCompletionDispatcher final {
public:
    Result<void> Register(
        const std::shared_ptr<AsyncExecutionRuntime>& runtime) noexcept {
        if (runtime == nullptr || runtime->Provider() == 0) {
            return Result<void>::Failure(
                "async.completion_runtime_invalid",
                "The completion dispatcher requires a live Host runtime.");
        }
        try {
            std::scoped_lock lock(_mutex);
            const auto provider = runtime->Provider();
            const auto found = _runtimes.find(provider);
            if (found != _runtimes.end()) {
                const auto existing = found->second.lock();
                if (existing != nullptr && existing != runtime) {
                    return Result<void>::Failure(
                        "async.completion_provider_collision",
                        "A completion provider is already owned by another live runtime.");
                }
                found->second = runtime;
                return Result<void>::Success();
            }
            if (_runtimes.size() == RuntimeCapacity) {
                for (auto iterator = _runtimes.begin();
                     iterator != _runtimes.end();) {
                    if (iterator->second.expired()) {
                        iterator = _runtimes.erase(iterator);
                    } else {
                        ++iterator;
                    }
                }
            }
            if (_runtimes.size() == RuntimeCapacity) {
                return Result<void>::Failure(
                    "async.completion_dispatch_capacity_exhausted",
                    "The bounded Host completion dispatcher is full.");
            }
            _runtimes.emplace(provider, runtime);
            return Result<void>::Success();
        } catch (...) {
            return Result<void>::Failure(
                "async.completion_dispatch_allocation_failed",
                "The Host could not retain the completion runtime route.");
        }
    }

    Result<std::shared_ptr<AsyncExecutionRuntime>> Resolve(
        AsyncWorkToken work) noexcept {
        if (!work.IsValid()) {
            return Result<std::shared_ptr<AsyncExecutionRuntime>>::Failure(
                "async.completion_token_stale",
                "Completion references an invalid WorkToken.");
        }
        try {
            std::scoped_lock lock(_mutex);
            const auto found = _runtimes.find(work.Provider);
            if (found == _runtimes.end()) {
                return Result<std::shared_ptr<AsyncExecutionRuntime>>::Failure(
                    "async.completion_runtime_retired",
                    "The WorkToken completion runtime has retired.");
            }
            auto runtime = found->second.lock();
            if (runtime == nullptr) {
                _runtimes.erase(found);
                return Result<std::shared_ptr<AsyncExecutionRuntime>>::Failure(
                    "async.completion_runtime_retired",
                    "The WorkToken completion runtime has retired.");
            }
            return Result<std::shared_ptr<AsyncExecutionRuntime>>::Success(
                std::move(runtime));
        } catch (...) {
            return Result<std::shared_ptr<AsyncExecutionRuntime>>::Failure(
                "async.completion_dispatch_failed",
                "The Host completion dispatcher could not resolve the WorkToken.");
        }
    }

private:
    static constexpr std::size_t RuntimeCapacity = 4096;
    std::mutex _mutex;
    std::unordered_map<
        std::uint64_t,
        std::weak_ptr<AsyncExecutionRuntime>> _runtimes;
};

CAbiCompletionDispatcher& CompletionDispatcher() noexcept {
    static CAbiCompletionDispatcher dispatcher;
    return dispatcher;
}

Result<AsyncResultPayload> CopyCompletionPayload(
    std::uint64_t type,
    std::uint32_t version,
    const void* data,
    std::uint64_t size) {
    if (FailNextCompletionPayloadCopyFlag.exchange(
            false, std::memory_order_acq_rel)) {
        return Result<AsyncResultPayload>::Failure(
            "async.result_payload_allocation_failed",
            "The Host could not copy the ABI completion payload.");
    }
    if (size > std::numeric_limits<std::size_t>::max() ||
        (data == nullptr && size != 0)) {
        return Result<AsyncResultPayload>::Failure(
            "async.result_payload_invalid",
            "The ABI completion payload is not a valid byte range.");
    }
    try {
        AsyncResultPayload payload;
        payload.Type = static_cast<TypeId>(type);
        payload.Version = version;
        if (size != 0) {
            const auto* bytes = static_cast<const std::byte*>(data);
            payload.Bytes.assign(
                bytes, bytes + static_cast<std::size_t>(size));
        }
        return Result<AsyncResultPayload>::Success(std::move(payload));
    } catch (...) {
        return Result<AsyncResultPayload>::Failure(
            "async.result_payload_allocation_failed",
            "The Host could not copy the ABI completion payload.");
    }
}

Result<AsyncLocalStateSnapshot> FindLocalState(
    InvocationState& invocation,
    TyeAbiOpaqueHandle state) {
    auto queried = invocation.Binding.Runtime->ObserveLocalState(
        ToLocal(state), invocation.Binding.Owner, invocation.Binding.World,
        invocation.Binding.Node.Origin);
    if (!queried) return queried;
    if (!MatchesLocalExecution(invocation, queried.Value())) {
        return Result<AsyncLocalStateSnapshot>::Failure(
            "async.local_execution_mismatch",
            "The LocalState belongs to another execution publication.");
    }
    return queried;
}

Result<AsyncTriggerBindingHandle> FindTriggerBinding(
    InvocationState& invocation,
    TyeAbiOpaqueHandle requested) {
    const auto handle = ToTrigger(requested);
    for (const auto& producer : invocation.Binding.Producers) {
        if (producer.Binding == handle) {
            return Result<AsyncTriggerBindingHandle>::Success(handle);
        }
    }
    for (const auto& target : invocation.Binding.Targets) {
        if (target.Binding == handle) {
            return Result<AsyncTriggerBindingHandle>::Success(handle);
        }
    }
    return Result<AsyncTriggerBindingHandle>::Failure(
        "async.command_trigger_mismatch",
        "The ABI callback referenced a Trigger outside this Command closure.");
}

Result<const AsyncCommandTargetBinding*> FindTriggerTarget(
    InvocationState& invocation,
    TypeId trigger) {
    const auto found = std::find_if(
        invocation.Binding.Targets.begin(), invocation.Binding.Targets.end(),
        [&](const auto& candidate) {
            return candidate.Trigger == trigger &&
                   candidate.Target == invocation.Binding.Node;
        });
    if (found == invocation.Binding.Targets.end()) {
        return Result<const AsyncCommandTargetBinding*>::Failure(
            "async.command_trigger_target_mismatch",
            "The Trigger is not bound to the currently executing Target Command.");
    }
    const auto& selected = found->SelectedOccurrence;
    if (found->OccurrenceConsumed || selected.Binding != found->Binding ||
        selected.State != AsyncTriggerState::Open || selected.Sequence == 0) {
        return Result<const AsyncCommandTargetBinding*>::Failure(
            "async.trigger_occurrence_unavailable",
            "No unconsumed occurrence was selected for this callback.");
    }
    return Result<const AsyncCommandTargetBinding*>::Success(&*found);
}

bool SameTriggerClaim(
    const AsyncTriggerClaim& left,
    const AsyncTriggerClaim& right) noexcept {
    return left.Binding == right.Binding && left.Target == right.Target &&
           left.Sequence == right.Sequence &&
           left.ClaimRevision == right.ClaimRevision;
}

bool SameLocalClaim(
    const AsyncLocalStateClaim& left,
    const AsyncLocalStateClaim& right) noexcept {
    return left.State == right.State &&
           left.StateRevision == right.StateRevision &&
           left.ClaimRevision == right.ClaimRevision;
}

std::uint32_t CAbiScopeKind(AsyncScopeKind kind) noexcept {
    switch (kind) {
        case AsyncScopeKind::World: return TYE_ABI_ASYNC_SCOPE_WORLD;
        case AsyncScopeKind::Static: return TYE_ABI_ASYNC_SCOPE_STATIC;
        case AsyncScopeKind::Core: return TYE_ABI_ASYNC_SCOPE_CORE;
        case AsyncScopeKind::Invalid: return TYE_ABI_ASYNC_SCOPE_INVALID;
    }
    return TYE_ABI_ASYNC_SCOPE_INVALID;
}

void FillExecutionScope(
    TyeAbiExecutionIdentity& execution,
    AsyncScopeIdentity scope) noexcept {
    execution.AsyncScope.Kind = CAbiScopeKind(scope.Kind);
    execution.AsyncScope.Identity = scope.Identity;
    execution.AsyncScope.Generation = scope.Generation;
    if (scope.Kind == AsyncScopeKind::World) {
        execution.World = TyeAbiHandle{
            static_cast<std::uint32_t>(scope.Identity),
            static_cast<std::uint32_t>(scope.Generation)};
    }
}

void FillWorkView(const AsyncWorkSnapshot& source, TyeAbiAsyncWorkView& target) {
    target = {};
    target.StructSize = sizeof(target);
    target.State = static_cast<std::uint32_t>(source.State);
    target.Work = FromWork(source.Token);
    target.Execution.ExecutionSet = source.ExecutionSet;
    target.Execution.PlanGeneration = source.PlanGeneration;
    target.Execution.Partition = source.Partition;
    target.Execution.Epoch = source.OriginEpoch;
    target.Execution.CommandHost = source.ParentCommand.Host;
    target.Execution.CommandSlot = source.ParentCommand.Slot;
    target.Execution.CommandGeneration = source.ParentCommand.Generation;
    target.Execution.Owner = TyeAbiGenerationOwner{
        {source.Owner.Module.Index, source.Owner.Module.Generation},
        source.Owner.CodeGeneration};
    FillExecutionScope(target.Execution, source.World);
    target.Trigger = source.Trigger;
    target.Sequence = source.Sequence;
    target.ResultBytes = source.ResultBytes;
    target.Result = FromResult(source.Result);
    target.Terminal = source.State == AsyncWorkState::Completed
                          ? TYE_ABI_ASYNC_TERMINAL_COMPLETED
                          : source.State == AsyncWorkState::Cancelled
                                ? TYE_ABI_ASYNC_TERMINAL_CANCELLED
                                : source.State == AsyncWorkState::Failed
                                      ? TYE_ABI_ASYNC_TERMINAL_FAILED
                                      : TYE_ABI_ASYNC_TERMINAL_NONE;
    target.CancelReason = static_cast<std::uint32_t>(source.CancelReason);
}

Result<AsyncWorkSnapshot> FindWorkInClosure(
    InvocationState& invocation,
    TyeAbiOpaqueHandle requested,
    bool producerOnly) {
    if (!detail::AsyncCAbiValidator::IsValid(requested)) {
        return Result<AsyncWorkSnapshot>::Failure(
            "async.c_abi_handle_invalid",
            "The ABI WorkToken handle is incomplete.");
    }
    const auto token = ToWork(requested);
    auto queried = invocation.Binding.Runtime->QueryWork(token);
    if (!queried) return queried;
    const auto& work = queried.Value();
    const auto& binding = invocation.Binding;
    const bool publicationMatches =
        work.Owner == binding.Owner && work.World == binding.World &&
        work.ExecutionSet == binding.ExecutionSet &&
        work.PlanGeneration == binding.PlanGeneration &&
        work.Partition == binding.Partition;
    const bool producerMatches = publicationMatches &&
        work.ParentCommand == binding.Node.Origin &&
        work.OriginEpoch == binding.Epoch &&
        std::any_of(
            binding.Producers.begin(), binding.Producers.end(),
            [&](const auto& producer) {
                return producer.Trigger == work.Trigger;
            });
    if (producerMatches) return queried;
    if (!producerOnly && publicationMatches) {
        const bool targetMatches = std::any_of(
            binding.Targets.begin(), binding.Targets.end(),
            [&](const auto& target) {
                const auto& selected = target.SelectedOccurrence;
                if (target.Target != binding.Node || selected.Binding != target.Binding ||
                    selected.State != AsyncTriggerState::Open || selected.Work != token ||
                    selected.Sequence != work.Sequence) return false;
                auto trigger = binding.Runtime->QueryTrigger(target.Binding);
                return trigger && trigger.Value().Work == token &&
                       trigger.Value().Sequence == work.Sequence;
            });
        if (targetMatches) return queried;
    }
    return Result<AsyncWorkSnapshot>::Failure(
        "async.c_abi_handle_scope_mismatch",
        "The ABI WorkToken is outside this Command callback closure.");
}

bool ValidInvocation(
    InvocationState& invocation,
    std::uint64_t requiredFeatures,
    TyeAbiModuleError* error) {
    if ((invocation.Binding.GrantedFeatures & requiredFeatures) !=
        requiredFeatures) {
        SetCError(
            error,
            "async.feature_not_granted",
            "The module did not declare every async feature required by this operation.");
        return false;
    }
    if (invocation.Binding.Runtime == nullptr) {
        SetCError(
            error,
            "async.command_runtime_unbound",
            "The ABI callback has no Host-owned async runtime.");
        return false;
    }
    return true;
}

bool ValidTaskGroupInvocation(
    InvocationState& invocation,
    TyeAbiModuleError* error) {
    if ((invocation.Binding.GrantedFeatures &
         AsyncHostFeatureBit(AsyncHostFeature::TaskGroup)) == 0) {
        SetCError(
            error,
            "async.feature_not_granted",
            "The module did not declare the TaskGroup async feature.");
        return false;
    }
    if (invocation.Binding.WorkerArena == nullptr) {
        SetCError(
            error,
            "async.command_worker_arena_unbound",
            "The ABI callback has no Host-owned WorkerArena.");
        return false;
    }
    return true;
}

std::uint32_t TYE_ABI_CALL CWorkComplete(
    void* context,
    TyeAbiOpaqueHandle work,
    std::uint64_t sequence,
    std::uint64_t type,
    std::uint32_t version,
    const void* data,
    std::uint64_t size,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto scoped = FindWorkInClosure(*active.Value(), work, true);
    if (!scoped) {
        SetCError(error, scoped.GetError());
        return 0;
    }
    if (size > std::numeric_limits<std::size_t>::max() ||
        (data == nullptr && size != 0)) {
        SetCError(error, "async.result_payload_invalid",
                  "The ABI completion payload is not a valid byte range.");
        return 0;
    }
    auto reservation = active.Value()->Binding.Runtime->ReserveCompletion(
        ToWork(work), sequence, static_cast<TypeId>(type), version,
        static_cast<std::size_t>(size));
    if (!reservation) {
        SetCError(error, reservation.GetError());
        return 0;
    }
    AsyncCompletionPreparation preparation{*active.Value()->Binding.Runtime, std::move(reservation).Value()};
    auto payload = CopyCompletionPayload(type, version, data, size);
    if (!payload) {
        SetCError(error, payload.GetError());
        return 0;
    }
    auto result = preparation.Commit(std::move(payload).Value());
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CWorkFail(
    void* context,
    TyeAbiOpaqueHandle work,
    std::uint64_t sequence,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto scoped = FindWorkInClosure(*active.Value(), work, true);
    if (!scoped) {
        SetCError(error, scoped.GetError());
        return 0;
    }
    auto result = AsyncCommandContext::Fail(
        *active.Value()->Context,
        AsyncArmResult{ToWork(work), sequence});
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CExternalWorkComplete(
    void* context,
    TyeAbiOpaqueHandle work,
    std::uint64_t sequence,
    std::uint64_t type,
    std::uint32_t version,
    const void* data,
    std::uint64_t size,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (context != &CompletionDispatcher()) {
        SetCError(error, "async.completion_context_invalid",
                  "The external completion context is not Host-owned.");
        return 0;
    }
    auto runtime = CompletionDispatcher().Resolve(ToWork(work));
    if (!runtime) {
        SetCError(error, runtime.GetError());
        return 0;
    }
    if (size > std::numeric_limits<std::size_t>::max() ||
        (data == nullptr && size != 0)) {
        SetCError(error, "async.result_payload_invalid",
                  "The ABI completion payload is not a valid byte range.");
        return 0;
    }
    auto reservation = runtime.Value()->ReserveCompletion(
        ToWork(work), sequence, static_cast<TypeId>(type), version,
        static_cast<std::size_t>(size));
    if (!reservation) {
        SetCError(error, reservation.GetError());
        return 0;
    }
    AsyncCompletionPreparation preparation{*runtime.Value(), std::move(reservation).Value()};
    auto payload = CopyCompletionPayload(type, version, data, size);
    if (!payload) {
        SetCError(error, payload.GetError());
        return 0;
    }
    auto completed = preparation.Commit(std::move(payload).Value());
    if (!completed) SetCError(error, completed.GetError());
    return completed ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CExternalWorkFail(
    void* context,
    TyeAbiOpaqueHandle work,
    std::uint64_t sequence,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (context != &CompletionDispatcher()) {
        SetCError(error, "async.completion_context_invalid",
                  "The external completion context is not Host-owned.");
        return 0;
    }
    auto runtime = CompletionDispatcher().Resolve(ToWork(work));
    if (!runtime) {
        SetCError(error, runtime.GetError());
        return 0;
    }
    auto failed = runtime.Value()->SignalFailure(ToWork(work), sequence);
    if (!failed) SetCError(error, failed.GetError());
    return failed ? 1u : 0u;
    });
}

TyeAbiAsyncCompletionAdapter MakeCompletionAdapter(void* context) noexcept {
    return {sizeof(TyeAbiAsyncCompletionAdapter), TYE_ABI_ASYNC_COMPLETION_VERSION,
        TYE_ABI_ASYNC_COMPLETION_INTERFACE_ID, TYE_ABI_ASYNC_COMPLETION_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_HANDLE,
        context, &CExternalWorkComplete, &CExternalWorkFail, {}};
}

std::uint32_t TYE_ABI_CALL CTriggerArm(
    void* context,
    std::uint64_t trigger,
    const TyeAbiAsyncWorkRequest* request,
    TyeAbiOpaqueHandle* work,
    std::uint64_t* sequence,
    TyeAbiAsyncCompletionAdapter* completion,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (work == nullptr || sequence == nullptr || completion == nullptr) {
        SetCError(error, "async.trigger_request_invalid",
                  "The ABI Trigger arm request is incomplete.");
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::WorkRequest(request);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
                           AsyncHostFeatureBit(AsyncHostFeature::Trigger) |
                           AsyncHostFeatureBit(
                               AsyncHostFeature::CompletionAdapter),
                       error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto registered = CompletionDispatcher().Register(
        active.Value()->Binding.Runtime);
    if (!registered) {
        SetCError(error, registered.GetError());
        return 0;
    }
    auto armed = AsyncCommandContext::Arm(
        *active.Value()->Context,
        static_cast<TypeId>(trigger),
        validated.Value().Kind,
        validated.Value().BudgetBytes,
        validated.Value().DrainBeforeCommit);
    if (!armed) {
        SetCError(error, armed.GetError());
        return 0;
    }
    *work = FromWork(armed.Value().Token);
    *sequence = armed.Value().Sequence;
    *completion = MakeCompletionAdapter(&CompletionDispatcher());
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTriggerQuery(
    void* context,
    TyeAbiOpaqueHandle requested,
    TyeAbiAsyncTriggerView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!detail::AsyncCAbiValidator::OutputRecord(output)) {
        SetCError(error, "async.trigger_view_invalid",
                  "The ABI Trigger view is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::Trigger), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto binding = FindTriggerBinding(*active.Value(), requested);
    if (!binding) {
        SetCError(error, binding.GetError());
        return 0;
    }
    auto snapshot = active.Value()->Binding.Runtime->QueryTrigger(binding.Value());
    if (!snapshot) {
        SetCError(error, snapshot.GetError());
        return 0;
    }
    const auto& source = snapshot.Value();
    *output = {};
    output->StructSize = sizeof(*output);
    output->State = static_cast<std::uint32_t>(source.State);
    output->Trigger = FromTrigger(source.Binding);
    output->Work = FromWork(source.Work);
    output->Result = FromResult(source.Result);
    output->Sequence = source.Sequence;
    output->Terminal = static_cast<std::uint32_t>(source.Terminal);
    output->PendingTargets = static_cast<std::uint32_t>(source.PendingTargets);
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTriggerOccurrenceQuery(void* context, std::uint64_t requested,
    TyeAbiAsyncTriggerView* output, TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!output || output->StructSize != sizeof(*output)) {
        SetCError(error, "async.trigger_view_invalid", "The occurrence view requires its exact size.");
        return 0;
    }
    auto active = FindInvocation(context);
    constexpr auto features = TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE | TYE_ABI_ASYNC_FEATURE_TRIGGER;
    if (!active || !ValidInvocation(*active.Value(), features, error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto target = FindTriggerTarget(*active.Value(), requested);
    if (!target) { SetCError(error, target.GetError()); return 0; }
    const auto& selection = *target.Value();
    const auto& source = selection.SelectedOccurrence;
    if (active.Value()->Binding.Targets.size() != 1 || selection.OccurrenceConsumed ||
        source.Binding != selection.Binding || !source.Sequence || source.State != AsyncTriggerState::Open) {
        SetCError(error, "async.trigger_occurrence_unavailable", "No unconsumed occurrence was selected for this callback.");
        return 0;
    }
    TyeAbiAsyncTriggerView view{};
    view.StructSize = sizeof(view);
    view.State = static_cast<std::uint32_t>(source.State);
    view.Trigger = FromTrigger(source.Binding);
    view.Work = FromWork(source.Work);
    if (active.Value()->Binding.GrantedFeatures & TYE_ABI_ASYNC_FEATURE_RESULT_BORROW)
        view.Result = FromResult(source.Result);
    view.Sequence = source.Sequence;
    view.Terminal = static_cast<std::uint32_t>(source.Terminal);
    view.PendingTargets = static_cast<std::uint32_t>(source.PendingTargets);
    *output = view;
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTriggerClaim(
    void* context,
    std::uint64_t requested,
    std::uint64_t sequence,
    TyeAbiAsyncTriggerClaim* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (output == nullptr || sequence == 0) {
        SetCError(error, "async.trigger_claim_invalid",
                  "The ABI Trigger claim is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::Trigger), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto target = FindTriggerTarget(
        *active.Value(), static_cast<TypeId>(requested));
    if (!target) {
        SetCError(error, target.GetError());
        return 0;
    }
    if (sequence != target.Value()->SelectedOccurrence.Sequence) {
        SetCError(error, "async.trigger_sequence_mismatch",
            "A callback may claim only its originally selected Trigger sequence.");
        return 0;
    }
    if (!LedgerHasCapacity(
            active.Value()->TriggerClaims,
            InvocationState::MaximumTriggerClaims,
            FailNextTriggerClaimLedgerPublishFlag)) {
        SetCError(error, "async.callback_trigger_claim_capacity_exhausted",
                  "The callback Trigger claim ledger is full.");
        return 0;
    }
    auto claimed = active.Value()->Binding.Runtime->ClaimTrigger(
        target.Value()->Binding, target.Value()->Target, sequence);
    if (!claimed) {
        SetCError(error, claimed.GetError());
        return 0;
    }
    const auto claim = claimed.Value().first;
    try {
        active.Value()->TriggerClaims.push_back(
            InvocationState::TriggerClaimEntry{
                claim, claimed.Value().second});
    } catch (...) {
        static_cast<void>(
            active.Value()->Binding.Runtime->AbortTrigger(claim));
        SetCError(
            error, "async.trigger_claim_allocation_failed",
            "The Host could not retain the callback-scoped Trigger claim.");
        return 0;
    }
    *output = TyeAbiAsyncTriggerClaim{
        FromTrigger(claim.Binding),
        claim.Target.Origin.Host,
        claim.Target.Origin.Slot,
        claim.Target.Origin.Generation,
        claim.Sequence,
        claim.ClaimRevision};
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTriggerCommit(
    void* context,
    TyeAbiAsyncTriggerClaim claim,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::Trigger), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::TriggerClaim(claim);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto& claims = active.Value()->TriggerClaims;
    const auto found = std::find_if(
        claims.begin(), claims.end(), [&](const auto& entry) {
            return SameTriggerClaim(entry.Claim, validated.Value());
        });
    if (found == claims.end()) {
        SetCError(
            error, "async.trigger_claim_callback_mismatch",
            "The Trigger claim was not issued to this callback.");
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->CommitTrigger(found->Claim);
    if (result) {
        for (auto& target : active.Value()->Binding.Targets)
            if (target.Binding == found->Claim.Binding && target.Target == found->Claim.Target &&
                target.SelectedOccurrence.Sequence == found->Claim.Sequence)
                target.OccurrenceConsumed = true;
        claims.erase(found);
    }
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CTriggerAbort(
    void* context,
    TyeAbiAsyncTriggerClaim claim,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::Trigger), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::TriggerClaim(claim);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto& claims = active.Value()->TriggerClaims;
    const auto found = std::find_if(
        claims.begin(), claims.end(), [&](const auto& entry) {
            return SameTriggerClaim(entry.Claim, validated.Value());
        });
    if (found == claims.end()) {
        SetCError(
            error, "async.trigger_claim_callback_mismatch",
            "The Trigger claim was not issued to this callback.");
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->AbortTrigger(found->Claim);
    if (result) claims.erase(found);
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CWorkQuery(
    void* context,
    TyeAbiOpaqueHandle token,
    TyeAbiAsyncWorkView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!detail::AsyncCAbiValidator::OutputRecord(output)) {
        SetCError(error, "async.work_view_invalid",
                  "The ABI WorkToken view is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto queried = FindWorkInClosure(*active.Value(), token, false);
    if (!queried) {
        SetCError(error, queried.GetError());
        return 0;
    }
    FillWorkView(queried.Value(), *output);
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CWorkCancel(
    void* context,
    TyeAbiOpaqueHandle token,
    std::uint32_t reason,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto scoped = FindWorkInClosure(*active.Value(), token, false);
    if (!scoped) {
        SetCError(error, scoped.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::CancelReason(reason);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->CancelWork(
        ToWork(token), validated.Value());
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CWorkReap(
    void* context,
    TyeAbiOpaqueHandle token,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::WorkToken), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto scoped = FindWorkInClosure(*active.Value(), token, false);
    if (!scoped) {
        SetCError(error, scoped.GetError());
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->ReapWork(ToWork(token));
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CResultBorrow(
    void* context,
    TyeAbiOpaqueHandle result,
    const TyeAbiExecutionIdentity* execution,
    std::uint64_t type,
    std::uint32_t version,
    TyeAbiAsyncResultView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::ResultBorrow),
                       error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::ResultBorrow(
        active.Value()->Binding, result, execution, output);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    const auto requested = ToResult(result);
    const auto claim = std::find_if(
        active.Value()->TriggerClaims.begin(),
        active.Value()->TriggerClaims.end(),
        [&](const auto& entry) {
            return entry.Outcome.Activated &&
                   entry.Outcome.Result == requested;
        });
    if (claim == active.Value()->TriggerClaims.end()) {
        SetCError(
            error, "async.result_trigger_claim_mismatch",
            "The Result is not owned by an active Trigger claim in this callback.");
        return 0;
    }
    if (!LedgerHasCapacity(
            active.Value()->Borrows, InvocationState::MaximumBorrows,
            FailNextResultBorrowLedgerPublishFlag)) {
        SetCError(error, "async.callback_result_borrow_capacity_exhausted",
                  "The callback Result borrow ledger is full.");
        return 0;
    }
    auto borrowed = active.Value()->Binding.Runtime->BorrowResult(
        requested, active.Value()->Binding.Owner,
        active.Value()->Binding.World, static_cast<TypeId>(type), version);
    if (!borrowed) {
        SetCError(error, borrowed.GetError());
        return 0;
    }
    if (borrowed.Value().Sequence() != claim->Claim.Sequence) {
        SetCError(
            error, "async.result_sequence_mismatch",
            "The Result sequence does not match the callback Trigger claim.");
        return 0;
    }
    try {
        active.Value()->Borrows.push_back(std::move(borrowed).Value());
    } catch (...) {
        SetCError(error, "async.result_borrow_allocation_failed",
                  "The Host could not retain the callback-scoped Result borrow.");
        return 0;
    }
    const auto& retained = active.Value()->Borrows.back();
    const auto bytes = retained.Bytes();
    *output = {};
    output->StructSize = sizeof(*output);
    output->Version = retained.Version();
    output->Type = retained.Type();
    output->Borrow = result;
    output->Data = bytes.empty() ? nullptr : bytes.data();
    output->Size = bytes.size();
    output->Sequence = retained.Sequence();
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CResultRelease(
    void* context,
    TyeAbiOpaqueHandle result,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active) {
        SetCError(error, active.GetError());
        return 0;
    }
    if (!ValidInvocation(
            *active.Value(),
            AsyncHostFeatureBit(AsyncHostFeature::ResultBorrow), error)) {
        return 0;
    }
    const auto handle = ToResult(result);
    auto& borrows = active.Value()->Borrows;
    const auto found = std::find_if(
        borrows.begin(), borrows.end(), [&](const auto& borrow) {
            return borrow.Handle() == handle;
        });
    if (found == borrows.end()) {
        SetCError(error, "async.result_borrow_stale",
                  "The Result borrow is not active in this callback.");
        return 0;
    }
    borrows.erase(found);
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CLocalBind(
    void* context,
    const TyeAbiAsyncLocalStateRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (output == nullptr) {
        SetCError(error, "async.local_bind_invalid",
                  "The ABI LocalState binding request is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::LocalStateRequest(
        active.Value()->Binding, request);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto bound = active.Value()->Binding.Runtime->BindLocalState(
        AsyncLocalStateBinding{
            active.Value()->Binding.Owner,
            active.Value()->Binding.World,
            active.Value()->Binding.Node.Origin,
            static_cast<TypeId>(request->StateType),
            request->InitialValue,
            validated.Value(),
            active.Value()->Binding.CodeLifetime,
            active.Value()->Binding.ExecutionSet,
            active.Value()->Binding.PlanGeneration,
            active.Value()->Binding.Partition,
            active.Value()->Binding.Grant});
    if (!bound) {
        SetCError(error, bound.GetError());
        return 0;
    }
    *output = FromLocal(bound.Value());
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CLocalQuery(
    void* context,
    TyeAbiOpaqueHandle state,
    TyeAbiAsyncLocalStateView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!detail::AsyncCAbiValidator::OutputRecord(output)) {
        SetCError(error, "async.local_view_invalid",
                  "The ABI LocalState view is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto queried = FindLocalState(*active.Value(), state);
    if (!queried) {
        SetCError(error, queried.GetError());
        return 0;
    }
    const auto& source = queried.Value();
    *output = {};
    output->StructSize = sizeof(*output);
    output->State = FromLocal(source.Handle);
    output->StateType = source.StateType;
    output->Value = source.Value;
    output->StateRevision = source.StateRevision;
    output->ClaimRevision = 0;
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CLocalClaim(
    void* context,
    TyeAbiOpaqueHandle state,
    std::uint64_t expected,
    TyeAbiAsyncLocalStateView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!detail::AsyncCAbiValidator::OutputRecord(output)) {
        SetCError(error, "async.local_claim_invalid",
                  "The ABI LocalState claim view is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto existing = FindLocalState(*active.Value(), state);
    if (!existing) {
        SetCError(error, existing.GetError());
        return 0;
    }
    if (!LedgerHasCapacity(
            active.Value()->LocalClaims,
            InvocationState::MaximumLocalClaims,
            FailNextLocalClaimLedgerPublishFlag)) {
        SetCError(error, "async.callback_local_claim_capacity_exhausted",
                  "The callback LocalState claim ledger is full.");
        return 0;
    }
    auto claimed = active.Value()->Binding.Runtime->ClaimLocalState(
        ToLocal(state), active.Value()->Binding.Owner,
        active.Value()->Binding.World, active.Value()->Binding.Node.Origin,
        expected);
    if (!claimed) {
        SetCError(error, claimed.GetError());
        return 0;
    }
    const auto source = claimed.Value();
    try {
        active.Value()->LocalClaims.push_back(source);
    } catch (...) {
        static_cast<void>(
            active.Value()->Binding.Runtime->CancelLocalStateClaim(source));
        SetCError(
            error, "async.local_claim_allocation_failed",
            "The Host could not retain the callback-scoped LocalState claim.");
        return 0;
    }
    *output = {};
    output->StructSize = sizeof(*output);
    output->Claimed = 1;
    output->State = FromLocal(source.State);
    output->StateRevision = source.StateRevision;
    output->ClaimRevision = source.ClaimRevision;
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CLocalCommit(
    void* context,
    TyeAbiOpaqueHandle state,
    std::uint64_t stateRevision,
    std::uint64_t claimRevision,
    std::uint64_t value,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto existing = FindLocalState(*active.Value(), state);
    if (!existing) {
        SetCError(error, existing.GetError());
        return 0;
    }
    const AsyncLocalStateClaim requested{
        ToLocal(state), stateRevision, claimRevision};
    auto& claims = active.Value()->LocalClaims;
    const auto found = std::find_if(
        claims.begin(), claims.end(), [&](const auto& claim) {
            return SameLocalClaim(claim, requested);
        });
    if (found == claims.end()) {
        SetCError(
            error, "async.local_claim_callback_mismatch",
            "The LocalState claim was not issued to this callback.");
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->CommitLocalState(
        *found, value);
    if (result) claims.erase(found);
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CLocalCancelClaim(
    void* context,
    TyeAbiOpaqueHandle state,
    std::uint64_t stateRevision,
    std::uint64_t claimRevision,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    const AsyncLocalStateClaim requested{
        ToLocal(state), stateRevision, claimRevision};
    auto& claims = active.Value()->LocalClaims;
    const auto found = std::find_if(
        claims.begin(), claims.end(), [&](const auto& claim) {
            return SameLocalClaim(claim, requested);
        });
    if (found == claims.end()) {
        SetCError(
            error, "async.local_claim_callback_mismatch",
            "The LocalState claim was not issued to this callback.");
        return 0;
    }
    auto result =
        active.Value()->Binding.Runtime->CancelLocalStateClaim(*found);
    if (result) claims.erase(found);
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CLocalRelease(
    void* context,
    TyeAbiOpaqueHandle state,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidInvocation(
                       *active.Value(),
                       AsyncHostFeatureBit(AsyncHostFeature::LocalState), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto existing = FindLocalState(*active.Value(), state);
    if (!existing) {
        SetCError(error, existing.GetError());
        return 0;
    }
    auto result = active.Value()->Binding.Runtime->ReleaseLocalState(ToLocal(state));
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

struct CAbiTaskThunk final {
    void* Context = nullptr;
    std::uint32_t (TYE_ABI_CALL *Invoke)(void*, std::uint32_t) = nullptr;

    static bool Run(void* opaque, const AsyncTaskContext& task) noexcept {
        auto* thunk = static_cast<CAbiTaskThunk*>(opaque);
        if (thunk == nullptr || thunk->Invoke == nullptr) return false;
        try {
            return thunk->Invoke(
                       thunk->Context,
                       task.IsCancellationRequested() ? 1u : 0u) != 0;
        } catch (...) {
            return false;
        }
    }
};

std::uint32_t TYE_WORK_CALL CWorkCancellation(const void* context) {
    return context == nullptr || static_cast<const WorkLifecycle*>(context)->IsCancellationRequested() ? 1u : 0u;
}

std::uint32_t TYE_ABI_CALL CExternalExit(void* context, TyeAbiOpaqueHandle work,
    std::uint64_t sequence, TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (context != &CompletionDispatcher()) { SetCError(error, "async.completion_context_invalid", "Invalid Host source context."); return 0; }
    auto runtime = CompletionDispatcher().Resolve(ToWork(work));
    if (!runtime) { SetCError(error, runtime.GetError()); return 0; }
    auto result = runtime.Value()->RequestExternalExit(ToWork(work), sequence);
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}
TyeAbiExternalWorkV1 MakeExternalWork(void* completionContext, const void* cancellationContext) noexcept {
    TyeAbiExternalWorkV1 result{};
    result.StructSize = sizeof(result); result.InterfaceVersion = 1;
    result.Completion = MakeCompletionAdapter(completionContext);
    result.Cancellation = {sizeof(TyeWorkCancellationV1), 1, cancellationContext, &CWorkCancellation};
    result.ConfirmExit = &CExternalExit;
    return result;
}
std::uint32_t TYE_ABI_CALL CArmSource(void* context, std::uint64_t trigger,
    const TyeAbiAsyncWorkRequest* request, const TyeWorkSourceV1* source,
    TyeAbiExternalWorkV1* output, TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (source == nullptr || output == nullptr || output->StructSize != sizeof(*output)) {
        SetCError(error, "async.external_source_invalid", "Arm requires an explicit source and complete output record."); return 0;
    }
    auto validated = detail::AsyncCAbiValidator::WorkRequest(request);
    if (!validated) { SetCError(error, validated.GetError()); return 0; }
    auto active = FindInvocation(context);
    const auto required = AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
        AsyncHostFeatureBit(AsyncHostFeature::Trigger) | AsyncHostFeatureBit(AsyncHostFeature::CompletionAdapter);
    if (!active || !ValidInvocation(*active.Value(), required, error)) {
        if (!active) SetCError(error, active.GetError()); return 0;
    }
    auto registered = CompletionDispatcher().Register(active.Value()->Binding.Runtime);
    if (!registered) { SetCError(error, registered.GetError()); return 0; }
    auto armed = AsyncCommandContext::Arm(*active.Value()->Context, trigger,
        validated.Value().Kind, validated.Value().BudgetBytes, validated.Value().DrainBeforeCommit, source);
    if (!armed) { SetCError(error, armed.GetError()); return 0; }
    if (auto hook = ExternalArmAcceptedHook.load(std::memory_order_acquire))
        hook(ExternalArmAcceptedHookContext.load(std::memory_order_acquire));
    // Arm and source ownership were committed together; the work cannot retire
    // until its source has drained, so this cancellation context stays pinned.
    auto cancellation = active.Value()->Binding.Runtime->ExternalCancellationContext(armed.Value().Token, armed.Value().Sequence);
    *output = MakeExternalWork(&CompletionDispatcher(), cancellation);
    output->Work = FromWork(armed.Value().Token); output->Sequence = armed.Value().Sequence;
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTaskGroupBegin(
    void* context,
    const TyeAbiAsyncTaskGroupRequest* request,
    TyeAbiOpaqueHandle* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (output == nullptr) {
        SetCError(error, "async.task_group_request_invalid",
                  "The ABI TaskGroup request is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::TaskGroupRequest(
        active.Value()->Binding, request);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto requestView = std::move(validated).Value();
    auto group = AsyncCommandContext::BeginTaskGroup(
        *active.Value()->Context,
        std::move(requestView.ParentAccess), requestView.BudgetBytes,
        ToWork(request->ParentWork), ToGroup(request->ParentGroup));
    if (!group) {
        SetCError(error, group.GetError());
        return 0;
    }
    *output = FromGroup(group.Value());
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTaskSubmit(
    void* context,
    TyeAbiOpaqueHandle group,
    const TyeAbiAsyncTaskRequest* request,
    TyeAbiTaskHandle* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (output == nullptr) {
        SetCError(error, "async.task_request_invalid",
                  "The ABI Task request is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::TaskRequest(request);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    try {
        auto requestView = std::move(validated).Value();
        auto thunk = std::make_shared<CAbiTaskThunk>();
        thunk->Context = request->Context;
        thunk->Invoke = request->Invoke;
        AsyncTaskRequest translated;
        translated.Instance = thunk;
        translated.Invoke = &CAbiTaskThunk::Run;
        translated.Access = std::move(requestView.Access);
        translated.BudgetBytes = requestView.BudgetBytes;
        translated.RequiresSchedulerThread = requestView.RequiresSchedulerThread;
        auto task = AsyncCommandContext::Submit(
            *active.Value()->Context,
            ToGroup(group), std::move(translated));
        if (!task) {
            SetCError(error, task.GetError());
            return 0;
        }
        *output = FromTask(task.Value());
        return 1;
    } catch (...) {
        SetCError(error, "async.task_allocation_failed",
                  "The Host could not retain the ABI Task callback.");
        return 0;
    }
    });
}

std::uint32_t TYE_ABI_CALL CTaskGroupCancel(
    void* context,
    TyeAbiOpaqueHandle group,
    std::uint32_t reason,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    if (!IsChildGroup(*active.Value(), ToGroup(group))) {
        SetCError(error, "async.task_group_command_mismatch",
                  "The TaskGroup does not belong to this Command callback.");
        return 0;
    }
    auto* arena = active.Value()->Binding.WorkerArena;
    if (arena == nullptr) {
        SetCError(error, "async.command_worker_arena_unbound",
                  "The ABI Command has no shared WorkerArena.");
        return 0;
    }
    auto validated = detail::AsyncCAbiValidator::CancelReason(reason);
    if (!validated) {
        SetCError(error, validated.GetError());
        return 0;
    }
    auto result = arena->Cancel(ToGroup(group), validated.Value());
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CTaskGroupJoin(
    void* context,
    TyeAbiOpaqueHandle group,
    std::uint64_t maxWaitNanoseconds,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto result = AsyncCommandContext::Join(
        *active.Value()->Context, ToGroup(group),
        maxWaitNanoseconds);
    if (!result) SetCError(error, result.GetError());
    return result ? 1u : 0u;
    });
}

std::uint32_t TYE_ABI_CALL CTaskGroupQuery(
    void* context,
    TyeAbiOpaqueHandle group,
    TyeAbiAsyncTaskGroupView* output,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    if (!detail::AsyncCAbiValidator::OutputRecord(output)) {
        SetCError(error, "async.task_group_view_invalid",
                  "The ABI TaskGroup view is incomplete.");
        return 0;
    }
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    if (!IsChildGroup(*active.Value(), ToGroup(group))) {
        SetCError(error, "async.task_group_command_mismatch",
                  "The TaskGroup does not belong to this Command callback.");
        return 0;
    }
    auto* arena = active.Value()->Binding.WorkerArena;
    if (arena == nullptr) {
        SetCError(error, "async.command_worker_arena_unbound",
                  "The ABI Command has no shared WorkerArena.");
        return 0;
    }
    auto queried = arena->Query(ToGroup(group));
    if (!queried) {
        SetCError(error, queried.GetError());
        return 0;
    }
    const auto& source = queried.Value();
    *output = {};
    output->StructSize = sizeof(*output);
    output->State = static_cast<std::uint32_t>(source.State);
    output->Group = FromGroup(source.Handle);
    output->Execution.Owner = TyeAbiGenerationOwner{
        {source.Owner.Module.Index, source.Owner.Module.Generation},
        source.Owner.CodeGeneration};
    FillExecutionScope(output->Execution, source.World);
    output->Execution.ExecutionSet = source.ExecutionSet;
    output->Execution.PlanGeneration = source.PlanGeneration;
    output->Execution.Partition = source.Partition;
    output->Execution.Epoch = source.OriginEpoch;
    output->Execution.CommandHost = source.ParentCommand.Host;
    output->Execution.CommandSlot = source.ParentCommand.Slot;
    output->Execution.CommandGeneration = source.ParentCommand.Generation;
    output->PendingTasks = source.PendingTasks;
    output->StateRevision = source.StateRevision;
    return 1;
    });
}

std::uint32_t TYE_ABI_CALL CTaskGroupRelease(
    void* context,
    TyeAbiOpaqueHandle group,
    TyeAbiModuleError* error) {
    return detail::InvokeCAbi(error, "async.c_abi_bridge_failed",
        "The Host rejected the operation after an internal exception.", [&]() -> std::uint32_t {
    auto active = FindInvocation(context);
    if (!active || !ValidTaskGroupInvocation(*active.Value(), error)) {
        if (!active) SetCError(error, active.GetError());
        return 0;
    }
    auto* arena = active.Value()->Binding.WorkerArena;
    const auto translated = ToGroup(group);
    if (arena == nullptr || !translated.IsValid() ||
        !IsChildGroup(*active.Value(), translated)) {
        SetCError(error, "async.task_group_release_invalid",
                  "The ABI TaskGroup does not belong to this callback.");
        return 0;
    }
    auto released = arena->ReleaseTaskGroup(translated);
    if (!released) {
        SetCError(error, released.GetError());
        return 0;
    }
    auto& children = active.Value()->ChildGroups;
    children.erase(std::remove(children.begin(), children.end(), translated),
                   children.end());
    return 1;
    });
}

template <typename T>
std::uint32_t TYE_ABI_CALL CUnavailable(
    void*, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableWorkQuery(
    void*, TyeAbiOpaqueHandle, TyeAbiAsyncWorkView*, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTriggerQuery(
    void*, TyeAbiOpaqueHandle, TyeAbiAsyncTriggerView*, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableResultBorrow(
    void*, TyeAbiOpaqueHandle, const TyeAbiExecutionIdentity*, std::uint64_t,
    std::uint32_t, TyeAbiAsyncResultView*, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableLocalBind(
    void*, const TyeAbiAsyncLocalStateRequest*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableLocalQuery(
    void*, TyeAbiOpaqueHandle, TyeAbiAsyncLocalStateView*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTaskGroupBegin(
    void*, const TyeAbiAsyncTaskGroupRequest*, TyeAbiOpaqueHandle*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTaskSubmit(
    void*, TyeAbiOpaqueHandle, const TyeAbiAsyncTaskRequest*, TyeAbiTaskHandle*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTriggerArm(
    void*, std::uint64_t, const TyeAbiAsyncWorkRequest*, TyeAbiOpaqueHandle*,
    std::uint64_t*, TyeAbiAsyncCompletionAdapter*, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableClaim(
    void*, std::uint64_t, std::uint64_t, TyeAbiAsyncTriggerClaim*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableCommit(
    void*, TyeAbiAsyncTriggerClaim, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableWorkComplete(
    void*, TyeAbiOpaqueHandle, std::uint64_t, std::uint64_t, std::uint32_t,
    const void*, std::uint64_t, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableWorkFail(
    void*, TyeAbiOpaqueHandle, std::uint64_t, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableCancel(
    void*, TyeAbiOpaqueHandle, std::uint32_t, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableReap(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableResultRelease(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableLocalClaim(
    void*, TyeAbiOpaqueHandle, std::uint64_t, TyeAbiAsyncLocalStateView*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableLocalCommit(
    void*, TyeAbiOpaqueHandle, std::uint64_t, std::uint64_t, std::uint64_t,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableLocalCancelClaim(
    void*, TyeAbiOpaqueHandle, std::uint64_t, std::uint64_t,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTaskGroupQuery(
    void*, TyeAbiOpaqueHandle, TyeAbiAsyncTaskGroupView*,
    TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableFinish(
    void*, TyeAbiOpaqueHandle, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CUnavailableTaskJoin(
    void*, TyeAbiOpaqueHandle, std::uint64_t, TyeAbiModuleError* error) {
    SetCError(error, "async.service_unavailable",
              "This async operation is unavailable outside a Command callback.");
    return 0;
}

std::uint64_t InvocationFeatures(void* context) noexcept {
    return IsCurrentInvocation(context)
               ? ActiveInvocation->Binding.GrantedFeatures
               : 0;
}

void* InvocationCallbackContext(const void* context) noexcept {
    if (!IsCurrentInvocation(context)) return nullptr;
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(ActiveInvocation->TaskInvocationIdentity));
}

TyeAbiAsyncWorkHostApi MakeAsyncWorkApi(
    void* context,
    bool active,
    std::uint64_t grantedFeatures) noexcept {
    TyeAbiAsyncWorkHostApi api{};
    api.StructSize = sizeof(api);
    api.InterfaceVersion = TYE_ABI_ASYNC_WORK_HOST_VERSION;
    api.InterfaceId = TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID;
    api.ContractHash = TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH;
    api.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    api.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    api.GrantedFeatures = grantedFeatures & AsyncWorkHostFeatures;
    api.Context = context;
    const bool work = active && HasAsyncHostFeature(
                                    api.GrantedFeatures,
                                    AsyncHostFeature::WorkToken);
    const bool trigger = active && HasAsyncHostFeature(
                                       api.GrantedFeatures,
                                       AsyncHostFeature::Trigger);
    const bool completion = active && HasAsyncHostFeature(
                                          api.GrantedFeatures,
                                          AsyncHostFeature::CompletionAdapter);
    const bool result = active && HasAsyncHostFeature(
                                      api.GrantedFeatures,
                                      AsyncHostFeature::ResultBorrow);
    const bool local = active && HasAsyncHostFeature(
                                     api.GrantedFeatures,
                                     AsyncHostFeature::LocalState);
    api.WorkComplete = work ? &CWorkComplete : &CUnavailableWorkComplete;
    api.WorkFail = work ? &CWorkFail : &CUnavailableWorkFail;
    api.WorkCancel = work ? &CWorkCancel : &CUnavailableCancel;
    api.WorkQuery = work ? &CWorkQuery : &CUnavailableWorkQuery;
    api.WorkReap = work ? &CWorkReap : &CUnavailableReap;
    api.TriggerArm = work && trigger && completion
                         ? &CTriggerArm
                         : &CUnavailableTriggerArm;
    api.TriggerQuery = trigger ? &CTriggerQuery : &CUnavailableTriggerQuery;
    api.TriggerClaim = trigger ? &CTriggerClaim : &CUnavailableClaim;
    api.TriggerCommit = trigger ? &CTriggerCommit : &CUnavailableCommit;
    api.TriggerAbort = trigger ? &CTriggerAbort : &CUnavailableCommit;
    api.ResultBorrow = result ? &CResultBorrow : &CUnavailableResultBorrow;
    api.ResultRelease = result ? &CResultRelease : &CUnavailableResultRelease;
    api.LocalBind = local ? &CLocalBind : &CUnavailableLocalBind;
    api.LocalQuery = local ? &CLocalQuery : &CUnavailableLocalQuery;
    api.LocalClaim = local ? &CLocalClaim : &CUnavailableLocalClaim;
    api.LocalCommit = local ? &CLocalCommit : &CUnavailableLocalCommit;
    api.LocalCancelClaim = local ? &CLocalCancelClaim
                                 : &CUnavailableLocalCancelClaim;
    api.LocalRelease = local ? &CLocalRelease : &CUnavailableReap;
    return api;
}

TyeAbiAsyncTaskGroupHostApi MakeAsyncTaskGroupApi(
    void* context,
    bool active,
    std::uint64_t grantedFeatures) noexcept {
    TyeAbiAsyncTaskGroupHostApi api{};
    api.StructSize = sizeof(api);
    api.InterfaceVersion = TYE_ABI_ASYNC_TASK_GROUP_HOST_VERSION;
    api.InterfaceId = TYE_ABI_ASYNC_TASK_GROUP_HOST_INTERFACE_ID;
    api.ContractHash = TYE_ABI_ASYNC_TASK_GROUP_HOST_CONTRACT_HASH;
    api.Scope = TYE_ABI_HOST_SCOPE_COMMAND_RUN;
    api.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    api.GrantedFeatures =
        grantedFeatures & AsyncHostFeatureBit(AsyncHostFeature::TaskGroup);
    api.Context = context;
    const bool taskGroup = active && api.GrantedFeatures != 0;
    api.TaskGroupBegin = taskGroup ? &CTaskGroupBegin
                                   : &CUnavailableTaskGroupBegin;
    api.TaskSubmit = taskGroup ? &CTaskSubmit : &CUnavailableTaskSubmit;
    api.TaskGroupCancel = taskGroup ? &CTaskGroupCancel : &CUnavailableCancel;
    api.TaskGroupJoin = taskGroup ? &CTaskGroupJoin : &CUnavailableTaskJoin;
    api.TaskGroupQuery = taskGroup ? &CTaskGroupQuery
                                   : &CUnavailableTaskGroupQuery;
    api.TaskGroupRelease = taskGroup ? &CTaskGroupRelease : &CUnavailableFinish;
    return api;
}

bool WorkExtensionAvailable(
    const void* context,
    std::uint64_t granted) noexcept {
    const auto& invocation = *static_cast<const InvocationState*>(context);
    return invocation.Binding.Runtime != nullptr &&
           (granted & AsyncWorkHostFeatures) != 0;
}

void WriteWorkExtension(
    void* context,
    std::uint64_t granted,
    void* output,
    std::uint32_t outputSize) noexcept {
    const auto api = MakeAsyncWorkApi(context, true, granted);
    std::memcpy(output, &api, std::min<std::size_t>(outputSize, sizeof(api)));
}

bool LifecycleExtensionAvailable(const void* context, std::uint64_t granted) noexcept {
    const auto& invocation = *static_cast<const InvocationState*>(context);
    constexpr auto sourceFeatures = AsyncHostFeatureBit(AsyncHostFeature::WorkToken) |
        AsyncHostFeatureBit(AsyncHostFeature::Trigger) | AsyncHostFeatureBit(AsyncHostFeature::CompletionAdapter);
    return invocation.Binding.WorkerArena != nullptr &&
        invocation.Binding.Runtime != nullptr && !invocation.Binding.Producers.empty() &&
        (granted & sourceFeatures) == sourceFeatures;
}
TyeWorkSourceHostV1 MakeWorkSourceTable(void* context, std::uint64_t granted) noexcept {
    TyeWorkSourceHostV1 api{};
    api.Header = {sizeof(api), TYE_WORK_SOURCE_HOST_VERSION,
        TYE_WORK_SOURCE_HOST_INTERFACE_ID, TYE_WORK_SOURCE_HOST_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context};
    api.GrantedFeatures = granted & AsyncWorkHostFeatures;
    api.Arm = &CArmSource;
    return api;
}
void WriteLifecycleExtension(void* context, std::uint64_t granted, void* output, std::uint32_t size) noexcept {
    const auto api = MakeWorkSourceTable(context, granted);
    std::memcpy(output, &api, std::min<std::size_t>(size, sizeof(api)));
}

struct StructuredTaskFrame {
    AsyncTaskGroupRuntime* Arena;
    const AsyncTaskContext* Task;
    std::uint64_t Identity;
    std::uint64_t Features;
    std::shared_ptr<const HostContractSelection> Selection;
};
thread_local StructuredTaskFrame* ActiveStructuredTask = nullptr;

struct StructuredAuthority {
    InvocationState* Command = nullptr;
    AsyncTaskGroupRuntime* Arena = nullptr;
    const AsyncTaskContext* Task = nullptr;
};

bool TryStructuredAuthority(void* context, StructuredAuthority& output) noexcept {
    const auto identity = reinterpret_cast<std::uintptr_t>(context);
    if (ActiveStructuredTask && AsyncTaskGroupRuntime::IsCurrentTaskInvocation(*ActiveStructuredTask->Task) &&
        ActiveStructuredTask->Identity == identity) {
        output = {nullptr, ActiveStructuredTask->Arena, ActiveStructuredTask->Task};
        return true;
    }
    if (ActiveInvocation && IsCurrentInvocation(ActiveInvocation->Context) &&
        ActiveInvocation->TaskInvocationIdentity == identity && identity &&
        (ActiveInvocation->Binding.GrantedFeatures & (TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK | TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT))) {
        output = {ActiveInvocation, ActiveInvocation->Binding.WorkerArena, nullptr};
        return true;
    }
    return false;
}

bool OwnsStructuredGroup(const StructuredAuthority& authority, AsyncTaskGroupHandle group) {
    if (authority.Command) return IsChildGroup(*authority.Command, group);
    return authority.Task && authority.Arena->CurrentTaskOwnsGroup(*authority.Task, group);
}

template<class Body>
std::uint32_t StructuredCall(void* context, TyeAbiModuleError* error, Body&& body,
    std::uint64_t feature = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK) noexcept {
    return detail::InvokeCAbi(error, "async.task_bridge_failed", "The Host could not prepare this operation.", [&]() -> std::uint32_t {
        StructuredAuthority authority;
        if (!TryStructuredAuthority(context, authority)) {
            SetCError(error, "async.task_wrong_invocation", "The table belongs to another or expired callback.");
            return 0;
        }
        const auto features = authority.Command ? authority.Command->Binding.GrantedFeatures : ActiveStructuredTask->Features;
        if (!(features & feature) || (feature == TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK && !authority.Arena)) {
            SetCError(error, "access.feature_not_granted", "The operation was not granted to this invocation.");
            return 0;
        }
        auto result = body(authority);
        if (!result) SetCError(error, result.GetError());
        return result ? 1u : 0u;
    });
}

Result<void> RequireStructuredGroup(const StructuredAuthority& authority, TyeTaskGroup group) {
    return OwnsStructuredGroup(authority, ToGroup(group)) ? Result<void>::Success() :
        Result<void>::Failure("async.task_group_foreign", "Only the creating invocation may operate this group.");
}

Result<HostResolvedGrant> ResolvePublicGrant(const StructuredAuthority& authority, TyeAccessGrant handle) {
    if (authority.Task) return authority.Arena->ResolveGrant(*authority.Task, handle);
    const auto* access = authority.Command->NativeClaimed ? authority.Command->Binding.NativeAccess : nullptr;
    auto claim = access ? access->ClaimOwner() : nullptr;
    if (!claim) return Result<HostResolvedGrant>::Failure("access.grant_not_admitted", "The Command did not claim shared access.");
    return claim->ResolveGrant(handle);
}

Result<std::vector<HostNativeGrantUse>> TranslateTaskAccess(const StructuredAuthority& authority,
    std::uint32_t mode, const TyeGrantUseV1* access, std::uint32_t count) {
    using Output = Result<std::vector<HostNativeGrantUse>>;
    if (mode == TYE_TASK_NO_SHARED_ACCESS && !access && !count) return Output::Success({});
    const auto features = authority.Command ? authority.Command->Binding.GrantedFeatures : ActiveStructuredTask->Features;
    if (mode != TYE_TASK_GRANTED_ACCESS || !access || !count || count > 64 || !(features & TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT))
        return Output::Failure("access.task_grant_invalid", "Shared Task access requires its declared complete grant set.");
    std::vector<HostNativeGrantUse> uses; uses.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        if (access[index].Flags || access[index].Mode > TYE_ABI_ACCESS_WRITE)
            return Output::Failure("access.task_mode_invalid", "Task uses accept only Read or Write.");
        auto resolved = ResolvePublicGrant(authority, access[index].Grant);
        if (!resolved) return Output::Failure(resolved.GetError());
        auto use = resolved.Value().Use;
        if (access[index].Mode == TYE_ABI_ACCESS_WRITE && use.Mode != CommandAccessMode::Write)
            return Output::Failure("access.mode_denied", "The requested mode exceeds the submitting invocation.");
        use.Mode = access[index].Mode == TYE_ABI_ACCESS_WRITE ? CommandAccessMode::Write : CommandAccessMode::Read;
        uses.push_back(std::move(use));
    }
    return Output::Success(std::move(uses));
}

std::uint32_t TYE_ABI_CALL CStructuredBegin(void* context, const TyeTaskGroupRequestV1* request,
    TyeTaskGroup* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        if (!request || request->StructSize != sizeof(*request) || request->Flags || !output ||
            request->ExtraBudgetBytes > std::numeric_limits<std::size_t>::max())
            return Result<void>::Failure("async.task_group_request_invalid", "A group requires an exact descriptor, zero flags and a bounded budget.");
        auto uses = TranslateTaskAccess(authority, request->AccessMode, request->Access, request->AccessCount);
        if (!uses) return Result<void>::Failure(uses.GetError());
        Result<AsyncTaskGroupHandle> begun = Result<AsyncTaskGroupHandle>::Failure("async.task_parent_invalid", "Invalid parent.");
        if (authority.Command) {
            if (request->Parent.Index || request->Parent.Generation || request->Parent.Provider)
                return Result<void>::Failure("async.task_parent_invalid", "A Command group must have a zero parent.");
            begun = AsyncCommandContext::BeginNativeTaskGroup(*authority.Command->Context, std::move(uses).Value(), request->ExtraBudgetBytes);
        } else {
            if (ToGroup(request->Parent) != authority.Task->Self.Group)
                return Result<void>::Failure("async.task_parent_invalid", "A Task child must name its actual parent group.");
            AsyncTaskGroupRequest translated;
            translated.ParentGroup = authority.Task->Self.Group;
            translated.StructuredPayloads = true; translated.BudgetBytes = request->ExtraBudgetBytes;
            translated.NativeAccess = std::move(uses).Value();
            begun = authority.Arena->BeginTaskGroup(std::move(translated));
        }
        if (!begun) return Result<void>::Failure(begun.GetError());
        *output = FromGroup(begun.Value());
        return Result<void>::Success();
    });
}

std::uint32_t TYE_ABI_CALL CStructuredSubmit(void* context, TyeTaskGroup group,
    const TyeTaskRequestV2* request, TyeAbiTaskHandle* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, group); if (!owns) return owns;
        if (!request || !output || request->StructSize != sizeof(*request) || request->Flags || !request->Invoke ||
            request->Payload.StructSize != sizeof(request->Payload) || request->Payload.Flags ||
            request->Payload.BudgetBytes > std::numeric_limits<std::size_t>::max() ||
            ((request->Payload.Object == nullptr) != (request->Payload.Drop == nullptr)) ||
            (!request->Payload.Object && request->Payload.BudgetBytes))
            return Result<void>::Failure("async.task_request_invalid", "Invalid owned task descriptor.");
        AsyncTaskRequest translated;
        auto uses = TranslateTaskAccess(authority, request->AccessMode, request->Access, request->AccessCount);
        if (!uses) return Result<void>::Failure(uses.GetError());
        translated.NativeAccess = std::move(uses).Value();
        translated.Payload = {request->Payload.Object, request->Payload.Drop, static_cast<std::size_t>(request->Payload.BudgetBytes)};
        translated.CInvoke = request->Invoke;
        auto task = authority.Command ? AsyncCommandContext::Submit(*authority.Command->Context, ToGroup(group), std::move(translated)) :
            authority.Arena->Submit(ToGroup(group), std::move(translated));
        if (!task) return Result<void>::Failure(task.GetError());
        *output = FromTask(task.Value());
        return Result<void>::Success();
    });
}

std::uint32_t TYE_ABI_CALL CStructuredJoin(void* context, TyeTaskGroup group, std::uint64_t wait, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, group); if (!owns) return owns;
        return authority.Command ? AsyncCommandContext::Join(*authority.Command->Context, ToGroup(group), wait) :
            authority.Arena->JoinFromTask(*authority.Task, ToGroup(group), wait);
    });
}
std::uint32_t TYE_ABI_CALL CStructuredCancel(void* context, TyeTaskGroup group, std::uint32_t reason, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, group); if (!owns) return owns;
        if (reason != TYE_TASK_CANCEL_EXPLICIT) return Result<void>::Failure("async.task_cancel_invalid", "Only explicit cancellation is public.");
        return authority.Arena->Cancel(ToGroup(group), AsyncCancelReason::Explicit);
    });
}

std::uint32_t TYE_ABI_CALL CStructuredQuery(void* context, TyeTaskGroup group, TyeTaskGroupStatusV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, group); if (!owns) return owns;
        if (!output || output->StructSize != sizeof(*output)) return Result<void>::Failure("async.task_output_invalid", "Group status requires its exact size.");
        auto snapshot = authority.Arena->Query(ToGroup(group));
        if (!snapshot) return Result<void>::Failure(snapshot.GetError());
        TyeTaskGroupStatusV1 result{}; result.StructSize = sizeof(result);
        switch (snapshot.Value().State) {
        case AsyncTaskGroupState::Open: result.State = TYE_TASK_GROUP_OPEN; break;
        case AsyncTaskGroupState::Joining: result.State = TYE_TASK_GROUP_JOINING; break;
        case AsyncTaskGroupState::Cancelling: result.State = TYE_TASK_GROUP_CANCELLING; break;
        case AsyncTaskGroupState::Completed: result.State = TYE_TASK_GROUP_COMPLETED; break;
        case AsyncTaskGroupState::Failed: result.State = TYE_TASK_GROUP_FAILED; break;
        case AsyncTaskGroupState::Cancelled: result.State = TYE_TASK_GROUP_CANCELLED; break;
        }
        for (const auto& task : snapshot.Value().Tasks) {
            if (task.State == AsyncTaskState::Queued) ++result.Queued;
            else if (task.State == AsyncTaskState::Running) { if (!task.Suspended) ++result.Running; }
            else ++result.LogicallyTerminal;
            if (task.UseExited) ++result.PhysicallyExited;
        }
        *output = result; return Result<void>::Success();
    });
}

std::uint32_t TYE_ABI_CALL CStructuredReclaim(void* context, TyeAbiTaskHandle task, TyeTaskReclaimV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, task.Group); if (!owns) return owns;
        if (!output || output->StructSize != sizeof(*output) || output->Status || output->Payload.StructSize ||
            output->Payload.Flags || output->Payload.Object || output->Payload.Drop || output->Payload.BudgetBytes)
            return Result<void>::Failure("async.task_output_invalid", "Reclaim requires exact size and an empty output owner.");
        const AsyncTaskHandle handle{ToGroup(task.Group), task.Index, task.Generation};
        auto reclaimed = authority.Command ? AsyncCommandContext::ReclaimNativePayload(*authority.Command->Context, handle) :
            authority.Arena->ReclaimPayload(handle, {0, authority.Task->Self});
        if (!reclaimed) return Result<void>::Failure(reclaimed.GetError());
        TyeTaskReclaimV1 result{}; result.StructSize = sizeof(result);
        switch (reclaimed.Value().Outcome) {
        case AsyncTaskOutcome::Succeeded: result.Status = TYE_TASK_SUCCESS; break;
        case AsyncTaskOutcome::Failed: result.Status = TYE_TASK_FAILED; break;
        case AsyncTaskOutcome::Cancelled: result.Status = TYE_TASK_CANCELLED; break;
        }
        const auto& payload = reclaimed.Value().Payload;
        result.Payload = {sizeof(TyeTaskPayloadV1), 0, payload.Object, payload.Drop, payload.BudgetBytes};
        *output = result; return Result<void>::Success();
    });
}

std::uint32_t TYE_ABI_CALL CStructuredRelease(void* context, TyeTaskGroup group, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        auto owns = RequireStructuredGroup(authority, group); if (!owns) return owns;
        auto released = authority.Arena->ReleaseTaskGroup(ToGroup(group));
        if (released && authority.Command) {
            std::erase(authority.Command->ChildGroups, ToGroup(group));
        }
        return released;
    });
}

TyeStructuredTaskHostV2 MakeStructuredTable(std::uint64_t identity, std::uint32_t scope) noexcept {
    return {{sizeof(TyeStructuredTaskHostV2), TYE_STRUCTURED_TASK_VERSION,
        TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, scope,
        TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, reinterpret_cast<void*>(static_cast<std::uintptr_t>(identity))},
        &CStructuredBegin, &CStructuredSubmit, &CStructuredJoin, &CStructuredCancel, &CStructuredQuery,
        &CStructuredReclaim, &CStructuredRelease};
}

std::uint32_t TYE_ABI_CALL CAccessBorrow(void* context, TyeAccessGrant grant,
    TyeBatchViewV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        if (!output || output->StructSize != sizeof(*output))
            return Result<void>::Failure("access.output_invalid", "A batch output requires its exact size.");
        auto resolved = ResolvePublicGrant(authority, grant);
        if (!resolved) return Result<void>::Failure(resolved.GetError());
        const auto& use = resolved.Value();
        if (use.StableView) return Result<void>::Failure("access.representation_mismatch", "Stable Views cannot expose bytes.");
        auto borrowed = authority.Task ? authority.Arena->BorrowNative(*authority.Task, use.Use.Grant, 0, use.Bytes, use.Use.Mode) :
            AsyncCommandContext::BorrowNative(*authority.Command->Context, use.Use.Grant, 0, use.Bytes, use.Use.Mode);
        if (!borrowed) return Result<void>::Failure(borrowed.GetError());
        const auto& view = borrowed.Value();
        // Lossless opaque transport of the ORIGINAL invocation/sequence token.
        // It does not allocate another borrow handle or record.
        *output = {sizeof(*output), use.Mode,
            {static_cast<std::uint32_t>(view.Token.Sequence), static_cast<std::uint32_t>(view.Token.Sequence >> 32), view.Token.Invocation},
            view.ReadData, view.WriteData, view.ByteExtent, view.LayoutRevision};
        return Result<void>::Success();
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

std::uint32_t TYE_ABI_CALL CAccessRelease(void* context, TyeBatchBorrow borrow, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        const HostNativeBorrowToken token{borrow.Provider, (std::uint64_t(borrow.Generation) << 32) | borrow.Index};
        return authority.Task ? authority.Arena->ReleaseNative(*authority.Task, token) :
            AsyncCommandContext::ReleaseNative(*authority.Command->Context, token);
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

std::uint32_t TYE_ABI_CALL CAccessBorrowView(void* context, TyeAccessGrant grant,
    TyeAbiResourceViewV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        if (!output || output->StructSize != sizeof(*output))
            return Result<void>::Failure("access.output_invalid", "A View output requires its exact size.");
        auto resolved = ResolvePublicGrant(authority, grant);
        if (!resolved) return Result<void>::Failure(resolved.GetError());
        if (!resolved.Value().StableView) return Result<void>::Failure("access.representation_mismatch", "Only Stable View grants can borrow Views.");
        auto borrowed = authority.Task ? authority.Arena->BorrowView(*authority.Task, resolved.Value().Use.Grant) :
            AsyncCommandContext::BorrowView(*authority.Command->Context, resolved.Value().Use.Grant);
        if (!borrowed) return Result<void>::Failure(borrowed.GetError());
        *output = borrowed.Value(); return Result<void>::Success();
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

std::uint32_t TYE_ABI_CALL CAccessQueryView(void* context, TyeAbiResourceViewTokenV1 token,
    TyeAbiResourceViewV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        if (!output || output->StructSize != sizeof(*output))
            return Result<void>::Failure("access.output_invalid", "A View output requires its exact size.");
        auto queried = authority.Task ? authority.Arena->QueryView(*authority.Task, token) :
            AsyncCommandContext::QueryView(*authority.Command->Context, token);
        if (!queried) return Result<void>::Failure(queried.GetError());
        *output = queried.Value(); return Result<void>::Success();
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

std::uint32_t TYE_ABI_CALL CAccessReleaseView(void* context, TyeAbiResourceViewTokenV1 token, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) {
        return authority.Task ? authority.Arena->ReleaseView(*authority.Task, token) :
            AsyncCommandContext::ReleaseView(*authority.Command->Context, token);
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

TyeAccessRunV1 MakeAccessTable(std::uint64_t identity, std::uint32_t scope) noexcept {
    return {{sizeof(TyeAccessRunV1), TYE_ACCESS_RUN_VERSION, TYE_ACCESS_RUN_INTERFACE_ID,
        TYE_ACCESS_RUN_CONTRACT_HASH, scope, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK,
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(identity))},
        &CAccessBorrow, &CAccessRelease, &CAccessBorrowView, &CAccessQueryView, &CAccessReleaseView};
}

std::uint32_t TYE_ABI_CALL CResourceBorrowQuery(void* context, TyeBatchBorrow borrow,
    TyeResourceBorrowViewV1* output, TyeAbiModuleError* error) {
    return StructuredCall(context, error, [&](const StructuredAuthority& authority) -> Result<void> {
        if (!output || output->StructSize != sizeof(*output))
            return Result<void>::Failure("access.output_invalid", "Resource query requires the exact output size.");
        const HostNativeBorrowToken token{borrow.Provider, (std::uint64_t(borrow.Generation) << 32) | borrow.Index};
        auto queried = [&]() -> Result<TyeResourceBorrowViewV1> {
            if (authority.Task) return authority.Arena->QueryResource(*authority.Task, token);
            auto active = FindInvocation(*authority.Command->Context);
            if (!active) return Result<TyeResourceBorrowViewV1>::Failure(active.GetError());
            auto* access = active.Value()->NativeClaimed ? active.Value()->Binding.NativeAccess : nullptr;
            if (!access) return Result<TyeResourceBorrowViewV1>::Failure("access.grant_not_admitted", "No original Resource access was claimed.");
            return access->QueryResource(token);
        }();
        if (!queried) return Result<void>::Failure(queried.GetError());
        queried.Value().Borrow = borrow; *output = queried.Value();
        return Result<void>::Success();
    }, TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT);
}

TyeResourceBorrowQueryHostV1 MakeResourceQueryTable(std::uint64_t identity, std::uint32_t scope) noexcept {
    return {{sizeof(TyeResourceBorrowQueryHostV1), TYE_RESOURCE_BORROW_QUERY_VERSION,
        TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID, TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH,
        scope, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, reinterpret_cast<void*>(static_cast<std::uintptr_t>(identity))}, &CResourceBorrowQuery};
}

bool AccessExtensionAvailable(const void* context, std::uint64_t granted) noexcept {
    const auto& invocation = *static_cast<const InvocationState*>(context);
    return (granted & TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT) && invocation.TaskInvocationIdentity &&
        invocation.NativeClaimed && invocation.Binding.NativeAccess;
}
void WriteAccessExtension(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    const auto table = MakeAccessTable(ActiveInvocation->TaskInvocationIdentity, TYE_ABI_HOST_SCOPE_COMMAND_RUN);
    const auto bytes = std::min<std::size_t>(size, sizeof(table));
    std::memcpy(output, &table, bytes - (bytes - sizeof(TyeHostTableHeaderV1)) % sizeof(void*));
}
void WriteResourceQueryExtension(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    const auto table = MakeResourceQueryTable(ActiveInvocation->TaskInvocationIdentity, TYE_ABI_HOST_SCOPE_COMMAND_RUN);
    const auto bytes = std::min<std::size_t>(size, sizeof(table));
    std::memcpy(output, &table, bytes - (bytes - sizeof(TyeHostTableHeaderV1)) % sizeof(void*));
}

std::uint32_t TYE_WORK_CALL StructuredCancellation(const void* opaque) noexcept {
    StructuredAuthority authority;
    return !TryStructuredAuthority(const_cast<void*>(opaque), authority) ||
        !authority.Task || authority.Task->IsCancellationRequested() ? 1u : 0u;
}

bool StructuredExtensionAvailable(const void* context, std::uint64_t granted) noexcept {
    const auto& invocation = *static_cast<const InvocationState*>(context);
    return invocation.Binding.WorkerArena && invocation.Binding.Grant.IsValid() &&
        invocation.Binding.Grant.WorkBudgetBytes >= AsyncHostMinimumWorkBudgetBytes(AsyncHostCapabilityRoundTrip::TaskGroup) &&
        (granted & TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK) && invocation.TaskInvocationIdentity;
}
void WriteStructuredExtension(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    const auto table = MakeStructuredTable(ActiveInvocation->TaskInvocationIdentity, TYE_ABI_HOST_SCOPE_COMMAND_RUN);
    // Only complete function pointer prefixes may be copied.
    const auto bytes = std::min<std::size_t>(size, sizeof(table));
    std::memcpy(output, &table, bytes - (bytes - sizeof(TyeHostTableHeaderV1)) % sizeof(void*));
}

bool OccurrenceExtensionAvailable(const void* context, std::uint64_t granted) noexcept {
    const auto& invocation = *static_cast<const InvocationState*>(context);
    constexpr auto features = TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE | TYE_ABI_ASYNC_FEATURE_TRIGGER;
    if ((granted & features) != features || !invocation.Binding.Runtime || invocation.Binding.Targets.size() != 1)
        return false;
    const auto& target = invocation.Binding.Targets.front();
    return target.Target == invocation.Binding.Node && !target.OccurrenceConsumed &&
        target.SelectedOccurrence.Binding == target.Binding && target.SelectedOccurrence.Sequence &&
        target.SelectedOccurrence.State == AsyncTriggerState::Open;
}

TyeTriggerOccurrenceHostV1 MakeOccurrenceTable(void* context) noexcept {
    return {{sizeof(TyeTriggerOccurrenceHostV1), TYE_TRIGGER_OCCURRENCE_VERSION,
        TYE_TRIGGER_OCCURRENCE_INTERFACE_ID, TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context}, &CTriggerOccurrenceQuery};
}
void WriteOccurrenceExtension(void* context, std::uint64_t, void* output, std::uint32_t) noexcept {
    const auto table = MakeOccurrenceTable(context);
    std::memcpy(output, &table, sizeof(table));
}

const std::array<detail::CommandRunHostExtensionDescriptor, 6>&
CommandRunExtensionRegistry() noexcept {
    static const std::array<detail::CommandRunHostExtensionDescriptor, 6>
        registry{{
        {TYE_TRIGGER_OCCURRENCE_INTERFACE_ID, TYE_TRIGGER_OCCURRENCE_CONTRACT_HASH,
         TYE_TRIGGER_OCCURRENCE_VERSION, sizeof(TyeTriggerOccurrenceHostV1), sizeof(TyeTriggerOccurrenceHostV1),
         &OccurrenceExtensionAvailable, &WriteOccurrenceExtension},
        {TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID, TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH,
         TYE_RESOURCE_BORROW_QUERY_VERSION, sizeof(TyeHostTableHeaderV1), sizeof(TyeResourceBorrowQueryHostV1),
         &AccessExtensionAvailable, &WriteResourceQueryExtension},
        {TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH,
         TYE_ACCESS_RUN_VERSION, sizeof(TyeHostTableHeaderV1), sizeof(TyeAccessRunV1),
         &AccessExtensionAvailable, &WriteAccessExtension},
        {TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
         TYE_STRUCTURED_TASK_VERSION, sizeof(TyeHostTableHeaderV1), sizeof(TyeStructuredTaskHostV2),
         &StructuredExtensionAvailable, &WriteStructuredExtension},
        {TYE_WORK_SOURCE_HOST_INTERFACE_ID, TYE_WORK_SOURCE_HOST_CONTRACT_HASH,
         TYE_WORK_SOURCE_HOST_VERSION, sizeof(TyeHostTableHeaderV1), sizeof(TyeWorkSourceHostV1),
         &LifecycleExtensionAvailable, &WriteLifecycleExtension},
        {TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID,
         TYE_ABI_ASYNC_WORK_HOST_CONTRACT_HASH,
         TYE_ABI_ASYNC_WORK_HOST_VERSION,
         TYE_ABI_ASYNC_WORK_HOST_V1_PREFIX_SIZE,
         sizeof(TyeAbiAsyncWorkHostApi),
         &WorkExtensionAvailable,
         &WriteWorkExtension},
    }};
    return registry;
}

std::uint32_t TYE_ABI_CALL CQueryCommandRunExtension(
    void* context,
    const TyeAbiHostExtensionRequest* request,
    void* output,
    std::uint32_t outputSize,
    TyeAbiModuleError* error) {
    auto active = FindInvocation(context);
    if (!active) {
        SetCError(error, active.GetError());
        return 0;
    }
    if (!request || request->StructSize < sizeof(*request)) {
        SetCError(error, "host.extension_query_rejected", "A complete Host extension request is required.");
        return 0;
    }
    if ((request->InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID || request->InterfaceId == TYE_ACCESS_RUN_INTERFACE_ID ||
        request->InterfaceId == TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID) &&
        (request->MinimumStructSize < sizeof(TyeHostTableHeaderV1) ||
         (request->MinimumStructSize - sizeof(TyeHostTableHeaderV1)) % sizeof(void*) != 0)) {
        SetCError(error, "host.extension_query_rejected", "A structured table prefix must end at a complete field.");
        return 0;
    }
    const auto& selection = active.Value()->Binding.Grant.Selection;
    const auto& registry = CommandRunExtensionRegistry();
    const auto selected = std::find_if(registry.begin(), registry.end(), [&](const auto& d) {
        return d.InterfaceId == request->InterfaceId && selection &&
            selection->Allows(d.InterfaceId, d.ContractHash, d.InterfaceVersion,
                TYE_ABI_HOST_SCOPE_COMMAND_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK);
    });
    if (selected == registry.end()) {
        SetCError(error, "host.extension_query_rejected", "The contract was not selected for this generation.");
        return 0;
    }
    if (detail::ResolveCommandRunHostExtension(
            CommandRunExtensionRegistry(), request, active.Value(), context,
            active.Value()->Binding.GrantedFeatures, output, outputSize)) {
        return 1;
    }
    SetCError(
        error, "host.extension_query_rejected",
        "The requested Host extension was not declared, is unavailable, or is incompatible in this scope.");
    return 0;
}

std::uint32_t TYE_ABI_CALL CQueryUnavailableExtension(
    void*, const TyeAbiHostExtensionRequest*, void*, std::uint32_t,
    TyeAbiModuleError* error) {
    SetCError(
        error, "host.extension_unavailable",
        "No optional Host extension is available in this callback scope.");
    return 0;
}

bool TaskStructuredAvailable(const void* opaque, std::uint64_t features) noexcept {
    const auto& frame = *static_cast<const StructuredTaskFrame*>(opaque);
    return frame.Arena && (features & TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK);
}
bool TaskAccessAvailable(const void* opaque, std::uint64_t features) noexcept {
    const auto& frame = *static_cast<const StructuredTaskFrame*>(opaque);
    return (features & TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT) && frame.Arena->HasTaskAccess(*frame.Task, false);
}
bool TaskResourceAvailable(const void* opaque, std::uint64_t features) noexcept {
    const auto& frame = *static_cast<const StructuredTaskFrame*>(opaque);
    return (features & TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT) && frame.Arena->HasTaskAccess(*frame.Task, true);
}
template<class Table> void CopyTaskTable(const Table& table, void* output, std::uint32_t size) noexcept {
    const auto bytes = std::min<std::size_t>(size, sizeof(table));
    std::memcpy(output, &table, bytes - (bytes - sizeof(TyeHostTableHeaderV1)) % sizeof(void*));
}
void WriteTaskStructured(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    CopyTaskTable(MakeStructuredTable(ActiveStructuredTask->Identity, TYE_ABI_HOST_SCOPE_TASK_RUN), output, size);
}
void WriteTaskAccess(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    CopyTaskTable(MakeAccessTable(ActiveStructuredTask->Identity, TYE_ABI_HOST_SCOPE_TASK_RUN), output, size);
}
void WriteTaskResource(void*, std::uint64_t, void* output, std::uint32_t size) noexcept {
    CopyTaskTable(MakeResourceQueryTable(ActiveStructuredTask->Identity, TYE_ABI_HOST_SCOPE_TASK_RUN), output, size);
}
const std::array<detail::CommandRunHostExtensionDescriptor, 3>& TaskExtensionRegistry() noexcept {
    static const std::array<detail::CommandRunHostExtensionDescriptor, 3> registry{{
        {TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH, TYE_STRUCTURED_TASK_VERSION,
         sizeof(TyeHostTableHeaderV1), sizeof(TyeStructuredTaskHostV2), &TaskStructuredAvailable, &WriteTaskStructured},
        {TYE_ACCESS_RUN_INTERFACE_ID, TYE_ACCESS_RUN_CONTRACT_HASH, TYE_ACCESS_RUN_VERSION,
         sizeof(TyeHostTableHeaderV1), sizeof(TyeAccessRunV1), &TaskAccessAvailable, &WriteTaskAccess},
        {TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID, TYE_RESOURCE_BORROW_QUERY_CONTRACT_HASH, TYE_RESOURCE_BORROW_QUERY_VERSION,
         sizeof(TyeHostTableHeaderV1), sizeof(TyeResourceBorrowQueryHostV1), &TaskResourceAvailable, &WriteTaskResource}
    }};
    return registry;
}
std::uint32_t TYE_ABI_CALL CQueryTaskExtension(void* context, const TyeAbiHostExtensionRequest* request,
    void* output, std::uint32_t size, TyeAbiModuleError* error) {
    StructuredAuthority authority;
    if (!TryStructuredAuthority(context, authority) || !authority.Task || !request ||
        request->StructSize != sizeof(*request) || !ActiveStructuredTask->Selection ||
        !ActiveStructuredTask->Selection->Allows(request->InterfaceId, request->ContractHash,
            request->InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID ? TYE_STRUCTURED_TASK_VERSION : 1,
            TYE_ABI_HOST_SCOPE_TASK_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK) ||
        request->MinimumStructSize < sizeof(TyeHostTableHeaderV1) ||
        (request->MinimumStructSize - sizeof(TyeHostTableHeaderV1)) % sizeof(void*) ||
        !detail::ResolveCommandRunHostExtension(TaskExtensionRegistry(), request, ActiveStructuredTask,
            context, ActiveStructuredTask->Features, output, size, TYE_ABI_HOST_SCOPE_TASK_RUN)) {
        SetCError(error, "host.extension_query_rejected", "This extension is not available to the actual Task callback.");
        return 0;
    }
    return 1;
}
TyeAbiHostExtensionQueryApi TaskQueryApi(void* context) noexcept {
    return {sizeof(TyeAbiHostExtensionQueryApi), TYE_ABI_HOST_EXTENSION_QUERY_VERSION,
        TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID, TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_TASK_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, context, &CQueryTaskExtension, {}};
}

}  // namespace

bool detail::ResolveCommandRunHostExtension(
    std::span<const CommandRunHostExtensionDescriptor> registry,
    const TyeAbiHostExtensionRequest* request,
    const void* availabilityContext,
    void* callbackContext,
    std::uint64_t grantedFeatures,
    void* output,
    std::uint32_t outputSize, std::uint32_t scope) noexcept {
    if (request == nullptr || request->StructSize < sizeof(*request) ||
        request->MinimumVersion == 0 ||
        request->Scope != scope || output == nullptr ||
        std::any_of(
            std::begin(request->Reserved), std::end(request->Reserved),
            [](std::uint64_t value) { return value != 0; })) {
        return false;
    }
    for (const auto& descriptor : registry) {
        if (request->InterfaceId != descriptor.InterfaceId) continue;
        const bool descriptorValid = descriptor.InterfaceId != 0 &&
            descriptor.ContractHash != 0 && descriptor.InterfaceVersion != 0 &&
            descriptor.MinimumPrefixSize != 0 &&
            descriptor.MinimumPrefixSize <= descriptor.StructSize &&
            descriptor.Available != nullptr && descriptor.Write != nullptr;
        if (!descriptorValid ||
            request->ContractHash != descriptor.ContractHash ||
            request->MinimumVersion > descriptor.InterfaceVersion ||
            request->MinimumStructSize < descriptor.MinimumPrefixSize ||
            request->MinimumStructSize > descriptor.StructSize ||
            outputSize < request->MinimumStructSize ||
            !descriptor.Available(availabilityContext, grantedFeatures)) {
            return false;
        }
        descriptor.Write(
            callbackContext, grantedFeatures, output,
            std::min(outputSize, descriptor.StructSize));
        return true;
    }
    return false;
}

void detail::AppendExecutorHostInterfaces(std::vector<HostInterfaceContract>& output) {
    const auto append = [&](const auto& registry, std::uint32_t scope) {
        for (const auto& d : registry) {
            bool complete = true;
            if (d.InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID) {
                const auto t = MakeStructuredTable(0, scope);
                complete = t.Begin && t.Submit && t.Join && t.Cancel && t.Query && t.ReclaimPayload && t.ReleaseGroup;
            } else if (d.InterfaceId == TYE_ACCESS_RUN_INTERFACE_ID) {
                const auto t = MakeAccessTable(0, scope);
                complete = t.Borrow && t.ReleaseBorrow && t.BorrowView && t.QueryView && t.ReleaseView;
            } else if (d.InterfaceId == TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID) {
                complete = MakeResourceQueryTable(0, scope).Query != nullptr;
            } else if (d.InterfaceId == TYE_TRIGGER_OCCURRENCE_INTERFACE_ID) {
                complete = MakeOccurrenceTable(nullptr).Query != nullptr;
            }
            std::uint64_t operations = 0;
            std::uint32_t step = sizeof(void*);
            if (d.InterfaceId == TYE_STRUCTURED_TASK_INTERFACE_ID) operations = TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK;
            else if (d.InterfaceId == TYE_ACCESS_RUN_INTERFACE_ID || d.InterfaceId == TYE_RESOURCE_BORROW_QUERY_INTERFACE_ID)
                operations = TYE_ABI_ASYNC_FEATURE_ACCESS_GRANT;
            else if (d.InterfaceId == TYE_TRIGGER_OCCURRENCE_INTERFACE_ID) { operations = TYE_ABI_ASYNC_FEATURE_TRIGGER_OCCURRENCE; step = 0; }
            else if (d.InterfaceId == TYE_WORK_SOURCE_HOST_INTERFACE_ID) {
                const auto t = MakeWorkSourceTable(nullptr, AsyncWorkHostFeatures);
                complete = t.Arm == &CArmSource;
                operations = TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
                step = 1; // Existing WorkSource Query accepts any byte prefix in its range.
            } else if (d.InterfaceId == TYE_ABI_ASYNC_WORK_HOST_INTERFACE_ID) {
                const auto t = MakeAsyncWorkApi(nullptr, true, AsyncWorkHostFeatures);
                if (t.WorkComplete == &CWorkComplete && t.WorkFail == &CWorkFail && t.WorkCancel == &CWorkCancel &&
                    t.WorkQuery == &CWorkQuery && t.WorkReap == &CWorkReap) operations |= TYE_ABI_ASYNC_FEATURE_WORK_TOKEN;
                if (t.TriggerArm == &CTriggerArm && t.TriggerQuery == &CTriggerQuery && t.TriggerClaim == &CTriggerClaim &&
                    t.TriggerCommit == &CTriggerCommit && t.TriggerAbort == &CTriggerAbort) operations |= TYE_ABI_ASYNC_FEATURE_TRIGGER;
                if (t.TriggerArm == &CTriggerArm) operations |= TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER;
                if (t.ResultBorrow == &CResultBorrow && t.ResultRelease == &CResultRelease) operations |= TYE_ABI_ASYNC_FEATURE_RESULT_BORROW;
                if (t.LocalBind == &CLocalBind && t.LocalQuery == &CLocalQuery && t.LocalClaim == &CLocalClaim &&
                    t.LocalCommit == &CLocalCommit && t.LocalCancelClaim == &CLocalCancelClaim && t.LocalRelease == &CLocalRelease)
                    operations |= TYE_ABI_ASYNC_FEATURE_LOCAL_STATE;
                step = 1; // Preserve the original Query contract; operation floors are checked separately.
            }
            if (complete && operations && d.Available && d.Write && d.MinimumPrefixSize && d.StructSize >= d.MinimumPrefixSize)
                output.push_back({d.InterfaceId, d.ContractHash, d.InterfaceVersion, d.StructSize, scope,
                    TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, d.MinimumPrefixSize, step,
                    HostInterfaceContract::Acquisition::Query, operations});
        }
    };
    append(CommandRunExtensionRegistry(), TYE_ABI_HOST_SCOPE_COMMAND_RUN);
    append(TaskExtensionRegistry(), TYE_ABI_HOST_SCOPE_TASK_RUN);
    // Same query implementation wired into every actual v2 invocation below.
    const auto query = TaskQueryApi(nullptr);
    if (query.QueryExtension) output.push_back({query.InterfaceId, query.ContractHash, query.InterfaceVersion, query.StructSize, query.Scope,
        query.Lifetime, query.StructSize, 0, HostInterfaceContract::Acquisition::Query, TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK});
    const auto external = MakeExternalWork(nullptr, nullptr);
    const auto& completion = external.Completion;
    if (completion.Complete == &CExternalWorkComplete && completion.Fail == &CExternalWorkFail &&
        external.Cancellation.IsCancellationRequested == &CWorkCancellation && external.ConfirmExit == &CExternalExit)
        output.push_back({completion.InterfaceId, completion.ContractHash, completion.InterfaceVersion, completion.StructSize,
            completion.Scope, completion.Lifetime, completion.StructSize, 0, HostInterfaceContract::Acquisition::Returned,
            TYE_ABI_ASYNC_FEATURE_COMPLETION_ADAPTER});
}

AsyncTaskOutcome detail::InvokeStructuredTaskC(AsyncTaskGroupRuntime& arena, const AsyncTaskContext& task,
    void* payload, std::uint32_t (TYE_ABI_CALL *invoke)(const TyeTaskInvocationV2*)) noexcept {
    const auto identity = AllocateHostInvocationIdentity();
    if (!identity) return AsyncTaskOutcome::Failed;
    StructuredTaskFrame frame{&arena, &task, identity, arena.CurrentTaskFeatures(task), arena.CurrentTaskSelection(task)};
    if (!frame.Selection ||
        !frame.Selection->Allows(TYE_STRUCTURED_TASK_INTERFACE_ID, TYE_STRUCTURED_TASK_CONTRACT_HASH,
            TYE_STRUCTURED_TASK_VERSION, TYE_ABI_HOST_SCOPE_TASK_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK) ||
        !frame.Selection->Allows(TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID, TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH,
            TYE_ABI_HOST_EXTENSION_QUERY_VERSION, TYE_ABI_HOST_SCOPE_TASK_RUN, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK))
        return AsyncTaskOutcome::Failed;
    auto* previous = ActiveStructuredTask;
    ActiveStructuredTask = &frame;
    const auto table = MakeStructuredTable(identity, TYE_ABI_HOST_SCOPE_TASK_RUN);
    const auto access = MakeAccessTable(identity, TYE_ABI_HOST_SCOPE_TASK_RUN);
    const auto extensions = TaskQueryApi(table.Header.Context);
    const TyeTaskInvocationV2 invocation{sizeof(TyeTaskInvocationV2), 0, FromTask(task.Self), &table,
        TaskAccessAvailable(&frame, frame.Features) && frame.Selection->Allows(TYE_ACCESS_RUN_INTERFACE_ID,
            TYE_ACCESS_RUN_CONTRACT_HASH, TYE_ACCESS_RUN_VERSION, TYE_ABI_HOST_SCOPE_TASK_RUN,
            TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK) ? &access : nullptr,
        {sizeof(TyeWorkCancellationV1), 1, table.Header.Context, &StructuredCancellation}, payload, extensions};
    std::uint32_t result = TYE_TASK_FAILED;
    try { result = invoke(&invocation); } catch (...) {}
    ActiveStructuredTask = previous;
    switch (result) {
    case TYE_TASK_SUCCESS: return AsyncTaskOutcome::Succeeded;
    case TYE_TASK_CANCELLED: return AsyncTaskOutcome::Cancelled;
    default: return AsyncTaskOutcome::Failed;
    }
}

void async_command_context_test::SetExternalArmAcceptedHook(void (*hook)(void*) noexcept, void* context) noexcept {
    ExternalArmAcceptedHookContext.store(context, std::memory_order_release);
    ExternalArmAcceptedHook.store(hook, std::memory_order_release);
}

void async_command_context_test::FailNextCompletionPayloadCopy() noexcept {
    FailNextCompletionPayloadCopyFlag.store(true, std::memory_order_release);
}

void async_command_context_test::FailNextCallbackLedgerReservation() noexcept {
    FailNextCallbackLedgerReservationFlag.store(true, std::memory_order_release);
}

void async_command_context_test::FailNextTriggerClaimLedgerPublish() noexcept {
    FailNextTriggerClaimLedgerPublishFlag.store(true, std::memory_order_release);
}

void async_command_context_test::FailNextResultBorrowLedgerPublish() noexcept {
    FailNextResultBorrowLedgerPublishFlag.store(true, std::memory_order_release);
}

void async_command_context_test::FailNextLocalClaimLedgerPublish() noexcept {
    FailNextLocalClaimLedgerPublishFlag.store(true, std::memory_order_release);
}

void async_command_context_test::FailNextChildGroupLedgerPublish() noexcept {
    FailNextChildGroupLedgerPublishFlag.store(true, std::memory_order_release);
}

TyeAbiAsyncWorkHostApi MakeCAbiAsyncCommandRunHost(
    CommandRunContext& context) noexcept {
    return MakeAsyncWorkApi(
        InvocationCallbackContext(&context), true, InvocationFeatures(&context));
}

TyeAbiAsyncTaskGroupHostApi MakeCAbiAsyncTaskGroupCommandRunHost(
    CommandRunContext& context) noexcept {
    return MakeAsyncTaskGroupApi(
        InvocationCallbackContext(&context), true, InvocationFeatures(&context));
}

TyeAbiHostExtensionQueryApi MakeCAbiHostExtensionQuery(
    std::uint32_t scope,
    void* context,
    bool asyncAvailable) noexcept {
    TyeAbiHostExtensionQueryApi api{};
    api.StructSize = sizeof(api);
    api.InterfaceVersion = TYE_ABI_HOST_EXTENSION_QUERY_VERSION;
    api.InterfaceId = TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID;
    api.ContractHash = TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH;
    api.Scope = scope;
    api.Lifetime = TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK;
    api.Context = context;
    api.QueryExtension = asyncAvailable &&
            scope == TYE_ABI_HOST_SCOPE_COMMAND_RUN
        ? &CQueryCommandRunExtension
        : &CQueryUnavailableExtension;
    if (asyncAvailable && scope == TYE_ABI_HOST_SCOPE_COMMAND_RUN)
        api.Context = InvocationCallbackContext(context);
    return api;
}

void FillCAbiAsyncExecutionScope(
    const CommandRunContext& context,
    TyeAbiExecutionIdentity& execution) noexcept {
    if (IsCurrentInvocation(&context)) {
        FillExecutionScope(execution, ActiveInvocation->Binding.World);
    }
}

struct detail::AsyncCommandInvocationScope::State final {
    const std::uint64_t CallbackIdentity = AllocateHostInvocationIdentity();
    HostCallbackExecutionScope CallbackExecution{CallbackIdentity};
    InvocationState Invocation;
    InvocationState* Previous = nullptr;
    bool Finished = false;
};

detail::AsyncCommandInvocationScope::AsyncCommandInvocationScope(
    CommandRunContext& context,
    AsyncCommandInvocationBinding binding)
    : _state(std::make_unique<State>()) {
    _state->Invocation.Context = &context;
    _state->Invocation.CallbackExecution = &_state->CallbackExecution;
    _state->Invocation.Binding = std::move(binding);
    // All callback tables share the original one-shot authority, including
    // Work/Query tables that previously borrowed a recyclable Context address.
    _state->Invocation.TaskInvocationIdentity = _state->CallbackIdentity;
    if (!_state->Invocation.TaskInvocationIdentity) throw std::bad_alloc{};
    if (ConsumeFault(FailNextCallbackLedgerReservationFlag)) {
        throw std::bad_alloc{};
    }
    _state->Invocation.Borrows.reserve(InvocationState::MaximumBorrows);
    _state->Invocation.TriggerClaims.reserve(
        InvocationState::MaximumTriggerClaims);
    _state->Invocation.LocalClaims.reserve(
        InvocationState::MaximumLocalClaims);
    if (_state->Invocation.Binding.WorkerArena)
        _state->Invocation.ChildGroups.reserve(_state->Invocation.Binding.WorkerArena->GroupCapacity());
    _state->Previous = ActiveInvocation;
    ActiveInvocation = &_state->Invocation;
}

bool detail::HasActiveExecutorInvocation() noexcept {
    return ActiveInvocation != nullptr || AsyncTaskGroupRuntime::HasActiveTaskInvocation();
}

detail::AsyncCommandInvocationScope::~AsyncCommandInvocationScope() {
    static_cast<void>(Finish());
}

CommandCallbackEvidence CurrentCommandCallbackEvidence() noexcept {
    if (!ActiveInvocation || !IsCurrentInvocation(ActiveInvocation->Context) || !ActiveInvocation->InCallback) return {};
    return {ActiveInvocation->Context, ActiveInvocation->CallbackPlacement, ActiveInvocation->Binding.ParentAccess};
}
void CloseCommandCallbackRequests(CommandRunContext& context) noexcept {
    if (ActiveInvocation && ActiveInvocation->Context == &context)
        ActiveInvocation->Requests.Close();
}
void detail::AsyncCommandInvocationScope::BeginCallback(const HostCommandPlacementGrant* placement) noexcept {
    if (!_state || _state->Finished || !_state->Invocation.Requests.IsOpen() || ActiveInvocation != &_state->Invocation) return;
    _state->Invocation.CallbackPlacement = placement;
    _state->Invocation.InCallback = true;
}
void detail::AsyncCommandInvocationScope::EndCallback() noexcept {
    if (!_state || !_state->Invocation.InCallback) return;
    _state->Invocation.InCallback = false;
    // EndControls and the following guard/payload cleanup may execute foreign
    // code. Retain the original invocation/physical roots and reentry gate,
    // but close every Command request route before entering cleanup callbacks.
    _state->Invocation.Requests.Close();
    _state->Invocation.CallbackPlacement = nullptr;
    CommandRunContextHostAccess::EndControls(*_state->Invocation.Context);
}

Result<void> detail::AsyncCommandInvocationScope::ClaimNativeAccess() {
    if (!_state || _state->Finished || !_state->Invocation.Requests.IsOpen()) return Result<void>::Failure("access.invocation_closed", "The callback already finished.");
    auto& invocation = _state->Invocation;
    auto& binding = invocation.Binding;
    if (invocation.NativeClaimed)
        return Result<void>::Failure("access.invocation_already_claimed", "The callback already owns its native authority.");
    const auto metadata = CommandRunContextHostAccess::Inspect(*invocation.Context);
    const auto execution = invocation.Context->Execution();
    if (invocation.Context->Command() != binding.Node.Origin || metadata.Owner != binding.Owner ||
        metadata.World != binding.World.AsLegacyWorld() || metadata.PlanGeneration != binding.PlanGeneration ||
        metadata.Partition != binding.Partition || execution.ExecutionSet != binding.ExecutionSet || execution.Epoch != binding.Epoch)
        return Result<void>::Failure("access.invocation_identity_mismatch", "The Host binding and callback identity must agree.");
    if (!binding.NativeAccess) return Result<void>::Success();
    auto claimed = binding.NativeAccess->Claim(binding.Node.Origin, binding.Owner, binding.World,
        binding.ExecutionSet, binding.PlanGeneration, binding.Partition, binding.Epoch);
    invocation.NativeClaimed = claimed.IsSuccess();
    return claimed;
}

Result<HostNativeBatchView> AsyncCommandContext::BorrowNative(CommandRunContext& context,
    const std::shared_ptr<const void>& grant, std::uint64_t offset, std::uint64_t bytes, CommandAccessMode mode) {
    auto invocation = FindInvocation(context);
    if (!invocation) return Result<HostNativeBatchView>::Failure(invocation.GetError());
    auto* access = invocation.Value()->NativeClaimed ? invocation.Value()->Binding.NativeAccess : nullptr;
    if (!access) return Result<HostNativeBatchView>::Failure("access.grant_not_admitted", "The callback has no native grant authority.");
    auto claim = access->ClaimOwner();
    PublicationVisibilityGuard gate(claim->Gate());
    if (invocation.Value()->Binding.WorkerArena && invocation.Value()->Binding.WorkerArena->HasNativeDelegation(
            claim, {claim->Identity(), {}}, {grant, mode}))
        return Result<HostNativeBatchView>::Failure("access.range_delegated", "The child group still owns this parent range.");
    return access->Borrow(grant.get(), offset, bytes, mode);
}

Result<TyeAbiResourceViewV1> AsyncCommandContext::BorrowView(CommandRunContext& context,
    const std::shared_ptr<const void>& grant) {
    using Output = Result<TyeAbiResourceViewV1>;
    auto invocation = FindInvocation(context);
    if (!invocation) return Output::Failure(invocation.GetError());
    auto* access = invocation.Value()->NativeClaimed ? invocation.Value()->Binding.NativeAccess : nullptr;
    if (!access) return Output::Failure("access.grant_not_admitted", "The callback has no admitted grants.");
    auto claim = access->ClaimOwner();
    if (!claim) return Output::Failure("access.invocation_closed", "The callback has ended.");
    {
        PublicationVisibilityGuard gate(claim->Gate());
        if (invocation.Value()->Binding.WorkerArena && invocation.Value()->Binding.WorkerArena->HasNativeDelegation(
            claim, {claim->Identity(), {}}, {grant, CommandAccessMode::Read}))
            return Output::Failure("access.range_delegated", "A child group still owns this range.");
    }
    // Export is module code. Existing invocation authority survives Prepare/
    // Revoke; do not hold the publication gate across the original Resource call.
    return access->BorrowView(grant.get());
}

Result<TyeAbiResourceViewV1> AsyncCommandContext::QueryView(CommandRunContext& context, TyeAbiResourceViewTokenV1 token) {
    auto invocation = FindInvocation(context);
    if (!invocation) return Result<TyeAbiResourceViewV1>::Failure(invocation.GetError());
    auto* access = invocation.Value()->NativeClaimed ? invocation.Value()->Binding.NativeAccess : nullptr;
    if (!access) return Result<TyeAbiResourceViewV1>::Failure("access.grant_not_admitted", "The callback has no admitted grants.");
    return access->QueryView(token);
}

Result<void> AsyncCommandContext::ReleaseView(CommandRunContext& context, TyeAbiResourceViewTokenV1 token) {
    auto invocation = FindInvocation(context);
    if (!invocation) return Result<void>::Failure(invocation.GetError());
    auto* access = invocation.Value()->NativeClaimed ? invocation.Value()->Binding.NativeAccess : nullptr;
    if (!access) return Result<void>::Failure("access.grant_not_admitted", "The callback has no admitted grants.");
    return access->ReleaseView(token);
}

Result<AsyncTaskGroupHandle> AsyncCommandContext::BeginNativeTaskGroup(CommandRunContext& context,
    std::vector<HostNativeGrantUse> uses, std::size_t budgetBytes) {
    using Output = Result<AsyncTaskGroupHandle>;
    auto active = FindInvocation(context);
    if (!active || !active.Value()->Binding.WorkerArena || (!uses.empty() && !active.Value()->NativeClaimed))
        return Output::Failure("async.command_worker_arena_unbound", "Native structured groups require the actual Command callback.");
    auto& invocation = *active.Value();
    auto& binding = invocation.Binding;
    if ((binding.GrantedFeatures & (AsyncHostFeatureBit(AsyncHostFeature::TaskGroup) |
        TYE_ABI_ASYNC_FEATURE_STRUCTURED_TASK)) == 0 || !binding.Grant.IsValid())
        return Output::Failure("async.task_grant_required", "The Command has no immutable structured Task grant.");
    if (invocation.NativeClaimed) {
        auto checked = binding.NativeAccess->CheckDelegation(uses);
        if (!checked) return Output::Failure(checked.GetError());
    }
    if (!LedgerHasCapacity(invocation.ChildGroups, invocation.ChildGroups.capacity(), FailNextChildGroupLedgerPublishFlag))
        return Output::Failure("async.callback_child_group_capacity_exhausted", "The parent group ledger is full.");
    AsyncTaskGroupRequest request;
    request.Owner = binding.Owner; request.World = binding.World; request.ParentCommand = binding.Node.Origin;
    request.ParentAffinity = binding.Affinity; request.BudgetBytes = budgetBytes; request.CodeLifetime = binding.CodeLifetime;
    request.ParentPlacement = binding.Placement;
    request.ExecutionSet = binding.ExecutionSet; request.PlanGeneration = binding.PlanGeneration;
    request.Partition = binding.Partition; request.OriginEpoch = binding.Epoch; request.Grant = binding.Grant;
    if (invocation.NativeClaimed) request.NativeClaim = binding.NativeAccess->ClaimOwner();
    request.CommandInvocation = request.NativeClaim ? request.NativeClaim->Identity() : invocation.TaskInvocationIdentity;
    request.StructuredPayloads = true; request.NativeAccess = std::move(uses);
    auto begun = binding.WorkerArena->BeginTaskGroup(std::move(request));
    if (begun) invocation.ChildGroups.push_back(begun.Value());
    return begun;
}

Result<AsyncTaskPayloadReclaim> AsyncCommandContext::ReclaimNativePayload(CommandRunContext& context, AsyncTaskHandle task) {
    auto active = FindInvocation(context);
    if (!active || !active.Value()->Binding.WorkerArena ||
        !IsChildGroup(*active.Value(), task.Group))
        return Result<AsyncTaskPayloadReclaim>::Failure("async.task_reclaim_unauthorized", "Only the original current Command can reclaim this Task payload.");
    const auto identity = active.Value()->NativeClaimed ? active.Value()->Binding.NativeAccess->ClaimOwner()->Identity() :
        active.Value()->TaskInvocationIdentity;
    return active.Value()->Binding.WorkerArena->ReclaimPayload(task, {identity, {}});
}

Result<void> AsyncCommandContext::ReleaseNative(CommandRunContext& context, HostNativeBorrowToken token) {
    auto invocation = FindInvocation(context);
    if (!invocation) return Result<void>::Failure(invocation.GetError());
    auto* access = invocation.Value()->NativeClaimed ? invocation.Value()->Binding.NativeAccess : nullptr;
    if (!access) return Result<void>::Failure("access.grant_not_admitted", "The callback has no native grant authority.");
    return access->Release(token);
}

Result<void> detail::AsyncCommandInvocationScope::Finish() noexcept {
    if (_state == nullptr || _state->Finished) return Result<void>::Success();
    _state->Invocation.Requests.Close();
    EndCallback();
    _state->Finished = true;
    bool unjoined = false;
    Error cleanupFailure;
    auto& invocation = _state->Invocation;
    invocation.Borrows.clear();
    if (invocation.Binding.Runtime != nullptr) {
        for (auto iterator = invocation.TriggerClaims.rbegin();
             iterator != invocation.TriggerClaims.rend(); ++iterator) {
            auto aborted =
                invocation.Binding.Runtime->AbortTrigger(iterator->Claim);
            if (!aborted && cleanupFailure.Code().empty()) {
                cleanupFailure = aborted.GetError();
            }
        }
        invocation.TriggerClaims.clear();
        for (auto iterator = invocation.LocalClaims.rbegin();
             iterator != invocation.LocalClaims.rend(); ++iterator) {
            auto cancelled =
                invocation.Binding.Runtime->CancelLocalStateClaim(*iterator);
            if (!cancelled && cleanupFailure.Code().empty()) {
                cleanupFailure = cancelled.GetError();
            }
        }
        invocation.LocalClaims.clear();
    }
    auto* arena = _state->Invocation.Binding.WorkerArena;
    if (arena != nullptr) {
        for (auto iterator = _state->Invocation.ChildGroups.rbegin();
             iterator != _state->Invocation.ChildGroups.rend(); ++iterator) {
            const bool explicitlyJoined = arena->HasCompletedJoin(*iterator);
            if (!explicitlyJoined) {
                unjoined = true;
                static_cast<void>(arena->Cancel(*iterator));
                auto joined = arena->Join(*iterator);
                if (!joined &&
                    joined.GetError().Code() != "async.task_group_cancelled" &&
                    cleanupFailure.Code().empty()) {
                    cleanupFailure = joined.GetError();
                }
            }
            AsyncTaskGroupRuntime::ReleaseDisposition disposition;
            const auto released = arena->ReleaseTaskGroupImpl(*iterator, &disposition);
            const bool acceptedDeferredCleanup = explicitlyJoined &&
                disposition == AsyncTaskGroupRuntime::ReleaseDisposition::DeferredPayload;
            if (!released && !acceptedDeferredCleanup && cleanupFailure.Code().empty()) {
                cleanupFailure = released.GetError();
            }
        }
    }
    if (invocation.NativeClaimed) {
        invocation.Binding.NativeAccess->Finish();
        invocation.NativeClaimed = false;
    }
    ActiveInvocation = _state->Previous;
    _state->CallbackExecution.Finish();
    if (!cleanupFailure.Code().empty()) {
        return Result<void>::Failure(cleanupFailure);
    }
    if (unjoined) {
        return Result<void>::Failure(
            "async.task_group_unjoined",
            "A parent Command returned before explicitly joining its child TaskGroup.");
    }
    return Result<void>::Success();
}

Result<AsyncArmResult> AsyncCommandContext::Arm(
    CommandRunContext& context,
    TypeId trigger,
    AsyncWorkKind kind,
    std::size_t budgetBytes,
    bool drainBeforeCommit,
    const TyeWorkSourceV1* externalSource) {
    auto active = FindInvocation(context);
    if (!active) {
        return Result<AsyncArmResult>::Failure(active.GetError());
    }
    auto& invocation = *active.Value();
    const auto found = std::find_if(
        invocation.Binding.Producers.begin(),
        invocation.Binding.Producers.end(),
        [&](const auto& item) { return item.Trigger == trigger; });
    if (found == invocation.Binding.Producers.end() ||
        invocation.Binding.Runtime == nullptr) {
        return Result<AsyncArmResult>::Failure(
            "async.command_producer_unbound",
            "This Command is not the compiled producer for the requested Trigger.");
    }
    return invocation.Binding.Runtime->ArmTrigger(
        found->Binding,
        AsyncArmRequest{
            found->Owner,
            found->World,
            invocation.Binding.Node,
            invocation.Binding.Epoch,
            kind,
            drainBeforeCommit,
            budgetBytes,
            invocation.Binding.ExecutionSet,
            invocation.Binding.PlanGeneration,
            invocation.Binding.Partition,
            invocation.Binding.Node.Origin,
            invocation.Binding.Grant,
            externalSource,
        }, invocation.Binding.WorkerArena);
}

Result<AsyncCompletionAdapter> AsyncCommandContext::ArmExternal(
    CommandRunContext& context,
    TypeId trigger,
    std::size_t budgetBytes,
    bool drainBeforeCommit) {
    auto armed = Arm(
        context, trigger, AsyncWorkKind::ExternalCompletion,
        budgetBytes, drainBeforeCommit);
    if (!armed) {
        return Result<AsyncCompletionAdapter>::Failure(armed.GetError());
    }
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.Runtime == nullptr) {
        return Result<AsyncCompletionAdapter>::Failure(
            "async.command_context_unbound",
            "The producer callback lost its completion runtime.");
    }
    AsyncCompletionAdapter adapter;
    adapter._runtime = active.Value()->Binding.Runtime;
    adapter._arm = armed.Value();
    return Result<AsyncCompletionAdapter>::Success(std::move(adapter));
}

Result<void> AsyncCompletionAdapter::Signal(AsyncResultPayload result) {
    if (_runtime == nullptr) {
        return Result<void>::Failure(
            "async.completion_adapter_stale",
            "The completion adapter no longer owns a WorkToken.");
    }
    auto signalled = _runtime->SignalCompletion(
        _arm.Token, _arm.Sequence, std::move(result));
    if (signalled) _runtime.reset();
    return signalled;
}

Result<void> AsyncCompletionAdapter::Fail() {
    if (_runtime == nullptr) {
        return Result<void>::Failure(
            "async.completion_adapter_stale",
            "The completion adapter no longer owns a WorkToken.");
    }
    auto signalled = _runtime->SignalFailure(_arm.Token, _arm.Sequence);
    if (signalled) _runtime.reset();
    return signalled;
}

Result<void> AsyncCommandContext::Complete(
    CommandRunContext& context,
    AsyncArmResult arm,
    AsyncResultPayload result) {
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.Runtime == nullptr) {
        return Result<void>::Failure(
            "async.command_context_unbound",
            "Completion requires the currently executing producer callback.");
    }
    return active.Value()->Binding.Runtime->SignalCompletion(
        arm.Token, arm.Sequence, std::move(result));
}

Result<void> AsyncCommandContext::Fail(
    CommandRunContext& context,
    AsyncArmResult arm) {
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.Runtime == nullptr) {
        return Result<void>::Failure(
            "async.command_context_unbound",
            "Failure completion requires the current producer callback.");
    }
    return active.Value()->Binding.Runtime->SignalFailure(
        arm.Token, arm.Sequence);
}

Result<AsyncCommandTargetOutcome> AsyncCommandContext::AcceptTarget(
    CommandRunContext& context,
    TypeId resultType,
    std::uint32_t resultVersion) {
    auto active = FindInvocation(context);
    if (!active) {
        return Result<AsyncCommandTargetOutcome>::Failure(active.GetError());
    }
    auto& invocation = *active.Value();
    if (invocation.Binding.Runtime == nullptr ||
        invocation.Binding.Targets.size() != 1) {
        return Result<AsyncCommandTargetOutcome>::Failure(
            "async.command_target_unbound",
            "This Command does not have exactly one compiled Trigger occurrence.");
    }
    if (invocation.Borrows.size() >= InvocationState::MaximumBorrows) {
        return Result<AsyncCommandTargetOutcome>::Failure(
            "async.callback_result_borrow_capacity_exhausted",
            "The callback Result borrow ledger is full.");
    }
    auto selected = FindTriggerTarget(invocation, invocation.Binding.Targets.front().Trigger);
    if (!selected) {
        return Result<AsyncCommandTargetOutcome>::Failure(selected.GetError());
    }
    const auto& target = *selected.Value();
    auto claimed = invocation.Binding.Runtime->ClaimTrigger(
        target.Binding, target.Target, target.SelectedOccurrence.Sequence);
    if (!claimed) {
        return Result<AsyncCommandTargetOutcome>::Failure(claimed.GetError());
    }
    const auto claim = claimed.Value().first;
    const auto outcome = claimed.Value().second;
    AsyncCommandTargetOutcome accepted;
    accepted.Terminal = outcome.Terminal;
    accepted.Sequence = target.SelectedOccurrence.Sequence;
    if (outcome.Result.IsValid()) {
        auto borrowed = invocation.Binding.Runtime->BorrowResult(
            outcome.Result,
            invocation.Binding.Owner,
            invocation.Binding.World,
            resultType,
            resultVersion);
        if (!borrowed) {
            static_cast<void>(invocation.Binding.Runtime->AbortTrigger(claim));
            return Result<AsyncCommandTargetOutcome>::Failure(borrowed.GetError());
        }
        accepted.Type = borrowed.Value().Type();
        accepted.Version = borrowed.Value().Version();
        accepted.Bytes = borrowed.Value().Bytes();
        invocation.Borrows.push_back(std::move(borrowed).Value());
    } else if (resultType != 0 || resultVersion != 0) {
        static_cast<void>(invocation.Binding.Runtime->AbortTrigger(claim));
        return Result<AsyncCommandTargetOutcome>::Failure(
            "async.result_missing",
            "The accepted Trigger occurrence has no typed result.");
    }
    auto committed = invocation.Binding.Runtime->CommitTrigger(claim);
    if (!committed) {
        invocation.Borrows.clear();
        return Result<AsyncCommandTargetOutcome>::Failure(committed.GetError());
    }
    invocation.Binding.Targets.front().OccurrenceConsumed = true;
    return Result<AsyncCommandTargetOutcome>::Success(accepted);
}

Result<AsyncTaskGroupHandle> AsyncCommandContext::BeginTaskGroup(
    CommandRunContext& context,
    std::vector<AsyncAccessPartition> parentAccess,
    std::size_t budgetBytes,
    AsyncWorkToken parentWork,
    AsyncTaskGroupHandle parentGroup) {
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.WorkerArena == nullptr) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.command_worker_arena_unbound",
            "The current Command has no shared WorkerArena admission.");
    }
    auto& invocation = *active.Value();
    if (!LedgerHasCapacity(
            invocation.ChildGroups, invocation.ChildGroups.capacity(),
            FailNextChildGroupLedgerPublishFlag)) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.callback_child_group_capacity_exhausted",
            "The callback child TaskGroup ledger is full.");
    }
    if (parentGroup.IsValid() && !IsChildGroup(invocation, parentGroup)) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_parent_foreign",
            "A nested TaskGroup parent must belong to this Command callback.");
    }
    if (!parentGroup.IsValid() &&
        std::any_of(
            parentAccess.begin(), parentAccess.end(),
            [&](const auto& child) {
                return std::none_of(
                    invocation.Binding.ParentAccess.begin(),
                    invocation.Binding.ParentAccess.end(),
                    [&](const auto& parent) {
                        return AccessWithin(child, parent);
                    });
            })) {
        return Result<AsyncTaskGroupHandle>::Failure(
            "async.task_group_command_partition_invalid",
            "A root TaskGroup access domain must be within its parent Command declaration.");
    }
    if (parentWork.IsValid()) {
        if (invocation.Binding.Runtime == nullptr) {
            return Result<AsyncTaskGroupHandle>::Failure(
                "async.task_group_parent_work_foreign",
                "ParentWork does not belong to this Command runtime.");
        }
        auto work = invocation.Binding.Runtime->QueryWork(parentWork);
        if (!work || work.Value().Owner != invocation.Binding.Owner ||
            work.Value().World != invocation.Binding.World ||
            work.Value().ExecutionSet != invocation.Binding.ExecutionSet ||
            work.Value().PlanGeneration != invocation.Binding.PlanGeneration ||
            work.Value().Partition != invocation.Binding.Partition ||
            work.Value().OriginEpoch != invocation.Binding.Epoch ||
            work.Value().ParentCommand != invocation.Binding.Node.Origin) {
            return Result<AsyncTaskGroupHandle>::Failure(
                "async.task_group_parent_work_foreign",
                "ParentWork crossed provider, owner, World, or publication lifetime.");
        }
    }
    AsyncTaskGroupRequest request{
            invocation.Binding.Owner,
            invocation.Binding.World,
            invocation.Binding.Node.Origin,
            parentWork,
            parentGroup,
            invocation.Binding.Affinity,
            std::move(parentAccess),
            budgetBytes,
            invocation.Binding.CodeLifetime,
            invocation.Binding.ExecutionSet,
            invocation.Binding.PlanGeneration,
            invocation.Binding.Partition,
            invocation.Binding.Epoch,
            invocation.Binding.Grant,
        };
    request.ParentPlacement = invocation.Binding.Placement;
    auto begun = invocation.Binding.WorkerArena->BeginTaskGroup(std::move(request));
    if (begun) invocation.ChildGroups.push_back(begun.Value());
    return begun;
}

Result<AsyncTaskHandle> AsyncCommandContext::Submit(
    CommandRunContext& context,
    AsyncTaskGroupHandle group,
    AsyncTaskRequest request) {
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.WorkerArena == nullptr ||
        std::find(
            active.Value()->ChildGroups.begin(),
            active.Value()->ChildGroups.end(), group) ==
            active.Value()->ChildGroups.end()) {
        return Result<AsyncTaskHandle>::Failure(
            "async.task_group_command_mismatch",
            "The TaskGroup does not belong to this Command callback.");
    }
    return active.Value()->Binding.WorkerArena->Submit(
        group, std::move(request));
}

Result<void> AsyncCommandContext::Join(
    CommandRunContext& context,
    AsyncTaskGroupHandle group,
    std::uint64_t maxWaitNanoseconds) {
    auto active = FindInvocation(context);
    if (!active || active.Value()->Binding.WorkerArena == nullptr ||
        std::find(
            active.Value()->ChildGroups.begin(),
            active.Value()->ChildGroups.end(), group) ==
            active.Value()->ChildGroups.end()) {
        return Result<void>::Failure(
            "async.task_group_command_mismatch",
            "The TaskGroup does not belong to this Command callback.");
    }
    const auto& invocation = *active.Value();
    const auto identity = invocation.NativeClaimed ? invocation.Binding.NativeAccess->ClaimOwner()->Identity() :
        invocation.TaskInvocationIdentity;
    return invocation.Binding.WorkerArena->JoinFromCommand(
        group, maxWaitNanoseconds, identity, invocation.Binding.Affinity, invocation.Binding.Placement);
}

}  // namespace tye
