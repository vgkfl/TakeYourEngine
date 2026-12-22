#include <WorldManager/control/WorldLocationObjectPrivate.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/LocationBridgeFixture.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <stdexcept>

// A single allocation failure, confined to the calling management thread.
// Recovery and diagnostic construction can allocate normally afterwards.
static thread_local int RejectAfter = -1;
static thread_local bool RejectAll = false;
static thread_local unsigned Attempts = 0;
void* operator new(std::size_t size) {
    if (RejectAll) { ++Attempts; throw std::bad_alloc{}; }
    if (RejectAfter == 0) { RejectAfter = -1; throw std::bad_alloc{}; }
    if (RejectAfter > 0) --RejectAfter;
    if (void* p = std::malloc(std::max<std::size_t>(size, 1))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

using namespace tye;
static void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}

struct Counts { unsigned Runs = 0, Invoked = 0, Discarded = 0, Released = 0; };
struct Payload final : LocationDirectory::HostDispatch {
    Counts& Calls;
    std::shared_ptr<void> Value;
    bool Success;
    Payload(Counts& calls, std::shared_ptr<void> value, bool success)
        : Calls(calls), Value(std::move(value)), Success(success) {}
    ~Payload() override { ++Calls.Released; }
    bool Run(const std::shared_ptr<LocationDirectory::WorkTicket>&) noexcept override {
        ++Calls.Runs; return Success;
    }
    void Complete(const std::shared_ptr<LocationDirectory::WorkTicket>&, bool invoked) noexcept override {
        if (invoked) ++Calls.Invoked; else ++Calls.Discarded;
    }
};

static void Scenario(const char* servicePath, bool closeBeforeAdmission, bool rejectAllocations, bool bodySuccess) {
    LocationBridgeEvidence evidence;
    auto loaded = NativeLibrary::Open(servicePath); Require(bool(loaded), "Load the local service fixture");
    auto library = std::move(loaded).Value();
    auto symbol = library.FindSymbol("OpenLocationService"); Require(bool(symbol), "Find service entry");
    TyeLocationServiceV1 (*open)(LocationBridgeEvidence*);
    auto address = symbol.Value(); std::memcpy(&open, &address, sizeof(open));
    auto budget = BudgetLedger::Create(BudgetLedgerConfig::Defaults()); Require(bool(budget), "Create ledger");
    std::shared_ptr<BudgetLedger> ledger = std::move(budget).Value();
    auto made = LocationDirectory::Create(9401, ledger, 1); Require(bool(made), "Create directory");
    auto directory = std::move(made).Value();
    TyeLocationRegistrationV1 registration{sizeof(registration), 1, TYE_LOCATION_REGISTRATION_HASH,
        9, 4096, 4, 1, 1000000000, open(&evidence)};
    auto registered = directory->RegisterCurrent(registration, library.CodeLifetime());
    Require(bool(registered), "Register original location");
    const auto location = registered.Value();
    const auto idleCharge = ledger->Snapshot().Global.ChargedBytes;
    Counts calls;
    std::weak_ptr<void> valueWeak;
    std::weak_ptr<const void> codeWeak;
    bool threw = false, rejected = false, releasedBeforeCleanup = false;
    unsigned dispatchAllocations = 0;
    LocationDirectory::WorkObservation observed{};
    {
        auto acquired = directory->Acquire(location, LocationDirectory::LeaseKind::Object);
        Require(bool(acquired), "Acquire object lease");
        auto code = std::make_shared<int>(1); codeWeak = code;
        auto value = std::make_shared<int>(2); valueWeak = value;
        // Error construction no longer allocates. Inject at the actual ticket
        // object/control-block preparation instead of expecting a rejection to
        // throw while returning its fixed Error after ownership transfer.
        const auto preparationCharge = ledger->Snapshot().Global.ChargedBytes;
        for (const int allocation : {0, 1}) {
            RejectAfter = allocation;
            auto failed = directory->PrepareWork(acquired.Value(), LocationDirectory::WorkKind::Business, code);
            const bool consumed = RejectAfter == -1;
            RejectAfter = -1;
            Require(consumed && !failed && failed.GetError().Code() == "location.work_allocation",
                "Actual ticket preparation allocation failure was not contained.");
            Require(ledger->Snapshot().Global.ChargedBytes == preparationCharge &&
                !codeWeak.expired() && !valueWeak.expired() && calls.Released == 0,
                "Rejected ticket preparation lost caller ownership or retained a reservation.");
        }
        auto prepared = directory->PrepareWork(std::move(acquired).Value(), LocationDirectory::WorkKind::Business, code);
        Require(bool(prepared), "Prepare original work");
        code.reset();
        auto ticket = std::move(prepared).Value();
        Require(bool(directory->ReserveWorkCapacity(ticket)), "Reserve the original queue cell");
        auto payloadBudget = directory->ReserveHostStorage(sizeof(Payload) + 64);
        Require(bool(payloadBudget), "Reserve owned payload storage");
        Require(bool(directory->AttachDispatch(ticket, std::make_shared<Payload>(calls, std::move(value), bodySuccess),
            std::move(payloadBudget).Value())), "Attach owned invocation");
        if (closeBeforeAdmission) Require(bool(directory->RequestClose(location)), "Close before admission");
        Attempts = 0; RejectAll = rejectAllocations;
        try {
            auto result = LocationObjectFactoryAccess::DispatchPreparation(*directory, location, ticket, 0);
            rejected = !result;
        } catch (const std::bad_alloc&) { threw = true; }
        dispatchAllocations = Attempts;
        RejectAll = false;
        auto inspected = directory->InspectWork(ticket); Require(bool(inspected), "Inspect exact original ticket");
        observed = inspected.Value();
        releasedBeforeCleanup = valueWeak.expired() && codeWeak.expired() && calls.Released == 1;
        // Always clean up before reporting a regression, including the unfixed
        // case. This test returns an error; it does not abandon live service code.
        Require(bool(directory->CancelWork(ticket)), "Cleanup original ticket");
    }
    const bool refunded = ledger->Snapshot().Global.ChargedBytes == idleCharge;
    Require(bool(directory->RequestClose(location)), "Close service");
    TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
        1, 1, 0, 0, LocationDirectory::NowNs() + 1000000000};
    Require(bool(directory->Drive(location, drive)), "Physically exit original service");
    Require(bool(directory->Unregister(location)), "Unregister after physical exit");
    Require(evidence.Stops == 1 && evidence.Releases == 1 && !evidence.WrongThreadCalls, "Service lifetime and owner");
    Require(!threw && dispatchAllocations == 0,
        "Dispatch/admission rejection allocated or threw after the original payload was attached.");
    if (closeBeforeAdmission) {
        Require(rejected || threw, "Closed location must reject admission");
        Require(observed.Phase == LocationDirectory::WorkState::Cancelled && !observed.DispatchPending &&
            !observed.CapacityReserved && releasedBeforeCleanup && !calls.Runs && calls.Discarded == 1,
            "Preparation admission exception retained its uninvoked payload, code and reserved capacity");
    } else {
        Require(!rejected && !threw && calls.Runs == 1 && calls.Invoked == 1 && !calls.Discarded,
            "Physically returned body result must remain available to the typed caller");
        Require(observed.Phase == (bodySuccess ? LocationDirectory::WorkState::Completed : LocationDirectory::WorkState::Failed) &&
            !observed.DispatchPending && valueWeak.expired(), "Body completion must prove its physical tail");
    }
    Require(refunded, "Original ticket and payload budgets must be refunded");
    std::cout << "closed=" << closeBeforeAdmission << " reject_allocations=" << rejectAllocations
              << " dispatch_allocations=" << dispatchAllocations
              << " body_success=" << bodySuccess << " ok\n";
}

int main(int argc, char** argv) {
    try {
        Require(argc == 2, "Pass the local service fixture path");
        Scenario(argv[1], true, true, true);
        Scenario(argv[1], true, false, true);
        Scenario(argv[1], false, true, true);
        Scenario(argv[1], false, true, false);
        return 0;
    } catch (const std::exception& error) {
        RejectAfter = -1;
        RejectAll = false;
        std::cerr << error.what() << '\n';
        return 1;
    }
}
