#include <string>
namespace TyeBoundaryLintFixture {
void Fallible();
void Safe() noexcept;
void Direct() noexcept { Fallible(); }
void Guarded() noexcept { try { Fallible(); } catch (...) { Safe(); } }
void ExplicitlyFallible() noexcept(false) { Fallible(); }
void CatchAllocation() noexcept { try { Fallible(); } catch (...) { auto* p = new int(3); delete p; } }
void NestedLambda() {
    auto callback = []() noexcept { Fallible(); };
    callback();
}
struct Converts { Converts(int) { Fallible(); } };
void Consume(Converts) noexcept;
void ImplicitConversion() noexcept { Consume(1); }
void Indirect(void (*callback)()) noexcept { callback(); }
void StringFailure() noexcept { std::string value(80, 'x'); }
}
