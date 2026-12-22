#include <ResourceManager/include/coreOnly/tye/resource/detail/ResourcePackage.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tye::service {
namespace {

constexpr std::array<char, 8> PackageMagic{
    'T', 'Y', 'E', 'A', 'S', 'S', 'T', '2'};
constexpr std::uint32_t PackageVersion = 2;
constexpr std::uint64_t MaximumPackageSize = 4ull * 1024ull * 1024ull * 1024ull;
constexpr std::uint32_t MaximumEntryCount = 1'000'000;
constexpr std::uint64_t PackageEntryFixedBytes = 5 * sizeof(std::uint32_t) +
    6 * sizeof(std::uint64_t) + sizeof(std::uint8_t) + ResourceDigest{}.size();

#if !defined(__APPLE__)
constexpr std::array<std::uint32_t, 64> ShaConstants{
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

[[nodiscard]] constexpr std::uint32_t RotateRight(
    std::uint32_t value,
    std::uint32_t count) noexcept {
    return (value >> count) | (value << (32u - count));
}

void ProcessShaBlock(
    std::array<std::uint32_t, 8>& state,
    const std::byte* block) noexcept {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t index = 0; index < 16; ++index) {
        const auto offset = index * 4;
        words[index] =
            (static_cast<std::uint32_t>(block[offset]) << 24u) |
            (static_cast<std::uint32_t>(block[offset + 1]) << 16u) |
            (static_cast<std::uint32_t>(block[offset + 2]) << 8u) |
            static_cast<std::uint32_t>(block[offset + 3]);
    }
    for (std::size_t index = 16; index < words.size(); ++index) {
        const auto s0 = RotateRight(words[index - 15], 7) ^
                        RotateRight(words[index - 15], 18) ^
                        (words[index - 15] >> 3u);
        const auto s1 = RotateRight(words[index - 2], 17) ^
                        RotateRight(words[index - 2], 19) ^
                        (words[index - 2] >> 10u);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }

    auto a = state[0];
    auto b = state[1];
    auto c = state[2];
    auto d = state[3];
    auto e = state[4];
    auto f = state[5];
    auto g = state[6];
    auto h = state[7];
    for (std::size_t index = 0; index < words.size(); ++index) {
        const auto sum1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^
                          RotateRight(e, 25);
        const auto choice = (e & f) ^ ((~e) & g);
        const auto temporary1 = h + sum1 + choice + ShaConstants[index] +
                                words[index];
        const auto sum0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^
                          RotateRight(a, 22);
        const auto majority = (a & b) ^ (a & c) ^ (b & c);
        const auto temporary2 = sum0 + majority;
        h = g;
        g = f;
        f = e;
        e = d + temporary1;
        d = c;
        c = b;
        b = a;
        a = temporary1 + temporary2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

constexpr std::array<std::uint32_t, 8> InitialShaState{
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

ResourceDigest FinishSha256(std::array<std::uint32_t, 8> state,
    std::span<const std::byte> remainder, std::uint64_t bytes) noexcept {
    std::array<std::byte, 128> tail{};
    std::copy(remainder.begin(), remainder.end(), tail.begin());
    tail[remainder.size()] = std::byte{0x80};
    const auto totalTail = remainder.size() < 56 ? 64u : 128u;
    const auto bitLength = bytes * 8u;
    for (std::size_t index = 0; index < 8; ++index)
        tail[totalTail - 1 - index] = static_cast<std::byte>((bitLength >> (index * 8u)) & 0xFFu);
    ProcessShaBlock(state, tail.data());
    if (totalTail == 128) ProcessShaBlock(state, tail.data() + 64);
    ResourceDigest result{};
    for (std::size_t index = 0; index < state.size(); ++index) {
        result[index * 4] = static_cast<std::byte>(state[index] >> 24u);
        result[index * 4 + 1] = static_cast<std::byte>(state[index] >> 16u);
        result[index * 4 + 2] = static_cast<std::byte>(state[index] >> 8u);
        result[index * 4 + 3] = static_cast<std::byte>(state[index]);
    }
    return result;
}
#endif

class BufferWriter final {
public:
    template <typename T>
    void Scalar(T value) {
        static_assert(std::is_integral_v<T>);
        for (std::size_t index = 0; index < sizeof(T); ++index) {
            Bytes.push_back(static_cast<std::byte>(
                (static_cast<std::make_unsigned_t<T>>(value) >> (index * 8u)) &
                0xFFu));
        }
    }

    void Raw(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::byte*>(data);
        Bytes.insert(Bytes.end(), bytes, bytes + size);
    }

    void Text(const std::string& value) {
        Scalar<std::uint32_t>(static_cast<std::uint32_t>(value.size()));
        Raw(value.data(), value.size());
    }

    std::vector<std::byte> Bytes;
};

class BufferReader final {
public:
    explicit BufferReader(std::span<const std::byte> bytes) : _bytes(bytes) {}

    template <typename T>
    bool Scalar(T& output) noexcept {
        static_assert(std::is_integral_v<T>);
        if (Remaining() < sizeof(T)) {
            return false;
        }
        std::make_unsigned_t<T> value = 0;
        for (std::size_t index = 0; index < sizeof(T); ++index) {
            value |= static_cast<std::make_unsigned_t<T>>(_bytes[_offset + index])
                     << (index * 8u);
        }
        output = static_cast<T>(value);
        _offset += sizeof(T);
        return true;
    }

    bool Raw(void* output, std::size_t size) noexcept {
        if (Remaining() < size) {
            return false;
        }
        std::memcpy(output, _bytes.data() + _offset, size);
        _offset += size;
        return true;
    }

    bool Text(std::string& output) {
        std::uint32_t size = 0;
        if (!Scalar(size) || Remaining() < size) {
            return false;
        }
        output.assign(
            reinterpret_cast<const char*>(_bytes.data() + _offset), size);
        _offset += size;
        return true;
    }

    [[nodiscard]] std::size_t Offset() const noexcept { return _offset; }
    [[nodiscard]] std::size_t Remaining() const noexcept {
        return _bytes.size() - _offset;
    }

private:
    std::span<const std::byte> _bytes;
    std::size_t _offset = 0;
};

struct EntryLocation final {
    std::uint64_t Offset = 0;
    std::uint64_t Size = 0;
    std::uint32_t EntryIndex = 0;
};

struct FileBuffer final {
    std::unique_ptr<std::byte[]> Bytes;
    std::size_t Size = 0;
    std::span<const std::byte> View() const noexcept { return {Bytes.get(), Size}; }
};

Result<FileBuffer> ReadPackageBuffer(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return Result<FileBuffer>::Failure("resource.file_open_failed", "Could not open file: " + path.string());
    const auto end = stream.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > MaximumPackageSize)
        return Result<FileBuffer>::Failure("resource.file_size_invalid", "The file is too large or its size could not be read: " + path.string());
    FileBuffer buffer{std::make_unique_for_overwrite<std::byte[]>(static_cast<std::size_t>(end)), static_cast<std::size_t>(end)};
    stream.seekg(0);
    if (buffer.Size && !stream.read(reinterpret_cast<char*>(buffer.Bytes.get()), end))
        return Result<FileBuffer>::Failure("resource.file_read_failed", "Could not read file: " + path.string());
    return Result<FileBuffer>::Success(std::move(buffer));
}

}  // namespace

ResourceDigest Sha256(std::span<const std::byte> data) noexcept {
#if defined(__APPLE__)
    // CommonCrypto is part of the system SDK/libSystem. Keep the identical
    // SHA256 wire digest; chunk sizes must fit its 32-bit update length.
    static_assert(CC_SHA256_DIGEST_LENGTH == sizeof(ResourceDigest));
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    while (!data.empty()) {
        const auto count = std::min<std::size_t>(data.size(), std::numeric_limits<CC_LONG>::max());
        CC_SHA256_Update(&context, data.data(), static_cast<CC_LONG>(count));
        data = data.subspan(count);
    }
    ResourceDigest result{};
    CC_SHA256_Final(reinterpret_cast<unsigned char*>(result.data()), &context);
    return result;
#else
    auto state = InitialShaState;
    std::size_t offset = 0;
    while (data.size() - offset >= 64) {
        ProcessShaBlock(state, data.data() + offset);
        offset += 64;
    }

    return FinishSha256(state, data.subspan(offset), data.size());
#endif
}

Result<std::vector<std::byte>> ReadBinaryFile(
    const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        return Result<std::vector<std::byte>>::Failure(
            "resource.file_open_failed",
            "Could not open file: " + path.string());
    }
    const auto end = stream.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > MaximumPackageSize) {
        return Result<std::vector<std::byte>>::Failure(
            "resource.file_size_invalid",
            "The file is too large or its size could not be read: " +
                path.string());
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    stream.seekg(0);
    if (!bytes.empty() &&
        !stream.read(reinterpret_cast<char*>(bytes.data()), end)) {
        return Result<std::vector<std::byte>>::Failure(
            "resource.file_read_failed",
            "Could not read file: " + path.string());
    }
    return Result<std::vector<std::byte>>::Success(std::move(bytes));
}

Result<ResourceDigest> Sha256File(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return Result<ResourceDigest>::Failure(
        "resource.file_open_failed", "Could not open file: " + path.string());
    const auto end = stream.tellg();
    if (end < 0 || static_cast<std::uint64_t>(end) > MaximumPackageSize)
        return Result<ResourceDigest>::Failure("resource.file_size_invalid",
            "The file is too large or its size could not be read: " + path.string());
    stream.seekg(0);
#if defined(__APPLE__)
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
#else
    auto state = InitialShaState;
    std::size_t remainder = 0;
#endif
    std::array<std::byte, 64 * 1024> buffer;
    auto remaining = static_cast<std::uint64_t>(end);
    while (remaining != 0) {
        const auto bytes = static_cast<std::streamsize>(std::min<std::uint64_t>(remaining, buffer.size()));
        if (!stream.read(reinterpret_cast<char*>(buffer.data()), bytes)) return Result<ResourceDigest>::Failure(
            "resource.file_read_failed", "Could not read file: " + path.string());
#if defined(__APPLE__)
        CC_SHA256_Update(&context, buffer.data(), static_cast<CC_LONG>(bytes));
#else
        std::size_t offset = 0;
        for (; static_cast<std::size_t>(bytes) - offset >= 64; offset += 64)
            ProcessShaBlock(state, buffer.data() + offset);
        // Every non-final chunk is a multiple of SHA256's block size.
        remainder = static_cast<std::size_t>(bytes) - offset;
        std::memmove(buffer.data(), buffer.data() + offset, remainder);
#endif
        remaining -= static_cast<std::uint64_t>(bytes);
    }
    if (stream.peek() != std::char_traits<char>::eof() || stream.bad())
        return Result<ResourceDigest>::Failure("resource.file_changed_during_read",
            "The file changed while hashing: " + path.string());
#if defined(__APPLE__)
    ResourceDigest digest{};
    CC_SHA256_Final(reinterpret_cast<unsigned char*>(digest.data()), &context);
    return Result<ResourceDigest>::Success(digest);
#else
    return Result<ResourceDigest>::Success(FinishSha256(state,
        std::span<const std::byte>(buffer.data(), remainder), static_cast<std::uint64_t>(end)));
#endif
}

Result<ResourcePackage> ReadResourcePackage(
    const std::filesystem::path& path) {
    auto buffer = ReadPackageBuffer(path);
    if (!buffer) {
        return Result<ResourcePackage>::Failure(buffer.GetError());
    }
    const auto file = buffer.Value().View();
    BufferReader reader(file);
    std::array<char, 8> magic{};
    std::uint32_t version = 0;
    ResourcePackage package;
    if (!reader.Raw(magic.data(), magic.size()) || magic != PackageMagic ||
        !reader.Scalar(version) || version != PackageVersion ||
        !reader.Text(package.SourcePath) ||
        !reader.Raw(package.SourceHash.data(), package.SourceHash.size()) ||
        !reader.Text(package.ImporterModuleId) ||
        !reader.Text(package.ImporterBuildId) ||
        !reader.Text(package.ImporterVersion) ||
        !reader.Scalar(package.CatalogSetFingerprint) ||
        !reader.Scalar(package.TargetAbiFingerprint)) {
        return Result<ResourcePackage>::Failure(
            "resource.cache_header_invalid",
            "The resource cache header is invalid: " + path.string());
    }
    std::uint32_t entryCount = 0;
    if (!reader.Scalar(entryCount) || entryCount > MaximumEntryCount) {
        return Result<ResourcePackage>::Failure(
            "resource.cache_entry_count_invalid",
            "The resource cache entry count is invalid: " + path.string());
    }
    // Even empty strings/payloads require a complete fixed-size table row.
    // Reject impossible counts before allocating entry/location arrays.
    if (entryCount > reader.Remaining() / PackageEntryFixedBytes) {
        return Result<ResourcePackage>::Failure(
            "resource.cache_table_invalid",
            "The resource cache table is truncated: " + path.string());
    }
    package.Entries.resize(entryCount);
    std::vector<EntryLocation> locations(entryCount);
    for (std::uint32_t index = 0; index < entryCount; ++index) {
        auto& entry = package.Entries[index];
        std::uint8_t portability = 0;
        if (!reader.Text(entry.Name) || !reader.Scalar(entry.Type) ||
            !reader.Scalar(entry.SchemaVersion) ||
            !reader.Scalar(entry.SchemaLayoutHash) ||
            !reader.Text(entry.CatalogId) ||
            !reader.Text(entry.CatalogBuildId) ||
            !reader.Scalar(entry.SerializationFormatVersion) ||
            !reader.Scalar(entry.SerializationContractHash) ||
            !reader.Scalar(entry.ProducerRuntimeLayoutHash) ||
            !reader.Scalar(portability) ||
            !reader.Scalar(locations[index].Offset) ||
            !reader.Scalar(locations[index].Size) ||
            !reader.Raw(entry.Checksum.data(), entry.Checksum.size())) {
            return Result<ResourcePackage>::Failure(
                "resource.cache_table_invalid",
                "The resource cache table is truncated: " + path.string());
        }
        entry.Portability = static_cast<ResourceSerializationPortability>(
            portability);
        locations[index].EntryIndex = index;
    }
    // All table extents are known now. Reject any impossible range before
    // materializing even the first payload, preserving the bounds diagnostic
    // when a later row is corrupt and earlier payload copies would exhaust RAM.
    const auto dataBegin = reader.Offset();
    for (const auto& location : locations) {
        if (location.Offset > file.size() ||
            location.Size > file.size() - location.Offset) {
            return Result<ResourcePackage>::Failure(
                "resource.cache_payload_bounds_invalid",
                "A resource cache payload points outside the package.");
        }
        if (location.Offset < dataBegin) {
            return Result<ResourcePackage>::Failure(
                "resource.cache_payload_before_data",
                "A resource cache payload points into the header or entry table.");
        }
    }
    // Preserve logical table order through EntryIndex while sorting only the
    // existing location scratch. Every check precedes payload allocation.
    std::sort(locations.begin(), locations.end(), [](const auto& left, const auto& right) {
        return left.Offset < right.Offset;
    });
    std::uint64_t previousEnd = dataBegin;
    for (const auto& location : locations) {
        if (location.Size == 0) continue;
        if (location.Offset < previousEnd) {
            return Result<ResourcePackage>::Failure(
                "resource.cache_payload_overlap",
                "Nonempty resource cache payload regions must not overlap.");
        }
        // The subtraction-based range check above already proved this sum.
        previousEnd = location.Offset + location.Size;
    }
    // Hash the immutable input spans before copying any payload. A corrupt
    // later entry must not require materializing all earlier payloads first.
    for (const auto& location : locations) {
        const auto payload = file.subspan(static_cast<std::size_t>(location.Offset),
            static_cast<std::size_t>(location.Size));
        if (Sha256(payload) != package.Entries[location.EntryIndex].Checksum) {
            return Result<ResourcePackage>::Failure(
                "resource.cache_payload_checksum_failed",
                "A resource cache payload checksum does not match.");
        }
    }
    for (const auto& location : locations) {
        auto& entry = package.Entries[location.EntryIndex];
        entry.Payload.assign(
            file.begin() + static_cast<std::ptrdiff_t>(location.Offset),
            file.begin() + static_cast<std::ptrdiff_t>(
                                     location.Offset + location.Size));
    }
    return Result<ResourcePackage>::Success(std::move(package));
}

Result<std::uint64_t> AppendResourcePackageSerializedSize(std::uint64_t bytes,
    std::size_t entryCount, const ResourcePackageEntrySize& additional) {
    using R = Result<std::uint64_t>;
    if (entryCount >= MaximumEntryCount)
        return R::Failure("resource.cache_entry_count_invalid", "The resource package contains too many entries.");
    const auto add = [&](std::uint64_t amount) {
        if (bytes > MaximumPackageSize || amount > MaximumPackageSize - bytes) return false;
        bytes += amount;
        return true;
    };
    const auto text = [&](std::uint64_t amount) {
        return amount <= std::numeric_limits<std::uint32_t>::max() && add(amount);
    };
    if (!add(PackageEntryFixedBytes) ||
        !text(additional.NameBytes) || !text(additional.CatalogIdBytes) ||
        !text(additional.CatalogBuildIdBytes) || !add(additional.PayloadBytes))
        return R::Failure("resource.cache_file_size_invalid", "The encoded package exceeds its wire text or file-size domain.");
    return R::Success(bytes);
}

Result<std::uint64_t> ResourcePackageSerializedSize(const ResourcePackage& package,
    const ResourcePackageEntrySize* additional) {
    using R = Result<std::uint64_t>;
    if (package.Entries.size() > MaximumEntryCount ||
        (additional && package.Entries.size() == MaximumEntryCount))
        return R::Failure("resource.cache_entry_count_invalid", "The resource package contains too many entries.");
    std::uint64_t bytes = PackageMagic.size() + sizeof(std::uint32_t) + ResourceDigest{}.size() +
        4 * sizeof(std::uint32_t) + 2 * sizeof(std::uint64_t) + sizeof(std::uint32_t);
    const auto add = [&](std::uint64_t amount) {
        if (amount > MaximumPackageSize - bytes) return false;
        bytes += amount; return true;
    };
    const auto text = [&](std::uint64_t amount) {
        return amount <= std::numeric_limits<std::uint32_t>::max() && add(amount);
    };
    if (!text(package.SourcePath.size()) || !text(package.ImporterModuleId.size()) ||
        !text(package.ImporterBuildId.size()) || !text(package.ImporterVersion.size()))
        return R::Failure("resource.cache_file_size_invalid", "The encoded package exceeds its wire text or file-size domain.");
    std::size_t count = 0;
    for (const auto& value : package.Entries) {
        auto next = AppendResourcePackageSerializedSize(bytes, count++,
            {value.Name.size(), value.CatalogId.size(), value.CatalogBuildId.size(), value.Payload.size()});
        if (!next) return next;
        bytes = next.Value();
    }
    return additional ? AppendResourcePackageSerializedSize(bytes, count, *additional) : R::Success(bytes);
}

Result<void> WriteResourcePackageAtomically(
    const std::filesystem::path& path,
    const ResourcePackage& package) {
    const auto encodedSize = ResourcePackageSerializedSize(package);
    if (!encodedSize) return Result<void>::Failure(encodedSize.GetError());
    BufferWriter writer;
    if (encodedSize.Value() > writer.Bytes.max_size())
        return Result<void>::Failure("resource.cache_file_size_invalid", "The encoded package exceeds the host buffer-size domain.");
    writer.Bytes.reserve(static_cast<std::size_t>(encodedSize.Value()));
    writer.Raw(PackageMagic.data(), PackageMagic.size());
    writer.Scalar(PackageVersion);
    writer.Text(package.SourcePath);
    writer.Raw(package.SourceHash.data(), package.SourceHash.size());
    writer.Text(package.ImporterModuleId);
    writer.Text(package.ImporterBuildId);
    writer.Text(package.ImporterVersion);
    writer.Scalar(package.CatalogSetFingerprint);
    writer.Scalar(
        package.TargetAbiFingerprint == 0
            ? CurrentResourceTargetAbiFingerprint()
            : package.TargetAbiFingerprint);
    writer.Scalar<std::uint32_t>(
        static_cast<std::uint32_t>(package.Entries.size()));

    std::vector<std::size_t> offsetPositions;
    offsetPositions.reserve(package.Entries.size());
    for (const auto& entry : package.Entries) {
        writer.Text(entry.Name);
        writer.Scalar(entry.Type);
        writer.Scalar(entry.SchemaVersion);
        writer.Scalar(entry.SchemaLayoutHash);
        writer.Text(entry.CatalogId);
        writer.Text(entry.CatalogBuildId);
        writer.Scalar(entry.SerializationFormatVersion);
        writer.Scalar(entry.SerializationContractHash);
        writer.Scalar(entry.ProducerRuntimeLayoutHash);
        writer.Scalar(static_cast<std::uint8_t>(entry.Portability));
        offsetPositions.push_back(writer.Bytes.size());
        writer.Scalar<std::uint64_t>(0);
        writer.Scalar<std::uint64_t>(
            static_cast<std::uint64_t>(entry.Payload.size()));
        const auto checksum = Sha256(entry.Payload);
        writer.Raw(checksum.data(), checksum.size());
    }

    for (std::size_t index = 0; index < package.Entries.size(); ++index) {
        const auto offset = static_cast<std::uint64_t>(writer.Bytes.size());
        for (std::size_t byte = 0; byte < sizeof(offset); ++byte) {
            writer.Bytes[offsetPositions[index] + byte] = static_cast<std::byte>(
                (offset >> (byte * 8u)) & 0xFFu);
        }
        writer.Raw(
            package.Entries[index].Payload.data(),
            package.Entries[index].Payload.size());
    }

    std::error_code filesystemError;
    std::filesystem::create_directories(path.parent_path(), filesystemError);
    if (filesystemError) {
        return Result<void>::Failure(
            "resource.cache_directory_failed",
            "Could not create the cache directory: " +
                filesystemError.message());
    }
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(
            temporary,
            std::ios::binary | std::ios::trunc);
        if (!stream ||
            (!writer.Bytes.empty() &&
             !stream.write(
                 reinterpret_cast<const char*>(writer.Bytes.data()),
                 static_cast<std::streamsize>(writer.Bytes.size()))) ||
            !stream.flush()) {
            std::filesystem::remove(temporary, filesystemError);
            return Result<void>::Failure(
                "resource.cache_write_failed",
                "Could not write the temporary resource package.");
        }
    }
    if (!ReplaceFileAtomically(temporary, path, filesystemError)) {
        const auto replaceError = filesystemError;
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        return Result<void>::Failure(
            "resource.cache_replace_failed",
            "Could not atomically replace the resource package: " +
                replaceError.message());
    }
    return Result<void>::Success();
}

