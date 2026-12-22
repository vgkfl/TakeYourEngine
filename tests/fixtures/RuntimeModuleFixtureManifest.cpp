// Build-time manifest authoring compiles the exact fixture declaration with
// the fixture target's definitions. It never calls Load, creates an Instance,
// registers a codec, or consumes a Host Resource handle.
#include "RuntimeModuleFixture.cpp"
#include <ModuleManager/include/Support/tye/module/ModuleManifestAuthor.hpp>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        tye::abi::RuntimeModuleCExportState exported(Descriptor);
        const TyePlanDeclarationV1* plan = nullptr;
        for (std::uint32_t i = 0; i < exported.ProtocolCount(); ++i) {
            const auto& protocol = exported.Protocols()[i];
            if (protocol.InterfaceId == TYE_MODULE_PLAN_ID)
                plan = static_cast<const TyeObjectPlanProtocolV1*>(protocol.Table)->Declaration;
        }
        const auto input = tye::abi::MakeModuleManifestAuthorV10(exported.Descriptor(),
            exported.Protocols(), exported.ProtocolCount(), plan,
            std::filesystem::path(argv[1]).filename().string());
        std::ofstream output(argv[2]); output << tye::abi::WriteModuleManifestV10(input);
        return output ? 0 : 1;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
