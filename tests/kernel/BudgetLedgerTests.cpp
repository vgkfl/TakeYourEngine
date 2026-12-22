#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/CheckedIdentity.hpp>
#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <system_error>
#include <string_view>
#include <vector>

namespace {
using namespace tye;

void Require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

BudgetLedgerConfig SmallConfig() {
    BudgetLedgerConfig config;
    config.Global = {100, 150, 200};
    for (auto& subsystem : config.Subsystems) {
        subsystem = {10, 20, 40};
    }
    config.EmergencyCategoryBytes = {10, 10, 10, 10};
    config.ReservationSlots = 128;
    config.EmergencyReservationSlots = 8;
    config.EmergencyArenaBytes = 256;
    config.CriticalDiagnosticSlots = 2;
    config.OpaqueModuleAdmissionCharge = 1;
    config.UnavailableMargin = 1;
    config.GraphEstimateVersion = 1;
    config.DiagnosticReaderScratchLimit = 1;
    return config;
}

std::atomic<bool> InjectFailure{false};
std::atomic<bool> InjectInitializationFailure{false};

bool AdmissionHook(BudgetSubsystem subsystem) noexcept {
    return subsystem != BudgetSubsystem::Resource ||
           !InjectFailure.load(std::memory_order_acquire);
}

bool InitializationHook() noexcept {
    return !InjectInitializationFailure.load(std::memory_order_acquire);
}

void TestClosedGrowthAdmission() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(static_cast<bool>(created), "closed-growth ledger creation failed");
    auto ledger = std::move(created).Value();
    auto reserved = ledger->Reserve({BudgetSubsystem::Resource,
        BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 5});
    Require(static_cast<bool>(reserved), "closed-growth reservation failed");
    auto token = std::move(reserved).Value();
    ledger->CloseOrdinaryAdmission();
    const auto before = ledger->Snapshot();
    auto rejected = token.Resize(6);
    Require(!rejected && rejected.GetError().Code() == "budget.admission_closed" && token.Bytes() == 5,
            "closed ordinary admission permitted reservation growth");
    const auto after = ledger->Snapshot();
    Require(after.Global.ReservedBytes == before.Global.ReservedBytes &&
                after.Global.ChargedBytes == before.Global.ChargedBytes,
            "rejected growth changed ledger usage");
    Require(token.Commit().IsSuccess() && token.Resize(5).IsSuccess() && token.Resize(3).IsSuccess(),
            "close incorrectly rejected pre-reserved Commit or refund");
    auto emergency = ledger->Reserve({BudgetSubsystem::Resource,
        BudgetAdmissionCategory::Retirement, BudgetValueKind::Known, 1});
    Require(emergency && emergency.Value().Commit() && emergency.Value().Resize(2) && emergency.Value().Release(),
            "close blocked bounded emergency cleanup");
    auto chargedGrowth = token.Resize(4);
    Require(!chargedGrowth && chargedGrowth.GetError().Code() == "budget.admission_closed" &&
                token.Bytes() == 3 && ledger->Snapshot().Global.ChargedBytes == 3,
            "closed admission permitted committed reservation growth");
    Require(token.Release().IsSuccess() && ledger->Snapshot().Global.ChargedBytes == 0,
            "closed ledger did not return all reservations");
    ledger->OpenOrdinaryAdmission();
    for (int attempt = 0; attempt != 32; ++attempt) {
        auto next = ledger->Reserve({BudgetSubsystem::Resource,
            BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1});
        Require(static_cast<bool>(next), "concurrent close fixture failed");
        auto concurrent = std::move(next).Value();
        std::atomic<bool> begin{false};
        std::thread closer([&] { while (!begin.load()) std::this_thread::yield(); ledger->CloseOrdinaryAdmission(); });
        begin.store(true);
        auto growth = concurrent.Resize(2);
        closer.join();
        Require(concurrent.Bytes() == (growth ? 2u : 1u) && !concurrent.Resize(3),
                "close/growth did not linearize under the ledger lock");
        Require(concurrent.Resize(0).IsSuccess(), "close race blocked shrink");
        concurrent.Cancel();
        ledger->OpenOrdinaryAdmission();
    }
}

