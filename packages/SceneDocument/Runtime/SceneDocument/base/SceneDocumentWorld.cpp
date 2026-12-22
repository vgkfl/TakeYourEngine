#include "SceneDocumentWorld.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace tye::scene_document {
namespace {

constexpr std::uint8_t Magic[]{'T', 'Y', 'S', 'D'};
constexpr std::uint16_t FormatVersion = 1;
constexpr std::uint32_t HeaderBytes = 36;
constexpr std::uint32_t NodeBytes = 96;
constexpr std::uint32_t RecordHeaderBytes = 32;
constexpr std::uint32_t ReferenceBytes = 36;

bool Less(AuthoredId a, AuthoredId b) noexcept {
    return a.High < b.High || (a.High == b.High && a.Low < b.Low);
}

bool ValidUtf8(const char* begin, const char* end) noexcept {
    for (auto* cursor = reinterpret_cast<const unsigned char*>(begin);
         cursor != reinterpret_cast<const unsigned char*>(end);) {
        const auto lead = *cursor++;
        if (lead < 0x80) continue;
        const std::uint32_t count = lead >= 0xf0 && lead <= 0xf4 ? 3 :
                                    lead >= 0xe0 && lead <= 0xef ? 2 :
                                    lead >= 0xc2 && lead <= 0xdf ? 1 : 0;
        if (!count || static_cast<std::size_t>(end - reinterpret_cast<const char*>(cursor)) < count)
            return false;
        const auto first = cursor[0];
        if (first < 0x80 || first > 0xbf ||
            (lead == 0xe0 && first < 0xa0) ||
            (lead == 0xed && first > 0x9f) ||
            (lead == 0xf0 && first < 0x90) ||
            (lead == 0xf4 && first > 0x8f))
            return false;
        for (std::uint32_t index = 1; index < count; ++index)
            if (cursor[index] < 0x80 || cursor[index] > 0xbf) return false;
        cursor += count;
    }
    return true;
}

struct Reader final {
    const std::uint8_t* Data;
    std::uint32_t Size;
    std::uint32_t Position = 0;

    bool Take(void* target, std::uint32_t count) noexcept {
        if (count > Size - Position) return false;
        if (count) std::memcpy(target, Data + Position, count);
        Position += count;
        return true;
    }
    bool U16(std::uint16_t& result) noexcept {
        std::uint8_t bytes[2];
        if (!Take(bytes, 2)) return false;
        result = static_cast<std::uint16_t>(bytes[0] | (bytes[1] << 8));
        return true;
    }
    bool U32(std::uint32_t& result) noexcept {
        std::uint8_t bytes[4];
        if (!Take(bytes, 4)) return false;
        result = static_cast<std::uint32_t>(bytes[0]) |
                 (static_cast<std::uint32_t>(bytes[1]) << 8) |
                 (static_cast<std::uint32_t>(bytes[2]) << 16) |
                 (static_cast<std::uint32_t>(bytes[3]) << 24);
        return true;
    }
    bool U64(std::uint64_t& result) noexcept {
        std::uint32_t low, high;
        if (!U32(low) || !U32(high)) return false;
        result = static_cast<std::uint64_t>(low) |
                 (static_cast<std::uint64_t>(high) << 32);
        return true;
    }
    bool Id(AuthoredId& result) noexcept {
        return U64(result.High) && U64(result.Low);
    }
};

struct Writer final {
    std::uint8_t* Data;
    std::uint32_t Position = 0;

