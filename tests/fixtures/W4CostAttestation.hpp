#ifndef TYE_TESTS_W4_COST_ATTESTATION_HPP
#define TYE_TESTS_W4_COST_ATTESTATION_HPP

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace w4cost {

struct Attestation {
    std::string Head;
    std::string CardSha256;
};

inline std::optional<Attestation> FromEnvironment(std::string_view revision, bool dirty) {
    const char* value = std::getenv("TYE_W4_COST_ATTESTATION");
    if (!value) return std::nullopt;
    const std::string_view raw(value);
    if (raw.size() != 148 || raw[40] != ':' || raw[81] != ':' || raw[146] != ':' ||
        raw.substr(0, 40) != revision || raw[147] != (dirty ? '1' : '0')) return std::nullopt;
    const auto lowercaseHex = [](std::string_view part) {
        return part.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    };
    if (!lowercaseHex(raw.substr(0, 40)) || !lowercaseHex(raw.substr(41, 40)) ||
        !lowercaseHex(raw.substr(82, 64))) return std::nullopt;
    return Attestation{std::string(raw.substr(41, 40)), std::string(raw.substr(82, 64))};
}

}  // namespace w4cost

#endif  // TYE_TESTS_W4_COST_ATTESTATION_HPP
