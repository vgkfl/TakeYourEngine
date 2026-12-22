#include <cstdio>
#include <filesystem>
#include <string_view>

#include <ResourceManager/include/coreOnly/tye/resource/ResourceManager.hpp>
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
#include <common/include/coreOnly/tye/common/EventLog.hpp>

namespace {
int Fail(const tye::Error& error) {
    const auto code = error.Code(), message = error.Message();
    std::fprintf(stderr, "%.*s: %.*s\n", int(code.size()), code.data(),
                 int(message.size()), message.data());
    return 1;
}
}

int main(int argc, char** argv) {
    if (argc != 9) {
        std::fprintf(stderr, "Usage: tye_prepare_shared_fbx <asset-root> <cache-root> <fbx-library> "
                             "<catalog-id> <catalog-build> <importer-id> <importer-build> <importer-version>\n");
        return 2;
    }
    tye::ResourceManagerConfig config;
    config.AssetRoot = std::filesystem::absolute(argv[1]);
    config.CacheRoot = std::filesystem::absolute(argv[2]);
    const auto library = std::filesystem::absolute(argv[3]);
    config.DataCatalogs.push_back({argv[4], argv[5], library});
    config.Importers.push_back({argv[6], argv[7], argv[8], library, {".fbx"}});
    auto ledger = tye::BudgetLedger::Create(tye::BudgetLedgerConfig::Defaults());
    if (!ledger) return Fail(ledger.GetError());
    tye::EventLog events;
    tye::ResourceManager manager(events, ledger.Value().get());
    auto configured = manager.Configure(std::move(config));
    if (!configured) return Fail(configured.GetError());
    auto prepared = manager.PrepareResourceUpdates();
    if (!prepared) return Fail(prepared.GetError());
    for (const auto& issue : prepared.Value().Issues)
        std::fprintf(stderr, "%s: %s\n", issue.Code.c_str(), issue.Message.c_str());
    if (!prepared.Value().Observed || prepared.Value().Failed || !prepared.Value().Issues.empty()) return 1;
    const auto committed = manager.TryCommitResourceUpdatesAtEpochBoundary();
    manager.RetireCommittedResourceUpdates();
    if (committed.ErrorCode || committed.CommittedSources != prepared.Value().Observed) return 1;
    return 0;
}
