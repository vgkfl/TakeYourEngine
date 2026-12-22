#pragma once

#include <Ecs/include/Interface/tye/ecs/EcsWorldApi.h>
#include <Ecs/include/Support/tye/ecs/ComponentDataSchema.hpp>
#include <string>

namespace tye::ecs::data {

inline bool SameEntity(TyeEcsEntityV1 a, TyeEcsEntityV1 b) noexcept {
    return a.WorldIndex == b.WorldIndex && a.WorldGeneration == b.WorldGeneration &&
        a.Slot == b.Slot && a.Generation == b.Generation;
}
inline constexpr std::uint64_t ComponentWidgetId(std::uint64_t type,
                                                std::uint32_t field) noexcept {
    return 0x8000000000000000ull |
        ((type ^ (std::uint64_t(field) * 0x9e3779b97f4a7c15ull)) & 0x7fffffffffffffffull);
}
inline std::string FormatFloat(float value) {
    if (!std::isfinite(value)) return "Invalid";
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
        std::chars_format::general, std::numeric_limits<float>::max_digits10);
    return result.ec == std::errc{} ? std::string(buffer, result.ptr) : "Invalid";
}
inline std::string FormatField(const std::byte* bytes, FieldKind kind) {
    if(kind==FieldKind::Boolean) {
        bool value=false;std::memcpy(&value,bytes,sizeof(value));return value?"Yes":"No";
    }
    if(kind==FieldKind::Int32) {
        std::int32_t value=0;std::memcpy(&value,bytes,sizeof(value));return std::to_string(value);
    }
    if (kind == FieldKind::Float32 || kind == FieldKind::Float3) {
        float values[3]{};
        std::memcpy(values, bytes, FieldBytes(kind));
        if (kind == FieldKind::Float32) return FormatFloat(values[0]);
        for (float value : values) if (!std::isfinite(value)) return "Invalid";
        return FormatFloat(values[0]) + ", " + FormatFloat(values[1]) + ", " + FormatFloat(values[2]);
    }
    if (kind == FieldKind::Unsigned64) {
        std::uint64_t value = 0; std::memcpy(&value, bytes, sizeof(value));
        return std::to_string(value);
    }
    std::uint32_t value = 0; std::memcpy(&value, bytes, sizeof(value));
    if (kind == FieldKind::Boolean32) return value ? "Yes" : "No";
    return std::to_string(value);
}
inline std::string FormatField(const std::byte* bytes,const Field& field) {
    if(field.Kind!=FieldKind::Utf8)return FormatField(bytes,field.Kind);
    std::string_view text;
    return ReadUtf8(bytes,FieldBytes(field),text)?std::string(text):"Invalid UTF-8";
}

struct FieldValue final {
    std::string Name, Text;
    std::uint64_t WidgetId = 0;
    bool Editable = false;
    FieldKind Kind = FieldKind::Unsigned32;
};
enum class CaptureStatus { Missing, Captured, ContractMismatch, ReadFailed };
enum class EditStatus { Ignored, Applied, Failed };
using ValidateComponent = bool (*)(std::span<const std::byte>) noexcept;

inline bool SameContract(const TyeEcsComponentContractV1& a,
                         const TyeEcsComponentContractV1& b) noexcept {
    return a.TypeId == b.TypeId && a.LayoutHash == b.LayoutHash &&
        a.Version == b.Version && a.ElementBytes == b.ElementBytes;
}
inline bool ValidFields(const TyeEcsComponentContractV1& contract,
                        std::span<const Field> fields) noexcept {
    if (!contract.TypeId || !contract.LayoutHash || !contract.Version ||
        !contract.ElementBytes || fields.size() > 1024) return false;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto& field = fields[i];
        const auto bytes = FieldBytes(field);
        if (!bytes || field.Offset > contract.ElementBytes ||
            bytes > contract.ElementBytes - field.Offset || (field.Editable && !field.Id))
            return false;
        for (std::size_t j = 0; j < i; ++j)
            if ((field.Id && field.Id == fields[j].Id) ||
                (field.Offset < fields[j].Offset + FieldBytes(fields[j]) &&
                 fields[j].Offset < field.Offset + bytes)) return false;
    }
    return true;
}

