#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>

#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>

namespace {
thread_local bool LimitAllocations = false;
thread_local std::size_t LargestAllocation = 0;
thread_local std::size_t LargeRequests = 0;
thread_local std::size_t AllowedLargeRequests = 0;
constexpr std::size_t AllocationLimit = 1024 * 1024;

void WriteBytes(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!output) throw std::runtime_error("Could not write package boundary fixture.");
}

struct PackageFixture final {
    tye::service::ResourcePackage Package;
    std::vector<std::byte> Bytes;
    std::vector<std::size_t> OffsetFields;
    std::size_t DataBegin = 0;
};

PackageFixture MakePackageFixture(const std::filesystem::path& path, std::initializer_list<std::size_t> sizes) {
    PackageFixture fixture;
    fixture.Package.TargetAbiFingerprint = tye::service::CurrentResourceTargetAbiFingerprint();
    std::size_t payloadBytes = 0;
    for (const auto size : sizes) {
        auto& entry = fixture.Package.Entries.emplace_back();
        entry.Name = "entry-" + std::to_string(fixture.Package.Entries.size());
        entry.Payload.resize(size, std::byte{0x41});
        entry.Checksum = tye::service::Sha256(entry.Payload);
        payloadBytes += size;
    }
    if (!tye::service::WriteResourcePackageAtomically(path, fixture.Package)) throw std::runtime_error("fixture writer failed");
    auto encoded = tye::service::ReadBinaryFile(path);
    if (!encoded) throw std::runtime_error("fixture input failed");
    fixture.Bytes = std::move(encoded).Value();
    fixture.DataBegin = fixture.Bytes.size() - payloadBytes;
    fixture.OffsetFields.resize(fixture.Package.Entries.size());
    auto rowEnd = fixture.DataBegin;
    const auto header = tye::service::ResourcePackageSerializedSize({}).Value();
    for (std::size_t i = fixture.Package.Entries.size(); i-- != 0;) {
        const auto& entry = fixture.Package.Entries[i];
        fixture.OffsetFields[i] = rowEnd - 2 * sizeof(std::uint64_t) - tye::service::ResourceDigest{}.size();
        const auto row = tye::service::AppendResourcePackageSerializedSize(header, 0,
            {entry.Name.size(), entry.CatalogId.size(), entry.CatalogBuildId.size(), 0});
        if (!row) throw std::runtime_error("fixture table sizing failed");
        rowEnd -= static_cast<std::size_t>(row.Value() - header);
    }
    return fixture;
}

void SetOffset(std::vector<std::byte>& bytes, std::size_t field, std::uint64_t offset) {
    for (std::size_t i = 0; i < sizeof(offset); ++i)
        bytes.at(field + i) = static_cast<std::byte>((offset >> (8 * i)) & 0xffu);
}

bool RejectLayout(const std::filesystem::path& path, const std::vector<std::byte>& bytes, std::string_view code) {
    WriteBytes(path, bytes);
    bool rejected = false;
    LargeRequests = LargestAllocation = 0;
    AllowedLargeRequests = bytes.size() >= AllocationLimit ? 1 : 0;
    LimitAllocations = true;
    try {
        const auto read = tye::service::ReadResourcePackage(path);
        rejected = !read && read.GetError().Code() == code;
    } catch (...) {}
    LimitAllocations = false;
    std::cout << "layout_error=" << code << " rejected=" << rejected << " large_allocations=" << LargeRequests << '\n';
    return rejected && LargeRequests == AllowedLargeRequests;
}