void TestConfiguration() {
    auto config = SmallConfig();
    Require(ValidateBudgetLedgerConfig(config).IsSuccess(),
            "a valid budget configuration was rejected");

    auto invalid = config;
    invalid.Global.AdmissionLimit = invalid.Global.SoftLimit;
    Require(!ValidateBudgetLedgerConfig(invalid),
            "equal budget watermarks were accepted");

    invalid = config;
    invalid.Subsystems[0].AdmissionLimit = 100;
    Require(!ValidateBudgetLedgerConfig(invalid),
            "a subsystem admission sum above the global limit was accepted");

    invalid = config;
    invalid.EmergencyCategoryBytes = {20, 20, 20, 20};
    Require(!ValidateBudgetLedgerConfig(invalid),
            "emergency categories were allowed to exceed the reserve");
}

void TestAtomicAdmissionAndLifecycle() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "could not create a budget ledger");
    auto ledger = std::move(created).Value();

    BudgetReservationRequest request;
    request.Subsystem = BudgetSubsystem::Resource;
    request.Category = BudgetAdmissionCategory::Ordinary;
    request.ValueKind = BudgetValueKind::Known;
    request.Bytes = 15;
    request.Owner = {MakeTypeId("test.resource"), 7, 3};
    auto reserved = ledger->Reserve(request);
    Require(reserved.IsSuccess(), "ordinary budget reservation failed");
    auto token = std::move(reserved).Value();
    Require(token && token.State() == BudgetReservationState::Reserved,
            "reservation token did not expose Reserved state");
    auto snapshot = ledger->Snapshot();
    const auto resource = BudgetSubsystemIndex(BudgetSubsystem::Resource);
    Require(snapshot.Global.ReservedBytes == 15 &&
                snapshot.Subsystems[resource].ReservedBytes == 15 &&
                snapshot.Global.ChargedBytes == 0,
            "global and subsystem reservation were not atomic");
    Require(snapshot.Subsystems[resource].SoftLimitCrossings == 1,
            "soft-limit crossing was not recorded");

    auto rejected = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Resource,
        BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Known,
        6});
    Require(!rejected &&
                rejected.GetError().Code() ==
                    "budget.admission_limit_exceeded",
            "ordinary work consumed subsystem emergency space");
    auto afterRejected = ledger->Snapshot();
    Require(afterRejected.Global.ReservedBytes == 15 &&
                afterRejected.Subsystems[resource].ReservedBytes == 15,
            "a rejected reservation partially changed accounting");

    Require(token.Commit().IsSuccess() &&
                token.State() == BudgetReservationState::Committed,
            "reservation commit failed");
    Require(token.Resize(12).IsSuccess() &&
                token.ReclassifyValue(BudgetValueKind::Estimated, 7),
            "committed charge could not return estimate slack");
    snapshot = ledger->Snapshot();
    Require(snapshot.Global.ReservedBytes == 0 &&
                snapshot.Global.ChargedBytes == 12 &&
                snapshot.Global.Values[BudgetValueKindIndex(
                    BudgetValueKind::Known)].Sources == 0 &&
                snapshot.Global.Values[BudgetValueKindIndex(
                    BudgetValueKind::Estimated)].Bytes == 12,
            "reservation commit changed total ownership");
    Require(token.Release().IsSuccess(), "committed charge release failed");
    snapshot = ledger->Snapshot();
    Require(snapshot.Global.ChargedBytes == 0 &&
                snapshot.Subsystems[resource].ChargedBytes == 0 &&
                snapshot.Subsystems[resource].SoftLimitCrossings == 2,
            "released charge did not leave the soft watermark cleanly");
    const auto duplicateRelease = token.Release();
    Require(!duplicateRelease &&
                duplicateRelease.GetError().Code() ==
                    "budget.reservation_invalid",
            "duplicate release was not rejected");
}