// Caller supplies the owner schema and holds a live ECS read lease. Output
// contains copies only; no component pointer survives the synchronous callback.
inline CaptureStatus CaptureFields(const TyeEcsReadApiV1& read, const void* world,
    TyeEcsEntityV1 entity, const TyeEcsComponentContractV1& contract,
    std::span<const Field> fields, std::vector<FieldValue>& output) noexcept {
    if (!world || !read.Alive || !read.ComponentContract || !read.VisitPage ||
        !read.Alive(world, entity)) return CaptureStatus::ReadFailed;
    if (!ValidFields(contract, fields)) return CaptureStatus::ContractMismatch;
    TyeEcsComponentContractV1 actual{};
    if (read.ComponentContract(world, contract.TypeId, &actual) != TYE_ECS_OK_V1 ||
        !SameContract(actual, contract)) return CaptureStatus::ContractMismatch;
    struct Capture {
        TyeEcsEntityV1 Entity;
        TyeEcsComponentContractV1 Contract;
        std::span<const Field> Fields;
        std::vector<FieldValue> Values;
        bool Found = false, Failed = false;
        static std::uint32_t Visit(void* raw, const TyeEcsEntityV1* entities,
            const void* values, std::uint32_t count, std::uint32_t stride) noexcept {
            auto& self = *static_cast<Capture*>(raw);
            if (!entities || !values || stride != self.Contract.ElementBytes) {
                self.Failed = true; return 0;
            }
            for (std::uint32_t row = 0; row < count; ++row) {
                if (!SameEntity(entities[row], self.Entity)) continue;
                try {
                    const auto* bytes = static_cast<const std::byte*>(values) + std::size_t(row) * stride;
                    for (const auto& field : self.Fields)
                        self.Values.push_back({std::string(field.Name), FormatField(bytes + field.Offset, field),
                            field.Id ? ComponentWidgetId(self.Contract.TypeId, field.Id) : 0,
                            field.Editable, field.Kind});
                    self.Found = true;
                } catch (...) { self.Failed = true; }
                return 0;
            }
            return 1;
        }
    } capture{entity, contract, fields};
    const auto status = read.VisitPage(world, contract.TypeId, 1, &Capture::Visit, &capture);
    if (capture.Failed || (status != TYE_ECS_OK_V1 &&
        !(status == TYE_ECS_ABORTED_V1 && capture.Found))) return CaptureStatus::ReadFailed;
    if (!capture.Found) return CaptureStatus::Missing;
    output = std::move(capture.Values);
    return CaptureStatus::Captured;
}

// Caller holds the ECS write lease and validates the editor event's entity
// identity. Only schema-approved fields can change; runtime handles stay intact.
inline EditStatus EditField(const TyeEcsReadApiV1& read, const TyeEcsWriteApiV1& write,
    void* world, TyeEcsEntityV1 entity, const TyeEcsComponentContractV1& contract,
    std::span<const Field> fields, std::uint32_t fieldId, std::string_view text,
    ValidateComponent validate = nullptr) noexcept {
    if (!ValidFields(contract, fields)) return EditStatus::Failed;
    const Field* selected = nullptr;
    for (const auto& field : fields) if (field.Id == fieldId && field.Editable) selected = &field;
    if (!selected) return EditStatus::Ignored;
    if (!world || !read.Alive || !read.ComponentContract || !write.VisitPage) return EditStatus::Failed;
    if (!read.Alive(world, entity)) return EditStatus::Ignored;
    TyeEcsComponentContractV1 actual{};
    if (read.ComponentContract(world, contract.TypeId, &actual) != TYE_ECS_OK_V1 ||
        !SameContract(actual, contract)) return EditStatus::Failed;
    struct Edit {
        TyeEcsEntityV1 Entity;
        const Field& Selected;
        std::string_view Text;
        std::uint32_t Bytes;
        ValidateComponent Validate;
        bool Found = false, Applied = false, Failed = false;
        static std::uint32_t Visit(void* raw, const TyeEcsEntityV1* entities,
            void* values, std::uint32_t count, std::uint32_t stride) noexcept {
            auto& self = *static_cast<Edit*>(raw);
            if (!entities || !values || stride != self.Bytes) { self.Failed = true; return 0; }
            for (std::uint32_t row = 0; row < count; ++row) {
                if (!SameEntity(entities[row], self.Entity)) continue;
                self.Found = true;
                auto* bytes = static_cast<std::byte*>(values) + std::size_t(row) * stride;
                if (!self.Validate) {
                    self.Applied = EditFieldText({bytes, stride}, self.Selected, self.Text);
                } else try {
                    if (stride > MaxArchiveBytes) { self.Failed = true; return 0; }
                    std::vector<std::byte> candidate(bytes, bytes + stride);
                    if (EditFieldText(candidate, self.Selected, self.Text) && self.Validate(candidate)) {
                        std::memcpy(bytes + self.Selected.Offset, candidate.data() + self.Selected.Offset,
                                    FieldBytes(self.Selected));
                        self.Applied = true;
                    }
                } catch (...) { self.Failed = true; }
                return 0;
            }
            return 1;
        }
    } edit{entity, *selected, text, contract.ElementBytes, validate};
    const auto status = write.VisitPage(world, contract.TypeId, 1, &Edit::Visit, &edit);
    if (edit.Failed || (status != TYE_ECS_OK_V1 &&
        !(status == TYE_ECS_ABORTED_V1 && edit.Found))) return EditStatus::Failed;
    return edit.Applied ? EditStatus::Applied : EditStatus::Ignored;
}
} // namespace tye::ecs::data
