#include "EditorUiService.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string_view>
#include <cstring>
#include <ModuleSdk/include/Support/tye/common/CheckedIdentity.hpp>

namespace tye::editor {
namespace {
bool ReadWorldViewport(World& domain, SnapshotInfo& info, WindowSnapshot& viewport) {
    if (domain.Describe(&info) != Ok) return false;
    std::array<WindowSnapshot, MaxWindows> windows{};
    std::vector<WidgetSnapshot> widgets(info.WidgetCount);
    if (domain.Read(windows.data(), MaxWindows, widgets.data(),
            static_cast<std::uint32_t>(widgets.size()), &info) != Ok) return false;
    const auto end = windows.begin() + info.WindowCount;
    const auto found = std::find_if(windows.begin(), end, [](const auto& window) {
        return window.Content == WindowContentKind::Viewport && window.ViewIdentity == 2;
    });
    if (found == end) return false;
    viewport = *found;
    return true;
}
} // namespace

UiService::Entry* UiService::Find(WorldHandle world) noexcept {
    auto found = std::find_if(_worlds.begin(), _worlds.end(),
        [world](const Entry& entry) { return entry.Handle == world; });
    return found == _worlds.end() ? nullptr : &*found;
}

bool UiService::Register(WorldHandle world, ModuleGenerationOwner owner,
                         const std::shared_ptr<World>& domain) {
    if (!world.IsValid() || owner != _owner || !domain) return false;
    std::lock_guard lock(_mutex);
    if (_retired) return false;
    if (auto* entry = Find(world)) {
        if (entry->Registrations == std::numeric_limits<std::uint32_t>::max() ||
            entry->Domain.lock() != domain) return false;
        ++entry->Registrations;
        return true;
    }
    _worlds.push_back({world, domain, 1});
    if(_playbackHost)_worlds.back().Mode=SimulationMode::Stopped;
    if (!_selected.IsValid()) _selected = world;
    return true;
}

void UiService::Unregister(WorldHandle world,
                            ModuleGenerationOwner owner) noexcept {
    if (owner != _owner) return;
    std::lock_guard lock(_mutex);
    auto* entry = Find(world);
    if (!entry || --entry->Registrations != 0) return;
    const auto author=entry->PlayAuthor;
    if(auto* running=Find(entry->PlayRuntime);running && !running->PlayPending)QueuePlayback(*running,PlaybackHostAction::Stop);
    if(!entry->PlayPending)if(auto* original=Find(author);original && original->PlayRuntime==world)original->PlayRuntime={};
    _worlds.erase(std::remove_if(_worlds.begin(), _worlds.end(),
        [world](const Entry& candidate) { return candidate.Handle == world; }),
        _worlds.end());
    if (_selected == world){
        const auto* original=Find(author);
        _selected=original && !original->Domain.expired()?author:_worlds.empty()?WorldHandle{}:_worlds.front().Handle;
    }
}

bool UiService::IsRegistered(WorldHandle world) noexcept {
    std::lock_guard lock(_mutex);
    auto* entry = Find(world);
    return !_retired && entry && !entry->Domain.expired();
}

bool UiService::Select(WorldHandle world) noexcept {
    std::lock_guard lock(_mutex);
    const auto* entry = Find(world);
    if (_retired || !entry || entry->Domain.expired()) return false;
    _selected = world;
    _selectedProjectFile.reset();
    return true;
}

std::vector<WorldDocument> UiService::WorldDocuments() const {
    std::lock_guard lock(_mutex);
    std::vector<WorldDocument> result;
    if (_retired) return result;
    for (const auto& entry : _worlds) {
        if (entry.DocumentName.empty() || entry.Domain.expired() || entry.PlayAuthor.IsValid()) continue;
        result.push_back({entry.Handle, entry.DocumentPath, entry.DocumentName, entry.DocumentOpen,
                          entry.DocumentFocusSerial});
    }
    return result;
}

void UiService::DiscoverOpenWorldDocuments() {
    std::lock_guard lock(_mutex);
    if (_retired) return;
    for (auto& entry : _worlds) {
        if (!entry.DocumentName.empty() || entry.PlayAuthor.IsValid()) continue;
        const auto domain = entry.Domain.lock();
        std::array<char, MaxTextBytes + 1> name{};
        if (domain && domain->ReadOpenWorldDocumentName(name)) {
            entry.DocumentName.assign(name.data());
            entry.DocumentOpen = true;
        }
    }
}

std::shared_ptr<World> UiService::ReadOpenWorldDocument(WorldHandle world) noexcept {
    std::lock_guard lock(_mutex);
    const auto* entry = _retired ? nullptr : Find(world);
    return entry && entry->DocumentOpen ? entry->Domain.lock() : nullptr;
}

WorldHandle UiService::WorldDocumentOwner(WorldHandle world) noexcept {
    std::lock_guard lock(_mutex);
    const auto* entry = _retired ? nullptr : Find(world);
    return entry && entry->PlayAuthor.IsValid() ? entry->PlayAuthor : world;
}

bool UiService::RecordWorldDocument(WorldHandle world, std::string_view name) noexcept {
    try {
        if (name.empty() || name.size() > MaxTextBytes || name.find('\0') != name.npos) return false;
        std::lock_guard lock(_mutex);
        auto* entry = Find(world);
        if (_retired || !entry || entry->Domain.expired()) return false;
        if (entry->DocumentName.empty()) {
            entry->DocumentName.assign(name);
            entry->DocumentOpen = true;
        }
        return true;
    } catch (...) { return false; }
}

bool UiService::SelectWorldDocument(WorldHandle world) noexcept {
    try {
        std::lock_guard lock(_mutex);
        auto* entry = Find(world);
        auto domain = entry ? entry->Domain.lock() : nullptr;
        SnapshotInfo info;
        WindowSnapshot viewport;
        if (_retired || !domain || entry->DocumentName.empty() ||
            !ReadWorldViewport(*domain, info, viewport) ||
            domain->SubmitWindowAction(info.Stamp, viewport.Id, viewport.Open
                ? ButtonEvent::Action::FocusWindow : ButtonEvent::Action::ReopenWindow) != Ok)
            return false;
        entry->DocumentOpen = true;
        entry->DocumentFocusSerial = ++_documentFocusSerial;
        _selected = world;
        _selectedProjectFile.reset();
        return true;
    } catch (...) { return false; }
}

bool UiService::CloseWorldDocument(WorldHandle world) noexcept {
    try {
        std::lock_guard lock(_mutex);
        auto* entry = Find(world);
        auto domain = entry ? entry->Domain.lock() : nullptr;
        SnapshotInfo info;
        WindowSnapshot viewport;
        if (_retired || !domain || entry->DocumentName.empty() ||
            !ReadWorldViewport(*domain, info, viewport) ||
            domain->SubmitWindowAction(info.Stamp, viewport.Id, ButtonEvent::Action::CloseWindow) != Ok)
            return false;
        entry->DocumentOpen = false;
        if (_selected == world) {
            for (const auto& other : _worlds)
                if (other.DocumentOpen && !other.Domain.expired()) {
                    _selected = other.Handle;
                    break;
                }
            _selectedProjectFile.reset();
        }
        return true;
    } catch (...) { return false; }
}

std::vector<WorldHandle> UiService::RegisteredWorlds() const {
    std::lock_guard lock(_mutex);
    std::vector<WorldHandle> handles;
    if (_retired) return handles;
    handles.reserve(_worlds.size());
    for (const auto& entry : _worlds)
        if (!entry.Domain.expired()) handles.push_back(entry.Handle);
    return handles;
}

std::shared_ptr<World> UiService::Active(WorldHandle& world,
                                         SimulationMode& mode) noexcept {
    std::lock_guard lock(_mutex);
    if (_retired) return {};
    auto* entry = Find(_selected);
    if (!entry) return {};
    auto domain = entry->Domain.lock();
    if (domain) {
        world = entry->Handle;
        mode = entry->Mode;
        if(entry->PlayRuntime.IsValid())if(const auto* running=Find(entry->PlayRuntime))mode=running->Mode;
    }
    return domain;
}

bool UiService::SetAction(WorldHandle world, SimulationAction action) noexcept {
    std::lock_guard lock(_mutex);
    if (_retired || world != _selected) return false;
    auto* entry = Find(world);
    if (!entry) return false;
    return ApplyAction(*entry, action);
}
bool UiService::EnablePlaybackHost()noexcept{
    std::lock_guard lock(_mutex);if(_retired)return false;
    if(!_playbackHost){
        for(const auto& entry:_worlds)if(entry.Mode!=SimulationMode::Stopped && entry.Revision==std::numeric_limits<std::uint64_t>::max())return false;
        for(auto& entry:_worlds){if(entry.Mode!=SimulationMode::Stopped){entry.Mode=SimulationMode::Stopped;++entry.Revision;}entry.StepPending=false;}
        _playbackHost=true;
    }
    return true;
}
bool UiService::QueuePlayback(Entry& entry,PlaybackHostAction action)noexcept{
    if(entry.PlayPending || entry.Revision==std::numeric_limits<std::uint64_t>::max())return false;
    auto free=std::find_if(_playback.begin(),_playback.end(),[](const auto& slot){return !slot.Live;});
    if(free==_playback.end())return false;
    if(action==PlaybackHostAction::Play){
        if(entry.Mode!=SimulationMode::Stopped || entry.PlayAuthor.IsValid() || entry.PlayRuntime.IsValid())return false;
        if(auto domain=entry.Domain.lock()){const auto author=domain->ReadAuthorState();if(author.Unsaved || author.Pending)return false;}else return false;
        for(const auto& weak:_projectAuthorStates)if(auto author=weak.lock()){const auto state=author->ReadAuthorState();if(state.Unsaved || state.Pending)return false;}
    }else{
        const auto* author=Find(entry.PlayAuthor);
        if(!entry.PlayAuthor.IsValid() || (author && (author->PlayRuntime!=entry.Handle || author->Revision==std::numeric_limits<std::uint64_t>::max())))return false;
    }
    const auto serial=TakeIdentity(_nextPlayback);if(!serial)return false;
    PlaybackHostRequest request;request.Request=serial;request.Action=action;
    request.AuthorWorld=entry.PlayAuthor.IsValid()?entry.PlayAuthor:entry.Handle;
    request.RuntimeWorld=action==PlaybackHostAction::Stop?entry.Handle:WorldHandle{};
    free->Request=request;free->Live=true;free->Taken=false;entry.PlayPending=serial;entry.StepPending=false;++entry.Revision;
    if(action==PlaybackHostAction::Stop){
        if(auto* author=Find(entry.PlayAuthor))++author->Revision;
        // Window membership retires at Quiesce commit, before the Editor
        // domain's last reference necessarily disappears. Route the next UI
        // frame to the author before the Host can retire the play World.
        if(_selected==entry.Handle){_selected=entry.PlayAuthor;_selectedProjectFile.reset();}
    }
    return true;
}
bool UiService::TakePlayback(PlaybackHostRequest& output)noexcept{
    if(output.StructSize<sizeof(output))return false;
    std::lock_guard lock(_mutex);if(_retired)return false;
    // If an author retired while the fixed intent queue was full, the live
    // runtime registration keeps the cleanup responsibility until admission.
    for(auto& entry:_worlds)if(entry.PlayAuthor.IsValid() && !entry.PlayPending && !Find(entry.PlayAuthor))QueuePlayback(entry,PlaybackHostAction::Stop);
    for(auto& slot:_playback)if(slot.Live && !slot.Taken){output=slot.Request;slot.Taken=true;return true;}return false;
}
bool UiService::ReadPlayback(const PlaybackHostRequest& expected,PlaybackHostRequest& output)const noexcept{
    if(expected.StructSize<sizeof(expected) || output.StructSize<sizeof(output))return false;
    std::lock_guard lock(_mutex);if(_retired)return false;
    for(const auto& slot:_playback)if(slot.Live && slot.Request.Request==expected.Request && slot.Request.AuthorWorld==expected.AuthorWorld &&
        slot.Request.RuntimeWorld==expected.RuntimeWorld && slot.Request.Action==expected.Action){
            output=slot.Request;
            if(slot.Request.Action==PlaybackHostAction::Play){const auto author=std::find_if(_worlds.begin(),_worlds.end(),[&](const auto& entry){return entry.Handle==slot.Request.AuthorWorld;});if(author==_worlds.end() || author->Domain.expired())output.Cancelled=1;}
            return true;
        }return false;
}
bool UiService::PublishPlayback(const PlaybackHostOutcome& outcome)noexcept{
    if(outcome.StructSize<sizeof(outcome) || outcome.Expected.StructSize<sizeof(outcome.Expected) || outcome.Completed>1 ||
        !std::memchr(outcome.Name,0,sizeof(outcome.Name)))return false;
    try{
        std::lock_guard lock(_mutex);if(_retired)return false;
        auto slot=std::find_if(_playback.begin(),_playback.end(),[&](const auto& value){return value.Live && value.Taken && value.Request.Request==outcome.Expected.Request &&
            value.Request.AuthorWorld==outcome.Expected.AuthorWorld && value.Request.RuntimeWorld==outcome.Expected.RuntimeWorld && value.Request.Action==outcome.Expected.Action;});
        if(slot==_playback.end())return false;
        auto* author=Find(slot->Request.AuthorWorld);
        if(slot->Request.Action==PlaybackHostAction::Play && outcome.Completed){
            if(slot->Request.Cancelled || !author || author->PlayPending!=slot->Request.Request)return false;
            auto* running=Find(outcome.RuntimeWorld);if(!running || running->Domain.expired() || running->Handle==author->Handle || running->PlayAuthor.IsValid() ||
                running->Revision==std::numeric_limits<std::uint64_t>::max())return false;
            std::string title=author->DocumentName.empty()?std::string(outcome.Name):author->DocumentName;title+=" (Play)";
            std::string path=author->DocumentPath;
            running->DocumentName.swap(title);running->DocumentPath.swap(path);running->DocumentOpen=true;
            running->PlayAuthor=author->Handle;running->Mode=SimulationMode::Running;++running->Revision;author->PlayRuntime=running->Handle;author->PlayPending=0;
            if(_selected==author->Handle){_selected=running->Handle;_selectedProjectFile.reset();}
        }else if(slot->Request.Action==PlaybackHostAction::Stop && outcome.Completed){
            if(author){author->PlayRuntime={};author->PlayPending=0;
                if(_selected==slot->Request.RuntimeWorld || !_selected.IsValid())_selected=author->Handle;
            }
            if(auto* running=Find(slot->Request.RuntimeWorld)){running->PlayPending=0;running->PlayAuthor={};}
        }else {
            if(author && author->PlayPending==slot->Request.Request)author->PlayPending=0;
            if(auto* running=Find(slot->Request.RuntimeWorld);running && running->PlayPending==slot->Request.Request)running->PlayPending=0;
        }
        *slot={};return true;
    }catch(...){return false;}
}
bool UiService::PlaybackRetirementReady()const noexcept{
    std::lock_guard lock(_mutex);
    return std::none_of(_playback.begin(),_playback.end(),[](const auto& slot){return slot.Live;}) &&
        std::none_of(_worlds.begin(),_worlds.end(),[](const auto& entry){return entry.PlayRuntime.IsValid() || entry.PlayAuthor.IsValid();});
}
bool UiService::PlaybackPending(WorldHandle world)noexcept{
    std::lock_guard lock(_mutex);const auto* entry=Find(world);if(!entry)return false;
    if(entry->PlayPending)return true;
    const auto* runtime=Find(entry->PlayRuntime);return runtime && runtime->PlayPending;
}

bool UiService::ReadSimulationState(WorldHandle world, SimulationState& state) noexcept {
    if (state.StructSize < sizeof(SimulationState)) return false;
    std::lock_guard lock(_mutex);
    const auto* entry = Find(world);
    if (_retired || !entry || entry->Domain.expired()) return false;
    state = {sizeof(SimulationState), entry->Mode, entry->Revision,
             entry->StepPending ? 1u : 0u, world == _selected ? 1u : 0u,
             entry->PlayPending || entry->PlayRuntime.IsValid() || entry->PlayAuthor.IsValid() ? 1u : 0u,0};
    return true;
}

bool UiService::RequestSimulation(WorldHandle world, SimulationIntent intent,
                                  std::uint64_t expectedRevision) noexcept {
    std::lock_guard lock(_mutex);
    auto* entry = Find(world);
    if (_retired || world != _selected || !entry || entry->Domain.expired() ||
        !expectedRevision || entry->Revision != expectedRevision) return false;
    SimulationAction action;
    switch (intent) {
    case SimulationIntent::Play: action = SimulationAction::Play; break;
    case SimulationIntent::Pause: action = SimulationAction::Pause; break;
    case SimulationIntent::Stop: action = SimulationAction::Stop; break;
    case SimulationIntent::Step:
        if (entry->StepPending) return false;
        action = SimulationAction::Step;
        break;
    default: return false;
    }
    return ApplyAction(*entry, action);
}

bool UiService::ApplyAction(Entry& value, SimulationAction action) noexcept {
    auto* entry = &value;
    if(_playbackHost){
        if(entry->PlayRuntime.IsValid())if(auto* running=Find(entry->PlayRuntime))return ApplyAction(*running,action);
        if(entry->PlayPending){
            if(action==SimulationAction::Stop)for(auto& slot:_playback)if(slot.Live && slot.Request.Request==entry->PlayPending && slot.Request.Action==PlaybackHostAction::Play){slot.Request.Cancelled=1;return true;}
            return false;
        }
        if(action==SimulationAction::Play && entry->Mode==SimulationMode::Stopped && !entry->PlayAuthor.IsValid())return QueuePlayback(*entry,PlaybackHostAction::Play);
        if(action==SimulationAction::Stop && entry->PlayAuthor.IsValid())return QueuePlayback(*entry,PlaybackHostAction::Stop);
        if(!entry->PlayAuthor.IsValid() && action!=SimulationAction::Stop)return false;
    }
    const auto world = entry->Handle;
    if (action == SimulationAction::Step) {
        if (entry->Mode != SimulationMode::Paused) return false;
        entry->StepPending = true;
        if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_GATE_TRACE")) {
            if (auto* trace = std::fopen(path, "a")) {
                std::fprintf(trace, "action %u %u %u %u %llu\n", world.Index,
                    world.Generation, static_cast<unsigned>(action),
                    static_cast<unsigned>(entry->Mode),
                    static_cast<unsigned long long>(entry->Revision));
                std::fclose(trace);
            }
        }
        return true;
    }
    SimulationMode next;
    switch (action) {
    case SimulationAction::Play: next = SimulationMode::Running; break;
    case SimulationAction::Pause: next = SimulationMode::Paused; break;
    case SimulationAction::Stop: next = SimulationMode::Stopped; break;
    default: return false;
    }
    if (entry->Mode != next) {
        if (entry->Revision == std::numeric_limits<std::uint64_t>::max()) return false;
        entry->Mode = next;
        ++entry->Revision;
    }
    entry->StepPending = false;
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_GATE_TRACE")) {
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "action %u %u %u %u %llu\n", world.Index,
                world.Generation, static_cast<unsigned>(action),
                static_cast<unsigned>(entry->Mode),
                static_cast<unsigned long long>(entry->Revision));
            std::fclose(trace);
        }
    }
    return true;
}

