#include <ModuleSdk/include/Support/tye/common/Result.hpp>
#include <Scheduler/include/Interface/tye/system/CommandResult.hpp>
#include <Scheduler/include/Interface/tye/system/SystemHost.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

namespace {
bool RejectAllocation = false;
std::size_t Allocations = 0;
void Check(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "%s\n", message); std::abort(); }
}
struct CError { char Code[64]; char Message[384]; };
struct ThrowingValue {
    ThrowingValue() = default;
    ThrowingValue(ThrowingValue&&) noexcept(false) {}
};
static_assert(std::is_nothrow_copy_constructible_v<tye::Error>);
static_assert(std::is_nothrow_move_constructible_v<tye::Error>);
static_assert(!std::is_assignable_v<decltype(std::declval<tye::Error>().Code()), std::string_view>);
static_assert(noexcept(tye::Result<int>::Failure("a", "b")));
static_assert(noexcept(tye::Result<int>::Success(1)));
static_assert(!noexcept(tye::Result<ThrowingValue>::Success(ThrowingValue{})));
}

void* operator new(std::size_t size) {
    ++Allocations;
    if (RejectAllocation) throw std::bad_alloc{};
    if (void* value = std::malloc(size ? size : 1)) return value;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--fatal-oom") == 0) {
        tye::detail::HostFatalAllocationBoundary([] { throw std::bad_alloc{}; });
        return 1;
    }
    const std::string code(tye::Error::CodeCapacity, 'C');
    const std::string message(tye::Error::MessageCapacity, 'M');
    const std::string longCode = code + 'C';
    const std::string longMessage = message + 'M';
    std::array<char, 64> foreignCode;
    std::array<char, 384> foreignMessage;
    foreignCode.fill('F'); foreignMessage.fill('G');
    tye::HostBuildContext firstScope, secondScope;
    std::array<tye::HostCheckPointDeclaration, 2> declarations{{
        {tye::CheckPoint::Named("test.fixed.z"), {}, {}},
        {tye::CheckPoint::Named("test.fixed.a"), {}, {}}}};
    Check(firstScope.PushCheckPointScope(9, declarations).IsSuccess(), "Checkpoint scope failed");
    std::swap(declarations[0], declarations[1]);
    Check(secondScope.PushCheckPointScope(9, declarations).IsSuccess(), "Reordered checkpoint scope failed");
    const auto fingerprint = firstScope.VisibleCheckPointFingerprint();
    const auto before = Allocations;
    RejectAllocation = true;
    Check(firstScope.VisibleCheckPointFingerprint() == fingerprint &&
          secondScope.VisibleCheckPointFingerprint() == fingerprint,
          "Canonical checkpoint fingerprint allocated or changed with declaration order");
    tye::Error full(code, message);
    Check(full.Code() == code && full.Message() == message && !full.MessageTruncated(), "Exact capacity changed");
    Check(full.Code().data()[full.Code().size()] == '\0' && full.Message().data()[full.Message().size()] == '\0', "Missing terminator");
    tye::Error clipped("test.truncated", longMessage);
    Check(clipped.Message().size() == 512 && clipped.MessageTruncated(), "Long message not marked");
    const auto forwarded = tye::Result<int>::Failure(clipped);
    const auto copied = tye::Result<void>::Failure(forwarded.GetError());
    Check(copied.GetError().MessageTruncated(), "Forwarding lost truncation");
    const tye::Error invalidCode(longCode, message);
    Check(invalidCode.Code() == "error.code_capacity_exceeded", "Long code silently truncated");
    char rawCode[64]; char rawMessage[384];
    std::memcpy(rawCode, foreignCode.data(), sizeof(rawCode));
    std::memcpy(rawMessage, foreignMessage.data(), sizeof(rawMessage));
    const auto owned = tye::Error::FromBuffers(rawCode, rawMessage);
    std::memset(rawCode, 0, sizeof(rawCode)); std::memset(rawMessage, 0, sizeof(rawMessage));
    Check(owned.Code().size() == 64 && owned.Message().size() == 384 && owned.Code()[0] == 'F', "Foreign error is not owned or bounded");
    CError converted{};
    owned.WriteToBuffers(converted.Code, converted.Message);
    Check(converted.Code[63] == '\0' && converted.Message[383] == '\0', "C buffer overflow");
    auto command = tye::CommandResult::Fatal("test.fatal", "No allocation");
    command.Diagnostic.AppendMessage(" during cleanup");
    Check(command.Message() == "No allocation during cleanup", "Command diagnostic lost");
    Check(Allocations == before, "Error construction, forwarding or conversion allocated");

    bool rolledBack = false;
    struct Rollback { bool& Done; ~Rollback() { Done = true; } };
    const auto returned = tye::detail::InvokeCAbi(&converted, "test.exception", "Exception", [&]() -> std::uint32_t {
        Rollback rollback{rolledBack};
        throw std::bad_alloc{};
    });
    Check(returned == 0 && rolledBack && std::strcmp(converted.Code, "host.out_of_memory") == 0, "OOM escaped or skipped rollback");
    const auto exceptional = tye::detail::InvokeCAbi(&converted, "test.exception", "Exception", []() -> std::uint32_t { throw 7; });
    Check(exceptional == 0 && std::strcmp(converted.Code, "test.exception") == 0, "Other exception escaped");
    RejectAllocation = false;
    std::puts("Fixed errors, forwarding, C conversion and recovery boundaries passed.");
}
