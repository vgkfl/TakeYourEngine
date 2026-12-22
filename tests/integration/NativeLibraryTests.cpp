#include <atomic>
#include <cstring>
#include <cstdio>
#include <iostream>
#include <common/include/coreOnly/tye/common/NativeLibrary.hpp>
#include <common/include/coreOnly/tye/common/NativeLibraryTestHooks.hpp>
#include "ModuleManager/service/SharedLibrary.hpp"
#include "ModuleManager/service/ModuleShadowCache.hpp"
#include <ModuleManager/include/coreOnly/tye/module/ModuleLifecycleTestHooks.hpp>
#include "ResourceManager/service/DynamicLibrary.hpp"
#include "Bootstrapper/service/DynamicLibrary.hpp"
#include <chrono>
#include <fstream>
#include <system_error>
using namespace tye;
namespace {
void Require(bool success, const char* message) {
    if (!success) { std::cerr << message << '\n'; std::abort(); }
}
template<class Function, class Library> Function Symbol(Library& library, const char* name) {
    auto symbol = library.FindSymbol(name); Require(symbol.IsSuccess(), name);
    Function function; void* address = symbol.Value();
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function)); return function;
}
void Hook(void* context, unsigned event) {
    if (event == 9) static_cast<std::atomic<unsigned>*>(context)->fetch_add(1);
}
template<class Library> void ObserveUnload(Library& library, std::atomic<unsigned>& unloaded) {
    auto create = Symbol<void* (*)(void (*)(void*, unsigned), void*)>(library, "CreateTask");
    auto destroy = Symbol<void (*)(void*)>(library, "DestroyTask");
    void* context = create(&Hook, &unloaded); Require(context != nullptr, "create unload probe");
    destroy(context);
}
template<class Library> void Errors(const char* path, const char* open, const char* symbol) {
    auto missing = Library::Open(std::filesystem::path(path).parent_path() / "missing-native-library");
    Require(!missing && missing.GetError().Code() == open, "domain open error changed");
    auto library = Library::Open(path); Require(library.IsSuccess(), "domain open failed");
    auto absent = library.Value().FindSymbol("NoSuchLibrarySymbol");
    Require(!absent && absent.GetError().Code() == symbol, "domain symbol error changed");
    Require(!library.Value().FindSymbol(std::string_view("CreateTask\0suffix", 17)), "embedded NUL bypassed symbol validation");
}

