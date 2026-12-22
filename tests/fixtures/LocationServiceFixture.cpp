#include "LocationBridgeFixture.hpp"
#include <stdexcept>
#include <thread>
namespace {
LocationBridgeEvidence* Evidence = nullptr;
struct Service { LocationBridgeEvidence* Evidence; bool Stopped = false;
    std::thread::id Owner = std::this_thread::get_id(); };
void CheckOwner(Service* service) {
    if (service->Owner != std::this_thread::get_id()) ++service->Evidence->WrongThreadCalls;
}
uint32_t TYE_ABI_CALL Wake(void* p, TyeAbiModuleError*) {
    auto& e = *static_cast<Service*>(p)->Evidence;
    if (e.OnWake) e.OnWake(e.WakeContext);
    return !e.FailWake;
}
uint32_t TYE_ABI_CALL Poll(void* p, uint32_t, uint64_t deadline, uint32_t* out, TyeAbiModuleError*) {
    auto& e = *static_cast<Service*>(p)->Evidence; ++e.Polls;
    CheckOwner(static_cast<Service*>(p));
    if (e.OnPoll) e.OnPoll(e.PollContext, deadline);
    if (e.ThrowPoll) throw std::runtime_error("controlled service failure");
    *out = 1; return 1;
}
uint32_t TYE_ABI_CALL Probe(void* p, uint64_t nonce, uint64_t, uint64_t* echo, TyeAbiModuleError*) {
    CheckOwner(static_cast<Service*>(p)); ++static_cast<Service*>(p)->Evidence->Probes; *echo = nonce; return 1;
}
uint32_t TYE_ABI_CALL Stop(void* p, TyeAbiModuleError*) {
    auto& s = *static_cast<Service*>(p); CheckOwner(&s); ++s.Evidence->Stops; s.Stopped = true; return 1;
}
uint32_t TYE_ABI_CALL Exited(void* p, uint32_t* value, TyeAbiModuleError*) { CheckOwner(static_cast<Service*>(p)); *value = static_cast<Service*>(p)->Stopped; return 1; }
void TYE_ABI_CALL Release(void* p) {
    auto* s = static_cast<Service*>(p); CheckOwner(s); ++s->Evidence->Releases; delete s;
}
struct Unload { ~Unload() { if (Evidence) ++Evidence->ServiceUnloads; } } OnUnload;
}
extern "C" TYE_ABI_EXPORT TyeLocationServiceV1 OpenLocationService(LocationBridgeEvidence* evidence) {
    Evidence = evidence;
    return {{sizeof(TyeLocationServiceV1), 1, TYE_LOCATION_SERVICE_ID, TYE_LOCATION_SERVICE_HASH,
        TYE_LOCATION_SCOPE_HOST, TYE_LOCATION_LIFETIME_REGISTRATION, new Service{evidence}},
        0, 0, Wake, Poll, nullptr, Probe, Stop, Exited, Release};
}
extern "C" TYE_ABI_EXPORT uint32_t InspectFromServiceDso(const TyeLocationHostV1* host,
    TyeAbiOpaqueHandle h, TyeLocationHealthV1* out) {
    return host->Inspect(host->Header.Context, h, out, sizeof(*out), nullptr);
}
namespace {
uint32_t TYE_ABI_CALL Open(void* p, uint64_t role, TyeLocationServiceV1* output,
    uint32_t capacity, TyeAbiModuleError*) {
    auto& e = *static_cast<LocationBridgeEvidence*>(p);
    if (!role || !output || capacity < sizeof(*output) || e.FailOpen) return 0;
    auto service = OpenLocationService(&e);
    ++e.Opens;
    if (e.OnOpen) e.OnOpen(e.OpenContext);
    *output = service;
    return 1;
}
}
extern "C" TYE_ABI_EXPORT TyeLocationFactoryV1 GetLocationFactory(LocationBridgeEvidence* evidence) {
    return {{sizeof(TyeLocationFactoryV1), 1, TYE_LOCATION_FACTORY_ID, TYE_LOCATION_FACTORY_HASH,
        TYE_LOCATION_SCOPE_HOST, TYE_PROTOCOL_LIFETIME_GENERATION, evidence}, Open};
}