    void Put(const void* source, std::uint32_t count) noexcept {
        if (count) std::memcpy(Data + Position, source, count);
        Position += count;
    }
    void U16(std::uint16_t value) noexcept {
        const std::uint8_t bytes[]{static_cast<std::uint8_t>(value),
                                   static_cast<std::uint8_t>(value >> 8)};
        Put(bytes, 2);
    }
    void U32(std::uint32_t value) noexcept {
        const std::uint8_t bytes[]{static_cast<std::uint8_t>(value),
                                   static_cast<std::uint8_t>(value >> 8),
                                   static_cast<std::uint8_t>(value >> 16),
                                   static_cast<std::uint8_t>(value >> 24)};
        Put(bytes, 4);
    }
    void U64(std::uint64_t value) noexcept {
        U32(static_cast<std::uint32_t>(value));
        U32(static_cast<std::uint32_t>(value >> 32));
    }
    void Id(AuthoredId value) noexcept { U64(value.High); U64(value.Low); }
};

} // namespace

std::uint32_t World::Validate(Document& document) {
    if (!document.Id.IsValid() ||
        (document.Kind != Scene && document.Kind != Prefab) ||
        document.Nodes.size() > MaxNodes ||
        document.Records.size() > MaxRecords ||
        document.References.size() > MaxReferences)
        return Invalid;

    std::sort(document.Nodes.begin(), document.Nodes.end(),
              [](const Node& a, const Node& b) { return Less(a.Id, b.Id); });
    const auto findNode = [&document](AuthoredId id) {
        const auto it = std::lower_bound(
            document.Nodes.begin(), document.Nodes.end(), id,
            [](const Node& node, AuthoredId key) { return Less(node.Id, key); });
        return it != document.Nodes.end() && it->Id == id ? it : document.Nodes.end();
    };
    for (std::size_t index = 0; index < document.Nodes.size(); ++index) {
        const auto& node = document.Nodes[index];
        if (!node.Id.IsValid() ||
            (index && document.Nodes[index - 1].Id == node.Id) ||
            !std::memchr(node.Name, 0, sizeof(node.Name)) ||
            (node.Parent.IsValid() && findNode(node.Parent) == document.Nodes.end()))
            return Invalid;
        const auto* end = static_cast<const char*>(
            std::memchr(node.Name, 0, sizeof(node.Name)));
        if (!ValidUtf8(node.Name, end) ||
            std::any_of(end + 1, node.Name + sizeof(node.Name),
                        [](char value) { return value != 0; }))
            return Invalid;
    }
    std::vector<std::uint8_t> visited(document.Nodes.size());
    std::vector<std::size_t> chain;
    chain.reserve(document.Nodes.size());
    for (std::size_t index = 0; index < document.Nodes.size(); ++index) {
        if (visited[index] == 2) continue;
        chain.clear();
        auto cursor = index;
        for (;;) {
            if (visited[cursor] == 1) return Invalid;
            if (visited[cursor] == 2) break;
            visited[cursor] = 1;
            chain.push_back(cursor);
            const auto parent = document.Nodes[cursor].Parent;
            if (!parent.IsValid()) break;
            const auto found = findNode(parent);
            if (found == document.Nodes.end()) return Invalid;
            cursor = static_cast<std::size_t>(found - document.Nodes.begin());
        }
        for (const auto entry : chain) visited[entry] = 2;
    }

    std::sort(document.Records.begin(), document.Records.end(),
              [](const Record& a, const Record& b) {
                  return a.Owner == b.Owner ? a.Type < b.Type
                                            : Less(a.Owner, b.Owner);
              });
    std::uint64_t payload = 0;
    for (std::size_t index = 0; index < document.Records.size(); ++index) {
        const auto& record = document.Records[index];
        if (!record.Type || !record.Schema ||
            findNode(record.Owner) == document.Nodes.end() ||
            record.Bytes.size() > MaxRecordBytes ||
            (index && document.Records[index - 1].Owner == record.Owner &&
             document.Records[index - 1].Type == record.Type))
            return Invalid;
        payload += record.Bytes.size();
        if (payload > MaxPayloadBytes) return Full;
    }

    std::sort(document.References.begin(), document.References.end(),
              [](const Reference& a, const Reference& b) {
                  if (a.Source != b.Source) return Less(a.Source, b.Source);
                  if (a.Target != b.Target) return Less(a.Target, b.Target);
                  return a.Required < b.Required;
              });
    for (std::size_t index = 0; index < document.References.size(); ++index) {
        const auto& reference = document.References[index];
        if (findNode(reference.Source) == document.Nodes.end() ||
            !reference.Target.IsValid() || reference.Required > 1 ||
            (index && document.References[index - 1].Source == reference.Source &&
             document.References[index - 1].Target == reference.Target) ||
            (reference.Required &&
             findNode(reference.Target) == document.Nodes.end()))
            return Invalid;
    }

    const std::uint64_t encoded = HeaderBytes +
        document.Nodes.size() * NodeBytes +
        document.Records.size() * RecordHeaderBytes +
        document.References.size() * ReferenceBytes + payload;
    if (encoded > MaxEncodedBytes) return Full;
    document.EncodedBytes = static_cast<std::uint32_t>(encoded);
    return Ok;
}

