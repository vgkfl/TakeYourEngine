#ifndef TYE_INPUT_CONTROL_API_HPP
#define TYE_INPUT_CONTROL_API_HPP

#include <cstdint>

#include <ModuleSdk/include/Support/tye/common/TypeId.hpp>

namespace tye::input {

// Platform-neutral source value. Cumulative look cursors preserve skipped
// samples. A null source deactivates input and resets the cursor baseline.
struct SourceFrame final {
    std::uint32_t StructSize=sizeof(SourceFrame);
    std::uint32_t Run=0,Quit=0;
    float MoveX=0,MoveY=0;
    std::uint64_t Sequence=0;
    double LookTotalX=0,LookTotalY=0;
};
struct ActionFrame final {
    std::uint32_t StructSize = sizeof(ActionFrame);
    std::uint32_t SourceActive = 0;
    float MoveX = 0;
    float MoveY = 0;
    float LookX = 0;
    float LookY = 0;
    std::uint32_t Run = 0;
    std::uint32_t Quit = 0;
    std::uint64_t FrameSequence = 0;
    std::uint64_t SourceSequence = 0;
};

struct InputControlApi final {
    static constexpr TypeId TyeControlType =
        MakeTypeId("tye.input.action_frame.read_control");
    static constexpr std::uint32_t TyeInterfaceVersion = 1;
    static constexpr std::uint64_t TyeContractHash = 0xe2ec2b675cc70814ull;

    // A complete value copy from the latest published ActionFrame.
    std::uint32_t (*ReadAction)(void*, ActionFrame*) noexcept = nullptr;
};

struct InputCaptureApi final {
    static constexpr TypeId TyeControlType=MakeTypeId("tye.input.capture.control");
    static constexpr std::uint32_t TyeInterfaceVersion=2;
    static constexpr std::uint64_t TyeContractHash=0x9cd1677dd7391e28ull;
    std::uint32_t (*Capture)(void*,const SourceFrame*) noexcept=nullptr;
};

}  // namespace tye::input

#endif
