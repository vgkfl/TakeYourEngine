#pragma once
#include <cstddef>
#include <deque>
#include <utility>
#include <type_traits>
#include <limits>

namespace tye::editor {
// Workspace owns records and resolves live objects only during Replay.
// No module pointer, callback or live borrow is retained by this journal.
template<class Record, std::size_t Limit = 256>
class EditHistory final {
    static_assert(Limit > 0);
    static_assert(std::is_nothrow_move_constructible_v<Record> && std::is_nothrow_move_assignable_v<Record>);
    std::deque<Record> _records;
    std::size_t _cursor = 0;
    bool _open = false;
public:
    void EndEdit() noexcept { _open = false; }
    void Clear() noexcept { _records.clear(); _cursor = 0; _open = false; }
    std::size_t UndoCount() const noexcept { return _cursor; }
    std::size_t RedoCount() const noexcept { return _records.size() - _cursor; }
    template<class Merge>
    void Push(Record record, Merge merge) {
        if (_open && _cursor && _cursor==_records.size()) {
            Record candidate=_records.back();
            if(merge(candidate,record)){_records.back()=std::move(candidate);return;}
        }
        const auto oldSize=_records.size();
        // Allocate the new deque node before deleting redo/old history.
        // The required non-throwing record moves make the remaining commit safe.
        _records.push_back(std::move(record));
        if (_cursor < oldSize) {
            _records.erase(_records.begin() + _cursor, _records.end()-1);
            _open = false;
        }
        if (_records.size() > Limit) { _records.pop_front(); --_cursor; }
        ++_cursor; _open = true;
    }
    bool DiscardOldest()noexcept {
        if(_records.size()<2 || !_cursor)return false;
        _records.pop_front();--_cursor;_open=false;return true;
    }
    template<class Size>std::size_t RetainedBytes(Size size)const noexcept {
        std::size_t bytes=0;
        for(const auto& record:_records){const auto n=size(record);if(n>std::numeric_limits<std::size_t>::max()-bytes)return std::numeric_limits<std::size_t>::max();bytes+=n;}
        return bytes;
    }
    // A rejected stale/conflicting record is consumed, but never offered as redo.
    // Each key press addresses exactly one user operation.
    template<class Replay>
    bool Undo(Replay replay) {
        EndEdit(); if (!_cursor) return false;
        const auto index = _cursor - 1;
        if (!replay(_records[index], false)) {
            _records.erase(_records.begin() + index); --_cursor; return false;
        }
        --_cursor; return true;
    }
    template<class Replay>
    bool Redo(Replay replay) {
        EndEdit(); if (_cursor == _records.size()) return false;
        if (!replay(_records[_cursor], true)) {
            _records.erase(_records.begin() + _cursor); return false;
        }
        ++_cursor; return true;
    }
};
} // namespace tye::editor
