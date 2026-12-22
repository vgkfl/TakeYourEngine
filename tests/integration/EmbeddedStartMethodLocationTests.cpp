#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <Bootstrapper/service/StartMethodLibrary.hpp>
#include <Executor/include/coreOnly/tye/execution/LocationHostAdapter.hpp>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include "../fixtures/LocationBridgeFixture.hpp"
#include <chrono>
#include <cstring>
#include <iostream>

using namespace tye;

#define CHECK(value) do { if (!(value)) { std::cerr << __LINE__ << ": " #value "\n"; std::abort(); } } while (0)

namespace {
struct JointOwner {
    std::shared_ptr<const void> Code;
    BudgetReservation Budget;
    std::shared_ptr<void> Storage;
    JointOwner(std::shared_ptr<const void> code, BudgetReservation budget, std::shared_ptr<void> storage)
        : Code(std::move(code)), Budget(std::move(budget)), Storage(std::move(storage)) {}
};

std::shared_ptr<void> Retain(std::shared_ptr<void> storage, std::shared_ptr<const void> code,
    BudgetReservation budget) {
    return std::make_shared<JointOwner>(std::move(code), std::move(budget), std::move(storage));
}

const HostCodeOwnerFactory OwnerFactory{sizeof(JointOwner), Retain};

template<class Function>
Function Symbol(NativeLibrary& library, const char* name) {
    auto symbol = library.FindSymbol(name);
    CHECK(symbol);
    auto* address = symbol.Value();
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}
}

int main(int argc, char** argv) {
    CHECK(argc == 3);
    auto opened = NativeLibrary::Open(argv[1]);
    CHECK(opened);
    auto serviceLibrary = std::move(opened).Value();
    auto method = bootstrap::StartMethodLibrary::Load(argv[2]);
    CHECK(method);
    auto budgetResult = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    CHECK(budgetResult);
    std::shared_ptr<BudgetLedger> budget(std::move(budgetResult).Value());
    auto implementationCode = std::make_shared<int>(1);
    auto directoryResult = LocationDirectory::Create(8501, budget, 2, nullptr,
        implementationCode, &OwnerFactory);
    CHECK(directoryResult);
    auto directory = std::move(directoryResult).Value();
    LocationBridgeEvidence evidence;
    auto service = Symbol<TyeLocationServiceV1 (*)(LocationBridgeEvidence*)>(
        serviceLibrary, "OpenLocationService")(&evidence);
    auto hostResult = CreateLocationHostAdapter(directory, service,
        serviceLibrary.CodeLifetime(), implementationCode, &OwnerFactory);
    CHECK(hostResult);
    auto host = std::move(hostResult).Value();
    TyeLocationRegistrationV1 registration{sizeof(registration), 1,
        TYE_LOCATION_REGISTRATION_HASH, 37, 4096, 8, 2, 1000000, service};
    TyeAbiModuleError error{};
    TyeAbiOpaqueHandle location{};
    CHECK(host.Services->RegisterCurrent(host.Services->Header.Context, &registration,
        &location, sizeof(location), &error));
    CHECK(directory->FindReadyRole(37));

    bootstrap::Bootstrapper bootstrapper;
    const char* arguments[] = {"embedded-host", "--epochs", "1"};
    bootstrap::StartMethodRequest request;
    request.Bootstrap = &bootstrapper;
    request.ExecutablePath = arguments[0];
    request.ArgumentCount = 3;
    request.Arguments = arguments;
    request.Locations.CodeLifetime = implementationCode;
    request.Locations.Budget = budget;
    request.Locations.DirectoryOwner = directory;
    request.Locations.ReadyRole = 38;
    CHECK(!method.Value().Execute(request));
    CHECK(directory->FindReadyRole(37) && !evidence.Stops && !evidence.Releases);

    request.Locations.ReadyRole = 37;
    auto unrelatedBudget = BudgetLedger::Create(BudgetLedgerConfig::Defaults());
    CHECK(unrelatedBudget);
    request.Locations.Budget = std::move(unrelatedBudget).Value();
    auto wrongBudget = method.Value().Execute(request);
    if (!wrongBudget) std::cerr << "wrongBudget: " << wrongBudget.GetError().Code() << ": "
                                << wrongBudget.GetError().Message() << '\n';
    CHECK(!wrongBudget && wrongBudget.GetError().Code() ==
        "runtime.location_embedded_custody_mismatch");
    request.Locations.Budget = budget;
    request.Locations.CodeLifetime = std::make_shared<int>(2);
    auto wrongCode = method.Value().Execute(request);
    CHECK(!wrongCode && wrongCode.GetError().Code() ==
        "runtime.location_embedded_custody_mismatch");
    request.Locations.CodeLifetime = implementationCode;
    CHECK(directory->FindReadyRole(37) && !evidence.Stops && !evidence.Releases);

    auto ran = method.Value().Execute(request);
    if (!ran) std::cerr << ran.GetError().Code() << ": " << ran.GetError().Message() << '\n';
    CHECK(ran);
    CHECK(directory->FindReadyRole(37) && !evidence.Stops && !evidence.Releases);

    CHECK(directory->RequestClose(location));
    for (unsigned attempt = 0; attempt != 3; ++attempt) {
        TyeLocationDriveRequestV1 drive{sizeof(drive), 1, TYE_LOCATION_DRIVE_REQUEST_HASH,
            1, 1, 0, 0, LocationDirectory::NowNs() + 1000000};
        auto result = directory->Drive(location, drive);
        CHECK(result);
        if (result.Value().State == TYE_LOCATION_EXITED) break;
    }
    CHECK(directory->Unregister(location));
    CHECK(evidence.Stops == 1 && evidence.Releases == 1);
    CHECK(method.Value().JoinRetainedRoots(
        std::chrono::steady_clock::now() + std::chrono::seconds(3)));
    request.Locations = {};
    host = {};
    directory.reset();
    serviceLibrary.Release();
    CHECK(evidence.ServiceUnloads == 1);
    std::cout << "embedded StartMethod retained the original ready directory and owner\n";
}
