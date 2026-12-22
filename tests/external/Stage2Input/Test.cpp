#include <InputWindow/include/Support/tye/input_window/WindowInput.hpp>
#include <Input/base/InputWorld.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace {

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

bool Near(float left, float right) {
    return std::abs(left - right) < 0.00001f;
}

void TestMappingAndSequence() {
    tye::input::InputWorld input(1);
    tye::input::ActionFrame frame{};
    Check(input.Read(&frame) && frame.FrameSequence == 0 &&
              frame.SourceActive == 0, "Initial frame must be neutral");

    tye::window::InputSnapshot raw{};
    raw.Sequence = 4;
    raw.Keys = tye::window::KeyForward | tye::window::KeyRight |
               tye::window::KeyRun;
    raw.MouseDeltaX = 14;
    raw.MouseDeltaY = -8;
    raw.MouseTotalX = 14;
    raw.MouseTotalY = -8;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.SourceActive == 1 && frame.FrameSequence == 1 &&
              frame.SourceSequence == 4 && frame.Run == 1 &&
              Near(frame.MoveX, 0.70710678f) &&
              Near(frame.MoveY, 0.70710678f) &&
              frame.LookX == 0 && frame.LookY == 0,
          "First source frame did not map held keys or suppress stale look");

    raw.Sequence = 5;
    raw.Keys = tye::window::KeyBackward | tye::window::KeyLeft |
               tye::window::KeyEscape;
    raw.MouseDeltaX = 3;
    raw.MouseDeltaY = -2;
    raw.MouseTotalX = 17;
    raw.MouseTotalY = -10;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.FrameSequence == 2 && frame.SourceSequence == 5 &&
              Near(frame.MoveX, -0.70710678f) &&
              Near(frame.MoveY, -0.70710678f) &&
              frame.LookX == 3 && frame.LookY == -2 &&
              frame.Run == 0 && frame.Quit == 1,
          "New source frame did not map motion, look, or quit");

    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.FrameSequence == 3 && frame.SourceSequence == 5 &&
              frame.MoveX < 0 && frame.MoveY < 0 &&
              frame.LookX == 0 && frame.LookY == 0,
          "Unchanged source sequence replayed relative mouse motion");

    raw.Keys = tye::window::KeyForward | tye::window::KeyBackward |
               tye::window::KeyLeft | tye::window::KeyRight;
    raw.QuitRequested = 1;
    raw.MouseDeltaX = raw.MouseDeltaY = 0;
    ++raw.Sequence;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.MoveX == 0 && frame.MoveY == 0 && frame.Quit == 1,
          "Opposing keys or launcher quit did not map correctly");
}

void TestInactiveAndWorldIsolation() {
    tye::input::InputWorld first(1);
    tye::input::InputWorld second(2);
    tye::window::InputSnapshot raw{};
    raw.Sequence = 7;
    raw.Keys = tye::window::KeyForward;
    tye::input::ActionFrame a{};
    tye::input::ActionFrame b{};
    Check(tye::input_window::Capture(first,&raw) && first.Read(&a) && second.Read(&b) &&
              a.SourceActive == 1 && a.MoveY == 1 &&
              b.SourceActive == 0 && b.FrameSequence == 0,
          "A World published into another World's Input state");

    Check(tye::input_window::Capture(first,nullptr) && first.Read(&a) &&
              a.SourceActive == 0 && a.MoveY == 0 &&
              a.LookX == 0 && a.Quit == 0 && a.FrameSequence == 2,
          "Inactive route retained movement or quit");
    raw.MouseDeltaX = 20;
    raw.MouseTotalX = 20;
    Check(tye::input_window::Capture(first,&raw) && first.Read(&a) &&
              a.SourceActive == 1 && a.MoveY == 1 && a.LookX == 0,
          "Reactivated route replayed a stale mouse delta");
    raw.Sequence = 8;
    raw.MouseDeltaX = -4;
    raw.MouseTotalX = 16;
    Check(tye::input_window::Capture(first,&raw) && first.Read(&a) && a.LookX == -4,
          "Next live source frame lost mouse delta");
    Check(tye::input_window::Capture(second,&raw) && second.Read(&b) &&
              b.FrameSequence == 1 && b.SourceSequence == 8 &&
              b.LookX == 0 && a.FrameSequence == 4,
          "World-local sequence or first-frame suppression leaked");
}