bool UiService::ReadTickGate(WorldHandle world,
                             SimulationTickGate& gate) noexcept {
    std::lock_guard lock(_mutex);
    if (_retired) return false;
    auto* entry = Find(world);
    if (!entry) return false;
    gate.Mode = entry->Mode;
    gate.Advance = !entry->PlayPending && (entry->Mode == SimulationMode::Running ||
        (entry->Mode == SimulationMode::Paused && entry->StepPending));
    gate.TransitionRevision = entry->Revision;
    entry->StepPending = false;
    if (const auto* path = std::getenv("TYE_TEST_STAGE2_EDITOR_GATE_TRACE")) {
        if (auto* trace = std::fopen(path, "a")) {
            std::fprintf(trace, "gate %u %u %llu %u %u %llu\n", world.Index,
                world.Generation,
                static_cast<unsigned long long>(++entry->GateSequence),
                static_cast<unsigned>(gate.Mode), gate.Advance,
                static_cast<unsigned long long>(gate.TransitionRevision));
            std::fclose(trace);
        }
    } else ++entry->GateSequence;
    return true;
}

bool UiService::TakeDirectoryPanelRequest(
    DirectoryPanelRequest& request) noexcept {
    if (request.StructSize < sizeof(DirectoryPanelRequest)) return false;
    std::lock_guard lock(_mutex);
    if (_retired || _treeDirectoryTaken) return false;
    const bool tree = !_requestedDirectory;
    const auto& pending = tree ? _treeDirectoryRequest : _requestedDirectory;
    if (!pending) return false;
    const auto& path = *pending;
    if (path.size() > MaxDirectoryPanelPathBytes) return false;
    request.Size = static_cast<std::uint32_t>(path.size());
    std::copy(path.begin(), path.end(), request.Directory);
    request.Directory[request.Size] = '\0';
    if (tree) _treeDirectoryTaken = true;
    else _requestedDirectory.reset();
    return true;
}

