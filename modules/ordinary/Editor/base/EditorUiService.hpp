#ifndef TYE_EDITOR_UI_SERVICE_HPP
#define TYE_EDITOR_UI_SERVICE_HPP

#include "EditorWorld.hpp"

#include <Editor/include/Interface/tye/editor/EditorDirectoryPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectBuildPanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorConsolePanelApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorSimulationApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorProjectAuthorApi.hpp>
#include <Editor/include/Interface/tye/editor/EditorPlaybackHostApi.hpp>
#include <Editor/include/Support/tye/editor/LiveViewportState.hpp>

#include <array>
#include <algorithm>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tye::editor {

struct DirectoryPanelEntry final {
    std::string Path;
    std::string Name;
    DirectoryPanelEntryKind Kind = DirectoryPanelEntryKind::Other;
};

struct DirectoryPanelSnapshot final {
    std::string Heading;
    std::string Directory;
    std::vector<DirectoryPanelEntry> Entries;
    std::string Error;
};

struct SelectedProjectFile final {
    std::string Name;
    std::string Path;
    std::string Directory;
};

struct ProjectFileOpenStatus final {
    std::string Path;
    std::string Error;
    bool Pending = false;
};

struct WorldDocument final {
    WorldHandle World{};
    std::string Path;
    std::string Name;
    bool Open = false;
    std::uint64_t FocusSerial = 0;
};

struct BuildPanelSnapshot final {
    bool CanStart = false;
    bool CanCancel = false;
    BuildPanelPhase Phase = BuildPanelPhase::Idle;
    std::string ActiveArtifact;
    std::string DiagnosticCode;
    std::string DiagnosticMessage;
    std::string ErrorCode;
    std::string ErrorMessage;
    std::optional<std::int32_t> ExitCode;
};

struct ConsolePanelEvent final {
    std::uint64_t Revision = 0;
    Severity Level = Severity::Info;
    WorldHandle World;
    std::string Code;
    std::string Message;
};

struct ConsolePanelSnapshot final {
    std::vector<ConsolePanelEvent> Events;
    std::uint64_t Revision = 0;
    std::uint64_t NextEventRevision = 1;
    std::uint64_t DroppedCount = 0;
    std::uint64_t FailedEmitCount = 0;
    std::uint64_t BudgetRejectedCount = 0;
    std::uint64_t DisplayOverwrittenCount = 0;
    bool HasGap = false;
    bool HasMore = false;
    bool ReaderComplete = true;
    std::uint32_t InfoCount = 0;
    std::uint32_t WarningCount = 0;
    std::uint32_t ErrorCount = 0;
};

class UiService final {
public:
    struct PassAuthoring {
        std::mutex Mutex;
        std::vector<std::string> Types;
        std::optional<PassRequest> Pending;
        std::string Status,Pipeline;
        std::uint64_t Version=0;
        std::vector<std::pair<std::string,std::string>> Sources;
    } Passes;
    struct ProbeState {
        bool Ready=false,Pending=false,Dirty=false;
        bool Multiple=false,Edited=false;
        unsigned Selected=0,NeedsBake=0;
        ProbeSetRequest Request{};
        std::array<char,200> Message{};
    };
    bool PollProbe(WorldHandle world,const LocalProbe* current,ProbeRequest* out) noexcept {
        if(!current || !out)return false;
        ProbeSet one{};
        one.Regions[0].Data=*current;
        ProbeSetRequest next{};
        if(!PollProbeSet(world,&one,&next,false))return false;
        *out={next.Action,next.Value.Regions[0].Data};
        return true;
    }
    bool PollProbeSet(WorldHandle world,const ProbeSet* current,ProbeSetRequest* out,bool multiple=true) noexcept {
        std::lock_guard lock(_mutex);
        auto* entry=Find(world);
        if(!entry || !current || !out || !current->Count || current->Count>3)return false;
        auto& state=entry->Probe;
        if(!state.Ready || state.Multiple!=multiple) {
            state={}; state.Request.Value=*current; state.Ready=true; state.Multiple=multiple;
        }
        if(state.Request.Action==ProbeAction::None)return false;
        *out=state.Request;
        state.Request.Action=ProbeAction::None;
        return true;
    }
    void ReportProbe(WorldHandle world,const LocalProbe* current,DirectoryPanelText message,bool dirty) noexcept {
        if(!current)return;
        ProbeSet one{};
        one.Regions[0].Data=*current;
        ReportProbeSet(world,&one,message,dirty);
    }
    void ReportProbeSet(WorldHandle world,const ProbeSet* current,DirectoryPanelText message,bool dirty) noexcept {
        std::lock_guard lock(_mutex);
        auto* entry=Find(world);
        if(!entry || !current || !message.Data || !current->Count || current->Count>3)return;
        auto& state=entry->Probe;
        state.Request.Value=*current;
        state.Edited=false;
        state.NeedsBake=0;
        if(state.Selected>=current->Count)state.Selected=current->Count-1;
        state.Pending=false;
        state.Dirty=dirty;
        const auto n=std::min(message.Size,state.Message.size()-1);
        std::copy_n(message.Data,n,state.Message.data());
        state.Message[n]=0;
    }
    ProbeState Probe(WorldHandle world) noexcept {
        std::lock_guard lock(_mutex);
        auto* entry=Find(world);
        return entry?entry->Probe:ProbeState{};
    }
    void EditProbe(WorldHandle world,const ProbeState& value) noexcept {
        std::lock_guard lock(_mutex);
        auto* entry=Find(world);
        if(entry && !entry->Probe.Pending) entry->Probe=value;
    }
    explicit UiService(ModuleGenerationOwner owner) : _owner(owner) {}