void TestShrinkUnderEmergencyPressure() {
    for (const bool committed : {false, true}) {
        auto created = BudgetLedger::Create(SmallConfig());
        Require(static_cast<bool>(created), "could not create shrink pressure budget");
        auto ledger = std::move(created).Value();
        auto reserved = ledger->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 20});
        Require(static_cast<bool>(reserved), "ordinary pressure allocation failed");
        auto token = std::move(reserved).Value();
        if (committed) Require(static_cast<bool>(token.Commit()), "could not commit pressure allocation");
        auto emergency = ledger->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Resource, BudgetAdmissionCategory::Retirement, BudgetValueKind::Known, 10});
        Require(static_cast<bool>(emergency), "legal emergency pressure allocation failed");
        Require(token.Resize(19).IsSuccess() && token.Bytes() == 19,
                "ordinary reservation could not return bytes while legal emergency usage exceeded admission watermark");
        const auto snapshot = ledger->Snapshot();
        const auto& resource = snapshot.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
        Require(resource.ChargedBytes + resource.ReservedBytes == 29 && resource.AdmissionRejections == 0,
                "shrinking reservation changed rejection counters or failed to return exact bytes");
        Require(snapshot.Global.HighWaterBytes == 30 && resource.HighWaterBytes == 30 &&
                    snapshot.Global.CategoryBytes[BudgetCategoryIndex(BudgetAdmissionCategory::Ordinary)] == 19 &&
                    resource.CategoryBytes[BudgetCategoryIndex(BudgetAdmissionCategory::Retirement)] == 10 &&
                    snapshot.Global.Values[BudgetValueKindIndex(BudgetValueKind::Known)].Bytes == 29 &&
                    resource.Values[BudgetValueKindIndex(BudgetValueKind::Known)].Bytes == 29,
                "shrink did not preserve category/value/high-water accounting");
        Require(token.Resize(19).IsSuccess() && ledger->Snapshot().Revision == snapshot.Revision,
                "same-value resize changed its existing no-op semantics");
        Require(!token.Resize(20) && token.Bytes() == 19,
                "new growth bypassed ordinary admission under emergency pressure");
        const auto rejected = ledger->Snapshot();
        Require(rejected.Global.ChargedBytes == snapshot.Global.ChargedBytes &&
                    rejected.Global.ReservedBytes == snapshot.Global.ReservedBytes &&
                    rejected.Global.CategoryBytes == snapshot.Global.CategoryBytes &&
                    rejected.Global.Values[BudgetValueKindIndex(BudgetValueKind::Known)].Bytes == 29 &&
                    rejected.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)].CategoryBytes == resource.CategoryBytes,
                "rejected growth partially changed live accounting");
        Require(token.Resize(0).IsSuccess(), "shrinking to zero was rejected");
        const auto zero = ledger->Snapshot();
        const auto& zeroResource = zero.Subsystems[BudgetSubsystemIndex(BudgetSubsystem::Resource)];
        Require(zero.Global.ChargedBytes == 0 && zero.Global.ReservedBytes == 10 &&
                    zeroResource.ChargedBytes == 0 && zeroResource.ReservedBytes == 10 &&
                    zero.Global.CategoryBytes[BudgetCategoryIndex(BudgetAdmissionCategory::Ordinary)] == 0 &&
                    zeroResource.CategoryBytes[BudgetCategoryIndex(BudgetAdmissionCategory::Ordinary)] == 0 &&
                    zero.Global.Values[BudgetValueKindIndex(BudgetValueKind::Known)].Bytes == 10 &&
                    zeroResource.Values[BudgetValueKindIndex(BudgetValueKind::Known)].Bytes == 10 &&
                    zero.Global.HighWaterBytes == 30 && zeroResource.HighWaterBytes == 30,
                "zero shrink failed exact accounting or lowered historical high-water");
        Require((committed ? token.Release() : token.Cancel()).IsSuccess() && !token.Resize(0),
                "released/cancelled reservation accepted a shrink");
    }
    auto created = BudgetLedger::Create(SmallConfig());
    Require(static_cast<bool>(created), "could not create expired-token fixture");
    auto ledger = std::move(created).Value();
    auto reserved = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Resource, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1});
    Require(static_cast<bool>(reserved), "could not reserve expired-token fixture");
    auto token = std::move(reserved).Value();
    ledger.reset();
    Require(!token.Resize(0), "expired ledger accepted a shrinking reservation");
}