bool UiService::PublishDirectoryPanel(
    const DirectoryPanelInput& input) noexcept {
    const auto rejectListing = [&]() noexcept {
        std::lock_guard lock(_mutex);
        if (_treeDirectoryTaken) {
            _treeDirectoryTaken = false;
            _treeDirectoryRequest.reset();
        }
        return false;
    };
    const auto validText = [](DirectoryPanelText text) {
        return text.Size <= MaxDirectoryPanelPathBytes &&
            (text.Size == 0 || text.Data != nullptr) &&
            (text.Size == 0 || std::string_view(text.Data, text.Size).find('\0') ==
                std::string_view::npos);
    };
    if (input.StructSize < sizeof(DirectoryPanelInput) ||
        !validText(input.Heading) || !validText(input.Directory) ||
        !validText(input.Error) ||
        input.EntryCount > MaxDirectoryPanelEntries ||
        (input.EntryCount != 0 && input.Entries == nullptr)) return rejectListing();
    try {
        auto next = std::make_shared<DirectoryPanelSnapshot>();
        if (input.Heading.Size)
            next->Heading.assign(input.Heading.Data, input.Heading.Size);
        if (input.Directory.Size)
            next->Directory.assign(input.Directory.Data, input.Directory.Size);
        if (input.Error.Size)
            next->Error.assign(input.Error.Data, input.Error.Size);
        next->Entries.reserve(input.EntryCount);
        for (std::uint32_t i = 0; i < input.EntryCount; ++i) {
            const auto& entry = input.Entries[i];
            if (!validText(entry.Path) || !validText(entry.Name) ||
                entry.Path.Size == 0 || entry.Name.Size == 0 ||
                entry.Kind > DirectoryPanelEntryKind::Other) return rejectListing();
            DirectoryPanelEntry copied;
            copied.Path.assign(entry.Path.Data, entry.Path.Size);
            copied.Name.assign(entry.Name.Data, entry.Name.Size);
            copied.Kind = entry.Kind;
            next->Entries.push_back(std::move(copied));
        }
        std::lock_guard lock(_mutex);
        if (_retired) return false;
        // The Host serves one copied directory request at a time. A disclosure
        // read shares that provider but does not change the file grid or selection.
        if (_treeDirectoryTaken) {
            const bool matches = _treeDirectoryRequest && *_treeDirectoryRequest == next->Directory;
            _treeDirectoryTaken = false;
            _treeDirectoryRequest.reset();
            if (matches) _directoryTree = std::move(next);
            return matches;
        }
        if (_selectedProjectFile) {
            const auto found = std::find_if(next->Entries.begin(), next->Entries.end(),
                [&](const DirectoryPanelEntry& entry) {
                    return entry.Kind == DirectoryPanelEntryKind::File &&
                        entry.Path == _selectedProjectFile->Path;
                });
            if (!_directoryPanel ||
                _directoryPanel->Heading != next->Heading ||
                _selectedProjectFile->Directory != next->Directory ||
                found == next->Entries.end()) {
                _selectedProjectFile.reset();
            } else {
                _selectedProjectFile = std::make_shared<SelectedProjectFile>(
                    SelectedProjectFile{found->Name, found->Path,
                                        next->Directory});
            }
        }
        _directoryPanel = std::move(next);
        return true;
    } catch (...) {
        return rejectListing();
    }
}

