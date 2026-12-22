// Compile the module's own declaration as an offline authoring executable.
// This program never calls its exported Load entry or constructs module objects.
#include TYE_MANIFEST_MODULE_SOURCE
#include <ModuleManager/include/Support/tye/module/ModuleManifestAuthor.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>

#ifndef TYE_MANIFEST_GENERATION_POLICY
#define TYE_MANIFEST_GENERATION_POLICY 0
#endif

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    try {
        tye::abi::RuntimeModuleCExportState exported(Descriptor);
        const TyePlanDeclarationV1* plan = nullptr;
        for (std::uint32_t i = 0; i < exported.ProtocolCount(); ++i) {
            const auto& entry = exported.Protocols()[i];
            if (entry.InterfaceId == TYE_MODULE_PLAN_ID)
                plan = static_cast<const TyeObjectPlanProtocolV1*>(entry.Table)->Declaration;
        }
        auto input = tye::abi::MakeModuleManifestAuthorV10(exported.Descriptor(),
            exported.Protocols(), exported.ProtocolCount(), plan,
            std::filesystem::path(argv[1]).filename().string(), TYE_MANIFEST_GENERATION_POLICY);
        for (int i = 3; i < argc; ++i) input.Tags.emplace_back(argv[i]);
        std::ofstream output(argv[2]);
        output << tye::abi::WriteModuleManifestV10(input);
        return output ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
