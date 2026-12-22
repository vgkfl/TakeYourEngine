#ifndef TYE_CORE_RESOURCE_VIEW_VALIDATION_HPP
#define TYE_CORE_RESOURCE_VIEW_VALIDATION_HPP
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <ResourceManager/include/Interface/tye/resource/ResourceViewCApi.h>

namespace tye::detail {
inline bool SameViewKey(const TyeResourceViewKeyV1& a, const TyeResourceViewKeyV1& b) noexcept {
    return a.ViewId == b.ViewId && a.LayoutHash == b.LayoutHash && a.Version == b.Version && !a.Reserved && !b.Reserved;
}
inline bool ValidViewKey(const TyeResourceViewKeyV1& key) noexcept {
    return key.ViewId && key.LayoutHash && key.Version && !key.Reserved;
}
inline bool SameViewLayout(const TyeResourceViewArrayLayoutV1& a, const TyeResourceViewArrayLayoutV1& b) noexcept {
    return a.ArrayId == b.ArrayId && a.ElementFormat == b.ElementFormat &&
        a.ElementBytes == b.ElementBytes && a.Alignment == b.Alignment;
}
inline bool ValidViewContracts(std::span<const TyeResourceViewContractV1> views) noexcept {
    if (views.size() > TYE_ABI_RESOURCE_VIEW_MAX_CONTRACTS) return false;
    for (std::size_t i = 0; i < views.size(); ++i) {
        const auto& view = views[i];
        if (view.StructSize < sizeof(view) || !ValidViewKey(view.Key) || !view.Export || !view.ReleaseGuard ||
            !view.ArrayCount || view.ArrayCount > TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS ||
            std::any_of(std::begin(view.Reserved), std::end(view.Reserved), [](auto v) { return v != 0; })) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (views[j].Key.ViewId == view.Key.ViewId && views[j].Key.Version == view.Key.Version) return false;
        for (std::uint32_t j = 0; j < view.ArrayCount; ++j) {
            const auto& field = view.Arrays[j];
            if (!field.ArrayId || !field.ElementFormat || !field.ElementBytes || !field.Alignment ||
                (field.Alignment & (field.Alignment - 1)) || field.ElementBytes % field.Alignment) return false;
            for (std::uint32_t k = 0; k < j; ++k) if (view.Arrays[k].ArrayId == field.ArrayId) return false;
        }
    }
    return true;
}
inline bool ValidViewExport(const TyeResourceViewContractV1& contract, const TyeResourceViewExportV1& value) noexcept {
    if (value.StructSize < sizeof(value) || !value.Guard || value.ArrayCount != contract.ArrayCount ||
        value.ArrayCount > TYE_ABI_RESOURCE_VIEW_MAX_ARRAYS ||
        std::any_of(std::begin(value.Reserved), std::end(value.Reserved), [](auto v) { return v != 0; })) return false;
    for (std::uint32_t i = 0; i < value.ArrayCount; ++i) {
        const auto& array = value.Arrays[i];
        if (!SameViewLayout(array.Layout, contract.Arrays[i]) || array.StrideBytes < array.Layout.ElementBytes ||
            array.StrideBytes % array.Layout.Alignment) return false;
        if (!array.Count) {
            if (array.Data || array.ExtentBytes) return false;
            continue;
        }
        const auto address = reinterpret_cast<std::uintptr_t>(array.Data);
        const auto maximum = std::numeric_limits<std::uintptr_t>::max();
        if (!address || address % array.Layout.Alignment || array.ExtentBytes > maximum - address ||
            array.ExtentBytes > static_cast<std::uint64_t>(std::numeric_limits<std::ptrdiff_t>::max()) ||
            array.Count - 1 > (std::numeric_limits<std::uint64_t>::max() - array.Layout.ElementBytes) / array.StrideBytes ||
            (array.Count - 1) * array.StrideBytes + array.Layout.ElementBytes > array.ExtentBytes) return false;
    }
    return true;
}
} // namespace tye::detail
#endif