bool TestLayoutPolicy(const std::filesystem::path& path) {
    bool passed = true;
    auto regular = MakePackageFixture(path, {8, 0, 8});
    auto valid = tye::service::ReadResourcePackage(path);
    passed = valid && valid.Value() == regular.Package && passed; // Adjacent writer output.
    auto reordered = regular.Bytes;
    reordered.resize(regular.DataBegin + 64, std::byte{0xcc});
    std::copy(regular.Package.Entries[0].Payload.begin(), regular.Package.Entries[0].Payload.end(),
        reordered.begin() + regular.DataBegin + 32);
    std::copy(regular.Package.Entries[2].Payload.begin(), regular.Package.Entries[2].Payload.end(),
        reordered.begin() + regular.DataBegin + 8);
    SetOffset(reordered, regular.OffsetFields[0], regular.DataBegin + 32);
    SetOffset(reordered, regular.OffsetFields[2], regular.DataBegin + 8);
    for (const auto emptyOffset : {regular.DataBegin, regular.DataBegin + 35, reordered.size()}) {
        SetOffset(reordered, regular.OffsetFields[1], emptyOffset);
        WriteBytes(path, reordered);
        valid = tye::service::ReadResourcePackage(path);
        passed = valid && valid.Value() == regular.Package && passed;
    }
    for (const auto entry : {std::size_t{0}, std::size_t{1}}) {
        auto invalid = regular.Bytes;
        SetOffset(invalid, regular.OffsetFields[entry], regular.DataBegin - 1);
        passed = RejectLayout(path, invalid, "resource.cache_payload_before_data") && passed;
    }
    auto outsideEmpty = regular.Bytes;
    SetOffset(outsideEmpty, regular.OffsetFields[1], outsideEmpty.size() + 1);
    passed = RejectLayout(path, outsideEmpty, "resource.cache_payload_bounds_invalid") && passed;

    auto partial = MakePackageFixture(path, {16, 8});
    for (const auto offset : {partial.DataBegin, partial.DataBegin + 4, partial.DataBegin + 12}) {
        auto invalid = partial.Bytes;
        SetOffset(invalid, partial.OffsetFields[1], offset);
        passed = RejectLayout(path, invalid, "resource.cache_payload_overlap") && passed;
    }
    // The original KSTD-001 amplification case, now large enough to detect
    // any payload copy before the entire shared-region rejection is complete.
    auto shared = MakePackageFixture(path, {2 * AllocationLimit, 2 * AllocationLimit});
    SetOffset(shared.Bytes, shared.OffsetFields[1], shared.DataBegin);
    shared.Bytes.resize(shared.DataBegin + 2 * AllocationLimit);
    passed = RejectLayout(path, shared.Bytes, "resource.cache_payload_overlap") && passed;
    return passed;
}

bool TestChecksumsBeforeCopies(const std::filesystem::path& path) {
    auto fixture = MakePackageFixture(path, {2 * AllocationLimit, 0, 1});
    bool passed = true;
    for (const unsigned corrupted : {0u, 1u, 2u}) {
        auto bytes = fixture.Bytes;
        if (corrupted == 0) bytes[fixture.DataBegin] ^= std::byte{1};
        else if (corrupted == 1) bytes[fixture.OffsetFields[1] + 2 * sizeof(std::uint64_t)] ^= std::byte{1};
        else bytes.back() ^= std::byte{1};
        // Only the full input buffer may allocate >=1 MiB. Even a corrupt
        // empty/last entry must be rejected before copying the large first one.
        passed = RejectLayout(path, bytes, "resource.cache_payload_checksum_failed") && passed;
    }
    WriteBytes(path, fixture.Bytes);
    const auto valid = tye::service::ReadResourcePackage(path);
    return valid && valid.Value() == fixture.Package && passed;
}

