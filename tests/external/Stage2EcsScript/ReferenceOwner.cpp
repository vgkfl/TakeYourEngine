#include <ScriptReferences.generated.hpp>
#if defined(_WIN32)
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

extern "C" TEST_EXPORT std::uint32_t Stage2ReferenceOwnerType(
        std::uint32_t index, TyeEcsScriptTypeV1* out, std::uint32_t size) {
    if (!out || size < sizeof(*out)) return 0;
    return tye::generated_script_data::Catalog.Read(index, out);
}