void TestEmergencyIsolationAndKinds() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "could not create an emergency budget ledger");
    auto ledger = std::move(created).Value();

    auto rollback = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        BudgetAdmissionCategory::Rollback,
        BudgetValueKind::Estimated,
        10,
        0,
        {},
        0,
        0,
        16});
    Require(rollback.IsSuccess(), "rollback reserve was unavailable");
    auto rollbackToken = std::move(rollback).Value();
    Require(rollbackToken.EmergencyStorage().size() == 16,
            "rollback token did not own preallocated emergency storage");
    rollbackToken.EmergencyStorage().front() = std::byte{0x5a};
    auto exhausted = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        BudgetAdmissionCategory::Rollback,
        BudgetValueKind::Estimated,
        1});
    Require(!exhausted &&
                exhausted.GetError().Code() == "budget.hard_limit_exceeded",
            "one emergency category borrowed another category's share");
    auto stop = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        BudgetAdmissionCategory::Stop,
        BudgetValueKind::Unavailable,
        5});
    Require(stop.IsSuccess(),
            "an independent emergency category was blocked");
    auto stopToken = std::move(stop).Value();
    Require(stopToken.EmergencyStorage().empty(),
            "an emergency token exposed unrequested storage");
    auto snapshot = ledger->Snapshot();
    const auto unavailable = BudgetValueKindIndex(BudgetValueKind::Unavailable);
    Require(snapshot.Global.PolicyChargeBytes == 5 &&
                snapshot.Global.Values[unavailable].Sources == 1 &&
                !snapshot.Global.Values[unavailable].HasByteValue &&
                snapshot.Global.Values[unavailable].Bytes == 0,
            "Unavailable was displayed as a measured byte value");
    Require(rollbackToken.Cancel().IsSuccess() &&
                stopToken.Cancel().IsSuccess(),
            "emergency reservations did not cancel cleanly");
    auto reused = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        BudgetAdmissionCategory::Rollback,
        BudgetValueKind::Estimated,
        1,
        0,
        {},
        0,
        0,
        16});
    Require(reused.IsSuccess(), "cancelled emergency storage was not reusable");
    auto reusedToken = std::move(reused).Value();
    Require(reusedToken.EmergencyStorage().front() == std::byte{},
            "reused emergency storage retained old bookkeeping bytes");

    ledger->CloseOrdinaryAdmission();
    Require(!ledger->OrdinaryAdmissionOpen(),
            "ordinary admission did not close");
    auto ordinary = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Graph,
        BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated,
        1});
    auto retirement = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Graph,
        BudgetAdmissionCategory::Retirement,
        BudgetValueKind::Estimated,
        1});
    Require(!ordinary && retirement.IsSuccess(),
            "closing ordinary admission also disabled retirement reserve");
}

