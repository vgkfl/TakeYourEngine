#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <RuntimeControl/include/coreOnly/tye/runtime/RuntimeControl.hpp>

namespace tye::bootstrap::detail {

// Opt-in capture for local Host inspection; normal launches do not allocate
// compiled metadata or trace storage through this adapter.
class CompiledGraphExport final {
public:
    CompiledGraphExport() {
#if defined(TYE_START_METHOD_TESTING)
        if (const auto* path = std::getenv("TYE_TEST_HOST_DAG_EXPORT"))
            _path = path;
        if(const auto* metadata=std::getenv("TYE_TEST_HOST_DAG_METADATA_ONLY"))_metadataOnly=std::strcmp(metadata,"1")==0;
#endif
    }

    Result<void> Configure(RuntimeControl& runtime, BudgetLedger& budget) const {
        if (_path.empty()) return Result<void>::Success();
        return runtime.ConfigureCompiledDiagnostics(budget);
    }

    Result<void> Start(RuntimeControl& runtime, BudgetLedger& budget) const {
        if (_path.empty() || _metadataOnly) return Result<void>::Success();
        return runtime.StartExecutionTrace(budget, 8192);
    }

    Result<void> Write(RuntimeControl& runtime) const {
        if (_path.empty()) return Result<void>::Success();
        if(!_metadataOnly){auto stopped = runtime.StopExecutionTrace();if (!stopped) return stopped;}
        auto detailed = runtime.SetDiagnosticCaptureMode(
            HostDiagnosticCaptureMode::Detailed);
        if (!detailed) return detailed;
        const auto snapshot = runtime.ReadDiagnosticSnapshot();
        if (!snapshot) return Result<void>::Failure(
            "diagnostic.export_snapshot_missing", "Host snapshot is unavailable.");
        auto json = FormatHostDiagnosticSnapshotJson(*snapshot);
        if (!json) return Result<void>::Failure(json.GetError());
        // Do not overwrite prior evidence, even on repeated local launches.
        auto* output = std::fopen(_path.c_str(), "wx");
        if (output == nullptr) return Result<void>::Failure(
            "diagnostic.export_open_failed", "Cannot create the DAG export file.");
        const auto& bytes = json.Value();
        const auto written = std::fwrite(bytes.data(), 1, bytes.size(), output);
        const auto closed = std::fclose(output);
        if (written != bytes.size() || closed != 0) return Result<void>::Failure(
            "diagnostic.export_write_failed", "Cannot finish the DAG export file.");
        return Result<void>::Success();
    }

private:
    std::string _path;
    bool _metadataOnly=false;
};

} // namespace tye::bootstrap::detail