bool TestLatePayloadBounds(const std::filesystem::path& path) {
    tye::service::ResourcePackage package;
    package.TargetAbiFingerprint = tye::service::CurrentResourceTargetAbiFingerprint();
    package.Entries.resize(2);
    package.Entries[0].Name = "large-first";
    package.Entries[0].Payload.resize(2 * AllocationLimit, std::byte{0x4a});
    package.Entries[1].Name = "small-last";
    package.Entries[1].Payload = {std::byte{0x2a}};
    for (auto& entry : package.Entries) entry.Checksum = tye::service::Sha256(entry.Payload);
    if (!tye::service::WriteResourcePackageAtomically(path, package)) return false;
    const auto original = tye::service::ReadBinaryFile(path);
    if (!original) return false;
    auto bytes = original.Value();
    const auto tableEnd = bytes.size() - package.Entries[0].Payload.size() - package.Entries[1].Payload.size();
    // The final table row ends in uint64 offset, uint64 size, SHA256.
    const auto lastOffset = tableEnd - 2 * sizeof(std::uint64_t) - tye::service::ResourceDigest{}.size();
    for (const bool overflowingSize : {false, true}) {
        bytes = original.Value();
        const auto field = lastOffset + (overflowingSize ? sizeof(std::uint64_t) : 0);
        const auto invalid = overflowingSize ? std::numeric_limits<std::uint64_t>::max() :
            static_cast<std::uint64_t>(bytes.size()) + 1;
        for (std::size_t i = 0; i < sizeof(invalid); ++i)
            bytes[field + i] = static_cast<std::byte>((invalid >> (8 * i)) & 0xffu);
        WriteBytes(path, bytes);
        bool rejected = false;
        LargeRequests = LargestAllocation = 0;
        AllowedLargeRequests = 1;  // Admit only the original file input buffer.
        LimitAllocations = true;
        try {
            const auto read = tye::service::ReadResourcePackage(path);
            rejected = !read && read.GetError().Code() == "resource.cache_payload_bounds_invalid";
        } catch (...) {}
        LimitAllocations = false;
        std::cout << "late_payload_field=" << (overflowingSize ? "size" : "offset")
            << " rejected=" << rejected << " large_allocations=" << LargeRequests << '\n';
        if (!rejected || LargeRequests != 1) return false;
    }
    WriteBytes(path, original.Value());
    const auto valid = tye::service::ReadResourcePackage(path);
    return valid && valid.Value() == package;
}

bool TestWriterFailureRecovery(const std::filesystem::path& root) {
    auto fixture = MakePackageFixture(root / "writer.tyeasset", {8});
    const auto path = root / "writer.tyeasset";
    auto temporary = path;
    temporary += ".tmp";
    const std::vector<std::byte> sentinel{std::byte{0x71}};
    std::filesystem::create_directory(temporary);
    WriteBytes(temporary / "retained", sentinel);
    const auto writeFailure = tye::service::WriteResourcePackageAtomically(path, fixture.Package);
    const auto preserved = tye::service::ReadBinaryFile(path);
    bool passed = !writeFailure && writeFailure.GetError().Code() == "resource.cache_write_failed" &&
        preserved && preserved.Value() == fixture.Bytes &&
        std::filesystem::is_regular_file(temporary / "retained");
    std::filesystem::remove_all(temporary);

    const auto blockedParent = root / "blocked-parent";
    WriteBytes(blockedParent, sentinel);
    const auto directoryFailure = tye::service::WriteResourcePackageAtomically(
        blockedParent / "out.tyeasset", fixture.Package);
    const auto parent = tye::service::ReadBinaryFile(blockedParent);
    passed = !directoryFailure && directoryFailure.GetError().Code() == "resource.cache_directory_failed" &&
        parent && parent.Value() == sentinel && passed;

    const auto blockedDestination = root / "blocked-destination";
    std::filesystem::create_directory(blockedDestination);
    WriteBytes(blockedDestination / "retained", sentinel);
    const auto replaceFailure = tye::service::WriteResourcePackageAtomically(blockedDestination, fixture.Package);
    auto replaceTemporary = blockedDestination;
    replaceTemporary += ".tmp";
    passed = !replaceFailure && replaceFailure.GetError().Code() == "resource.cache_replace_failed" &&
        !std::filesystem::exists(replaceTemporary) &&
        std::filesystem::is_regular_file(blockedDestination / "retained") && passed;
    std::filesystem::remove_all(blockedDestination);
    const auto retried = tye::service::WriteResourcePackageAtomically(blockedDestination, fixture.Package);
    const auto recovered = tye::service::ReadResourcePackage(blockedDestination);
    passed = retried && recovered && recovered.Value() == fixture.Package && passed;

    auto large = fixture.Package;
    large.Entries[0].Payload.resize(2 * AllocationLimit, std::byte{0x42});
    large.Entries[0].Checksum = tye::service::Sha256(large.Entries[0].Payload);
    LargeRequests = LargestAllocation = AllowedLargeRequests = 0;
    bool allocationFailed = false;
    LimitAllocations = true;
    try {
        static_cast<void>(tye::service::WriteResourcePackageAtomically(path, large));
    } catch (const std::bad_alloc&) {
        allocationFailed = true;
    } catch (...) {}
    LimitAllocations = false;
    const auto afterAllocationFailure = tye::service::ReadBinaryFile(path);
    passed = allocationFailed && LargeRequests == 1 && afterAllocationFailure &&
        afterAllocationFailure.Value() == fixture.Bytes && !std::filesystem::exists(temporary) && passed;
    const auto retryLarge = tye::service::WriteResourcePackageAtomically(path, large);
    const auto readLarge = tye::service::ReadResourcePackage(path);
    passed = retryLarge && readLarge && readLarge.Value() == large && passed;
    std::cout << "writer_failure_recovery=" << passed << '\n';
    return passed;
}
}