    bool Register(WorldHandle world, ModuleGenerationOwner owner,
                  const std::shared_ptr<World>& domain);
    void Unregister(WorldHandle world, ModuleGenerationOwner owner) noexcept;
    std::uint32_t SceneChannel(WorldHandle world, bool enable=false) noexcept {
        std::lock_guard lock(_mutex);
        auto* entry=Find(world);
        if (!entry) return 0;
        if (enable) entry->ChannelsAvailable=true;
        return entry->ChannelsAvailable ? entry->Channel : UINT32_MAX;
    }
    void SelectChannel(WorldHandle world,std::uint32_t mode) noexcept {
        std::lock_guard lock(_mutex);
        if (auto* entry=Find(world); entry && entry->ChannelsAvailable) entry->Channel=mode;
    }
    bool IsRegistered(WorldHandle world) noexcept;
    // Editor-local directory of accepted, still-live World registrations.
    // Copies handles only; profile declarations are not selectable registrations.
    std::vector<WorldHandle> RegisteredWorlds() const;
    bool Select(WorldHandle world) noexcept;
    std::vector<WorldDocument> WorldDocuments() const;
    void DiscoverOpenWorldDocuments();
    std::shared_ptr<World> ReadOpenWorldDocument(WorldHandle world) noexcept;
    WorldHandle WorldDocumentOwner(WorldHandle world) noexcept;
    bool RecordWorldDocument(WorldHandle world, std::string_view name) noexcept;
    bool SelectWorldDocument(WorldHandle world) noexcept;
    bool CloseWorldDocument(WorldHandle world) noexcept;
    std::shared_ptr<World> Active(WorldHandle& world,
                                  SimulationMode& mode) noexcept;
    bool SetAction(WorldHandle world, SimulationAction action) noexcept;
    bool EnablePlaybackHost()noexcept;
    bool TakePlayback(PlaybackHostRequest&)noexcept;
    bool ReadPlayback(const PlaybackHostRequest&,PlaybackHostRequest&)const noexcept;
    bool PublishPlayback(const PlaybackHostOutcome&)noexcept;
    bool PlaybackRetirementReady()const noexcept;
    bool PlaybackPending(WorldHandle)noexcept;
    bool ReadTickGate(WorldHandle world, SimulationTickGate& gate) noexcept;
    bool ReadSimulationState(WorldHandle world, SimulationState& state) noexcept;
    bool RequestSimulation(WorldHandle world, SimulationIntent intent,
                           std::uint64_t expectedRevision) noexcept;
    bool TakeDirectoryPanelRequest(DirectoryPanelRequest& request) noexcept;
    bool PublishDirectoryPanel(const DirectoryPanelInput& input) noexcept;
    bool RequestDirectoryPanel(std::string_view directory) noexcept;
    std::shared_ptr<const DirectoryPanelSnapshot> ReadDirectoryPanel() const noexcept;
    bool RequestDirectoryTree(std::string_view directory) noexcept;
    std::shared_ptr<const DirectoryPanelSnapshot> ReadDirectoryTree() const noexcept;
    bool SelectProjectFile(std::string_view path) noexcept;
    bool RequestOpenProjectFile(std::string_view path) noexcept;
    bool TakeProjectFileOpen(ProjectFileOpenRequest& request) noexcept;
    bool PublishProjectFileOpen(const ProjectFileOpenOutcome& outcome) noexcept;
    std::shared_ptr<const ProjectFileOpenStatus> ReadProjectFileOpenStatus() const noexcept;
    std::shared_ptr<const SelectedProjectFile>
    ReadSelectedProjectFile() const noexcept;
    void ClearProjectSelection() noexcept;
    bool ReadProjectAuthorSelection(ProjectAuthorSelection&) const noexcept;
    bool PublishProjectAuthor(const ProjectAuthorSelection&,const std::shared_ptr<World>&) noexcept;
    std::shared_ptr<World> ReadProjectAuthor() const noexcept;
    bool RegisterProjectAuthorState(const std::shared_ptr<World>&)noexcept;
    AuthorState ReadAuthorState()const noexcept;
    bool SelectAuthorFile(const ProjectAuthorSelection&,std::string_view)noexcept;
    bool RequestProjectBuild(std::string_view description = {}) noexcept;
    bool RequestWorldBuild(WorldHandle world, BuildPanelActionKind trigger) noexcept;
    bool RequestProjectBuildCancel() noexcept;
    bool TakeProjectBuildAction(BuildPanelAction& action) noexcept;
    bool PublishProjectBuildPanel(const BuildPanelInput& input) noexcept;
    std::shared_ptr<const BuildPanelSnapshot>
    ReadProjectBuildPanel() const noexcept;
    bool ReadProjectBuildPanel(BuildPanelSnapshotSink& sink) const noexcept;
    bool ReadConsolePanelRequest(ConsolePanelRequest& request) const noexcept;
    bool PublishConsolePanel(const ConsolePanelBatchInput& input) noexcept;
    std::shared_ptr<const ConsolePanelSnapshot>
    ReadConsolePanel() const noexcept;
    bool ReadRecentErrorRevision(WorldHandle world,
                                 std::uint64_t& revision) const noexcept;
    bool ClearConsolePanel() noexcept;
    void Retire() noexcept;

private:
    struct Entry final {
        WorldHandle Handle{};
        std::weak_ptr<World> Domain;
        std::uint32_t Registrations = 0;
        SimulationMode Mode = SimulationMode::Running;
        std::uint64_t Revision = 1;
        std::uint64_t GateSequence = 0;
        std::uint64_t RecentErrorRevision = 0;
        bool StepPending = false;
        WorldHandle PlayAuthor{},PlayRuntime{};
        std::uint64_t PlayPending=0;
        std::string DocumentPath{};
        std::string DocumentName{};
        bool DocumentOpen = false;
        std::uint64_t DocumentFocusSerial = 0;
        ProbeState Probe{};
        bool ChannelsAvailable = false;
        std::uint32_t Channel = 0;
    };

