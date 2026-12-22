#pragma once

#include "ModuleProtocolTestHost.hpp"
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace tye::test {
// Read metadata from the installed consumer with no optional Host extensions.
// Destroy its instance while the library is still loaded, even on write failure.
inline void StageInstalledModule(const std::filesystem::path& binary,
                                 const std::filesystem::path& root) {
    auto library = NativeLibrary::Open(binary);
    if (!library) throw std::runtime_error("metadata library: " + std::string(library.GetError().Message()));
    auto symbol = library.Value().FindSymbol(TYE_MODULE_BOOTSTRAP_ENTRY);
    if (!symbol) throw std::runtime_error("metadata entry: " + std::string(symbol.GetError().Message()));
    TyeModuleBootstrapFunctionV1 entry{};
    auto address = symbol.Value();
    static_assert(sizeof(entry) == sizeof(address));
    std::memcpy(&entry, &address, sizeof(entry));
    TyeAbiModuleLoadHost host{};
    host.StructSize = sizeof(host);
    host.AbiVersion = TYE_MODULE_ABI_VERSION;
    host.ContractHash = TYE_ABI_MODULE_HOST_CONTRACT_HASH;
    host.Owner.Module = {1, 1};
    host.Owner.CodeGeneration = 1;
    host.Extensions = {sizeof(host.Extensions), TYE_ABI_HOST_EXTENSION_QUERY_VERSION,
        TYE_ABI_HOST_EXTENSION_QUERY_INTERFACE_ID, TYE_ABI_HOST_EXTENSION_QUERY_CONTRACT_HASH,
        TYE_ABI_HOST_SCOPE_MODULE_LOAD, TYE_ABI_HOST_EXTENSION_LIFETIME_CALLBACK, &host,
        [](void*, const TyeAbiHostExtensionRequest*, void*, uint32_t, TyeAbiModuleError*) -> uint32_t { return 0; }};
    TyeModuleRootV15 module{};
    TyeAbiModuleError error{};
    const auto bootstrap = ModuleBootstrap(host);
    if (!entry(&bootstrap, &module, sizeof(module), &error))
        throw std::runtime_error("read installed metadata: " + binary.string());
    struct RootOwner {
        TyeModuleRootV15& Root;
        ~RootOwner() { if (Root.Instance && Root.Destroy) Root.Destroy(Root.Instance); }
    } owner{module};
    std::ofstream out(root / "module.json");
    out << abi::WriteModuleManifestV10(ModuleManifestInput(module, binary.filename().string()));
    out.close();
    if (!out) throw std::runtime_error("write schema10 manifest: " + root.string());
    std::filesystem::copy_file(binary, root / binary.filename());
}
} // namespace tye::test