void TestFailureAndIdentityExhaustion() {
    budget_ledger_test::SetInitializationHook(&InitializationHook);
    InjectInitializationFailure.store(true, std::memory_order_release);
    auto initializationFailure = BudgetLedger::Create(SmallConfig());
    InjectInitializationFailure.store(false, std::memory_order_release);
    budget_ledger_test::SetInitializationHook(nullptr);
    Require(
        !initializationFailure &&
            initializationFailure.GetError().Code() ==
                "budget.emergency_storage_allocation_failed",
        "injected emergency preallocation failure did not fail Start storage");

    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "could not create a failure-test ledger");
    auto ledger = std::move(created).Value();
    budget_ledger_test::SetAdmissionHook(&AdmissionHook);
    const auto before = ledger->Snapshot();
    InjectFailure.store(true, std::memory_order_release);
    auto failed = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Resource,
        BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Known,
        5});
    InjectFailure.store(false, std::memory_order_release);
    budget_ledger_test::SetAdmissionHook(nullptr);
    const auto after = ledger->Snapshot();
    Require(!failed && before.Global.ChargedBytes == after.Global.ChargedBytes &&
                before.Global.ReservedBytes == after.Global.ReservedBytes &&
                before.Global.PolicyChargeBytes == after.Global.PolicyChargeBytes,
            "an injected admission failure partially changed the ledger");

    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t category = 0; category < BudgetAdmissionCategoryCount;
         ++category) {
        auto finalCreated = BudgetLedger::Create(SmallConfig());
        Require(finalCreated.IsSuccess(), "final-identity ledger creation failed");
        auto finalLedger = std::move(finalCreated).Value();
        auto original = finalLedger->Reserve({BudgetSubsystem::Runtime,
            BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 2});
        Require(original && original.Value().Id() == 1 &&
                    budget_ledger_test::SetNextReservationId(*finalLedger, maximum - 1),
                "could not position the original ledger near identity exhaustion");

        BudgetReservationRequest request{BudgetSubsystem::Runtime,
            static_cast<BudgetAdmissionCategory>(category),
            BudgetValueKind::Estimated, 1};
        auto invalidRequest = request;
        invalidRequest.EmergencyStorageBytes = category == 0 ? 1 : 33;
        auto invalid = finalLedger->Reserve(invalidRequest);
        Require(!invalid && !finalLedger->Snapshot().ReservationIdExhausted,
                "rejected storage request consumed a final reservation identity");
        auto penultimate = finalLedger->Reserve(request);
        auto last = finalLedger->Reserve(request);
        Require(penultimate && penultimate.Value().Id() == maximum - 1 &&
                    last && last.Value().Id() == maximum &&
                    finalLedger->Snapshot().ReservationIdExhausted,
                "the original ledger did not issue each final identity once");
        Require(!budget_ledger_test::SetNextReservationId(*finalLedger, 1) &&
                    !budget_ledger_test::SetNextReservationId(*finalLedger, maximum),
                "test injection reopened exhausted reservation identities");

        finalLedger->CloseOrdinaryAdmission();
        finalLedger->OpenOrdinaryAdmission();
        const auto beforeRejected = finalLedger->Snapshot();
        for (std::size_t other = 0; other < BudgetAdmissionCategoryCount; ++other) {
            request.Category = static_cast<BudgetAdmissionCategory>(other);
            auto exhausted = finalLedger->Reserve(request);
            Require(!exhausted && exhausted.GetError().Code() ==
                        "budget.reservation_exhausted",
                    "an admission category revived exhausted reservation identities");
        }
        Require(finalLedger->Snapshot().Global.ReservedBytes ==
                    beforeRejected.Global.ReservedBytes,
                "exhaustion rejection changed a live reservation charge");

        auto finalToken = std::move(last).Value();
        Require(!last.Value() && penultimate.Value().Cancel() &&
                    !penultimate.Value().Cancel() && finalToken.Commit() &&
                    finalToken.Resize(3) &&
                    finalToken.ReclassifyValue(BudgetValueKind::Known) &&
                    finalToken.Release() && !finalToken.Release() &&
                    original.Value().Commit() && original.Value().Resize(1) &&
                    original.Value().Release(),
                "identity exhaustion blocked existing token commit, cancel or cleanup");
        const auto settled = finalLedger->Snapshot();
        Require(settled.ReservationIdExhausted &&
                    settled.Global.ReservedBytes == 0 &&
                    settled.Global.ChargedBytes == 0,
                "final reservation cleanup leaked charges or reopened identities");
        for (const auto used : settled.EmergencyCategoryUsed)
            Require(used == 0, "final emergency reservation was not returned");
    }
}

