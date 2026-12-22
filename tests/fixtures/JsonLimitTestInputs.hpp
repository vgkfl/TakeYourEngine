#ifndef TYE_TEST_JSON_LIMIT_INPUTS_HPP
#define TYE_TEST_JSON_LIMIT_INPUTS_HPP
#include <string>
#include <string_view>
#include <ModuleSdk/include/Support/tye/common/JsonInput.hpp>
inline std::string JsonLimitInput(std::string_view kind) {
    const tye::JsonInputLimits limits;
    if (kind == "depth") return std::string(10000, '[') + "0" + std::string(10000, ']');
    if (kind == "bytes") return std::string(limits.Bytes + 1, ' ');
    if (kind == "string_bytes") return "\"" + std::string(limits.StringBytes + 1, 'a') + "\"";
    if (kind == "container_entries") {
        std::string value = "[0";
        for (std::size_t i = 0; i < limits.ContainerEntries; ++i) value += ",0";
        return value + "]";
    }
    std::string block = "[0";
    for (int i = 1; i < 60000; ++i) block += ",0";
    block += "]";
    return "[" + block + "," + block + "," + block + "," + block + "," + block + "]";
}
#endif
