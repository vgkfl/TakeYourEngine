#pragma once
#include <TransformEcs/include/Support/tye/transform_ecs/WorldApi.hpp>
#include <Editor/include/Support/tye/editor/EditHistory.hpp>
#include <Editor/include/Interface/tye/editor/EditorControlApi.hpp>
#include <Ecs/include/Support/tye/ecs/ComponentFieldAccess.hpp>
#include <Ecs/include/Support/tye/ecs/EcsMarkerOperations.hpp>
#include <Transform/include/Interface/tye/transform/TransformControlApi.hpp>
#include <array>
#include <optional>
#include <map>
#include <tuple>

namespace tye::workspace_editor {
// Project-side adapter: Editor does not acquire ECS or Transform itself.
struct FieldSchema {
    TyeEcsComponentContractV1 Contract{};
    std::span<const ecs::data::Field> Fields;
    ecs::data::ValidateComponent Validate = nullptr;
};
class AuthoringHistory final {
public:
    enum class Kind { Field, Transform, Marker };
    struct Record {
        Kind Operation{};
        TyeEcsEntityV1 Entity{};
        TyeEcsComponentContractV1 Contract{};
        std::uint64_t Widget = 0;
        std::uint32_t Part = 0;
        std::string Before, After;
        std::array<std::byte,16> BeforeTrs{}, AfterTrs{};
        bool BeforeMarker = false, AfterMarker = false;
    };
    editor::EditHistory<Record> History;
    editor::FrameStamp Origin{};
    std::string Status;
    using MarkerKey=std::tuple<std::uint32_t,std::uint32_t,std::uint32_t,std::uint32_t,std::uint64_t>;
    std::map<MarkerKey,bool> PendingMarkers;
    static MarkerKey Key(TyeEcsEntityV1 entity,std::uint64_t type) {
        return {entity.WorldIndex,entity.WorldGeneration,entity.Slot,entity.Generation,type};
    }
    // Structural commit follows this project edit command in the fixed graph.
    // This overlay only describes writes queued in the current drain, not another state authority.
    void BeginApply() { PendingMarkers.clear(); }
    bool MarkerPresent(TyeEcsEntityV1 entity,std::uint64_t type,bool committed) const {
        auto found=PendingMarkers.find(Key(entity,type));
        return found==PendingMarkers.end()?committed:found->second;
    }
    void Observe(const editor::FrameStamp& stamp) {
        if (Origin.World != stamp.World || Origin.Owner != stamp.Owner ||
            Origin.Instance != stamp.Instance) { History.Clear(); Origin = stamp; }
    }
    static TyeEcsEntityV1 Entity(const editor::ButtonEvent& event) {
        return {std::uint32_t(event.TargetHigh>>32),std::uint32_t(event.TargetHigh),
            std::uint32_t(event.TargetLow>>32),std::uint32_t(event.TargetLow)};
    }
    static std::pair<void*,std::size_t> Part(TyeTransformTrsV3& trs, unsigned part) {
        if (part == 1) return {&trs.Position,sizeof(trs.Position)};
        if (part == 2) return {&trs.Rotation,sizeof(trs.Rotation)};
        return {&trs.Scale,sizeof(trs.Scale)};
    }
    static std::optional<std::string> ReadField(const ecs::EcsControlApi& api, void* ew,
        TyeEcsEntityV1 entity, const FieldSchema& schema, std::uint64_t widget) {
        std::vector<ecs::data::FieldValue> values;
        if (ecs::data::CaptureFields(api.Read,ew,entity,schema.Contract,schema.Fields,values)
            != ecs::data::CaptureStatus::Captured) return {};
        for (const auto& field:values) if (field.WidgetId==widget && field.Editable)
            return field.Kind==ecs::data::FieldKind::Boolean32 ?
                (field.Text=="Yes" ? std::string("1") : std::string("0")) : field.Text;
        return {};
    }
    template<class Resolve>
    std::optional<Record> Capture(const editor::ButtonEvent& event,
        const ecs::EcsControlApi& api, void* ew,
        const transform::TransformControlApi* tr, void* tw, Resolve resolve) {
        const auto entity=Entity(event);
        if (!api.Read.Alive(ew,entity)) return {};
        Record record{}; record.Entity=entity; record.Widget=event.WidgetId;
        if (event.Kind==editor::ButtonEvent::Action::EditText) {
            const auto schema=resolve(event.WidgetId);
            if (!schema) return {};
            auto value=ReadField(api,ew,entity,*schema,event.WidgetId);
            if (!value) return {};
            record.Operation=Kind::Field; record.Contract=schema->Contract; record.Before=*value;
        } else if (event.Kind==editor::ButtonEvent::Action::EditVec3 ||
                   event.Kind==editor::ButtonEvent::Action::EditGizmoVec3) {
            record.Part=event.Kind==editor::ButtonEvent::Action::EditGizmoVec3
                ? event.GizmoOperation : event.WidgetId==7 ? 1 : event.WidgetId==8 ? 2 : event.WidgetId==9 ? 3 : 0;
            if (!record.Part || record.Part>3 || !tr || !tw) return {};
            TyeTransformTrsV3 local{};
            if (tye::transform_ecs::WorldApi(tr->World).GetLocal(tw,&api.Read,ew,entity,&local)!=TYE_TRANSFORM_OK_V3) return {};
            const auto [bytes,size]=Part(local,record.Part);
            std::memcpy(record.BeforeTrs.data(),bytes,size); record.Operation=Kind::Transform;
        } else return {};
        return record;
    }
    void Push(Record record) {
        History.Push(std::move(record),[](Record& previous,const Record& next) {
            if (previous.Operation!=next.Operation || previous.Widget!=next.Widget || previous.Part!=next.Part ||
                !ecs::data::SameEntity(previous.Entity,next.Entity) ||
                !ecs::data::SameContract(previous.Contract,next.Contract)) return false;
            if (next.Operation==Kind::Marker) return false;
            if (next.Operation==Kind::Field && previous.After!=next.Before) return false;
            if (next.Operation==Kind::Transform && previous.AfterTrs!=next.BeforeTrs) return false;
            previous.After=next.After; previous.AfterTrs=next.AfterTrs; return true;
        });
    }
    template<class Resolve>
    void Finish(std::optional<Record> record,const ecs::EcsControlApi& api,void* ew,
        const transform::TransformControlApi* tr,void* tw,Resolve resolve) {
        if (!record) return;
        if (record->Operation==Kind::Field) {
            const auto schema=resolve(record->Widget); if (!schema) return;
            const auto value=ReadField(api,ew,record->Entity,*schema,record->Widget); if (!value) return;
            record->After=*value; if (record->Before==record->After) return;
        } else {
            TyeTransformTrsV3 local{};
            if (!tr || tye::transform_ecs::WorldApi(tr->World).GetLocal(tw,&api.Read,ew,record->Entity,&local)!=TYE_TRANSFORM_OK_V3) return;
            const auto [bytes,size]=Part(local,record->Part);
            std::memcpy(record->AfterTrs.data(),bytes,size);
            if (record->BeforeTrs==record->AfterTrs) return;
        }
        Push(std::move(*record));
    }
    void Marker(TyeEcsEntityV1 entity,TyeEcsComponentContractV1 contract,bool before,bool after) {
        before=MarkerPresent(entity,contract.TypeId,before);
        PendingMarkers[Key(entity,contract.TypeId)]=after;
        if (before==after) return;
        Record record{};record.Operation=Kind::Marker;record.Entity=entity;record.Contract=contract;
        record.BeforeMarker=before;record.AfterMarker=after;
        History.EndEdit();Push(std::move(record));History.EndEdit();
    }
    template<class Resolve>
    bool Process(const editor::ButtonEvent& event,const ecs::EcsControlApi& api,void* ew,
        const transform::TransformControlApi* tr,void* tw,Resolve resolve) {
        Observe(event.Stamp);
        if (event.Kind==editor::ButtonEvent::Action::EndEdit) { History.EndEdit();return true; }
        if (event.Kind!=editor::ButtonEvent::Action::Undo && event.Kind!=editor::ButtonEvent::Action::Redo) return false;
        const bool redo=event.Kind==editor::ButtonEvent::Action::Redo;
        auto replay=[&](const Record& record,bool forward) {
            if (!api.Read.Alive(ew,record.Entity)) return false;
            if (record.Operation==Kind::Field) {
                auto schema=resolve(record.Widget);
                if (!schema || !ecs::data::SameContract(schema->Contract,record.Contract)) return false;
                auto current=ReadField(api,ew,record.Entity,*schema,record.Widget);
                if (!current || *current!=(forward?record.Before:record.After)) return false;
                for (const auto& field:schema->Fields)
                    if (ecs::data::ComponentWidgetId(schema->Contract.TypeId,field.Id)==record.Widget)
                        return ecs::data::EditField(api.Read,api.Write,ew,record.Entity,schema->Contract,
                            schema->Fields,field.Id,forward?record.After:record.Before,schema->Validate)==ecs::data::EditStatus::Applied;
                return false;
            }
            if (record.Operation==Kind::Marker) {
                TyeEcsComponentContractV1 contract{}; std::uint32_t present=0;
                if (api.Read.ComponentContract(ew,record.Contract.TypeId,&contract)!=TYE_ECS_OK_V1 ||
                    !ecs::data::SameContract(contract,record.Contract) ||
                    api.Query.Contains(ew,contract.TypeId,record.Entity,&present)!=TYE_ECS_OK_V1 ||
                    MarkerPresent(record.Entity,contract.TypeId,present)!=(forward?record.BeforeMarker:record.AfterMarker)) return false;
                const bool desired=forward?record.AfterMarker:record.BeforeMarker;
                if (ecs::QueueMarkerMembership(api,ew,contract.TypeId,record.Entity,desired)!=TYE_ECS_OK_V1) return false;
                PendingMarkers[Key(record.Entity,contract.TypeId)]=desired;return true;
            }
            TyeTransformTrsV3 local{};
            if (!tr || !tw || tye::transform_ecs::WorldApi(tr->World).GetLocal(tw,&api.Read,ew,record.Entity,&local)!=TYE_TRANSFORM_OK_V3) return false;
            const auto [bytes,size]=Part(local,record.Part);
            if (std::memcmp(bytes,(forward?record.BeforeTrs:record.AfterTrs).data(),size)) return false;
            std::memcpy(bytes,(forward?record.AfterTrs:record.BeforeTrs).data(),size);
            return tye::transform_ecs::WorldApi(tr->World).SetLocal(tw,&api.Read,ew,record.Entity,&local)==TYE_TRANSFORM_OK_V3;
        };
        const bool applied=redo?History.Redo(replay):History.Undo(replay);
        Status=applied?(redo?"已重做。":"已撤销。") : "没有可恢复的修改，或对象状态已改变。";
        return true;
    }
};
} // namespace tye::workspace_editor
