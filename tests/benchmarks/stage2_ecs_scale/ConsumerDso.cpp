#include "ConsumerAbi.hpp"

extern "C" void BenchmarkConsumeMulti(
    void* context, const std::uint32_t* entities, void* const* positions,
    void* const* velocities, std::uint32_t count) {
    auto& consumer = *static_cast<BenchmarkConsumer*>(context);
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& position = *static_cast<BenchmarkPosition*>(positions[index]);
        const auto& velocity = *static_cast<const BenchmarkVelocity*>(velocities[index]);
        if (consumer.Write) position.X += velocity.Delta;
        consumer.Checksum += position.X + velocity.Delta;
    }
    (void)entities;
}

extern "C" void BenchmarkConsumePage(
    void* context, const void* entities, void* components, std::uint32_t count) {
    auto& consumer = *static_cast<BenchmarkConsumer*>(context);
    auto* positions = static_cast<BenchmarkPosition*>(components);
    for (std::uint32_t index = 0; index < count; ++index) {
        if (consumer.Write) ++positions[index].X;
        consumer.Checksum += positions[index].X;
    }
    (void)entities;
}