void FinalizerReentry(const std::filesystem::path& path) {
    for (unsigned action = 0; action != 4; ++action) {
        auto opened = NativeLibrary::Open(path);
        Require(bool(opened), "open finalizer reentry image");
        auto holder = std::make_unique<NativeLibrary>(std::move(opened).Value());
        struct Context final {
            std::unique_ptr<NativeLibrary>& Holder;
            unsigned Action;
            bool Called = false;
            bool ReportedOpen = true;
            bool RecursiveClose = true;
            std::shared_ptr<const void> LatePin;
            NativeLibrary Moved;
        } context{holder, action};
        std::weak_ptr<const void> oldCode = holder->CodeLifetime();
        auto create = Symbol<void* (*)(void (*)(void*, unsigned), void*)>(*holder, "CreateTask");
        auto destroy = Symbol<void (*)(void*)>(*holder, "DestroyTask");
        auto* object = create(+[](void* opaque, unsigned event) {
            if (event != 9) return;
            auto& state = *static_cast<Context*>(opaque);
            state.Called = true;
            state.ReportedOpen = state.Holder->IsOpen();
            state.LatePin = state.Holder->CodeLifetime();
            state.RecursiveClose = state.Holder->Close();
            if (state.Action == 1) state.Holder->Release();
            if (state.Action == 2) state.Holder.reset();
            if (state.Action == 3) state.Moved = std::move(*state.Holder);
        }, &context);
        Require(object != nullptr, "construct finalizer reentry probe");
        destroy(object);
        const auto closed = holder->Close();
        Require(closed && context.Called && !context.ReportedOpen && !context.LatePin && !context.RecursiveClose,
            "native finalizer acquired a pin, observed open code or recursively closed its own image");
        Require(oldCode.expired(), "successful native close retained its old code-lifetime State");
        Require(!context.Moved.IsOpen() && !context.Moved.CodeLifetime(),
            "native close failed to clear the wrapper installed by a reentrant move");
        if (action == 2) Require(!holder, "finalizer did not destroy its NativeLibrary holder");
        else Require(holder && !holder->IsOpen() && !holder->CodeLifetime() && holder->Close(),
            "closed native metadata exposed code or prevented idempotent close");
    }
    auto opened = NativeLibrary::Open(path);
    Require(bool(opened), "open owner-transfer image");
    std::weak_ptr<const void> oldCode = opened.Value().CodeLifetime();
    NativeLibrary moved(std::move(opened).Value());
    NativeLibrary assigned;
    assigned = std::move(moved);
    Require(assigned.IsOpen() && assigned.Close() && oldCode.expired(),
        "ordinary NativeLibrary moves lost owner tracking or retained a closed State");
}
}
unsigned ShadowMutexCalls = 0;
void FailShadowMutex(const void*) {
    ++ShadowMutexCalls;
    std::fprintf(stderr, "original shadow cache mutex calls=%u\n", ShadowMutexCalls);
    throw std::system_error(std::make_error_code(std::errc::io_error), "test original shadow-cache synchronization failure");
}
int main(int argc, char** argv) {
    Require(argc == 2 || argc == 3, "expected pure C DSO");
    const auto path = std::filesystem::path(argv[1]);
    if (argc == 3) {
        const auto root = std::filesystem::temp_directory_path() /
            ("tye-shadow-sync-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        struct Cleanup {
            std::filesystem::path Root;
            ~Cleanup() {
                module_manager_test::SetShadowCacheMutexHook(nullptr);
                std::error_code ignored; std::filesystem::remove_all(Root, ignored);
            }
        } cleanup{root};
        const bool failure = std::string_view(argv[2]) == "facility";
        Require(failure || std::string_view(argv[2]) == "cache-normal", "unknown shadow mutex route");
        if (failure) module_manager_test::SetShadowCacheMutexHook(&FailShadowMutex);
        const auto shadow = root / "shadow";
        auto acquired = service::ModuleShadowCacheLease::TryAcquire(path, shadow, "actual-c-image");
        module_manager_test::SetShadowCacheMutexHook(nullptr);
        if (failure) {
            Require(ShadowMutexCalls == 1 && !acquired, "shadow facility probe missed the original mutex");
            std::cout << "shadow cache facility ignored=1 calls=" << ShadowMutexCalls << '\n';
            return 42;
        }
        Require(bool(acquired) && std::filesystem::is_regular_file(acquired->Path()), "normal immutable cache admission failed");
        const auto first = acquired->Path(); acquired.reset();
        auto next = service::ModuleShadowCacheLease::TryAcquire(path, shadow, "actual-c-image");
        Require(bool(next) && next->Path() != first, "one process reused an already issued cache image slot");
        Require(!service::ModuleShadowCacheLease::TryAcquire(root / "missing", shadow, "missing"), "ordinary missing input did not decline cache admission");
        const auto held = next->Path();
        const auto latestSource = root / path.filename();
        std::filesystem::copy_file(path, latestSource);
        {
            std::ofstream output(latestSource, std::ios::binary | std::ios::app);
            output.put('x');
            Require(bool(output), "could not write the newer source");
        }
        auto latest = service::ModuleShadowCacheLease::TryAcquire(latestSource, shadow, "actual-c-image");
        Require(bool(latest) && std::filesystem::exists(held) && !std::filesystem::exists(first),
            "new cache generation did not preserve its leased predecessor and remove its idle predecessor");
        next.reset();
        auto another = service::ModuleShadowCacheLease::TryAcquire(latestSource, shadow, "actual-c-image");
        Require(bool(another) && !std::filesystem::exists(held) &&
            std::filesystem::exists(latest->Path()), "released old cache slot was not reclaimed");
        std::error_code error;
        Require(latest->RemoveCachedImage(error) && !std::filesystem::exists(latest->Path()),
            "the retiring generation could not remove its owned cache image");
        std::cout << "shadow cache normal=1 distinct_process_slots=1 io_decline=1\n";
        return 0;
    }
    auto malformedText = path.native();
    malformedText.push_back(std::filesystem::path::value_type{});
    malformedText += std::filesystem::path(".different-image").native();
    const std::filesystem::path malformed(malformedText);
    bool rejected = true;
    const auto rejectAlias = [&](auto result, const char* code) {
        if (result || result.GetError().Code() != code) {
            std::cerr << "embedded NUL path selected a different native image: " << code << '\n';
            rejected = false;
        }
    };
    rejectAlias(NativeLibrary::Open(malformed), "library.open_failed");
    rejectAlias(service::SharedLibrary::Open(malformed), "hot_reload.library_open_failed");
    rejectAlias(resource_service::DynamicLibrary::Open(malformed), "resource.dynamic_library_open_failed");
    rejectAlias(bootstrap::DynamicLibrary::Open(malformed), "bootstrap.dynamic_library_open_failed");
    if (!rejected) return 1;
    FinalizerReentry(path);
    std::atomic<unsigned> unloaded{0};
    Errors<service::SharedLibrary>(argv[1], "hot_reload.library_open_failed", "hot_reload.symbol_not_found");
    Errors<resource_service::DynamicLibrary>(argv[1], "resource.dynamic_library_open_failed", "resource.dynamic_library_symbol_missing");
    Errors<bootstrap::DynamicLibrary>(argv[1], "bootstrap.dynamic_library_open_failed", "bootstrap.dynamic_library_symbol_missing");
    {
        auto result = NativeLibrary::Open(path); Require(result.IsSuccess(), "common load failed");
        auto library = std::move(result).Value(); ObserveUnload(library, unloaded);
        auto pin = library.CodeLifetime();
        Require(!library.Close() && library.IsOpen(), "physical close ignored live code pin");
        library.Release(); Require(unloaded == 0, "owner release unloaded borrowed code");
        pin.reset(); Require(unloaded == 1, "last code pin did not unload");
    }
    {
        auto result = NativeLibrary::Open(path); Require(result.IsSuccess(), "retry load failed");
        auto library = std::move(result).Value(); ObserveUnload(library, unloaded);
        std::weak_ptr<const void> oldCode = library.CodeLifetime();
        native_library_test::FailNextClose();
        Require(!library.Close() && library.IsOpen() && unloaded == 1, "failed native close discarded the handle");
        Require(!oldCode.expired(), "failed native close invalidated its original State");
        Require(library.FindSymbol("CreateTask").IsSuccess(), "failed close lost symbol resolution");
        Require(library.Close() && unloaded == 2, "native close retry failed");
        Require(oldCode.expired(), "successful retry retained its original State");
    }
    {
        auto module = service::SharedLibrary::Open(path);
        auto resource = resource_service::DynamicLibrary::Open(path);
        auto bootstrap = bootstrap::DynamicLibrary::Open(path);
        Require(module && resource && bootstrap, "three domain loading failed");
        ObserveUnload(module.Value(), unloaded);
        auto pin = bootstrap.Value().CodeLifetime();
        Require(module.Value().Close(), "module instance could not close its native reference");
        resource.Value().Close(); bootstrap.Value().Close();
        Require(unloaded == 2, "one domain unloaded another domain's active code");
        pin.reset(); Require(unloaded == 3, "three domains did not release their native references");
    }
    // Both intentionally resident cases use a fresh DSO with no callback probe,
    // so process teardown cannot call into an expired test context.
    const auto before = NativeLibrary::Residency();
    {
        auto library = NativeLibrary::Open(path); Require(library.IsSuccess(), "retention load failed");
        native_library_test::FailNextClose();
        library.Value().Release();
    }
    {
        auto library = NativeLibrary::Open(path); Require(library.IsSuccess(), "explicit retention load failed");
        library.Value().RetainUntilProcessExit();
    }
    const auto after = NativeLibrary::Residency();
    Require(after.CloseFailed == before.CloseFailed + 1 && after.Explicit == before.Explicit + 1,
            "resident library failure/retention diagnostics were discarded");
    struct Visitor { const std::filesystem::path* Expected; unsigned Found = 0; } visitor{&path};
    NativeLibrary::VisitResidency(+[](void* opaque, const std::filesystem::path& resident, NativeLibraryRetention) noexcept {
        auto& found = *static_cast<Visitor*>(opaque);
        if (resident == *found.Expected) ++found.Found;
    }, &visitor);
    Require(visitor.Found == 2, "resident paths were not retained for diagnosis");
    std::cout << "common native library lifetime passed\n";
}