void TestConcurrentAccounting() {
    auto config = SmallConfig();
    config.Global = {1000, 2000, 2500};
    for (auto& subsystem : config.Subsystems) {
        subsystem = {100, 300, 400};
    }
    auto created = BudgetLedger::Create(config);
    Require(created.IsSuccess(), "could not create a concurrent ledger");
    auto ledger = std::move(created).Value();
    std::atomic<int> failures{0};
    std::vector<std::thread> workers;
    for (int index = 0; index < 8; ++index) {
        workers.emplace_back([&] {
            for (int iteration = 0; iteration < 1000; ++iteration) {
                auto reserved = ledger->Reserve(BudgetReservationRequest{
                    BudgetSubsystem::Module,
                    BudgetAdmissionCategory::Ordinary,
                    BudgetValueKind::ExternalUnknown,
                    1});
                if (!reserved) {
                    ++failures;
                    continue;
                }
                auto token = std::move(reserved).Value();
                if (!token.Commit() || !token.Release()) {
                    ++failures;
                }
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }
    const auto snapshot = ledger->Snapshot();
    Require(failures.load() == 0 && snapshot.Global.ChargedBytes == 0 &&
                snapshot.Global.ReservedBytes == 0 &&
                snapshot.Global.PolicyChargeBytes == 0,
            "concurrent reservation ownership leaked or double-counted");
}

void TestTokenOutlivesLedgerSafely() {
    BudgetReservation token;
    BudgetReservation emergencyToken;
    {
        auto created = BudgetLedger::Create(SmallConfig());
        Require(created.IsSuccess(), "could not create a lifetime-test ledger");
        auto ledger = std::move(created).Value();
        auto reserved = ledger->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Diagnostic,
            BudgetAdmissionCategory::Ordinary,
            BudgetValueKind::Known,
            1});
        Require(reserved.IsSuccess(), "could not create a lifetime-test token");
        token = std::move(reserved).Value();
        Require(token.Commit().IsSuccess(),
                "could not commit the lifetime-test token");
        auto emergency = ledger->Reserve(BudgetReservationRequest{
            BudgetSubsystem::Runtime,
            BudgetAdmissionCategory::Rollback,
            BudgetValueKind::Estimated,
            1,
            1,
            {},
            0,
            0,
            16});
        Require(emergency.IsSuccess(),
                "could not create a lifetime-test emergency token");
        emergencyToken = std::move(emergency).Value();
        Require(emergencyToken.Commit().IsSuccess() &&
                    emergencyToken.EmergencyStorage().size() == 16,
                "could not commit the lifetime-test emergency token");
    }
    Require(!token &&
                token.Release().GetError().Code() == "budget.ledger_expired",
            "a token retained a dangling ledger after owner destruction");
    auto emergencyStorage = emergencyToken.EmergencyStorage();
    Require(emergencyStorage.size() == 16,
            "an emergency token lost its preallocated storage with the ledger owner");
    emergencyStorage.front() = std::byte{0x2a};
    Require(emergencyStorage.front() == std::byte{0x2a} &&
                emergencyToken.Release().GetError().Code() ==
                    "budget.ledger_expired",
            "an emergency token exposed freed arena storage after ledger destruction");
}

void TestRevisionSaturates() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "could not create a revision-test ledger");
    auto ledger = std::move(created).Value();
    Require(budget_ledger_test::SetRevision(
                *ledger, std::numeric_limits<std::uint64_t>::max() - 1),
            "could not position the budget revision near exhaustion");
    ledger->CloseOrdinaryAdmission();
    Require(ledger->Snapshot().Revision ==
                std::numeric_limits<std::uint64_t>::max(),
            "budget revision did not advance to its saturated value");
    ledger->OpenOrdinaryAdmission();
    auto reserved = ledger->Reserve(BudgetReservationRequest{
        BudgetSubsystem::Runtime,
        BudgetAdmissionCategory::Ordinary,
        BudgetValueKind::Estimated,
        1});
    Require(reserved.IsSuccess() &&
                ledger->Snapshot().Revision ==
                    std::numeric_limits<std::uint64_t>::max(),
            "budget revision wrapped after saturation");
}

void TestBudgetFollowsCompleteValueDestruction() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "value lifetime ledger creation failed");
    auto ledger = std::move(created).Value();
    auto reserved = ledger->Reserve({BudgetSubsystem::Graph,
        BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 8});
    Require(reserved && reserved.Value().Commit(), "value lifetime reservation failed");
    bool destructorCharged = false;
    struct Probe {
        BudgetLedger* Ledger = nullptr;
        bool* Charged = nullptr;
        ~Probe() { if (Charged) *Charged = Ledger->Snapshot().Global.ChargedBytes == 8; }
    };
    auto storage = std::make_shared<BudgetOwnedValue<Probe>>();
    storage->Budget = std::make_shared<BudgetReservation>(std::move(reserved).Value());
    storage->Value.Ledger = ledger.get(); storage->Value.Charged = &destructorCharged;
    std::weak_ptr<BudgetOwnedValue<Probe>> weak = storage;
    auto value = std::shared_ptr<Probe>(storage, &storage->Value);
    storage.reset();
    Require(ledger->Snapshot().Global.ChargedBytes == 8, "aliased value lost its charge");
    value.reset();
    Require(destructorCharged && ledger->Snapshot().Global.ChargedBytes == 0 && weak.expired(),
        "charge returned before payload destructor or waited for weak control-block release");
}

