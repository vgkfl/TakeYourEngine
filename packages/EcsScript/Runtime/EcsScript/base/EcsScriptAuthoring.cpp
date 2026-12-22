#include "EcsScriptWorld.hpp"
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>

namespace tye::ecs_script {
namespace {
constexpr std::uint64_t DocumentMagic=0x3150435345595455ull;
constexpr std::uint64_t OrderedDocumentMagic=0x3250435345595455ull;
constexpr std::uint32_t MaxDocumentBytes=16*1024*1024;
void Put(std::vector<std::uint8_t>& out,std::uint64_t value,std::uint32_t count) {
    for(std::uint32_t i=0;i<count;++i) out.push_back(value>>(i*8));
    if(out.size()>MaxDocumentBytes) throw std::length_error("Script document exceeds budget");
}
struct Reader {
    std::span<const std::uint8_t> Bytes; std::size_t At=0;
    std::uint64_t Get(std::uint32_t count) {
        if(count>8 || count>Bytes.size()-At) throw std::invalid_argument("Truncated script document");
        std::uint64_t value=0; for(std::uint32_t i=0;i<count;++i) value|=std::uint64_t(Bytes[At++])<<(i*8);
        return value;
    }
};
bool Valid(const TyeScriptValueV1& value,std::uint32_t kind) {
    if(value.Kind!=kind) return false;
    switch(kind) {
    case TYE_SCRIPT_BOOL: return value.Unsigned<=1;
    case TYE_SCRIPT_UINT32: return value.Unsigned<=UINT32_MAX;
    case TYE_SCRIPT_INT32: case TYE_SCRIPT_UINT64:return true;
    case TYE_SCRIPT_FLOAT:return std::isfinite(value.Vector[0]);
    case TYE_SCRIPT_VEC3:return std::all_of(std::begin(value.Vector),std::end(value.Vector),[](float f){return std::isfinite(f);});
    case TYE_SCRIPT_ENTITY:return (!value.Entity.High)==(!value.Entity.Low);
    case TYE_SCRIPT_COMPONENT:return value.Unsigned && (!value.Entity.High)==(!value.Entity.Low);
    case TYE_SCRIPT_TEXT:return value.TextSize<=TYE_SCRIPT_TEXT_BYTES && !std::memchr(value.Text,0,value.TextSize);
    default:return false;
    }
}
bool ValidFieldValue(const TyeScriptValueV1& value,const TyeScriptFieldV1& field) {
    return Valid(value,field.Kind) &&
        (field.Kind!=TYE_SCRIPT_COMPONENT || value.Unsigned==field.ComponentTypeId);
}
std::uint32_t PersistentFields(const TyeScriptAuthoringV1& author) {
    std::uint32_t count=0;
    for(unsigned i=0;i<author.FieldCount;++i) if(!author.Fields[i].Transient) ++count;
    return count;
}
void PutValue(std::vector<std::uint8_t>& out,const TyeScriptValueV1& value) {
    Put(out,value.Kind,4);
    switch(value.Kind) {
    case TYE_SCRIPT_INT32:Put(out,std::uint32_t(value.Integer),4);break;
    case TYE_SCRIPT_UINT32:case TYE_SCRIPT_UINT64:case TYE_SCRIPT_BOOL:Put(out,value.Unsigned,8);break;
    case TYE_SCRIPT_FLOAT:case TYE_SCRIPT_VEC3:
        for(unsigned i=0;i<(value.Kind==TYE_SCRIPT_FLOAT?1u:3u);++i) {std::uint32_t bits;std::memcpy(&bits,&value.Vector[i],4);Put(out,bits,4);}break;
    case TYE_SCRIPT_ENTITY:Put(out,value.Entity.High,8);Put(out,value.Entity.Low,8);break;
    case TYE_SCRIPT_COMPONENT:Put(out,value.Entity.High,8);Put(out,value.Entity.Low,8);Put(out,value.Unsigned,8);break;
    case TYE_SCRIPT_TEXT:Put(out,value.TextSize,4);for(unsigned i=0;i<value.TextSize;++i)Put(out,std::uint8_t(value.Text[i]),1);break;
    }
}
TyeScriptValueV1 ReadValue(Reader& reader) {
    TyeScriptValueV1 result{};result.Kind=reader.Get(4);
    switch(result.Kind) {
    case TYE_SCRIPT_INT32:{auto bits=std::uint32_t(reader.Get(4));std::memcpy(&result.Integer,&bits,4);break;}
    case TYE_SCRIPT_UINT32:case TYE_SCRIPT_UINT64:case TYE_SCRIPT_BOOL:result.Unsigned=reader.Get(8);break;
    case TYE_SCRIPT_FLOAT:case TYE_SCRIPT_VEC3:
        for(unsigned i=0;i<(result.Kind==TYE_SCRIPT_FLOAT?1u:3u);++i){auto bits=std::uint32_t(reader.Get(4));std::memcpy(&result.Vector[i],&bits,4);}break;
    case TYE_SCRIPT_ENTITY:result.Entity={reader.Get(8),reader.Get(8)};break;
    case TYE_SCRIPT_COMPONENT:result.Entity={reader.Get(8),reader.Get(8)};result.Unsigned=reader.Get(8);break;
    case TYE_SCRIPT_TEXT:result.TextSize=reader.Get(4);if(result.TextSize>TYE_SCRIPT_TEXT_BYTES)throw std::invalid_argument("Script text exceeds budget");for(unsigned i=0;i<result.TextSize;++i)result.Text[i]=reader.Get(1);break;
    default:throw std::invalid_argument("Unknown script field kind");
    }
    if(!Valid(result,result.Kind))throw std::invalid_argument("Invalid script value");
    return result;
}
}

std::uint32_t World::AttachReferenced(const TyeEcsReadApiV1* ecs,const TyeEcsEntityRefApiV1* refs,const void* ecsWorld,std::uint64_t type,TyeEcsEntityV1 entity,TyeEcsScriptInstanceV1* out) noexcept {
    TyeEcsEntityRefV1 reference{};
    if(!refs || !refs->Get || refs->Get(ecsWorld,entity,&reference)!=TYE_ECS_OK_V1) return TYE_ECS_SCRIPT_STALE_V1;
    const auto status=Attach(ecs,ecsWorld,type,entity,out);
    if(status==TYE_ECS_SCRIPT_OK_V1)_instances[out->Slot].Reference=reference;
    return status;
}
std::uint32_t World::TypeCount() const noexcept {return _types.size();}
std::uint32_t World::ReadType(std::uint32_t index,TyeScriptTypeInfoV1* out) const noexcept {
    if(!out || index>=_types.size())return TYE_ECS_SCRIPT_INVALID_V1;
    auto it=_types.begin();std::advance(it,index);const auto& type=it->second;
    TyeScriptTypeInfoV1 next{type.TypeId,type.ContractHash,type.Version,type.Authoring?type.Authoring->FieldCount:0, {}, {}};
    if(type.Authoring){std::strcpy(next.Name,type.Authoring->DisplayName);std::strcpy(next.SourcePath,type.Authoring->SourcePath);}
    *out=next;return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::ReadField(std::uint64_t type,std::uint32_t index,TyeScriptFieldV1* out) const noexcept {
    const auto found=_types.find(type);if(!out || found==_types.end() || !found->second.Authoring || index>=found->second.Authoring->FieldCount)return TYE_ECS_SCRIPT_INVALID_V1;
    *out=found->second.Authoring->Fields[index];return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::ReadInstance(std::uint32_t index,TyeScriptInstanceInfoV1* out) const noexcept {
    if(!out)return TYE_ECS_SCRIPT_INVALID_V1;
    const auto& live=LiveSlots();
    if(index>=live.size())return TYE_ECS_SCRIPT_STALE_V1;
    const auto slot=live[index];const auto& instance=_instances[slot];
    *out={{_worldIndex,_worldGeneration,slot,instance.Generation},instance.Entity,instance.TypeId,instance.Enabled};return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::ReadValue(TyeEcsScriptInstanceV1 handle,std::uint64_t fieldId,TyeScriptValueV1* out) const noexcept {
    if(!out || !Matches(handle))return TYE_ECS_SCRIPT_STALE_V1;
    const auto& instance=_instances[handle.Slot];const auto& type=_types.at(instance.TypeId);
    if(!type.Authoring)return TYE_ECS_SCRIPT_INVALID_V1;
    for(unsigned i=0;i<type.Authoring->FieldCount;++i)if(type.Authoring->Fields[i].Id==fieldId) {
        TyeScriptValueV1 candidate{};
        if(!type.Authoring->Read(instance.State,fieldId,&candidate) || !ValidFieldValue(candidate,type.Authoring->Fields[i]))return TYE_ECS_SCRIPT_CALLBACK_V1;
        *out=candidate;return TYE_ECS_SCRIPT_OK_V1;
    }
    return TYE_ECS_SCRIPT_INVALID_V1;
}
std::uint32_t World::WriteValue(TyeEcsScriptInstanceV1 handle,std::uint64_t fieldId,const TyeScriptValueV1* value) noexcept {
    if(_busy || _authorBatch)return TYE_ECS_SCRIPT_BUSY_V1;
    if(!value || !Matches(handle))return TYE_ECS_SCRIPT_STALE_V1;
    auto& instance=_instances[handle.Slot];const auto& type=_types.at(instance.TypeId);
    if(!type.Authoring)return TYE_ECS_SCRIPT_INVALID_V1;
    for(unsigned i=0;i<type.Authoring->FieldCount;++i)if(type.Authoring->Fields[i].Id==fieldId) {
        const auto& field=type.Authoring->Fields[i];
        if(!field.Editable || !ValidFieldValue(*value,field))return TYE_ECS_SCRIPT_INVALID_V1;
        return type.Authoring->Write(instance.State,fieldId,value)?TYE_ECS_SCRIPT_OK_V1:TYE_ECS_SCRIPT_CALLBACK_V1;
    }
    return TYE_ECS_SCRIPT_INVALID_V1;
}
std::uint32_t World::SetEnabled(TyeEcsScriptInstanceV1 handle,std::uint32_t enabled) noexcept {
    if(_busy || _authorBatch)return TYE_ECS_SCRIPT_BUSY_V1;if(enabled>1 || !Matches(handle))return TYE_ECS_SCRIPT_STALE_V1;
    if (_instances[handle.Slot].Enabled != bool(enabled)) {
        _instances[handle.Slot].Enabled=enabled;_executionCountsDirty=true;
    }
    return TYE_ECS_SCRIPT_OK_V1;
}
std::vector<std::uint32_t> World::PrepareRunOrder(const std::vector<Instance>& instances,
        const std::vector<std::uint64_t>& types) const {
    std::map<std::uint64_t, std::size_t> ranks;
    for (std::size_t i=0;i<types.size();++i) ranks.emplace(types[i],i);
    std::vector<std::uint32_t> order;
    for (std::uint32_t slot=1;slot<instances.size();++slot)
        if (instances[slot].State) {
            if (!ranks.contains(instances[slot].TypeId)) throw std::invalid_argument("Missing script execution type");
            order.push_back(slot);
        }
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){
        return ranks.at(instances[a].TypeId)<ranks.at(instances[b].TypeId);
    });
    return order;
}
std::uint32_t World::DescribeExecution(TyeScriptExecutionInfoV1* out) const noexcept {
    if (!out) return TYE_ECS_SCRIPT_INVALID_V1;
    *out={_executionRevision,static_cast<std::uint32_t>(_executionTypes.size()),0};
    return TYE_ECS_SCRIPT_OK_V1;
}
const TyeScriptExecutionTypeV1* World::ExecutionCounts(std::uint64_t type) const noexcept {
    if (_executionCountsDirty.load(std::memory_order_acquire)) {
        std::lock_guard lock(_executionCountsMutex);
        if (_executionCountsDirty.load(std::memory_order_relaxed)) {
            std::size_t index=0;
            for (const auto& [id,descriptor]:_types)
                _executionCounts[index++]={id,0,0,descriptor.ExecutionGroup};
            const auto end=_executionCounts.begin()+_types.size();
            for (const auto slot:LiveSlots()) {
                const auto& instance=_instances[slot];
                auto row=std::lower_bound(_executionCounts.begin(),end,instance.TypeId,
                    [](const auto& entry,std::uint64_t id){return entry.TypeId<id;});
                if (row!=end && row->TypeId==instance.TypeId) {
                    ++row->InstanceCount;if(instance.Enabled)++row->EnabledCount;
                }
            }
            _executionCountsDirty.store(false,std::memory_order_release);
        }
    }
    const auto end=_executionCounts.begin()+_types.size();
    const auto found=std::lower_bound(_executionCounts.begin(),end,type,
        [](const auto& entry,std::uint64_t id){return entry.TypeId<id;});
    return found!=end && found->TypeId==type?&*found:nullptr;
}
std::uint32_t World::ReadExecutionType(std::uint64_t revision,std::uint32_t index,
        TyeScriptExecutionTypeV1* out) const noexcept {
    if (revision!=_executionRevision) return TYE_ECS_SCRIPT_STALE_V1;
    if (!out || index>=_executionTypes.size()) return TYE_ECS_SCRIPT_INVALID_V1;
    const auto* value=ExecutionCounts(_executionTypes[index]);
    if (!value) return TYE_ECS_SCRIPT_INVALID_V1;
    *out=*value;return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::SetExecutionOrder(std::uint64_t revision,const std::uint64_t* ids,
        std::uint32_t count) noexcept {
    if (_busy || _authorBatch) return TYE_ECS_SCRIPT_BUSY_V1;
    if (revision!=_executionRevision) return TYE_ECS_SCRIPT_STALE_V1;
    if (count!=_types.size() || (count && !ids) || _executionRevision==UINT64_MAX)
        return TYE_ECS_SCRIPT_INVALID_V1;
    try {
        std::vector<std::uint64_t> candidate;
        std::set<std::uint64_t> seen;
        for (unsigned i=0;i<count;++i) {
            if (!_types.contains(ids[i]) || !seen.insert(ids[i]).second) return TYE_ECS_SCRIPT_INVALID_V1;
            candidate.push_back(ids[i]);
        }
        if (candidate==_executionTypes) return TYE_ECS_SCRIPT_OK_V1;
        auto plan=PrepareRunOrder(_instances,candidate);
        _executionTypes.swap(candidate);_runOrder.swap(plan);
        _runOrderDirty=false;++_executionRevision;
        return TYE_ECS_SCRIPT_OK_V1;
    } catch (...) {return TYE_ECS_SCRIPT_EXCEPTION_V1;}
}
std::vector<std::uint8_t> World::ExportDocument() const {
    if(_busy || _authorBatch)return {};
    std::vector<std::uint8_t> bytes;Put(bytes,OrderedDocumentMagic,8);
    Put(bytes,_executionTypes.size(),4);for(auto type:_executionTypes)Put(bytes,type,8);
    Put(bytes,Count(),4);
    for(const auto& instance:_instances)if(instance.State) {
        const auto& type=_types.at(instance.TypeId);
        if(!type.Authoring || !instance.Reference.High || !instance.Reference.Low)return {};
        Put(bytes,type.TypeId,8);Put(bytes,type.ContractHash,8);Put(bytes,type.Version,4);
        Put(bytes,instance.Reference.High,8);Put(bytes,instance.Reference.Low,8);Put(bytes,instance.Enabled,4);
        Put(bytes,PersistentFields(*type.Authoring),4);
        for(unsigned i=0;i<type.Authoring->FieldCount;++i){const auto& field=type.Authoring->Fields[i];TyeScriptValueV1 value{};
            if(field.Transient)continue;
            if(!type.Authoring->Read(instance.State,field.Id,&value) || !ValidFieldValue(value,field))return {};
            Put(bytes,field.Id,8);PutValue(bytes,value);}
    }
    return bytes;
}
std::uint32_t World::ImportDocument(const TyeEcsReadApiV1* ecs,const TyeEcsEntityRefApiV1* refs,const void* ecsWorld,const void* data,std::uint32_t size) noexcept {
    if(_busy || _authorBatch || !data || size>MaxDocumentBytes || !refs || !refs->Resolve || !ecs || !ecs->Alive)return TYE_ECS_SCRIPT_INVALID_V1;
    std::vector<Instance> staged;
    const auto cleanup=[&]{for(auto& i:staged)if(i.State){_types.at(i.TypeId).Destroy(i.State);i.State=nullptr;}};
    try {
        staged.resize(1);
        Reader reader{{static_cast<const std::uint8_t*>(data),size}};
        const auto magic=reader.Get(8);
        auto order=_executionTypes;
        if(magic==OrderedDocumentMagic) {
            order.clear();const auto count=reader.Get(4);if(count>256)throw std::invalid_argument("Script order budget exceeded");
            std::set<std::uint64_t> seen;
            for(unsigned i=0;i<count;++i) {
                const auto id=reader.Get(8);
                if(!id || !seen.insert(id).second)throw std::invalid_argument("Invalid or duplicate execution type");
                // An unused type may have been removed from the compiled catalog.
                // Instance rows below still require their exact live type/schema.
                if(_types.contains(id))order.push_back(id);
            }
            // Newly compiled types append after the saved order.
            for(auto id:_executionTypes)if(!seen.contains(id))order.push_back(id);
        } else if(magic!=DocumentMagic)return TYE_ECS_SCRIPT_LAYOUT_V1;
        if(_executionRevision==UINT64_MAX)return TYE_ECS_SCRIPT_INVALID_V1;
        const auto count=reader.Get(4);if(count>65536)return TYE_ECS_SCRIPT_LAYOUT_V1;
        std::set<std::tuple<std::uint64_t,std::uint64_t,std::uint64_t>> identities;
        for(unsigned row=0;row<count;++row) {
            const auto typeId=reader.Get(8),hash=reader.Get(8),version=reader.Get(4);
            const TyeEcsEntityRefV1 ref{reader.Get(8),reader.Get(8)};
            const auto enabled=reader.Get(4),fields=reader.Get(4);const auto found=_types.find(typeId);
            if(found==_types.end() || !found->second.Authoring || hash!=found->second.ContractHash || version!=found->second.Version ||
                fields!=PersistentFields(*found->second.Authoring) || enabled>1 || !identities.emplace(typeId,ref.High,ref.Low).second)
                throw std::invalid_argument("Script schema mismatch");
            TyeEcsEntityV1 entity{};if(refs->Resolve(ecsWorld,ref,&entity)!=TYE_ECS_OK_V1 || !ecs->Alive(ecsWorld,entity)) {cleanup();return TYE_ECS_SCRIPT_STALE_V1;}
            const auto& type=found->second;
            // Retire all previous handles on successful replacement, even when slots are reused.
            Instance instance;instance.TypeId=typeId;instance.Entity=entity;instance.Reference=ref;instance.Enabled=enabled;
            // Skip exhausted slots. Old handles must never become valid again.
            while(staged.size()<_instances.size() &&
                  (_instances[staged.size()].Generation==0 || _instances[staged.size()].Generation==UINT32_MAX)) {
                staged.emplace_back();staged.back().Generation=0;
            }
            const auto slot=staged.size();instance.Generation=slot<_instances.size()?_instances[slot].Generation+1:1;
            staged.push_back(instance);staged.back().State=type.Create(entity);if(!staged.back().State)throw std::runtime_error("Script creation failed");
            staged.back().Type=&type;
            staged.back().Component=type.ComponentData?type.ComponentData(staged.back().State):nullptr;
            if(type.ComponentData && !staged.back().Component)throw std::runtime_error("Missing script Data");
            std::set<std::uint64_t> seen;
            for(unsigned index=0;index<fields;++index){const auto id=reader.Get(8);auto value=::tye::ecs_script::ReadValue(reader);
                const auto* author=type.Authoring;const TyeScriptFieldV1* field=nullptr;
                for(unsigned j=0;j<author->FieldCount;++j)if(author->Fields[j].Id==id)field=&author->Fields[j];
                if(!field || field->Transient || !seen.insert(id).second || !ValidFieldValue(value,*field) || !author->Write(staged.back().State,id,&value))throw std::invalid_argument("Script field restore failed");}
        }
        if(reader.At!=size)throw std::invalid_argument("Trailing script data");
        // Keep unused slot generations, so a later attach cannot resurrect an old handle.
        if(staged.size()<_instances.size()){const auto begin=staged.size();staged.resize(_instances.size());for(auto i=begin;i<staged.size();++i){staged[i].Generation=_instances[i].Generation?_instances[i].Generation+1:0;}}
        auto plan=PrepareRunOrder(staged,order);
        std::vector<std::uint32_t> live;
        live.reserve(staged.size()-1);
        for(std::uint32_t slot=1;slot<staged.size();++slot)if(staged[slot].State)live.push_back(slot);
        _instances.swap(staged);_executionTypes.swap(order);_runOrder.swap(plan);
        _liveSlots.swap(live);_liveSlotsDirty=false;
        _executionCountsDirty=true;
        _componentIndexDirty=true;
        _runOrderDirty=false;++_executionRevision;
        // The complete accepted document supersedes any deferred native restore.
        // This also runs for Tick's import of that buffer, after Reader is done.
        _pendingDocument.clear();
        cleanup();return TYE_ECS_SCRIPT_OK_V1;
    } catch(...) {cleanup();return TYE_ECS_SCRIPT_LAYOUT_V1;}
}
void World::CleanupAuthoring(AuthoringBatch& batch) noexcept {
    const auto& indices=batch.Adopted?batch.Removed:batch.Created;
    for(auto slot:indices) {
        auto& instance=batch.Next[slot];auto* state=instance.State;
        instance.State=nullptr;
        if(state && instance.Type)instance.Type->Destroy(state);
    }
}
bool World::MatchesAuthoring(TyeScriptAuthoringTokenV1 token) const noexcept {
    return _authorBatch && token.Value==_authorBatch->Identity && token.WorldIndex==_worldIndex && token.WorldGeneration==_worldGeneration;
}
std::uint32_t World::PrepareAuthoring(const TyeEcsAuthoringApiV1* ecs,const void* ew,TyeEcsAuthoringTokenV1 ec,
    const TyeEcsEntityV1* scope,std::uint32_t scopeCount,const TyeScriptAuthoringInstanceV1* rows,std::uint32_t rowCount,
    const TyeScriptAuthoringRemovalV1* removals,std::uint32_t removalCount,
    TyeScriptAuthoringTokenV1* output) noexcept {
    if(_busy || _authorBatch || !_pendingDocument.empty())return TYE_ECS_SCRIPT_BUSY_V1;
    if(!output || !ecs || !ecs->Ready || !ecs->Alive || !ecs->Reference || !ew || ecs->Ready(ew,ec)!=TYE_ECS_OK_V1 ||
        ec.WorldIndex!=_worldIndex || ec.WorldGeneration!=_worldGeneration || scopeCount>65536 || rowCount>65536 ||
        (scopeCount && !scope) || (rowCount && !rows) || removalCount>65536 || (removalCount && !removals) || _executionRevision==UINT64_MAX)return TYE_ECS_SCRIPT_INVALID_V1;
    const auto identity=TakeIdentity(_nextAuthoring);
    if(!identity)return TYE_ECS_SCRIPT_INVALID_V1;
    std::unique_ptr<AuthoringBatch> batch;
    const auto entityKey=[](TyeEcsEntityV1 e){return std::tuple{e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation};};
    try {
        batch=std::make_unique<AuthoringBatch>();batch->Identity=identity;batch->Next=_instances;
        std::set<decltype(entityKey(TyeEcsEntityV1{}))> members;
        std::map<std::pair<std::uint64_t,std::uint64_t>,TyeEcsEntityV1> references;
        for(std::uint32_t i=0;i<scopeCount;++i) {
            const auto e=scope[i];
            if(e.WorldIndex!=_worldIndex || e.WorldGeneration!=_worldGeneration || !e.Slot || !e.Generation || !members.insert(entityKey(e)).second)
                throw std::invalid_argument("Invalid content member identity");
            if(ecs->Alive(ew,ec,e)) {
                TyeEcsEntityRefV1 reference{};
                if(ecs->Reference(ew,ec,e,&reference)!=TYE_ECS_OK_V1 || !reference.High || !reference.Low ||
                    !references.emplace(std::pair{reference.High,reference.Low},e).second)throw std::invalid_argument("Invalid prepared entity reference");
            }
        }
        std::set<std::tuple<std::uint32_t,std::uint32_t,std::uint32_t,std::uint32_t,std::uint64_t>> replaced;
        for(std::uint32_t i=0;i<rowCount;++i){const auto e=rows[i].Entity;replaced.emplace(e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation,rows[i].Type);}
        decltype(replaced) existing;
        if(removalCount)for(const auto& instance:_instances)if(instance.State && members.contains(entityKey(instance.Entity))){const auto e=instance.Entity;existing.emplace(e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation,instance.TypeId);}
        for(std::uint32_t i=0;i<removalCount;++i){const auto& row=removals[i];const auto e=row.Entity;
            const auto key=std::tuple{e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation,row.Type};
            if(!row.Type || !members.contains(entityKey(e)) || !ecs->Alive(ew,ec,e) || !existing.contains(key) || !replaced.insert(key).second)
                throw std::invalid_argument("Invalid scoped script removal");
        }
        for(std::uint32_t slot=1;slot<batch->Next.size();++slot) {
            auto& instance=batch->Next[slot];
            if(instance.State && members.contains(entityKey(instance.Entity)) &&
                (!ecs->Alive(ew,ec,instance.Entity) || replaced.contains({instance.Entity.WorldIndex,instance.Entity.WorldGeneration,instance.Entity.Slot,instance.Entity.Generation,instance.TypeId}))) {
                batch->Removed.push_back(slot);instance.State=nullptr;instance.Type=nullptr;instance.Component=nullptr;
                instance.TypeId=0;instance.Entity={};instance.Reference={};
                ++instance.Generation; // UINT32_MAX becomes the permanently exhausted zero.
            }
        }
        std::set<std::tuple<std::uint64_t,std::uint64_t,std::uint64_t>> identities;
        if(rowCount)for(const auto& instance:batch->Next)if(instance.State && members.contains(entityKey(instance.Entity)))
            identities.emplace(instance.TypeId,instance.Reference.High,instance.Reference.Low);
        for(std::uint32_t i=0;i<rowCount;++i) {
            const auto& row=rows[i];const auto found=_types.find(row.Type);
            if(!members.contains(entityKey(row.Entity)) || !ecs->Alive(ew,ec,row.Entity) || found==_types.end() ||
                !found->second.Authoring || row.Version!=found->second.Version || row.ContractHash!=found->second.ContractHash || row.Enabled>1 ||
                row.FieldCount!=PersistentFields(*found->second.Authoring) || (row.FieldCount && !row.Fields) ||
                !identities.emplace(row.Type,row.Reference.High,row.Reference.Low).second)throw std::invalid_argument("Invalid scoped script schema");
            TyeEcsEntityRefV1 actual{};
            if(ecs->Reference(ew,ec,row.Entity,&actual)!=TYE_ECS_OK_V1 || actual.High!=row.Reference.High || actual.Low!=row.Reference.Low)
                throw std::invalid_argument("Script entity reference differs from prepared ECS identity");
        }
        std::size_t bytes=0;
        for(std::uint32_t i=0;i<rowCount;++i) {
            const auto& row=rows[i];const auto& type=_types.at(row.Type);
            if(row.FieldCount>(MaxDocumentBytes-bytes)/sizeof(TyeScriptAuthoringFieldV1))throw std::length_error("Scoped script fields exceed capacity");
            bytes+=row.FieldCount*sizeof(TyeScriptAuthoringFieldV1);
            std::uint32_t slot=1;
            while(slot<batch->Next.size() && (batch->Next[slot].State || !batch->Next[slot].Generation))++slot;
            if(slot==batch->Next.size()) {
                if(slot>=65536)throw std::length_error("Scoped script instance capacity");
                batch->Next.emplace_back();
            }
            batch->Created.push_back(slot);
            auto& instance=batch->Next[slot];
            instance.TypeId=row.Type;instance.Entity=row.Entity;instance.Reference=row.Reference;instance.Enabled=row.Enabled!=0;instance.Type=&type;
            instance.State=type.Create(row.Entity);
            if(!instance.State)throw std::runtime_error("Script candidate construction failed");
            instance.Component=type.ComponentData?type.ComponentData(instance.State):nullptr;
            if(type.ComponentData && !instance.Component)throw std::runtime_error("Script candidate Data missing");
            std::set<std::uint64_t> seen;
            for(std::uint32_t f=0;f<row.FieldCount;++f) {
                const auto& value=row.Fields[f];const TyeScriptFieldV1* field=nullptr;
                for(std::uint32_t k=0;k<type.Authoring->FieldCount;++k)if(type.Authoring->Fields[k].Id==value.Id)field=&type.Authoring->Fields[k];
                if(!field || field->Transient || !seen.insert(value.Id).second || !ValidFieldValue(value.Value,*field))throw std::invalid_argument("Scoped script field mismatch");
                if((value.Value.Kind==TYE_SCRIPT_ENTITY || value.Value.Kind==TYE_SCRIPT_COMPONENT) && value.Value.Entity.High) {
                    if(!references.contains({value.Value.Entity.High,value.Value.Entity.Low}))throw std::invalid_argument("Cross-content script reference");
                    if(value.Value.Kind==TYE_SCRIPT_COMPONENT && !identities.contains({value.Value.Unsigned,value.Value.Entity.High,value.Value.Entity.Low}))
                        throw std::invalid_argument("Missing referenced script component");
                }
                if(!type.Authoring->Write(instance.State,value.Id,&value.Value))throw std::invalid_argument("Scoped script field rejected");
            }
        }
        batch->RunOrder=PrepareRunOrder(batch->Next,_executionTypes);
        batch->Live.reserve(batch->Next.size()-1);
        for(std::uint32_t slot=1;slot<batch->Next.size();++slot)if(batch->Next[slot].State)batch->Live.push_back(slot);
        _authorBatch=std::move(batch);*output={identity,_worldIndex,_worldGeneration};return TYE_ECS_SCRIPT_OK_V1;
    }catch(const std::bad_alloc&){if(batch)CleanupAuthoring(*batch);return TYE_ECS_SCRIPT_EXCEPTION_V1;}
    catch(...){if(batch)CleanupAuthoring(*batch);return TYE_ECS_SCRIPT_LAYOUT_V1;}
}
std::uint32_t World::ReadyAuthoring(TyeScriptAuthoringTokenV1 token) const noexcept {
    return MatchesAuthoring(token) && !_authorBatch->Adopted?TYE_ECS_SCRIPT_OK_V1:TYE_ECS_SCRIPT_INVALID_V1;
}
std::uint32_t World::AdoptAuthoring(TyeScriptAuthoringTokenV1 token) noexcept {
    if(ReadyAuthoring(token)!=TYE_ECS_SCRIPT_OK_V1)return TYE_ECS_SCRIPT_INVALID_V1;
    _instances.swap(_authorBatch->Next);_runOrder.swap(_authorBatch->RunOrder);_liveSlots.swap(_authorBatch->Live);
    _liveSlotsDirty=false;_executionCountsDirty=true;_componentIndexDirty=true;_runOrderDirty=false;
    ++_executionRevision;_authorBatch->Adopted=true;return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::AbortAuthoring(TyeScriptAuthoringTokenV1 token) noexcept {
    if(ReadyAuthoring(token)!=TYE_ECS_SCRIPT_OK_V1)return TYE_ECS_SCRIPT_INVALID_V1;
    CleanupAuthoring(*_authorBatch);_authorBatch.reset();return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::FinishAuthoring(TyeScriptAuthoringTokenV1 token) noexcept {
    if(!MatchesAuthoring(token) || !_authorBatch->Adopted)return TYE_ECS_SCRIPT_INVALID_V1;
    CleanupAuthoring(*_authorBatch);_authorBatch.reset();return TYE_ECS_SCRIPT_OK_V1;
}
std::uint32_t World::ReadScope(const TyeEcsEntityV1* scope,std::uint32_t count,TyeScriptInstanceInfoV1* output,
    std::uint32_t capacity,std::uint32_t* needed) const noexcept {
    if(!needed || count>65536 || (count && !scope))return TYE_ECS_SCRIPT_INVALID_V1;
    try {
        std::set<std::tuple<std::uint32_t,std::uint32_t,std::uint32_t,std::uint32_t>> members;
        for(std::uint32_t i=0;i<count;++i) {
            const auto e=scope[i];
            if(e.WorldIndex!=_worldIndex || e.WorldGeneration!=_worldGeneration || !e.Slot || !e.Generation ||
                !members.emplace(e.WorldIndex,e.WorldGeneration,e.Slot,e.Generation).second)return TYE_ECS_SCRIPT_INVALID_V1;
        }
        std::uint32_t total=0;
        for(const auto& instance:_instances)if(instance.State && members.contains({instance.Entity.WorldIndex,instance.Entity.WorldGeneration,instance.Entity.Slot,instance.Entity.Generation}))++total;
        *needed=total;if(total>capacity || (total && !output))return TYE_ECS_SCRIPT_BUSY_V1;
        std::uint32_t next=0;
        for(std::uint32_t slot=1;slot<_instances.size();++slot) {
            const auto& instance=_instances[slot];
            if(instance.State && members.contains({instance.Entity.WorldIndex,instance.Entity.WorldGeneration,instance.Entity.Slot,instance.Entity.Generation}))
                output[next++]={{_worldIndex,_worldGeneration,slot,instance.Generation},instance.Entity,instance.TypeId,instance.Enabled};
        }
        return TYE_ECS_SCRIPT_OK_V1;
    }catch(...){return TYE_ECS_SCRIPT_EXCEPTION_V1;}
}
const TyeScriptAuthoringApiV1& AuthoringApi() noexcept {
    static const TyeScriptAuthoringApiV1 api{
        [](void* w,const TyeEcsAuthoringApiV1* e,const void* ew,TyeEcsAuthoringTokenV1 et,const TyeEcsEntityV1* scope,std::uint32_t count,const TyeScriptAuthoringInstanceV1* rows,std::uint32_t rowCount,const TyeScriptAuthoringRemovalV1* removals,std::uint32_t removalCount,TyeScriptAuthoringTokenV1* out){return w?static_cast<World*>(w)->PrepareAuthoring(e,ew,et,scope,count,rows,rowCount,removals,removalCount,out):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,TyeScriptAuthoringTokenV1 t){return w?static_cast<const World*>(w)->ReadyAuthoring(t):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,TyeScriptAuthoringTokenV1 t){return w?static_cast<World*>(w)->AdoptAuthoring(t):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,TyeScriptAuthoringTokenV1 t){return w?static_cast<World*>(w)->AbortAuthoring(t):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,TyeScriptAuthoringTokenV1 t){return w?static_cast<World*>(w)->FinishAuthoring(t):TYE_ECS_SCRIPT_INVALID_V1;},
        [](const void* w,const TyeEcsEntityV1* scope,std::uint32_t count,TyeScriptInstanceInfoV1* out,std::uint32_t capacity,std::uint32_t* needed){return w?static_cast<const World*>(w)->ReadScope(scope,count,out,capacity,needed):TYE_ECS_SCRIPT_INVALID_V1;},
        [](void* w,const TyeEcsScriptTypeV1* types,std::uint32_t count,const TyeEcsReadApiV1* read,const TyeEcsEntityRefApiV1* refs,const void* ew){return w && count<=256 && (!count || types)?static_cast<World*>(w)->SynchronizeTypes({types,count},read,refs,ew):TYE_ECS_SCRIPT_INVALID_V1;}
    };
    return api;
}

bool ValidScriptDocument(const void* data,std::size_t size) noexcept {
    if(!data || size>MaxDocumentBytes)return false;
    try {Reader reader{{static_cast<const std::uint8_t*>(data),size}};
        const auto magic=reader.Get(8);
        if(magic==OrderedDocumentMagic){const auto count=reader.Get(4);if(count>256)return false;
            std::set<std::uint64_t> ids;for(unsigned i=0;i<count;++i){const auto id=reader.Get(8);if(!id || !ids.insert(id).second)return false;}}
        else if(magic!=DocumentMagic)return false;
        const auto count=reader.Get(4);if(count>65536)return false;
        std::set<std::tuple<std::uint64_t,std::uint64_t,std::uint64_t>> identities;
        for(unsigned i=0;i<count;++i){const auto type=reader.Get(8),hash=reader.Get(8),version=reader.Get(4);
            const auto high=reader.Get(8),low=reader.Get(8),enabled=reader.Get(4),fields=reader.Get(4);
            if(!type || !hash || !version || !high || !low || enabled>1 || fields>TYE_SCRIPT_MAX_FIELDS || !identities.emplace(type,high,low).second)return false;
            std::set<std::uint64_t> seen;for(unsigned j=0;j<fields;++j){const auto id=reader.Get(8);if(!id || !seen.insert(id).second)return false;::tye::ecs_script::ReadValue(reader);}}
        return reader.At==size;
    }catch(...){return false;}
}

std::uint32_t World::SynchronizeTypes(std::span<const TyeEcsScriptTypeV1> types,const TyeEcsReadApiV1* ecs,const TyeEcsEntityRefApiV1* refs,const void* ew) noexcept {
    if(_busy || _authorBatch)return TYE_ECS_SCRIPT_BUSY_V1;
    if(_executionRevision==UINT64_MAX)return TYE_ECS_SCRIPT_INVALID_V1;
    if(types.size()>256)return TYE_ECS_SCRIPT_INVALID_V1;
    bool same=types.size()==_types.size();
    for(std::size_t i=0;i<types.size();++i){const auto& type=types[i];
        if(!type.TypeId)return TYE_ECS_SCRIPT_INVALID_V1;
        for(std::size_t j=0;j<i;++j)
            if(types[j].TypeId==type.TypeId)return TYE_ECS_SCRIPT_INVALID_V1;
        const auto found=_types.find(type.TypeId);
        if(found==_types.end() || found->second.OwnerModuleIndex!=type.OwnerModuleIndex || found->second.OwnerModuleGeneration!=type.OwnerModuleGeneration || found->second.OwnerCodeGeneration!=type.OwnerCodeGeneration || found->second.ContractHash!=type.ContractHash || found->second.Version!=type.Version)same=false;}
    if(same)return TYE_ECS_SCRIPT_OK_V1;
    try {
        const auto document=ExportDocument();if(document.empty())return TYE_ECS_SCRIPT_BUSY_V1;
        World candidate(_worldIndex,_worldGeneration);candidate._contracts=_contracts;
        for(const auto& type:types){const auto result=candidate.RegisterType(&type);if(result!=TYE_ECS_SCRIPT_OK_V1)return result;}
        // Import against the existing generation table so exhausted slots are skipped.
        candidate._instances=_instances;
        for(auto& instance:candidate._instances)instance.State=nullptr;
        const auto imported=candidate.ImportDocument(ecs,refs,ew,document.data(),document.size());
        if(imported!=TYE_ECS_SCRIPT_OK_V1)return imported;
        _types.swap(candidate._types);_contracts.swap(candidate._contracts);_instances.swap(candidate._instances);
        _liveSlots.swap(candidate._liveSlots);
        const auto wasDirty=_liveSlotsDirty.load(std::memory_order_relaxed);
        _liveSlotsDirty.store(candidate._liveSlotsDirty.load(std::memory_order_relaxed),std::memory_order_release);
        candidate._liveSlotsDirty.store(wasDirty,std::memory_order_release);
        _executionCountsDirty=true;
        _componentIndexDirty=true;
        _executionTypes.swap(candidate._executionTypes);_runOrder.swap(candidate._runOrder);
        _runOrderDirty=candidate._runOrderDirty;++_executionRevision;
        return TYE_ECS_SCRIPT_OK_V1;
    }catch(...){return TYE_ECS_SCRIPT_EXCEPTION_V1;}
}
} // namespace tye::ecs_script
