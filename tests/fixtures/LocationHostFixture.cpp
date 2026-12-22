#include "LocationBridgeFixture.hpp"
#include <Executor/include/coreOnly/tye/execution/LocationHostAdapter.hpp>
namespace {
LocationBridgeEvidence* Evidence = nullptr;
struct Unload { ~Unload() { if (Evidence) ++Evidence->HostUnloads; } } OnUnload;
}
extern "C" TYE_ABI_EXPORT tye::Result<std::shared_ptr<tye::LocationDirectory>> CreateHostDirectory(
    std::shared_ptr<tye::BudgetLedger> ledger, std::shared_ptr<const void> code,
    const tye::HostCodeOwnerFactory* factory, LocationBridgeEvidence* evidence, uint64_t provider) {
    Evidence = evidence;
    return tye::LocationDirectory::Create(provider, std::move(ledger), 4, nullptr, std::move(code), factory);
}
extern "C" TYE_ABI_EXPORT tye::Result<tye::LocationHostOwner> BindHostService(
    std::shared_ptr<tye::LocationDirectory> directory, TyeLocationServiceV1 service,
    std::shared_ptr<const void> serviceCode, std::shared_ptr<const void> code,
    const tye::HostCodeOwnerFactory* factory) {
    return tye::CreateLocationHostAdapter(std::move(directory), service, std::move(serviceCode), std::move(code), factory);
}
extern "C" TYE_ABI_EXPORT tye::Result<std::shared_ptr<tye::LocationDirectory::Lease>> LeaseHostLocation(
    std::shared_ptr<tye::LocationDirectory> directory, TyeAbiOpaqueHandle h) {
    return directory->Acquire(h, tye::LocationDirectory::LeaseKind::Object);
}
extern "C" TYE_ABI_EXPORT tye::Result<std::shared_ptr<tye::LocationDirectory::WorkTicket>> PrepareHostWork(
    std::shared_ptr<tye::LocationDirectory> directory, std::shared_ptr<tye::LocationDirectory::Lease> object,
    std::shared_ptr<const void> code) {
    return directory->PrepareWork(std::move(object), tye::LocationDirectory::WorkKind::Business, std::move(code));
}
extern "C" TYE_ABI_EXPORT void SetHostLocationSynchronizationProbe(tye::location_test::SynchronizationHook hook) {
    tye::location_test::SetSynchronizationHook(hook);
}
extern "C" TYE_ABI_EXPORT tye::Result<std::uint64_t> WaitHostLocationProgress(
    std::shared_ptr<tye::LocationDirectory> directory, TyeAbiOpaqueHandle location, std::uint64_t progress,
    std::uint64_t deadline) {
    return directory->WaitForProgress(location, progress, deadline);
}