void* operator new(std::size_t bytes) {
    if (LimitAllocations) {
        LargestAllocation = std::max(LargestAllocation, bytes);
        if (bytes >= AllocationLimit && ++LargeRequests > AllowedLargeRequests) throw std::bad_alloc{};
    }
    if (auto* value = std::malloc(bytes ? bytes : 1)) return value;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("tye_package_boundaries_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    const auto path = root / "truncated.tyeasset";
    tye::service::ResourcePackage empty;
    bool passed = bool(tye::service::WriteResourcePackageAtomically(path, empty));
    const auto header = tye::service::ReadBinaryFile(path);
    passed = passed && bool(header) && header.Value().size() >= sizeof(std::uint32_t);
    if (passed) {
        // Preserve a valid writer-produced header and alter only its count.
        // There are zero table bytes, regardless of the permitted count value.
        for (const std::uint32_t count : {1u, 1'000'000u}) {
            auto bytes = header.Value();
            for (std::size_t i = 0; i < sizeof(count); ++i)
                bytes[bytes.size() - sizeof(count) + i] =
                    static_cast<std::byte>((count >> (8 * i)) & 0xffu);
            {
                std::ofstream output(path, std::ios::binary | std::ios::trunc);
                output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                passed = passed && bool(output);
            }
            bool rejected = false;
            LargestAllocation = 0;
            LargeRequests = AllowedLargeRequests = 0;
            LimitAllocations = true;
            try {
                const auto read = tye::service::ReadResourcePackage(path);
                rejected = !read && read.GetError().Code() == "resource.cache_table_invalid";
            } catch (...) {
                // The decoder must diagnose the malformed table before trying
                // to materialize the claimed entries, even under low memory.
            }
            LimitAllocations = false;
            passed = passed && rejected && LargestAllocation < AllocationLimit;
            std::cout << "truncated_count=" << count << " rejected=" << rejected
                << " largest_allocation=" << LargestAllocation << '\n';
        }
    }
    tye::service::ResourcePackage complete;
    complete.TargetAbiFingerprint = tye::service::CurrentResourceTargetAbiFingerprint();
    complete.Entries.emplace_back();
    complete.Entries.back().Name = "empty-payload";
    complete.Entries.back().Checksum = tye::service::Sha256({});
    const auto written = tye::service::WriteResourcePackageAtomically(path, complete);
    const auto read = tye::service::ReadResourcePackage(path);
    passed = passed && written && read && read.Value() == complete;
    passed = TestLatePayloadBounds(root / "late-payload.tyeasset") && passed;
    passed = TestLayoutPolicy(root / "layout.tyeasset") && passed;
    passed = TestChecksumsBeforeCopies(root / "checksum.tyeasset") && passed;
    passed = TestWriterFailureRecovery(root) && passed;
    std::filesystem::remove_all(root);
    return passed ? 0 : 1;
}