std::uint32_t World::Commit(Document&& document) noexcept {
    std::lock_guard lock(_mutex);
    if (_revision == std::numeric_limits<std::uint64_t>::max()) return Exhausted;
    _document = std::move(document);
    ++_revision;
    return Ok;
}

std::uint32_t World::Replace(const DocumentInput* input) noexcept {
    if (!input || (input->NodeCount && !input->Nodes) ||
        (input->RecordCount && !input->Records) ||
        (input->ReferenceCount && !input->References) ||
        input->NodeCount > MaxNodes || input->RecordCount > MaxRecords ||
        input->ReferenceCount > MaxReferences)
        return Invalid;
    try {
        Document candidate{};
        candidate.Id = input->Id;
        candidate.Kind = input->Kind;
        if (input->NodeCount)
            candidate.Nodes.assign(input->Nodes, input->Nodes + input->NodeCount);
        if (input->ReferenceCount)
            candidate.References.assign(input->References,
                                        input->References + input->ReferenceCount);
        candidate.Records.reserve(input->RecordCount);
        std::uint64_t payload = 0;
        for (std::uint32_t index = 0; index < input->RecordCount; ++index) {
            const auto& record = input->Records[index];
            if ((record.Size && !record.Bytes) || record.Size > MaxRecordBytes)
                return Invalid;
            payload += record.Size;
            if (payload > MaxPayloadBytes) return Full;
            Record copied{};
            copied.Owner = record.Owner;
            copied.Type = record.Type;
            copied.Schema = record.Schema;
            if (record.Size)
                copied.Bytes.assign(record.Bytes, record.Bytes + record.Size);
            candidate.Records.push_back(std::move(copied));
        }
        const auto valid = Validate(candidate);
        return valid == Ok ? Commit(std::move(candidate)) : valid;
    } catch (const std::bad_alloc&) {
        return NoMemory;
    } catch (...) {
        return Invalid;
    }
}