void TestConcurrentIdentityFinalValue() {
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    std::atomic<std::uint64_t> next{maximum - 1};
    std::atomic<unsigned> issued{0}, sawFinal{0};
    std::vector<std::thread> workers;
    for (unsigned i = 0; i != 8; ++i) workers.emplace_back([&] {
        const auto identity = TakeIdentity(next);
        if (identity) ++issued;
        if (identity == maximum) ++sawFinal;
    });
    for (auto& worker : workers) worker.join();
    Require(issued == 2 && sawFinal == 1 && next == 0 && TakeIdentity(next) == 0,
        "concurrent identity arithmetic wrapped, duplicated MAX or reopened exhaustion");
}

void TestConcurrentReservationIdentityFinalValue() {
    auto created = BudgetLedger::Create(SmallConfig());
    Require(created.IsSuccess(), "concurrent final-identity ledger creation failed");
    auto ledger = std::move(created).Value();
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    Require(!budget_ledger_test::SetNextReservationId(*ledger, 0) &&
                budget_ledger_test::SetNextReservationId(*ledger, maximum - 1) &&
                !budget_ledger_test::SetNextReservationId(*ledger, maximum - 2),
            "identity injection allowed zero or a counter rollback");
    std::array<BudgetReservation, 8> tokens;
    std::atomic<unsigned> rejected{0}, unexpected{0};
    std::vector<std::thread> workers;
    for (std::size_t index = 0; index < tokens.size(); ++index) {
        workers.emplace_back([&, index] {
            auto reserved = ledger->Reserve({BudgetSubsystem::Runtime,
                BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1});
            if (reserved) tokens[index] = std::move(reserved).Value();
            else if (reserved.GetError().Code() == "budget.reservation_exhausted")
                ++rejected;
            else ++unexpected;
        });
    }
    for (auto& worker : workers) worker.join();
    unsigned penultimate = 0, last = 0;
    for (auto& token : tokens) {
        if (!token) continue;
        if (token.Id() == maximum - 1) ++penultimate;
        if (token.Id() == maximum) ++last;
        Require(token.Commit() && token.Release(),
                "concurrent final reservation could not physically retire");
    }
    const auto settled = ledger->Snapshot();
    Require(penultimate == 1 && last == 1 && rejected == tokens.size() - 2 &&
                unexpected == 0 && settled.ReservationIdExhausted &&
                settled.Global.ReservedBytes == 0 && settled.Global.ChargedBytes == 0,
            "concurrent real ledger issuance duplicated, skipped or revived identities");
}

void TestCategorySlotExhaustionAndReuse() {
    auto config = SmallConfig();
    config.ReservationSlots = 17;
    config.EmergencyReservationSlots = 9; // Deliberately uneven category shares.
    config.EmergencyArenaBytes = 9 * 32;
    auto created = BudgetLedger::Create(config);
    Require(created.IsSuccess(), "slot reuse config rejected");
    auto ledger = std::move(created).Value();
    const std::array<std::size_t, BudgetAdmissionCategoryCount> capacities{8, 3, 2, 2, 2};
    std::array<std::vector<BudgetReservation>, BudgetAdmissionCategoryCount> held;
    for (std::size_t category = 0; category < held.size(); ++category)
        held[category].reserve(capacities[category]);
    for (unsigned round = 0; round < 8; ++round) {
        auto invalid = ledger->Reserve({BudgetSubsystem::Runtime, BudgetAdmissionCategory::Rollback,
            BudgetValueKind::Known, 1, 0, {}, 0, 0, 33});
        Require(!invalid && invalid.GetError().Code() == "budget.emergency_storage_exhausted",
                "oversized emergency storage did not reject before slot acquisition");
        for (std::size_t category = 0; category < held.size(); ++category) {
            const BudgetReservationRequest request{BudgetSubsystem::Runtime,
                static_cast<BudgetAdmissionCategory>(category), BudgetValueKind::Known, 1};
            for (std::size_t index = 0; index < capacities[category]; ++index) {
                auto reserved = ledger->Reserve(request);
                Require(reserved.IsSuccess(), "failure or reuse lost a category slot");
                held[category].push_back(std::move(reserved).Value());
            }
            const auto full = ledger->Reserve(request);
            Require(!full && full.GetError().Code() == "budget.reservation_capacity_exhausted",
                    "full category borrowed another category's slots");
        }
        for (auto& category : held) {
            // Recycle sparse holes while all other categories stay full.
            for (std::size_t index = 0; index < category.size(); ++index) {
                auto& token = category[index];
                const auto request = token.Request();
                const auto previousId = token.Id();
                if (index % 2) {
                    Require(token.Commit() && token.Release(), "committed slot release failed");
                    Require(!token.Release(), "duplicate release was accepted");
                } else {
                    Require(token.Cancel().IsSuccess(), "reserved slot cancellation failed");
                    Require(!token.Cancel(), "duplicate cancel was accepted");
                }
                auto replacement = ledger->Reserve(request);
                Require(replacement && replacement.Value().Id() > previousId,
                        "sparse slot reuse lost capacity or revived an old identity");
                token = std::move(replacement).Value();
            }
        }
        for (auto& category : held) category.clear();
        const auto snapshot = ledger->Snapshot();
        Require(snapshot.Global.ReservedBytes == 0 && snapshot.Global.ChargedBytes == 0,
                "category recycling leaked or double-returned a slot charge");
    }
}

}  // namespace

