#pragma once

#include <cstdint>

struct BenchmarkPosition { std::uint64_t X; };
struct BenchmarkVelocity { std::uint32_t Delta; };
struct BenchmarkConsumer {
    std::uint32_t Write;
    std::uint32_t Reserved;
    std::uint64_t Checksum;
};

using BenchmarkMultiCallback = void (*)(
    void*, const std::uint32_t*, void* const*, void* const*, std::uint32_t);
using BenchmarkPageCallback = void (*)(void*, const void*, void*, std::uint32_t);
