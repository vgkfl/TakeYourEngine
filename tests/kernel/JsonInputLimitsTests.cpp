#include "../fixtures/JsonLimitTestInputs.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleManifestLoader.hpp>
#include "Bootstrapper/default/service/RuntimeConfigurationLoader.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(std::string(message));
}
int main(int argc, char** argv) {
    try {
        using namespace tye;
        Require(argc == 2, "Expected isolated limit case.");
        const std::string kind = argv[1];
        JsonInputLimits small{32, 2, 8, 4, 2};
        Require(CheckJsonInputLimits("{\"a\":[1,2]}", "boundary", small).IsSuccess(), "Legal boundary rejected.");
        Require(!CheckJsonInputLimits("[[[]]]", "boundary", small), "Depth boundary bypassed.");
        Require(!CheckJsonInputLimits("[0,0,0]", "boundary", small), "Container boundary bypassed.");
        Require(!CheckJsonInputLimits("\"12345\"", "boundary", small), "String boundary bypassed.");
        small.Nodes = 3;
        Require(CheckJsonInputLimits("{\"a\":1}", "boundary", small).IsSuccess() &&
                    !CheckJsonInputLimits("{\"a\":[1]}", "boundary", small), "Node boundary mismatch.");
        small.Bytes = 4;
        std::istringstream exact("{}  "), growing("{}   ");
        Require(ReadJsonInputStream(exact, "growing", small).IsSuccess() &&
                    !ReadJsonInputStream(growing, "growing", small), "Streaming growth escaped byte limit.");
        const auto path = std::filesystem::temp_directory_path() /
            ("tye-json-limit-" + kind + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
        struct Remove { std::filesystem::path Path; ~Remove() { std::error_code e; std::filesystem::remove(Path, e); } } remove{path};
        { std::ofstream file(path, std::ios::binary); file << JsonLimitInput(kind); }
        const auto check = [&](const auto& result) {
            Require(!result, "Oversized production input was accepted.");
            const auto& error = result.GetError();
            Require(error.Code() == "json.input_limit_exceeded" &&
                error.Message().find("kind=" + kind) != std::string::npos &&
                error.Message().find("limit=") != std::string::npos &&
                error.Message().find("observed=") != std::string::npos &&
                error.Message().find(path.string()) != std::string::npos, "Limit error lost structured evidence.");
        };
        check(service::LoadModuleManifest(path));
        check(service::LoadRuntimeConfiguration(path));
        std::cout << "Module/Runtime/shared " << kind << " rejected before parsing\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