std::uint32_t World::Import(const std::uint8_t* bytes,
                            std::uint32_t size) noexcept {
    if (!bytes || size < HeaderBytes || size > MaxEncodedBytes) return Invalid;
    try {
        Reader reader{bytes, size};
        std::uint8_t magic[4];
        std::uint16_t version, kind;
        Document candidate{};
        std::uint32_t nodeCount, recordCount, referenceCount;
        if (!reader.Take(magic, 4) ||
            std::memcmp(magic, Magic, 4) != 0 ||
            !reader.U16(version) || version != FormatVersion ||
            !reader.U16(kind) || !reader.Id(candidate.Id) ||
            !reader.U32(nodeCount) || !reader.U32(recordCount) ||
            !reader.U32(referenceCount) || nodeCount > MaxNodes ||
            recordCount > MaxRecords || referenceCount > MaxReferences)
            return Invalid;
        candidate.Kind = static_cast<DocumentKind>(kind);
        candidate.Nodes.reserve(nodeCount);
        candidate.Records.reserve(recordCount);
        candidate.References.reserve(referenceCount);
        for (std::uint32_t index = 0; index < nodeCount; ++index) {
            Node node{};
            if (!reader.Id(node.Id) || !reader.Id(node.Parent) ||
                !reader.Take(node.Name, sizeof(node.Name))) return Invalid;
            candidate.Nodes.push_back(node);
        }
        std::uint64_t payload = 0;
        for (std::uint32_t index = 0; index < recordCount; ++index) {
            Record record{};
            std::uint32_t byteCount;
            if (!reader.Id(record.Owner) || !reader.U64(record.Type) ||
                !reader.U32(record.Schema) || !reader.U32(byteCount) ||
                byteCount > MaxRecordBytes || byteCount > size - reader.Position)
                return Invalid;
            payload += byteCount;
            if (payload > MaxPayloadBytes) return Full;
            record.Bytes.resize(byteCount);
            if (!reader.Take(record.Bytes.data(), byteCount)) return Invalid;
            candidate.Records.push_back(std::move(record));
        }
        for (std::uint32_t index = 0; index < referenceCount; ++index) {
            Reference reference{};
            if (!reader.Id(reference.Source) || !reader.Id(reference.Target) ||
                !reader.U32(reference.Required)) return Invalid;
            candidate.References.push_back(reference);
        }
        if (reader.Position != size) return Invalid;
        const auto valid = Validate(candidate);
        if (valid != Ok) return valid;
        if (candidate.EncodedBytes != size) return Invalid;
        return Commit(std::move(candidate));
    } catch (const std::bad_alloc&) {
        return NoMemory;
    } catch (...) {
        return Invalid;
    }
}

SnapshotInfo World::Info() const noexcept {
    return {_document.Id, _document.Kind, _revision,
            static_cast<std::uint32_t>(_document.Nodes.size()),
            static_cast<std::uint32_t>(_document.Records.size()),
            static_cast<std::uint32_t>(_document.References.size()),
            _document.EncodedBytes};
}

std::uint32_t World::Describe(SnapshotInfo* info) const noexcept {
    if (!info) return Invalid;
    std::lock_guard lock(_mutex);
    if (!_document.Id.IsValid()) return Missing;
    *info = Info();
    return Ok;
}

std::uint32_t World::Export(std::uint8_t* bytes, std::uint32_t capacity,
                            SnapshotInfo* info) const noexcept {
    if (!info || (capacity && !bytes)) return Invalid;
    std::lock_guard lock(_mutex);
    if (!_document.Id.IsValid()) return Missing;
    if (capacity < _document.EncodedBytes) return Full;
    Writer writer{bytes};
    writer.Put(Magic, 4);
    writer.U16(FormatVersion);
    writer.U16(static_cast<std::uint16_t>(_document.Kind));
    writer.Id(_document.Id);
    writer.U32(static_cast<std::uint32_t>(_document.Nodes.size()));
    writer.U32(static_cast<std::uint32_t>(_document.Records.size()));
    writer.U32(static_cast<std::uint32_t>(_document.References.size()));
    for (const auto& node : _document.Nodes) {
        writer.Id(node.Id);
        writer.Id(node.Parent);
        writer.Put(node.Name, sizeof(node.Name));
    }
    for (const auto& record : _document.Records) {
        writer.Id(record.Owner);
        writer.U64(record.Type);
        writer.U32(record.Schema);
        writer.U32(static_cast<std::uint32_t>(record.Bytes.size()));
        writer.Put(record.Bytes.data(), static_cast<std::uint32_t>(record.Bytes.size()));
    }
    for (const auto& reference : _document.References) {
        writer.Id(reference.Source);
        writer.Id(reference.Target);
        writer.U32(reference.Required);
    }
    *info = Info();
    return Ok;
}

void World::Reset() noexcept {
    std::lock_guard lock(_mutex);
    _document = {};
    if (_revision != std::numeric_limits<std::uint64_t>::max()) ++_revision;
}

} // namespace tye::scene_document
