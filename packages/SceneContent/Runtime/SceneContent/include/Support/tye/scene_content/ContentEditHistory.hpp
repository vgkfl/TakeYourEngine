#pragma once
#include <SceneContent/include/Support/tye/scene_content/WorldContent.hpp>
#include <array>
#include <memory>
#include <optional>

namespace tye::scene_content {
using AuthorMemberMapping=std::map<std::pair<std::uint64_t,std::uint64_t>,AuthoredId>;
struct ContentDomainState final {
    std::shared_ptr<const ContentSource> Source;
    std::vector<ComponentOverride> Overrides;
    bool WorldOwned=false;
    AuthorMemberMapping AuthorIds;
};
struct ContentHistoryEdit final {
    AuthoredId Route;
    std::optional<ContentDomainState> Before,After;
    std::string Label;
    std::size_t Bytes=0;
    bool PublishesSource=false;
    ComponentExemption Focus{};
    std::shared_ptr<const ContentAssetFiles> CreatedAsset{};
};
// Author values only. A replay resolves the current original owners and stages
// a new candidate; old runtime entities, pointers and grants are never revived.
class ContentEditHistory final {
public:
    static constexpr std::size_t Capacity=64,MaximumBytes=32u*1024u*1024u;
private:
    std::array<std::shared_ptr<const ContentHistoryEdit>,Capacity> _entries{};
    std::size_t _size=0,_cursor=0,_bytes=0;
    std::uint64_t _revision=1;
    static Result<std::size_t> Measure(const std::optional<ContentDomainState>& state){
        if(!state)return Result<std::size_t>::Success(0);
        if(!state->Source)return Result<std::size_t>::Failure("content.history_source_missing","An author history state needs its immutable source.");
        auto text=EncodeContentText(state->Source->Document);if(!text)return Result<std::size_t>::Failure(text.GetError());
        std::size_t bytes=text.Value().size()+state->AuthorIds.size()*64+state->Source->Name.size()+sizeof(ContentDomainState);
        if(state->Source->Composition){
            for(const auto& input:state->Source->Composition->Dependencies){if(!input.Document)return Result<std::size_t>::Failure("content.history_source_missing","A composed history source omitted its original input document.");auto value=EncodeContentText(*input.Document);if(!value)return Result<std::size_t>::Failure(value.GetError());
                if(value.Value().size()>MaximumBytes || bytes>MaximumBytes-value.Value().size())return Result<std::size_t>::Failure("content.history_capacity","The composed source inputs exceed the bounded author history capacity.");bytes+=value.Value().size();}
            for(const auto& origin:state->Source->Composition->Origins){const auto retained=sizeof(ComposedMemberOrigin)+(origin.InstancePath.size()+origin.RelativeMembers.size())*sizeof(AuthoredId);
                if(retained>MaximumBytes || bytes>MaximumBytes-retained)return Result<std::size_t>::Failure("content.history_capacity","The composed member origin mapping exceeds the bounded author history capacity.");bytes+=retained;}
        }
        for(const auto& value:state->Overrides){std::string record;json::AppendJson(record,content_json::WriteRecord(value.Record));
            if(record.size()>MaximumBytes || bytes>MaximumBytes-record.size())return Result<std::size_t>::Failure("content.history_capacity","The author edit exceeds the bounded history capacity.");
            bytes+=record.size();
        }
        return Result<std::size_t>::Success(bytes);
    }
public:
    std::uint64_t Revision()const noexcept{return _revision;}
    std::uint32_t UndoCount()const noexcept{return static_cast<std::uint32_t>(_cursor);}
    std::uint32_t RedoCount()const noexcept{return static_cast<std::uint32_t>(_size-_cursor);}
    std::size_t RetainedBytes()const noexcept{return _bytes;}
    std::size_t Cursor()const noexcept{return _cursor;}
    std::span<const std::shared_ptr<const ContentHistoryEdit>> Entries()const noexcept{return {_entries.data(),_size};}
    static Result<ContentEditHistory> Restore(std::vector<ContentHistoryEdit> entries,std::size_t cursor,std::uint64_t revision){
        if(entries.size()>Capacity || cursor>entries.size() || !revision)return Result<ContentEditHistory>::Failure("content.history_state_invalid","The author history handoff has invalid extent or revision.");
        ContentEditHistory restored;
        for(auto& entry:entries){auto before=Measure(entry.Before),after=Measure(entry.After);
            if(!before || !after)return Result<ContentEditHistory>::Failure(!before?before.GetError():after.GetError());
            if(before.Value()>MaximumBytes || after.Value()>MaximumBytes-before.Value())return Result<ContentEditHistory>::Failure("content.history_capacity","The author history handoff exceeds its capacity.");
            entry.Bytes=before.Value()+after.Value();
            if(entry.CreatedAsset){const auto extra=entry.CreatedAsset->Path.size()+entry.CreatedAsset->Text.size()+entry.CreatedAsset->Metadata.size();
                if(extra>MaximumBytes-entry.Bytes)return Result<ContentEditHistory>::Failure("content.history_capacity","Created asset handoff exceeds history capacity.");entry.Bytes+=extra;}
            if(entry.Bytes>MaximumBytes-restored._bytes)return Result<ContentEditHistory>::Failure("content.history_capacity","The complete author history exceeds its capacity.");
            restored._bytes+=entry.Bytes;restored._entries[restored._size++]=std::make_shared<const ContentHistoryEdit>(std::move(entry));
        }
        restored._cursor=cursor;restored._revision=revision;return Result<ContentEditHistory>::Success(std::move(restored));
    }
    const ContentHistoryEdit* Next(bool redo)const noexcept{
        if(redo)return _cursor<_size?_entries[_cursor].get():nullptr;
        return _cursor?_entries[_cursor-1].get():nullptr;
    }
    Result<ContentEditHistory> PreparePush(ContentHistoryEdit edit)const{
        auto before=Measure(edit.Before),after=Measure(edit.After);
        if(!before || !after)return Result<ContentEditHistory>::Failure(!before?before.GetError():after.GetError());
        if(before.Value()>MaximumBytes || after.Value()>MaximumBytes-before.Value())
            return Result<ContentEditHistory>::Failure("content.history_capacity","The complete author edit exceeds the bounded history capacity.");
        edit.Bytes=before.Value()+after.Value();
        if(edit.CreatedAsset){const auto extra=edit.CreatedAsset->Path.size()+edit.CreatedAsset->Text.size()+edit.CreatedAsset->Metadata.size();
            if(extra>MaximumBytes-edit.Bytes)return Result<ContentEditHistory>::Failure("content.history_capacity","Created asset history exceeds its retained-byte capacity.");edit.Bytes+=extra;}
        auto record=std::make_shared<const ContentHistoryEdit>(std::move(edit));
        ContentEditHistory next=*this;
        if(next._revision==UINT64_MAX)return Result<ContentEditHistory>::Failure("content.history_revision_exhausted","Author history revision is exhausted.");
        for(std::size_t i=next._cursor;i<next._size;++i){next._bytes-=next._entries[i]->Bytes;next._entries[i].reset();}next._size=next._cursor;
        while(next._size && (next._size==Capacity || record->Bytes>MaximumBytes-next._bytes)){
            next._bytes-=next._entries[0]->Bytes;
            for(std::size_t i=1;i<next._size;++i)next._entries[i-1]=std::move(next._entries[i]);
            next._entries[--next._size].reset();--next._cursor;
        }
        next._bytes+=record->Bytes;next._entries[next._size++]=std::move(record);next._cursor=next._size;++next._revision;
        return Result<ContentEditHistory>::Success(std::move(next));
    }
    Result<ContentEditHistory> PrepareReplay(bool redo,std::uint64_t expected)const{
        if(expected!=_revision)return Result<ContentEditHistory>::Failure("content.history_stale","The author history changed after this action was shown.");
        if(!Next(redo))return Result<ContentEditHistory>::Failure("content.history_empty",redo?"There is no author edit to redo.":"There is no author edit to undo.");
        if(_revision==UINT64_MAX)return Result<ContentEditHistory>::Failure("content.history_revision_exhausted","Author history revision is exhausted.");
        auto next=*this;if(redo)++next._cursor;else --next._cursor;++next._revision;return Result<ContentEditHistory>::Success(std::move(next));
    }
    Result<ContentEditHistory> PrepareClear(std::uint64_t expected)const{
        if(expected!=_revision)return Result<ContentEditHistory>::Failure("content.history_stale","The author history changed after this action was shown.");
        if(_revision==UINT64_MAX)return Result<ContentEditHistory>::Failure("content.history_revision_exhausted","Author history revision is exhausted.");
        ContentEditHistory next;next._revision=_revision+1;return Result<ContentEditHistory>::Success(std::move(next));
    }
};
} // namespace tye::scene_content
