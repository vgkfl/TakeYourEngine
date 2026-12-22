#include <cstdlib>
#include <iostream>
#include <string_view>

#include <Bootstrapper/include/coreOnly/tye/bootstrapper/Bootstrapper.hpp>
#include <common/include/coreOnly/tye/common/KernelBuildFeatures.hpp>

int main(int argc, char* argv[]) {
    if (argc == 2 && argv[1] && std::string_view(argv[1]) == "--kernel-features") {
        std::cout << tye::kernel::FeaturesJson << '\n';
        return EXIT_SUCCESS;
    }
    return tye::detail::HostFatalAllocationBoundary([&] {
    // Process launch policy is established before loading any SDL provider.
    int forwarded = 1;
    bool silent = false;
    for (int index = 1; index < argc; ++index) {
        if (argv[index] && std::string_view(argv[index]) == "--silent")
            silent = true;
        else
            argv[forwarded++] = argv[index];
    }
    argv[forwarded] = nullptr;
    if (silent) {
#if defined(_WIN32)
        const int status = _putenv_s("TYE_SILENT_STARTUP", "1");
#else
        const int status = ::setenv("TYE_SILENT_STARTUP", "1", 1);
#endif
        if (status != 0) {
            std::cerr << "TYE could not configure silent startup.\n";
            return EXIT_FAILURE;
        }
    }
    tye::bootstrap::Bootstrapper bootstrapper;
    auto started = bootstrapper.Start(forwarded, argv);
    if (!started) {
        std::cerr << "TYE bootstrap failed ["
                  << started.GetError().Code() << "]: "
                  << started.GetError().Message() << '\n';
        return EXIT_FAILURE;
    }

    const auto& report = started.Value();
    std::cout << "TYE bootstrap complete. method="
              << report.MethodId
              << " build=" << report.BuildId << '\n';
    return EXIT_SUCCESS;
    });
}
