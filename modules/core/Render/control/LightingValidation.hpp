#pragma once
#include <Render/include/Support/tye/render/LightingValidation.hpp>
#include <algorithm>
#include <cmath>

namespace tye::render {
inline bool InvertClip(const float* input, float* output) noexcept {
    double rows[4][8]{};
    for (unsigned r = 0; r < 4; ++r) {
        for (unsigned c = 0; c < 4; ++c) rows[r][c] = input[c * 4 + r];
        rows[r][r + 4] = 1;
    }
    for (unsigned c = 0; c < 4; ++c) {
        unsigned pivot = c;
        for (unsigned r = c + 1; r < 4; ++r)
            if (std::abs(rows[r][c]) > std::abs(rows[pivot][c])) pivot = r;
        if (std::abs(rows[pivot][c]) < 1e-15) return false;
        for (unsigned k = 0; k < 8; ++k) std::swap(rows[pivot][k], rows[c][k]);
        const auto d = rows[c][c];
        for (auto& value : rows[c]) value /= d;
        for (unsigned r = 0; r < 4; ++r) if (r != c) {
            const auto f = rows[r][c];
            for (unsigned k = 0; k < 8; ++k) rows[r][k] -= f * rows[c][k];
        }
    }
    for (unsigned r = 0; r < 4; ++r) for (unsigned c = 0; c < 4; ++c) {
        output[c * 4 + r] = static_cast<float>(rows[r][c + 4]);
        if (!std::isfinite(output[c * 4 + r])) return false;
    }
    return true;
}
} // namespace tye::render
