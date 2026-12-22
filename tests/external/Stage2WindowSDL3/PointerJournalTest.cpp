#include <WindowSDL3/base/PointerEventJournal.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>

namespace {

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::fprintf(stderr, "check failed: %s at line %d\n", #expression, __LINE__); \
        std::abort(); \
    } \
} while (false)

void Run() {
    using namespace tye::window;
    PointerEventJournal journal;
    std::array<PointerEvent, MaxPointerEvents> events{};
    PointerBatchInfo info{};
    CHECK(journal.Read(0, nullptr, 0, &info, 800, 600) ==
          PointerReadResult::Ok);
    CHECK(info.LatestSequence == 0 && info.EventCount == 0 &&
          info.ViewportWidth == 800 && info.ViewportHeight == 600);

    journal.Push(PointerEventKind::Move, 0, 11, 12);
    const auto first = info.LatestSequence + 1;
    journal.Push(PointerEventKind::Down, 1, 20, 21);
    CHECK(journal.Read(0, events.data(), events.size(), &info, 800, 600) ==
          PointerReadResult::Ok);
    CHECK(info.EventCount == 2 && info.LatestSequence == 2 &&
          events[0].Sequence == first &&
          events[0].Kind == PointerEventKind::Move &&
          events[1].Kind == PointerEventKind::Down &&
          events[1].X == 20 && events[1].Y == 21);
    PointerEvent independent{};
    CHECK(journal.Read(first, &independent, 1, &info, 800, 600) ==
          PointerReadResult::Ok);
    CHECK(independent.Sequence == 2 && info.EventCount == 1);
    independent.Sequence = 99;
    CHECK(journal.Read(0, &independent, 1, &info, 800, 600) ==
          PointerReadResult::Full);
    CHECK(independent.Sequence == 99 && info.EventCount == 2);
    CHECK(journal.Read(2, nullptr, 0, &info, 800, 600) ==
          PointerReadResult::Ok && info.EventCount == 0);

    journal.ResetRoute();
    CHECK(journal.Read(first, events.data(), events.size(), &info, 800, 600) ==
          PointerReadResult::Overrun);
    CHECK(journal.Read(0, nullptr, 0, &info, 800, 600) ==
          PointerReadResult::Ok && info.EventCount == 0);
    journal.Push(PointerEventKind::Up, 1, 30, 31);
    CHECK(journal.Read(0, events.data(), events.size(), &info, 800, 600) ==
          PointerReadResult::Ok && info.EventCount == 1 &&
          events[0].Sequence == 3 && events[0].Kind == PointerEventKind::Up);

    for (std::uint32_t i = 0; i < MaxPointerEvents; ++i)
        journal.Push(PointerEventKind::Move, 0, static_cast<float>(i), 0);
    independent.Sequence = 100;
    CHECK(journal.Read(0, &independent, 1, &info, 800, 600) ==
          PointerReadResult::Overrun);
    CHECK(independent.Sequence == 100 && info.EventCount == MaxPointerEvents);
    const auto resume = info.LatestSequence;
    CHECK(journal.Read(resume, nullptr, 0, &info, 800, 600) ==
          PointerReadResult::Ok && info.EventCount == 0);
    journal.Push(PointerEventKind::Down, 1, 40, 41);
    CHECK(journal.Read(resume, &independent, 1, &info, 800, 600) ==
          PointerReadResult::Ok && info.EventCount == 1 &&
          independent.X == 40 && independent.Y == 41);
}

}  // namespace

int main() { Run(); }