std::uint64_t CurrentResourceTargetAbiFingerprint() noexcept {
    // Cache bytes are only reusable on a matching execution ABI. Keep this
    // fingerprint independent from transaction revisions and include the
    // platform/compiler/standard-library tuple that affects object layout.
    std::uint64_t value = 1469598103934665603ull;
    const auto mix = [&value](std::uint64_t part) noexcept {
        value ^= part;
        value *= 1099511628211ull;
    };
    mix(0x5459455245533032ull);  // ResourcePackage format family.
    mix(sizeof(void*));
    mix(sizeof(std::size_t));
    mix(std::endian::native == std::endian::little ? 0x11ull : 0x22ull);
#if defined(__APPLE__)
    mix(0x4d41434f53ull);
#elif defined(_WIN32)
    mix(0x57494e3332ull);
#elif defined(__linux__)
    mix(0x4c494e5558ull);
#else
    mix(0x554e4b4e4f574eull);
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    mix(0x41524d3634ull);
#elif defined(__x86_64__) || defined(_M_X64)
    mix(0x5838363436ull);
#elif defined(__i386__) || defined(_M_IX86)
    mix(0x5838363632ull);
#else
    mix(0x554e4b4e4f574eull);
#endif
#if defined(__clang__)
    mix(0x434c414e47ull);
    mix(static_cast<std::uint64_t>(__clang_major__));
    mix(static_cast<std::uint64_t>(__clang_minor__));
#elif defined(__GNUC__)
    mix(0x474e554343ull);
    mix(static_cast<std::uint64_t>(__GNUC__));
    mix(static_cast<std::uint64_t>(__GNUC_MINOR__));
#elif defined(_MSC_VER)
    mix(0x4d535643ull);
    mix(static_cast<std::uint64_t>(_MSC_VER));
#else
    mix(0x554e4b4e4f574eull);
#endif
#if defined(_LIBCPP_VERSION)
    mix(0x4c4942435050ull);
    mix(static_cast<std::uint64_t>(_LIBCPP_VERSION));
#elif defined(__GLIBCXX__)
    mix(0x474c4942435858ull);
    mix(static_cast<std::uint64_t>(__GLIBCXX__));
#else
    mix(0x554e4b4e4f574eull);
#endif
    return value;
}

bool ReplaceFileAtomically(
    const std::filesystem::path& source,
    const std::filesystem::path& destination,
    std::error_code& error) noexcept {
#if defined(_WIN32)
    if (::MoveFileExW(
            source.c_str(),
            destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        error.clear();
        return true;
    }
    error = std::error_code(
        static_cast<int>(::GetLastError()), std::system_category());
    return false;
#else
    std::filesystem::rename(source, destination, error);
    return !error;
#endif
}

std::filesystem::path ResourceCachePath(
    const std::filesystem::path& cacheRoot,
    const std::filesystem::path& relativeSource) {
    auto result = cacheRoot / "Imported" / relativeSource;
    result += ".tyeasset";
    return result;
}

std::string DigestHex(const ResourceDigest& digest) {
    constexpr char Hex[] = "0123456789abcdef";
    std::string result;
    result.resize(digest.size() * 2);
    for (std::size_t index = 0; index < digest.size(); ++index) {
        const auto value = static_cast<unsigned char>(digest[index]);
        result[index * 2] = Hex[value >> 4u];
        result[index * 2 + 1] = Hex[value & 0x0Fu];
    }
    return result;
}

}  // namespace tye::service
