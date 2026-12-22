#include "../fixtures/ExecutionLocationLayout.h"
#include <Bootstrapper/include/coreOnly/tye/bootstrapper/StartMethodApi.hpp>
#include <cstring>
#include <type_traits>
static_assert(TyeProtocolContractHash(TYE_LOCATION_SOURCE_DECLARATION_SPEC) == TYE_LOCATION_SOURCE_DECLARATION_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.source-declaration") == TYE_LOCATION_SOURCE_DECLARATION_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_OBJECT_RULE_SPEC) == TYE_LOCATION_OBJECT_RULE_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.object-rule") == TYE_LOCATION_OBJECT_RULE_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_SOURCE_OBJECT_SPEC) == TYE_LOCATION_SOURCE_OBJECT_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.source-object") == TYE_LOCATION_SOURCE_OBJECT_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_REQUIREMENTS_SPEC) == TYE_LOCATION_REQUIREMENTS_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.requirements") == TYE_LOCATION_REQUIREMENTS_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_PLAN_COMMAND_SPEC) == TYE_LOCATION_PLAN_COMMAND_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.plan-command") == TYE_LOCATION_PLAN_COMMAND_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_PLAN_VIEW_SPEC) == TYE_LOCATION_PLAN_VIEW_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.plan-view") == TYE_LOCATION_PLAN_VIEW_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_PLAN_SOURCE_SPEC) == TYE_LOCATION_PLAN_SOURCE_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.plan-source") == TYE_LOCATION_PLAN_SOURCE_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_OBSERVATION_SPEC) == TYE_LOCATION_OBSERVATION_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.observation") == TYE_LOCATION_OBSERVATION_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_CONTEXT_SPEC) == TYE_LOCATION_CONTEXT_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.context") == TYE_LOCATION_CONTEXT_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_SERVICE_SPEC) == TYE_LOCATION_SERVICE_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.service") == TYE_LOCATION_SERVICE_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_REGISTRATION_SPEC) == TYE_LOCATION_REGISTRATION_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.registration") == TYE_LOCATION_REGISTRATION_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_DRIVE_REQUEST_SPEC) == TYE_LOCATION_DRIVE_REQUEST_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.drive-request") == TYE_LOCATION_DRIVE_REQUEST_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_DRIVE_REPORT_SPEC) == TYE_LOCATION_DRIVE_REPORT_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.drive-report") == TYE_LOCATION_DRIVE_REPORT_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_HEALTH_SPEC) == TYE_LOCATION_HEALTH_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.health") == TYE_LOCATION_HEALTH_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_RESUME_REQUEST_SPEC) == TYE_LOCATION_RESUME_REQUEST_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.resume-request") == TYE_LOCATION_RESUME_REQUEST_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_HOST_SPEC) == TYE_LOCATION_HOST_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.host") == TYE_LOCATION_HOST_ID);
static_assert(TyeProtocolContractHash(TYE_LOCATION_FACTORY_SPEC) == TYE_LOCATION_FACTORY_HASH);
static_assert(TyeProtocolContractHash("tye.execution-location.factory") == TYE_LOCATION_FACTORY_ID);
static_assert(TYE_MODULE_ROOT_VERSION == 15);
static_assert(std::is_standard_layout_v<TyeLocationHostV1>);
extern "C" int CheckExecutionLocationC(void);
int main() {
    using namespace tye::bootstrap;
    if (std::strcmp(StartMethodEntryPoint, "TYE_GetStartMethodInterface_v4")) return 201;
    StartMethodRequest request{};
    if (!HasSupportedStartMethodContract(request)) return 202;
    request.Version = 3;
    if (HasSupportedStartMethodContract(request)) return 203;
    request.Version = StartMethodRequestVersion;
    --request.StructSize;
    if (HasSupportedStartMethodContract(request)) return 204;
    request.StructSize = sizeof(request);
    TyeLocationHostV1 services{};
    request.Locations.ReadyRole = 37;
    if (HasSupportedStartMethodContract(request)) return 205;
    request.Locations = {};
    auto owner = std::make_shared<int>(1);
    request.Locations.DirectoryOwner = std::shared_ptr<tye::LocationDirectory>(
        owner, reinterpret_cast<tye::LocationDirectory*>(&services));
    if (HasSupportedStartMethodContract(request)) return 206;
    request.Locations.CodeLifetime = owner;
    request.Locations.Budget = std::shared_ptr<tye::BudgetLedger>(
        owner, reinterpret_cast<tye::BudgetLedger*>(&services));
    if (HasSupportedStartMethodContract(request)) return 209;
    request.Locations.ReadyRole = 37;
    if (!HasSupportedStartMethodContract(request)) return 210;
    // Outgoing directory deleter must run before its last code pin on both
    // assignment and destruction, even for a null alias with an owner.
    for (bool assign : {false, true}) {
        bool codeAlive = true, cleaned = false, orderValid = true;
        {
            StartMethodLocationInput input;
            input.CodeLifetime = std::shared_ptr<const void>(nullptr,
                [&](const void*) { codeAlive = false; });
            input.DirectoryOwner = std::shared_ptr<tye::LocationDirectory>(nullptr,
                [&](tye::LocationDirectory*) { cleaned = true; orderValid = codeAlive; });
            if (input.IsEmpty()) return 207;
            if (assign) input = {};
        }
        if (!cleaned || codeAlive || !orderValid) return 208;
    }
    return CheckExecutionLocationC();
}
