#include <SceneDocument/include/Support/tye/scene_document/ContentJson.hpp>
#include <SceneDocument/include/Support/tye/scene_document/ContentOverrides.hpp>
#include <stdexcept>
#include <limits>

using namespace tye::scene_document;
namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
ContentDocument Fixture() {
    ContentDocument doc;
    ContentRecord values{42, 1, 99, RecordKind::Component, true, {}};
    values.Fields = {{1, false}, {2, std::int32_t{-123}}, {3, std::uint32_t{4294967295u}},
        {4, std::numeric_limits<std::uint64_t>::max()}, {5, .1f},
        {6, std::array<float,3>{-0.f, 1e-30f, 3.5f}}, {7, std::string("材质与实体 🎮")},
        {8, EntityReference{{1,2}}}, {9, ComponentReference{{1,2},42}},
        {10, AssetReference{{99,101},"Mesh/主体"}}};
    doc.Entities = {{{1,2}, {}, "Second root", {ContentRecord{42,1,99,RecordKind::Component,true,{}}}},
        {{1,1}, {}, "Primary", {values, ContentRecord{50,1,77,RecordKind::Tag,true,{}}}}};
    doc.Exemptions = {{{1,1},42}};
    return doc;
}
void Roundtrip() {
    auto doc = Fixture();
    auto text = EncodeContentText(doc);
    Check(bool(text), "scene encode rejected");
    Check(text.Value().find("材质与实体") != std::string::npos, "author text is not readable UTF-8");
    Check(text.Value().find("18446744073709551615") != std::string::npos, "uint64 rounded through double");
    auto parsed = DecodeContentText(text.Value());
    CanonicalizeContent(doc);
    Check(parsed && parsed.Value() == doc, "typed scene fields failed roundtrip");
    std::reverse(doc.Entities.begin(), doc.Entities.end());
    std::reverse(doc.Entities.back().Records.front().Fields.begin(), doc.Entities.back().Records.front().Fields.end());
    Check(EncodeContentText(doc).Value() == text.Value(), "canonical text changed with insertion order");
    doc.Kind = Prefab; doc.Primary = {1,1};
    Check(bool(DecodeContentText(EncodeContentText(doc).Value())), "explicit non-descendant Prefab member rejected");
    doc.Primary = {9,9}; Check(!ValidateContent(doc), "missing primary accepted");
    auto metadata = EncodeAssetMetadata({0xffffffffffffffffull,2});
    Check(metadata && DecodeAssetMetadata(metadata.Value()).Value() == AssetId{0xffffffffffffffffull,2}, "metadata identity failed roundtrip");
}
void Reject() {
    auto doc = Fixture();
    auto invalid = doc;
    invalid.Entities[0].Parent = {1,1}; invalid.Entities[1].Parent = {1,2};
    Check(!ValidateContent(invalid), "parent cycle accepted");
    invalid = doc; invalid.Entities[0].Id = {1,1}; Check(!ValidateContent(invalid), "duplicate member accepted");
    invalid = doc; invalid.Entities[1].Records.front().Fields[7].Value = EntityReference{{8,8}};
    Check(!ValidateContent(invalid), "cross-content reference accepted");
    invalid = doc; invalid.Exemptions.push_back({{1,1},50}); Check(!ValidateContent(invalid), "marker value exemption accepted");
    invalid = doc; invalid.Exemptions.push_back(invalid.Exemptions.front()); Check(!ValidateContent(invalid), "duplicate exemption accepted");
    invalid = doc; invalid.Entities[1].Records.front().Fields[4].Value = std::numeric_limits<float>::infinity();
    Check(!EncodeContentText(invalid), "non-finite float encoded");
    auto text = EncodeContentText(doc).Value();
    text.insert(1, "\"commands\":[],"); Check(!DecodeContentText(text), "content document accepted execution declarations");
    Check(!DecodeContentText("{\"schemaVersion\":1,\"schemaVersion\":1}"), "duplicate JSON key accepted");
    Check(!DecodeContentText(std::string(100, '[') + std::string(100, ']')), "deep input bypassed preflight");
    Check(!DecodeAssetMetadata("{\"schemaVersion\":1,\"assetId\":\"00000000000000000000000000000000\"}"), "zero asset identity accepted");
}
void OwnerContracts() {
    ContentDocument doc;
    doc.Entities = {{{1,1},{},"Entity",{ContentRecord{42,1,99,RecordKind::Component,true,{}}}}};
    const std::array<tye::TypeId,1> required{123};
    const std::array catalog{ContentTypeContract{42,1,99,RecordKind::Component,{},required}};
    Check(!ValidateContentTypes(doc,{},required), "missing type accepted");
    Check(!ValidateContentTypes(doc,catalog,{}), "missing consumer command accepted");
    Check(bool(ValidateContentTypes(doc,catalog,required)), "installed contract rejected");
    doc.Entities.front().Records.front().Schema = 100;
    Check(!ValidateContentTypes(doc,catalog,required), "schema mismatch accepted");
}
void Overrides() {
    auto doc = Fixture();
    auto local = doc.Entities[1].Records[0];
    local.Fields[4].Value = .75f;
    auto edits = EditLocalComponent(doc,{}, {1,1},local);
    Check(edits && edits.Value().size()==1,"authorized component edit rejected");
    auto updated = doc;
    updated.Entities[1].Records[0].Fields[4].Value = .5f;
    auto inherited = EffectiveContent(updated,{});
    auto preserved = EffectiveContent(updated,edits.Value());
    Check(inherited && preserved,"source update failed");
    Check(std::get<float>(FindRecord(*FindEntity(preserved.Value(),{1,1}),42)->Fields[4].Value)==.75f,"source update overwrote local component value");
    Check(std::get<float>(FindRecord(*FindEntity(inherited.Value(),{1,1}),42)->Fields[4].Value)==.5f,"untouched instance stopped inheriting source");
    updated.Exemptions.clear();
    Check(!EffectiveContent(updated,edits.Value()),"source silently removed a used exemption");
    auto reset = EditLocalComponent(doc,edits.Value(),{1,1},doc.Entities[1].Records[0]);
    Check(reset && reset.Value().empty(),"reset did not restore inheritance");
    Check(!EditLocalComponent(doc,{}, {1,2},doc.Entities[0].Records[0]),"non-exempt component edited locally");
    const std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId> map{{{1,1},{90,1}},{{1,2},{90,2}}};
    auto copy = RemapContent(doc,map);
    Check(copy && FindEntity(copy.Value(),{90,1}) && !FindEntity(copy.Value(),{1,1}),"instance identity remapping failed");
    const auto* record = FindRecord(*FindEntity(copy.Value(),{90,1}),42);
    Check(std::get<EntityReference>(record->Fields[7].Value).Entity==AuthoredId{90,2},"instance kept source entity reference");
    Check(std::get<AssetReference>(record->Fields[9].Value).Asset==AssetId{99,101},"instance remapped a shared asset identity");
}
}
int main() { Roundtrip(); Reject(); OwnerContracts(); Overrides(); }