bool UiService::RequestDirectoryPanel(std::string_view directory) noexcept {
    if (directory.size() > MaxDirectoryPanelPathBytes ||
        directory.find('\0') != std::string_view::npos) return false;
    try {
        std::lock_guard lock(_mutex);
        if (_retired) return false;
        _requestedDirectory = std::string(directory);
        if (!_directoryPanel || _directoryPanel->Directory != directory)
            _selectedProjectFile.reset();
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const DirectoryPanelSnapshot>
UiService::ReadDirectoryPanel() const noexcept {
    std::lock_guard lock(_mutex);
    return _retired ? nullptr : _directoryPanel;
}

bool UiService::RequestDirectoryTree(std::string_view directory) noexcept {
    if (directory.size() > MaxDirectoryPanelPathBytes ||
        directory.find('\0') != std::string_view::npos) return false;
    try {
        std::lock_guard lock(_mutex);
        if (_retired || _treeDirectoryRequest) return false;
        _treeDirectoryRequest = std::string(directory);
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const DirectoryPanelSnapshot>
UiService::ReadDirectoryTree() const noexcept {
    std::lock_guard lock(_mutex);
    return _retired ? nullptr : _directoryTree;
}

bool UiService::RequestOpenProjectFile(std::string_view path) noexcept {
    try {
        std::lock_guard lock(_mutex);
        if (_retired || !_directoryPanel || _fileOpenInFlight || path.empty() ||
            path.size() > MaxDirectoryPanelPathBytes || path.find('\0') != std::string_view::npos ||
            _fileOpenSequence == std::numeric_limits<std::uint64_t>::max()) return false;
        const auto found = std::find_if(_directoryPanel->Entries.begin(),
            _directoryPanel->Entries.end(), [&](const auto& entry) {
                return entry.Path == path && entry.Kind == DirectoryPanelEntryKind::File;
            });
        if (found == _directoryPanel->Entries.end()) return false;
        auto status = std::make_shared<ProjectFileOpenStatus>();
        status->Path = path;
        status->Pending = true;
        ProjectFileOpenRequest request;
        request.RequestId = ++_fileOpenSequence;
        request.PathSize = static_cast<std::uint32_t>(path.size());
        std::copy(path.begin(), path.end(), request.Path);
        _fileOpenStatus = std::move(status);
        _pendingFileOpen = request;
        _fileOpenInFlight = true;
        return true;
    } catch (...) { return false; }
}

bool UiService::TakeProjectFileOpen(ProjectFileOpenRequest& request) noexcept {
    if (request.StructSize < sizeof(request)) return false;
    std::lock_guard lock(_mutex);
    if (_retired || !_pendingFileOpen) return false;
    request = *_pendingFileOpen;
    _pendingFileOpen.reset();
    return true;
}

bool UiService::PublishProjectFileOpen(const ProjectFileOpenOutcome& outcome) noexcept {
    try {
        if (outcome.StructSize < sizeof(outcome) || outcome.Opened > 1 ||
            outcome.Error.Size > 1024 || (outcome.Error.Size && !outcome.Error.Data)) return false;
        std::lock_guard lock(_mutex);
        if (_retired || !_fileOpenInFlight || outcome.RequestId != _fileOpenSequence) return false;
        auto status = std::make_shared<ProjectFileOpenStatus>(*_fileOpenStatus);
        status->Pending = false;
        if (outcome.Error.Size) status->Error.assign(outcome.Error.Data, outcome.Error.Size);
        if (outcome.Opened) {
            auto* entry = Find(outcome.World);
            auto domain = entry ? entry->Domain.lock() : nullptr;
            if (!domain) return false;
            SnapshotInfo info;
            WindowSnapshot viewport;
            if (!ReadWorldViewport(*domain, info, viewport)) return false;
            auto documentPath = status->Path;
            const auto slash = documentPath.find_last_of('/');
            auto documentName = documentPath.substr(slash == std::string::npos ? 0 : slash + 1);
            if (domain->SubmitWindowAction(info.Stamp, viewport.Id,
                    viewport.Open ? ButtonEvent::Action::FocusWindow
                                   : ButtonEvent::Action::ReopenWindow) != Ok) return false;
            entry->DocumentPath = std::move(documentPath);
            entry->DocumentName = std::move(documentName);
            entry->DocumentOpen = true;
            entry->DocumentFocusSerial = ++_documentFocusSerial;
            _selected = outcome.World;
            _selectedProjectFile.reset();
        }
        _fileOpenStatus = std::move(status);
        _pendingFileOpen.reset();
        _fileOpenInFlight = false;
        return true;
    } catch (...) { return false; }
}

std::shared_ptr<const ProjectFileOpenStatus> UiService::ReadProjectFileOpenStatus() const noexcept {
    std::lock_guard lock(_mutex);
    return _fileOpenStatus;
}

bool UiService::SelectProjectFile(std::string_view path) noexcept {
    try {
        std::lock_guard lock(_mutex);
        if (_retired || !_directoryPanel || !_directoryPanel->Error.empty())
            return false;
        const auto found = std::find_if(_directoryPanel->Entries.begin(),
            _directoryPanel->Entries.end(), [&](const DirectoryPanelEntry& entry) {
                return entry.Path == path &&
                    entry.Kind == DirectoryPanelEntryKind::File;
            });
        if (found == _directoryPanel->Entries.end()) return false;
        if(_selectedProjectFile && _selectedProjectFile->Path==path){
            if(const auto* entry=Find(_selected)){auto domain=entry->Domain.lock();if(!domain || !domain->AcceptsInput())return false;}
            return true;
        }
        if(_projectSelectionRevision==std::numeric_limits<std::uint64_t>::max())return false;
        auto selection=std::make_shared<SelectedProjectFile>(
            SelectedProjectFile{found->Name, found->Path, _directoryPanel->Directory});
        // The project decides whether/how this file has a domain inspector.
        // A failed bounded delivery leaves the prior selection intact.
        if (const auto* entry=Find(_selected)) if (auto domain=entry->Domain.lock()) {
            if (path.size()<=MaxTextBytes && domain->SubmitProjectFileSelection(
                    {path.data(),static_cast<std::uint32_t>(path.size())})!=Ok) return false;
        }
        _selectedProjectFile=std::move(selection);
        ++_projectSelectionRevision;
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const SelectedProjectFile>
UiService::ReadSelectedProjectFile() const noexcept {
    std::lock_guard lock(_mutex);
    return _retired ? nullptr : _selectedProjectFile;
}

void UiService::ClearProjectSelection() noexcept {
    std::lock_guard lock(_mutex);
    if(_selectedProjectFile && _projectSelectionRevision!=std::numeric_limits<std::uint64_t>::max())++_projectSelectionRevision;
    _selectedProjectFile.reset();
    _projectAuthor.reset();_projectAuthorPath.clear();
}

bool UiService::ReadProjectAuthorSelection(ProjectAuthorSelection& output)const noexcept {
    std::lock_guard lock(_mutex);
    if(_retired || output.StructSize<sizeof(output))return false;
    ProjectAuthorSelection selection;selection.Revision=_projectSelectionRevision;
    if(_selectedProjectFile){if(_selectedProjectFile->Path.size()>=sizeof(selection.Path))return false;std::memcpy(selection.Path,_selectedProjectFile->Path.data(),_selectedProjectFile->Path.size());}
    output=selection;return true;
}
bool UiService::PublishProjectAuthor(const ProjectAuthorSelection& selection,const std::shared_ptr<World>& domain)noexcept {
    try {
        if(!domain || selection.StructSize<sizeof(selection) || selection.Reserved || !std::memchr(selection.Path,0,sizeof(selection.Path)))return false;
        SnapshotInfo info;if(!domain->AcceptsInput() || domain->Describe(&info)!=Ok || info.Stamp.World.IsValid())return false;
        std::string path(selection.Path);
        std::lock_guard lock(_mutex);
        if(_retired || selection.Revision!=_projectSelectionRevision || path!=(_selectedProjectFile?_selectedProjectFile->Path:std::string{}))return false;
        _projectAuthorPath=std::move(path);_projectAuthorRevision=selection.Revision;_projectAuthor=domain;return true;
    }catch(...){return false;}
}
std::shared_ptr<World> UiService::ReadProjectAuthor()const noexcept {
    std::lock_guard lock(_mutex);
    return !_retired && _projectAuthorRevision==_projectSelectionRevision &&
        _projectAuthorPath==(_selectedProjectFile?_selectedProjectFile->Path:std::string{})?_projectAuthor:nullptr;
}
bool UiService::RegisterProjectAuthorState(const std::shared_ptr<World>& domain)noexcept{
    SnapshotInfo info;if(!domain || domain->Describe(&info)!=Ok || info.Stamp.World.IsValid() || !info.Stamp.Owner.IsValid())return false;
    std::lock_guard lock(_mutex);if(_retired)return false;
    for(auto& entry:_projectAuthorStates)if(auto previous=entry.lock()){
        SnapshotInfo old;if(previous==domain || (previous->Describe(&old)==Ok && old.Stamp.Owner.Module==info.Stamp.Owner.Module)){entry=domain;return true;}}
    for(auto& entry:_projectAuthorStates)if(entry.expired()){entry=domain;return true;}
    return false;
}
AuthorState UiService::ReadAuthorState()const noexcept{
    std::lock_guard lock(_mutex);if(_retired)return {};
    AuthorState state;
    state.Pending=std::any_of(_playback.begin(),_playback.end(),[](const auto& slot){return slot.Live;});
    for(const auto& entry:_projectAuthorStates)if(auto domain=entry.lock()){
        const auto next=domain->ReadAuthorState();state.Unsaved|=next.Unsaved;state.Pending|=next.Pending;}
    for(const auto& entry:_worlds)if(auto domain=entry.Domain.lock()){
        const auto next=domain->ReadAuthorState();state.Unsaved|=next.Unsaved;state.Pending|=next.Pending;}
    return state;
}
bool UiService::SelectAuthorFile(const ProjectAuthorSelection& expected,std::string_view path)noexcept{
    try{
        if(path.empty() || path.size()>MaxDirectoryPanelPathBytes || path.find('\0')!=path.npos || expected.StructSize<sizeof(expected) || !std::memchr(expected.Path,0,sizeof(expected.Path)))return false;
        const auto slash=path.find_last_of('/');
        auto selection=std::make_shared<SelectedProjectFile>(SelectedProjectFile{std::string(slash==path.npos?path:path.substr(slash+1)),std::string(path),std::string(slash==path.npos?std::string_view{}:path.substr(0,slash))});
        std::lock_guard lock(_mutex);
        if(_retired || expected.Revision!=_projectSelectionRevision || std::string_view(expected.Path)!=(_selectedProjectFile?_selectedProjectFile->Path:std::string{}) || _projectSelectionRevision==UINT64_MAX)return false;
        if (path.ends_with(".pass.json")) _requestedDirectory=selection->Directory;
        _selectedProjectFile=std::move(selection);++_projectSelectionRevision;return true;
    }catch(...){return false;}
}

bool UiService::RequestProjectBuild(std::string_view description) noexcept {
    try {
        BuildPanelAction action{};
        if (description.size() >= sizeof(action.Description) || description.find('\0') != description.npos)
            return false;
        std::copy(description.begin(), description.end(), action.Description);
        std::lock_guard lock(_mutex);
        if (_retired || !_buildPanel || !_buildPanel->CanStart ||
            _buildActionInFlight) return false;
        auto pending = std::make_shared<BuildPanelSnapshot>(*_buildPanel);
        pending->CanStart = false;
        _buildPanel = std::move(pending);
        _pendingBuildAction = action;
        _buildActionInFlight = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool UiService::RequestWorldBuild(WorldHandle world, BuildPanelActionKind trigger) noexcept {
    if (!world.IsValid() ||
        (trigger != BuildPanelActionKind::WorldFocus && trigger != BuildPanelActionKind::WorldBuild))
        return false;
    try {
        std::lock_guard lock(_mutex);
        const auto* entry = Find(world);
        if (_retired || !entry || !entry->DocumentOpen || entry->Domain.expired())
            return false;
        const bool supersedesFocus = _pendingBuildAction &&
            _pendingBuildAction->Kind == BuildPanelActionKind::WorldFocus;
        if (!supersedesFocus && (_pendingBuildAction || _buildActionInFlight))
            return false;
        BuildPanelAction action{};
        action.Kind = trigger;
        action.World = world;
        _pendingBuildAction = action;
        _buildActionInFlight = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool UiService::RequestProjectBuildCancel() noexcept {
    try {
        std::lock_guard lock(_mutex);
        if (_retired || !_buildPanel || !_buildPanel->CanCancel ||
            _buildActionInFlight) return false;
        auto pending = std::make_shared<BuildPanelSnapshot>(*_buildPanel);
        pending->CanCancel = false;
        _buildPanel = std::move(pending);
        BuildPanelAction action{};
        action.Kind = BuildPanelActionKind::Cancel;
        _pendingBuildAction = action;
        _buildActionInFlight = true;
        return true;
    } catch (...) {
        return false;
    }
}

bool UiService::TakeProjectBuildAction(BuildPanelAction& action) noexcept {
    if (action.StructSize < sizeof(BuildPanelAction)) return false;
    std::lock_guard lock(_mutex);
    if (_retired || !_pendingBuildAction) return false;
    action = *_pendingBuildAction;
    _pendingBuildAction.reset();
    return true;
}

bool UiService::PublishProjectBuildPanel(const BuildPanelInput& input) noexcept {
    const auto validText = [](BuildPanelText text) {
        return text.Size <= MaxBuildPanelTextBytes &&
            (text.Size == 0 || text.Data != nullptr) &&
            (text.Size == 0 || std::string_view(text.Data, text.Size).find('\0') ==
                std::string_view::npos);
    };
    if (input.StructSize < sizeof(BuildPanelInput) ||
        input.CanStart > 1 || input.CanCancel > 1 ||
        input.Phase > BuildPanelPhase::Cancelled || input.HasExitCode > 1 ||
        !validText(input.ActiveArtifact) ||
        !validText(input.DiagnosticCode) ||
        !validText(input.DiagnosticMessage) ||
        !validText(input.ErrorCode) ||
        !validText(input.ErrorMessage)) return false;
    try {
        auto next = std::make_shared<BuildPanelSnapshot>();
        next->CanStart = input.CanStart != 0;
        next->CanCancel = input.CanCancel != 0;
        next->Phase = input.Phase;
        const auto copy = [](std::string& target, BuildPanelText source) {
            if (source.Size) target.assign(source.Data, source.Size);
        };
        copy(next->ActiveArtifact, input.ActiveArtifact);
        copy(next->DiagnosticCode, input.DiagnosticCode);
        copy(next->DiagnosticMessage, input.DiagnosticMessage);
        copy(next->ErrorCode, input.ErrorCode);
        copy(next->ErrorMessage, input.ErrorMessage);
        if (input.HasExitCode) next->ExitCode = input.ExitCode;
        std::lock_guard lock(_mutex);
        if (_retired) return false;
        _buildPanel = std::move(next);
        _buildActionInFlight = false;
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const BuildPanelSnapshot>
UiService::ReadProjectBuildPanel() const noexcept {
    std::lock_guard lock(_mutex);
    return _retired ? nullptr : _buildPanel;
}

bool UiService::ReadProjectBuildPanel(BuildPanelSnapshotSink& sink) const noexcept {
    if (sink.StructSize < sizeof(sink) || !sink.SetSnapshot) return false;
    const auto snapshot = ReadProjectBuildPanel();
    if (!snapshot) return false;
    const auto view = [](const std::string& text) {
        return BuildPanelText{text.data(), text.size()};
    };
    BuildPanelInput input{};
    input.CanStart = snapshot->CanStart;
    input.CanCancel = snapshot->CanCancel;
    input.Phase = snapshot->Phase;
    input.ActiveArtifact = view(snapshot->ActiveArtifact);
    input.DiagnosticCode = view(snapshot->DiagnosticCode);
    input.DiagnosticMessage = view(snapshot->DiagnosticMessage);
    input.ErrorCode = view(snapshot->ErrorCode);
    input.ErrorMessage = view(snapshot->ErrorMessage);
    input.HasExitCode = snapshot->ExitCode.has_value();
    input.ExitCode = snapshot->ExitCode.value_or(0);
    // The immutable snapshot is kept alive, and no service lock covers user code.
    return sink.SetSnapshot(sink.Context, &input) != 0;
}

bool UiService::ReadConsolePanelRequest(
    ConsolePanelRequest& request) const noexcept {
    std::lock_guard lock(_mutex);
    if (_retired || request.StructSize < sizeof(ConsolePanelRequest))
        return false;
    request = ConsolePanelRequest{};
    request.FromRevision = _consoleCursor;
    return true;
}

bool UiService::PublishConsolePanel(
    const ConsolePanelBatchInput& input) noexcept {
    const auto validText = [](ConsolePanelText text, std::size_t maximum) {
        return text.Size <= maximum &&
            (text.Size == 0 || text.Data != nullptr) &&
            (text.Size == 0 ||
             std::string_view(text.Data, text.Size).find('\0') ==
                 std::string_view::npos);
    };
    if (input.StructSize < sizeof(ConsolePanelBatchInput) ||
        input.EventCount > MaxConsoleBatchEvents ||
        (input.EventCount != 0 && input.Events == nullptr) ||
        input.FromRevision == 0 || input.OldestRevision == 0 ||
        input.NextRevision < input.OldestRevision ||
        input.RevisionGap > 1 || input.HasMore > 1 || input.Complete > 1)
        return false;
    if (input.Complete &&
        (input.ContinuationRevision < input.FromRevision ||
         input.ContinuationRevision > input.NextRevision ||
         input.HasMore !=
             static_cast<std::uint32_t>(
                 input.ContinuationRevision < input.NextRevision)))
        return false;
    std::uint64_t previous = input.FromRevision - 1;
    for (std::uint32_t index = 0; index < input.EventCount; ++index) {
        const auto& event = input.Events[index];
        if (event.Revision <= previous ||
            event.Revision >= input.NextRevision ||
            (input.Complete && event.Revision != previous + 1 &&
             !input.RevisionGap) ||
            event.Level > Severity::CoreFatal ||
            !validText(event.Code, MaxConsoleCodeBytes) ||
            event.Code.Size == 0 ||
            !validText(event.Message, MaxConsoleMessageBytes))
            return false;
        previous = event.Revision;
    }
    if (input.Complete && input.EventCount != 0 &&
        input.ContinuationRevision != previous + 1)
        return false;
    if (input.Complete && input.EventCount == 0 &&
        !input.RevisionGap &&
        input.ContinuationRevision != input.FromRevision)
        return false;
    try {
        std::lock_guard lock(_mutex);
        if (_retired || input.FromRevision != _consoleCursor ||
            _consoleRevision == std::numeric_limits<std::uint64_t>::max())
            return false;
        auto next = _consolePanel
            ? std::make_shared<ConsolePanelSnapshot>(*_consolePanel)
            : std::make_shared<ConsolePanelSnapshot>();
        next->Revision = _consoleRevision + 1;
        next->DroppedCount = input.DroppedCount;
        next->FailedEmitCount = input.FailedEmitCount;
        next->BudgetRejectedCount = input.BudgetRejectedCount;
        next->HasGap |= input.RevisionGap != 0;
        next->ReaderComplete = input.Complete != 0;
        next->HasMore = input.HasMore != 0;
        if (input.Complete) {
            for (std::uint32_t index = 0; index < input.EventCount; ++index) {
                const auto& source = input.Events[index];
                ConsolePanelEvent copied;
                copied.Revision = source.Revision;
                copied.Level = source.Level;
                copied.World = source.World;
                copied.Code.assign(source.Code.Data, source.Code.Size);
                if (source.Message.Size)
                    copied.Message.assign(source.Message.Data,
                                          source.Message.Size);
                next->Events.push_back(std::move(copied));
            }
            if (next->Events.size() > MaxConsoleRetainedEvents) {
                const auto excess = next->Events.size() -
                    MaxConsoleRetainedEvents;
                next->Events.erase(next->Events.begin(),
                                   next->Events.begin() + excess);
                next->DisplayOverwrittenCount =
                    excess > std::numeric_limits<std::uint64_t>::max() -
                                 next->DisplayOverwrittenCount
                        ? std::numeric_limits<std::uint64_t>::max()
                        : next->DisplayOverwrittenCount + excess;
            }
            next->NextEventRevision = input.ContinuationRevision;
        }
        next->InfoCount = 0;
        next->WarningCount = 0;
        next->ErrorCount = 0;
        for (const auto& event : next->Events) {
            if (event.Level == Severity::Info) ++next->InfoCount;
            else if (event.Level == Severity::Warning)
                ++next->WarningCount;
            else ++next->ErrorCount;
        }
        if (input.Complete) {
            for (std::uint32_t index = 0; index < input.EventCount; ++index) {
                const auto& event = input.Events[index];
                if (event.Level != Severity::RecoverableError &&
                    event.Level != Severity::CoreFatal) continue;
                if (auto* entry = Find(event.World))
                    entry->RecentErrorRevision = event.Revision;
            }
        }
        if (input.Complete) _consoleCursor = input.ContinuationRevision;
        _consoleRevision = next->Revision;
        _consolePanel = std::move(next);
        return true;
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const ConsolePanelSnapshot>
UiService::ReadConsolePanel() const noexcept {
    std::lock_guard lock(_mutex);
    return _retired ? nullptr : _consolePanel;
}

bool UiService::ReadRecentErrorRevision(
    WorldHandle world, std::uint64_t& revision) const noexcept {
    std::lock_guard lock(_mutex);
    if (_retired) return false;
    const auto found = std::find_if(_worlds.begin(), _worlds.end(),
        [world](const Entry& entry) { return entry.Handle == world; });
    if (found == _worlds.end() || found->Domain.expired()) return false;
    revision = found->RecentErrorRevision;
    return true;
}

bool UiService::ClearConsolePanel() noexcept {
    try {
        std::lock_guard lock(_mutex);
        if (_retired || _consoleRevision ==
                            std::numeric_limits<std::uint64_t>::max())
            return false;
        auto next = _consolePanel
            ? std::make_shared<ConsolePanelSnapshot>(*_consolePanel)
            : std::make_shared<ConsolePanelSnapshot>();
        next->Revision = ++_consoleRevision;
        next->Events.clear();
        next->InfoCount = 0;
        next->WarningCount = 0;
        next->ErrorCount = 0;
        next->HasGap = false;
        _consolePanel = std::move(next);
        return true;
    } catch (...) {
        return false;
    }
}

void UiService::Retire() noexcept {
    std::lock_guard lock(_mutex);
    _retired = true;
    _playback={};
    _worlds.clear();
    _selected = {};
    _directoryPanel.reset();
    _requestedDirectory.reset();
    _treeDirectoryRequest.reset();
    _treeDirectoryTaken = false;
    _directoryTree.reset();
    _selectedProjectFile.reset();
    _projectAuthor.reset();_projectAuthorPath.clear();
    _projectAuthorStates={};
    _buildPanel.reset();
    _pendingFileOpen.reset();
    _fileOpenStatus.reset();
    _fileOpenInFlight = false;
    _consolePanel.reset();
    _pendingBuildAction.reset();
    _buildActionInFlight = false;
}

}  // namespace tye::editor