void TestSkippedSnapshotsAndInvalidTotals() {
    tye::input::InputWorld input(1);
    tye::window::InputSnapshot raw{};
    raw.Sequence = 10;
    raw.MouseTotalX = 100;
    raw.MouseTotalY = -50;
    tye::input::ActionFrame frame{};
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 0 && frame.LookY == 0,
          "First cumulative source did not establish a neutral baseline");

    raw.Sequence = 13;
    raw.MouseDeltaX = 2;
    raw.MouseDeltaY = -1;
    raw.MouseTotalX = 112;
    raw.MouseTotalY = -55;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 12 && frame.LookY == -5,
          "Skipped Pump snapshots lost cumulative motion");
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 0 && frame.LookY == 0,
          "Repeated source snapshot replayed cumulative motion");
    raw.MouseTotalX = 113;
    Check(!tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.FrameSequence == 3,
          "A changed total with unchanged source sequence was accepted");

    Check(tye::input_window::Capture(input,nullptr) && input.Read(&frame) &&
              frame.SourceActive == 0,
          "Inactive route did not publish a neutral frame");
    raw.Sequence = 15;
    raw.MouseTotalX = 120;
    raw.MouseTotalY = -56;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 0 && frame.LookY == 0,
          "Reactivated route replayed motion from inactive Pumps");
    raw.Sequence = 17;
    raw.MouseTotalX = 124;
    raw.MouseTotalY = -59;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 4 && frame.LookY == -3,
          "Live motion after reactivation was lost");

    const auto publishedSequence = frame.FrameSequence;
    raw.Sequence = 18;
    raw.MouseTotalX = std::numeric_limits<double>::infinity();
    Check(!tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.FrameSequence == publishedSequence,
          "Nonfinite cumulative motion changed the published frame");
    raw.MouseTotalX = 124 +
        2.0 * std::numeric_limits<float>::max();
    Check(!tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.FrameSequence == publishedSequence,
          "Unrepresentable cumulative delta changed the published frame");
    raw.MouseTotalX = 125;
    Check(tye::input_window::Capture(input,&raw) && input.Read(&frame) &&
              frame.LookX == 1 && frame.LookY == 0,
          "Rejected cumulative motion advanced the cursor");
}

void TestRejectedOutputIsUnchanged() {
    tye::input::InputWorld input(1);
    tye::input::ActionFrame frame{};
    frame.StructSize = sizeof(frame) - 1;
    frame.MoveY = 42;
    Check(!input.Read(&frame) && frame.MoveY == 42,
          "Undersized caller output was modified");
    tye::window::InputSnapshot raw{};
    raw.StructSize = sizeof(raw) - 1;
    Check(!tye::input_window::Capture(input,&raw), "Undersized launcher snapshot was accepted");
    frame.StructSize = sizeof(frame);
    Check(input.Read(&frame) && frame.FrameSequence == 0,
          "Failed capture changed the published frame");
    tye::input::InputWorld invalid(0);
    Check(!tye::input_window::Capture(invalid,nullptr) && !invalid.Read(&frame),
          "Invalid World generation was accepted");
}

void TestNeutralSourceWithoutWindow() {
    tye::input::InputWorld input(9);
    tye::input::SourceFrame source{};source.MoveX=.25f;source.MoveY=-.5f;
    source.Run=1;source.Sequence=1;source.LookTotalX=50;
    tye::input::ActionFrame frame{};
    Check(input.Capture(&source) && input.Read(&frame) && frame.MoveX==.25f &&
        frame.MoveY==-.5f && frame.Run==1 && frame.LookX==0,"Neutral source baseline failed");
    source.Sequence=2;source.LookTotalX=53;
    Check(input.Capture(&source) && input.Read(&frame) && frame.LookX==3,"Neutral source delta failed");
    source.MoveX=2;
    Check(!input.Capture(&source) && input.Read(&frame) && frame.FrameSequence==2,
        "Invalid neutral source changed the published frame");
}

}  // namespace

int main() {
    TestNeutralSourceWithoutWindow();
    TestMappingAndSequence();
    TestInactiveAndWorldIsolation();
    TestSkippedSnapshotsAndInvalidTotals();
    TestRejectedOutputIsUnchanged();
    std::puts("input_action_frame=ok world_isolation=ok sequence=ok");
}
