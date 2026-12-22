#pragma once
#include <atomic>
#include <cstdint>
struct TrsLayoutProbe final { std::atomic<std::uint64_t> Descriptions{0}; };