    Entry* Find(WorldHandle world) noexcept;
    bool ApplyAction(Entry& entry, SimulationAction action) noexcept;
    bool QueuePlayback(Entry&,PlaybackHostAction)noexcept;
    const ModuleGenerationOwner _owner;
    mutable std::mutex _mutex;
    std::vector<Entry> _worlds;
    WorldHandle _selected{};
    std::uint64_t _documentFocusSerial = 0;
    bool _retired = false;
    struct PlaybackSlot {PlaybackHostRequest Request;bool Live=false,Taken=false;};
    std::array<PlaybackSlot,16> _playback{};
    std::uint64_t _nextPlayback=1;
    bool _playbackHost=false;
    std::shared_ptr<const DirectoryPanelSnapshot> _directoryPanel;
    std::optional<std::string> _requestedDirectory{std::string{}};
    std::optional<std::string> _treeDirectoryRequest;
    bool _treeDirectoryTaken = false;
    std::shared_ptr<const DirectoryPanelSnapshot> _directoryTree;
    std::shared_ptr<const SelectedProjectFile> _selectedProjectFile;
    std::optional<ProjectFileOpenRequest> _pendingFileOpen;
    std::shared_ptr<const ProjectFileOpenStatus> _fileOpenStatus;
    std::uint64_t _fileOpenSequence = 0;
    bool _fileOpenInFlight = false;
    std::uint64_t _projectSelectionRevision=1,_projectAuthorRevision=0;
    std::array<std::weak_ptr<World>,4> _projectAuthorStates{};
    std::string _projectAuthorPath;
    std::shared_ptr<World> _projectAuthor;
    std::shared_ptr<const BuildPanelSnapshot> _buildPanel;
    std::shared_ptr<const ConsolePanelSnapshot> _consolePanel;
    std::uint64_t _consoleCursor = 1;
    std::uint64_t _consoleRevision = 0;
    std::optional<BuildPanelAction> _pendingBuildAction;
    bool _buildActionInFlight = false;
};

}  // namespace tye::editor

#endif