bool FailNextBudgetLock = false;
void FailBudgetLock() {
    if (!FailNextBudgetLock) return;
    FailNextBudgetLock = false;
    throw std::system_error(std::make_error_code(std::errc::resource_deadlock_would_occur));
}
int ExerciseBudgetFacilityFailure(std::string_view route) {
    auto made = BudgetLedger::Create(SmallConfig());
    Require(made.IsSuccess(), "facility probe ledger setup failed");
    auto ledger = std::move(made).Value();
    auto reserved = ledger->Reserve({BudgetSubsystem::Runtime, BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1});
    Require(reserved.IsSuccess(), "facility probe original token failed");
    auto token = std::move(reserved).Value();
    Require(token.Commit().IsSuccess(), "facility probe original token commit failed");
    budget_ledger_test::SetLockHook(&FailBudgetLock);
    if (route == "cabi") {
        EventLog events;
        ResourceManager resources(events, ledger.get());
        const ModuleGenerationOwner owner{{91, 1}, 1};
        auto host = resources.CreateResourceHostApi(owner);
        Require(host.IsSuccess(), "facility probe real C Host setup failed");
        abi::ResourceIdentity output{}; abi::ModuleError error{};
        FailNextBudgetLock = true;
        static_cast<void>(host.Value().Api.Allocate(host.Value().Api.Context, MakeTypeId("test.budget.facility"), &output, &error));
    } else {
        FailNextBudgetLock = true;
        if (route == "reserve") static_cast<void>(ledger->Reserve({BudgetSubsystem::Runtime,
            BudgetAdmissionCategory::Ordinary, BudgetValueKind::Known, 1}));
        else if (route == "resize") static_cast<void>(token.Resize(2));
        else if (route == "reset") token = {};
        else if (route == "snapshot") static_cast<void>(ledger->Snapshot());
        else throw std::runtime_error("unknown facility probe route");
    }
    FailNextBudgetLock = false;
    budget_ledger_test::SetLockHook(nullptr);
    std::cerr << "Budget facility fault returned to a recoverable caller.\n";
    return 42;
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--fatal-budget-sync")
            return ExerciseBudgetFacilityFailure(argv[2]);
        TestClosedGrowthAdmission();
        TestConfiguration();
        TestAtomicAdmissionAndLifecycle();
        TestEmergencyIsolationAndKinds();
        TestShrinkUnderEmergencyPressure();
        TestFailureAndIdentityExhaustion();
        TestConcurrentAccounting();
        TestTokenOutlivesLedgerSafely();
        TestRevisionSaturates();
        TestBudgetFollowsCompleteValueDestruction();
        TestConcurrentIdentityFinalValue();
        TestConcurrentReservationIdentityFinalValue();
        TestCategorySlotExhaustionAndReuse();
        std::cout << "Budget ledger tests passed.\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "FAIL: " << exception.what() << '\n';
        return 1;
    }
}
