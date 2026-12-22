#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_gpu.h>

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {
namespace fs = std::filesystem;

struct Entry final { fs::path Path; bool Directory; };

struct CapturedFrame final {
    fs::path Path;
    std::optional<SDL_Rect> Crop;
    SDL_GPUTexture* Texture = nullptr;
    Uint32 Width = 0;
    Uint32 Height = 0;
    std::string Error;

    void Load(SDL_GPUDevice* device) {
        if (Path.empty()) return;
        @autoreleasepool {
            auto* url = [NSURL fileURLWithPath:
                [NSString stringWithUTF8String:Path.string().c_str()]];
            auto* image = (NSBitmapImageRep*)[NSBitmapImageRep imageRepWithContentsOfURL:url];
            CGImageRef sourceImage = image ? [image CGImage] : nullptr;
            if (!sourceImage) {
                Error = "Captured frame could not be opened.";
                return;
            }
            const auto sourceWidth = CGImageGetWidth(sourceImage);
            const auto sourceHeight = CGImageGetHeight(sourceImage);
            SDL_Rect region = Crop.value_or(SDL_Rect{0, 0,
                static_cast<int>(sourceWidth), static_cast<int>(sourceHeight)});
            if (region.x < 0 || region.y < 0 || region.w <= 0 || region.h <= 0 ||
                static_cast<std::size_t>(region.x) + region.w > sourceWidth ||
                static_cast<std::size_t>(region.y) + region.h > sourceHeight) {
                Error = "Captured frame crop is outside the image.";
                return;
            }
            Width = static_cast<Uint32>(region.w);
            Height = static_cast<Uint32>(region.h);
            auto* cropped = CGImageCreateWithImageInRect(sourceImage,
                CGRectMake(region.x, region.y, region.w, region.h));
            if (!cropped) {
                Error = "Captured frame crop failed.";
                return;
            }
            std::vector<Uint8> pixels(static_cast<std::size_t>(Width) * Height * 4);
            auto* colorSpace = CGColorSpaceCreateDeviceRGB();
            auto* bitmap = CGBitmapContextCreate(pixels.data(), Width, Height, 8,
                Width * 4, colorSpace,
                static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) |
                    static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Big));
            CGColorSpaceRelease(colorSpace);
            if (!bitmap) {
                CGImageRelease(cropped);
                Error = "Captured frame decode failed.";
                return;
            }
            CGContextDrawImage(bitmap, CGRectMake(0, 0, Width, Height), cropped);
            CGContextRelease(bitmap);
            CGImageRelease(cropped);

            SDL_GPUTextureCreateInfo textureInfo{};
            textureInfo.type = SDL_GPU_TEXTURETYPE_2D;
            textureInfo.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            textureInfo.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
            textureInfo.width = Width;
            textureInfo.height = Height;
            textureInfo.layer_count_or_depth = 1;
            textureInfo.num_levels = 1;
            textureInfo.sample_count = SDL_GPU_SAMPLECOUNT_1;
            Texture = SDL_CreateGPUTexture(device, &textureInfo);
            SDL_GPUTransferBufferCreateInfo transferInfo{};
            transferInfo.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            transferInfo.size = static_cast<Uint32>(pixels.size());
            auto* transfer = SDL_CreateGPUTransferBuffer(device, &transferInfo);
            if (!Texture || !transfer) {
                Error = SDL_GetError();
            } else {
                void* mapped = SDL_MapGPUTransferBuffer(device, transfer, false);
                if (!mapped) {
                    Error = SDL_GetError();
                } else {
                    std::memcpy(mapped, pixels.data(), pixels.size());
                    SDL_UnmapGPUTransferBuffer(device, transfer);
                    auto* command = SDL_AcquireGPUCommandBuffer(device);
                    auto* pass = command ? SDL_BeginGPUCopyPass(command) : nullptr;
                    if (!pass) {
                        Error = SDL_GetError();
                        if (command) SDL_CancelGPUCommandBuffer(command);
                    } else {
                        SDL_GPUTextureTransferInfo source{};
                        source.transfer_buffer = transfer;
                        SDL_GPUTextureRegion destination{};
                        destination.texture = Texture;
                        destination.w = Width;
                        destination.h = Height;
                        destination.d = 1;
                        SDL_UploadToGPUTexture(pass, &source, &destination, false);
                        SDL_EndGPUCopyPass(pass);
                        if (!SDL_SubmitGPUCommandBuffer(command))
                            Error = SDL_GetError();
                        else SDL_WaitForGPUIdle(device);
                    }
                }
            }
            if (transfer) SDL_ReleaseGPUTransferBuffer(device, transfer);
            if (!Error.empty() && Texture) {
                SDL_ReleaseGPUTexture(device, Texture);
                Texture = nullptr;
            }
        }
    }
};

struct FolderDialog final {
    std::mutex Mutex;
    std::string Path;
    std::string Error;
    bool Finished = false;
};

struct Workbench final {
    fs::path Root;
    fs::path CurrentFolder;
    fs::path Selected;
    std::vector<std::string> Log;
    std::shared_ptr<FolderDialog> Dialog;
    bool ShowHidden = false;
    bool ShowHierarchy = true;
    bool ShowInspector = true;
    bool ShowConsole = true;
    bool ProjectFront = true;
    bool SelectCapturedFrame = true;
    char Search[128]{};
    std::string IndexedQuery;
    std::vector<Entry> SearchResults;
    std::unique_ptr<fs::recursive_directory_iterator> SearchCursor;
    std::size_t SearchVisited = 0;
    std::unordered_map<std::string, std::vector<Entry>> DirectoryCache;
    float LeftWidth = 250.f;
    float RightWidth = 365.f;
    float ConsoleHeight = 240.f;

    void InvalidateProject() {
        DirectoryCache.clear();
        IndexedQuery.clear();
        SearchResults.clear();
        SearchCursor.reset();
        SearchVisited = 0;
    }

    void Open(const fs::path& path) {
        std::error_code error;
        auto root = fs::canonical(path, error);
        if (error || !fs::is_directory(root)) {
            Log.push_back("Project folder is unavailable: " + path.string());
            return;
        }
        if (fs::is_directory(root / "source" / "WorldManager") &&
            fs::is_directory(root / "sdk" / "ModuleSdk")) {
            Log.push_back("The engine source folder is not a project workspace.");
            return;
        }
        if (!fs::is_regular_file(root / ".tye/project.json", error) || error) {
            Log.push_back("Not a project workspace: " + root.string());
            return;
        }
        Root = std::move(root);
        CurrentFolder = Root;
        Selected.clear();
        Search[0] = '\0';
        InvalidateProject();
        Log.push_back("Opened project: " + Root.string());
    }

    void Choose(SDL_Window* window) {
        if (Dialog) return;
        Dialog = std::make_shared<FolderDialog>();
        auto* state = new std::shared_ptr<FolderDialog>(Dialog);
        SDL_ShowOpenFolderDialog([](void* userdata, const char* const* files, int) {
            std::unique_ptr<std::shared_ptr<FolderDialog>> owned(
                static_cast<std::shared_ptr<FolderDialog>*>(userdata));
            std::lock_guard lock((*owned)->Mutex);
            if (!files) (*owned)->Error = "Folder selection failed.";
            else if (files[0]) (*owned)->Path = files[0];
            (*owned)->Finished = true;
        }, state, window, nullptr, false);
    }

    void PollDialog() {
        if (!Dialog) return;
        std::string path, error;
        {
            std::lock_guard lock(Dialog->Mutex);
            if (!Dialog->Finished) return;
            path = std::move(Dialog->Path);
            error = std::move(Dialog->Error);
        }
        Dialog.reset();
        if (!error.empty()) Log.push_back(std::move(error));
        if (!path.empty()) Open(path);
    }

    const std::vector<Entry>& Children(const fs::path& folder) {
        const auto key = folder.generic_string();
        if (const auto found = DirectoryCache.find(key); found != DirectoryCache.end())
            return found->second;
        std::vector<Entry> entries;
        std::error_code error;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied,
                                        error), end;
             !error && it != end; it.increment(error)) {
            const auto name = it->path().filename().string();
            if (name == ".DS_Store" || name == ".git" || name == "build" ||
                name.starts_with("build-") ||
                (!ShowHidden && !name.empty() && name.front() == '.')) continue;
            std::error_code statusError;
            const auto status = it->symlink_status(statusError);
            if (statusError || fs::is_symlink(status)) continue;
            entries.push_back({it->path(), fs::is_directory(status)});
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            if (a.Directory != b.Directory) return a.Directory;
            return a.Path.filename().string() < b.Path.filename().string();
        });
        return DirectoryCache.emplace(key, std::move(entries)).first->second;
    }

    bool Navigate(const fs::path& folder) {
        if (Root.empty()) return false;
        std::error_code error;
        const auto canonical = fs::canonical(folder, error);
        if (error || !fs::is_directory(canonical)) return false;
        const auto relative = canonical.lexically_relative(Root);
        if (relative.empty() || (!relative.empty() && *relative.begin() == ".."))
            return false;
        CurrentFolder = canonical;
        return true;
    }

    static std::string Lower(std::string text) {
        for (auto& c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }

    void UpdateSearch() {
        const auto query = Lower(Search);
        if (query == IndexedQuery) return;
        IndexedQuery = query;
        SearchResults.clear();
        SearchCursor.reset();
        SearchVisited = 0;
        if (Root.empty() || query.empty()) return;
        std::error_code error;
        auto cursor = fs::recursive_directory_iterator(Root,
            fs::directory_options::skip_permission_denied, error);
        if (!error) SearchCursor =
            std::make_unique<fs::recursive_directory_iterator>(std::move(cursor));
    }

    void PumpSearch() {
        if (!SearchCursor) return;
        std::error_code error;
        const fs::recursive_directory_iterator end;
        for (std::size_t frame = 0; frame < 256 && *SearchCursor != end &&
             SearchVisited < 20000; ++frame, ++SearchVisited) {
            const auto& item = **SearchCursor;
            const auto name = item.path().filename().string();
            if (name == ".git" || name == "build" || name.starts_with("build-") ||
                (!ShowHidden && !name.empty() && name.front() == '.')) {
                if (item.is_directory(error)) SearchCursor->disable_recursion_pending();
            } else {
                const auto status = item.symlink_status(error);
                if (error) break;
                if (fs::is_symlink(status)) {
                    SearchCursor->disable_recursion_pending();
                } else if (Lower(name).find(IndexedQuery) != std::string::npos &&
                           SearchResults.size() < 512) {
                    SearchResults.push_back({item.path(), fs::is_directory(status)});
                }
            }
            if (error) break;
            SearchCursor->increment(error);
        }
        if (error || *SearchCursor == end || SearchVisited == 20000) {
            SearchCursor.reset();
            std::sort(SearchResults.begin(), SearchResults.end(),
                [](const Entry& a, const Entry& b) {
                    if (a.Directory != b.Directory) return a.Directory;
                    return a.Path.generic_string() < b.Path.generic_string();
                });
        }
    }

    void Tree(const fs::path& folder, int depth = 0) {
        if (depth > 12) return;
        for (const auto& entry : Children(folder)) {
            if (!entry.Directory) continue;
            const auto name = entry.Path.filename().string();
            ImGui::PushID(entry.Path.string().c_str());
            const auto flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                (CurrentFolder == entry.Path ? ImGuiTreeNodeFlags_Selected : 0);
            const bool open = ImGui::TreeNodeEx(name.c_str(), flags);
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                Navigate(entry.Path);
                Selected = entry.Path;
            }
            if (open) { Tree(entry.Path, depth + 1); ImGui::TreePop(); }
            ImGui::PopID();
        }
    }
};

void SetTheme() {
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = style.ChildRounding = 0;
    style.FrameRounding = style.PopupRounding = 2;
    style.WindowBorderSize = 1;
    style.WindowPadding = {9, 7};
    style.FramePadding = {5, 3};
    style.ItemSpacing = {5, 5};
    style.ScrollbarSize = 10;
    style.IndentSpacing = 14;
    const ImVec4 accent{.922f, .341f, .341f, 1};
    const ImVec4 base{.098f, .098f, .098f, 1};
    const ImVec4 surface{.125f, .125f, .125f, 1};
    const ImVec4 raised{.150f, .150f, .150f, 1};
    const ImVec4 hover{.165f, .165f, .165f, 1};
    const ImVec4 text{.812f, .812f, .812f, 1};
    const ImVec4 border{.184f, .184f, .184f, 1};
    const auto mix = [](ImVec4 a, ImVec4 b, float t) {
        return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                      a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
    };
    auto* c = style.Colors;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = mix(text, base, .62f);
    c[ImGuiCol_TextSelectedBg] = {accent.x, accent.y, accent.z, .35f};
    c[ImGuiCol_WindowBg] = base;
    c[ImGuiCol_ChildBg] = surface;
    c[ImGuiCol_PopupBg] = raised;
    c[ImGuiCol_FrameBg] = surface;
    c[ImGuiCol_FrameBgHovered] = mix(hover, accent, .12f);
    c[ImGuiCol_FrameBgActive] = mix(surface, accent, .22f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = base;
    c[ImGuiCol_MenuBarBg] = base;
    c[ImGuiCol_Header] = hover;
    c[ImGuiCol_HeaderHovered] = mix(hover, accent, .28f);
    c[ImGuiCol_HeaderActive] = mix(hover, accent, .42f);
    c[ImGuiCol_Button] = surface;
    c[ImGuiCol_ButtonHovered] = mix(surface, accent, .26f);
    c[ImGuiCol_ButtonActive] = mix(surface, accent, .40f);
    c[ImGuiCol_Separator] = c[ImGuiCol_Border] = border;
    c[ImGuiCol_ScrollbarBg] = {0, 0, 0, 0};
    c[ImGuiCol_ScrollbarGrab] = mix(surface, text, .14f);
    c[ImGuiCol_ScrollbarGrabHovered] = mix(surface, text, .26f);
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_Tab] = base;
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = surface;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = base;
    c[ImGuiCol_TabDimmedSelected] = surface;
    c[ImGuiCol_TabDimmedSelectedOverline] = accent;
    c[ImGuiCol_TableHeaderBg] = surface;
    c[ImGuiCol_TableRowBgAlt] = {1, 1, 1, .02f};
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrabActive] =
        c[ImGuiCol_NavCursor] = accent;
}

void BeginPanel(const char* title, ImVec2 pos, ImVec2 size) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin(title, nullptr, ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
}

void DragDivider(const char* id, ImVec2 pos, ImVec2 size, float& value,
                 float sign, float minimum, float maximum, bool vertical) {
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    ImGui::InvisibleButton("drag", size);
    if (ImGui::IsItemActive())
        value = std::clamp(value + sign * (vertical ? ImGui::GetIO().MouseDelta.y :
            ImGui::GetIO().MouseDelta.x), minimum, maximum);
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeNS :
            ImGuiMouseCursor_ResizeEW);
    ImGui::End();
}

void DrawProjectItem(Workbench& state, const Entry& entry, float tileWidth) {
    const auto name = entry.Path.filename().string();
    const auto id = entry.Path.generic_string();
    ImGui::PushID(id.c_str());
    const auto top = ImGui::GetCursorScreenPos();
    const bool selected = state.Selected == entry.Path;
    ImGui::InvisibleButton("##asset", {tileWidth - 4.f, 91.f});
    if (ImGui::IsItemClicked()) {
        state.Selected = entry.Path;
        if (entry.Directory && ImGui::IsMouseDoubleClicked(0))
            state.Navigate(entry.Path);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", id.c_str());
    auto* draw = ImGui::GetWindowDrawList();
    const auto background = selected ? IM_COL32(81, 49, 49, 255) :
        (ImGui::IsItemHovered() ? IM_COL32(43, 40, 40, 255) : IM_COL32(32, 32, 32, 255));
    draw->AddRectFilled(top, {top.x + tileWidth - 4.f, top.y + 91.f}, background, 2.f);
    const auto extension = entry.Directory ? std::string("DIR") :
        Workbench::Lower(entry.Path.extension().string());
    const bool image = extension == ".png" || extension == ".jpg" ||
        extension == ".jpeg" || extension == ".dds";
    const auto iconColor = entry.Directory ? IM_COL32(190, 147, 84, 255) :
        (image ? IM_COL32(102, 158, 163, 255) : IM_COL32(135, 138, 146, 255));
    const ImVec2 iconMin{top.x + (tileWidth - 40.f) * .5f, top.y + 12.f};
    draw->AddRectFilled(iconMin, {iconMin.x + 36.f, iconMin.y + 38.f}, iconColor, 3.f);
    const auto iconLabel = entry.Directory ? std::string("/") :
        (extension.empty() ? std::string("FILE") : extension.substr(1, 4));
    const auto iconText = ImGui::CalcTextSize(iconLabel.c_str());
    draw->AddText({iconMin.x + (36.f - iconText.x) * .5f,
                   iconMin.y + (38.f - iconText.y) * .5f},
        IM_COL32(24, 24, 24, 255), iconLabel.c_str());
    std::string label = name;
    if (ImGui::CalcTextSize(label.c_str()).x > tileWidth - 12.f) {
        while (!label.empty() && ImGui::CalcTextSize(
                (label + "...").c_str()).x > tileWidth - 12.f) {
            auto start = label.size() - 1;
            while (start &&
                   (static_cast<unsigned char>(label[start]) & 0xc0u) == 0x80u)
                --start;
            label.resize(start);
        }
        label += "...";
    }
    draw->AddText({top.x + 5.f, top.y + 61.f},
        IM_COL32(210, 210, 210, 255), label.c_str());
    ImGui::PopID();
}

void Draw(Workbench& state, SDL_Window* window, const CapturedFrame& frame) {
    state.PollDialog();
    state.PumpSearch();
    const auto display = ImGui::GetIO().DisplaySize;
    const float width = std::max(display.x, 800.f);
    const float height = std::max(display.y, 600.f);
    constexpr float menuHeight = 23.f, toolbarHeight = 38.f;
    constexpr float toolbar = menuHeight + toolbarHeight, status = 23.f, gap = 3.f;
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            if (ImGui::MenuItem("Open Project...")) state.Choose(window);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("View")) {
            if (ImGui::MenuItem("Reset Layout")) {
                state.LeftWidth = 250.f;
                state.RightWidth = 365.f;
                state.ConsoleHeight = 240.f;
                state.ShowHierarchy = state.ShowInspector = state.ShowConsole = true;
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Window")) {
            ImGui::MenuItem("Hierarchy", nullptr, &state.ShowHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &state.ShowInspector);
            ImGui::MenuItem("Project / Console", nullptr, &state.ShowConsole);
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
    state.LeftWidth = state.ShowHierarchy ?
        std::clamp(state.LeftWidth, 190.f, width * .32f) : 0.f;
    state.RightWidth = state.ShowInspector ?
        std::clamp(state.RightWidth, 245.f, width * .38f) : 0.f;
    state.ConsoleHeight = state.ShowConsole ?
        std::clamp(state.ConsoleHeight, 170.f, (height - toolbar - status) * .46f) : 0.f;
    const float centerX = state.LeftWidth + gap;
    const float centerWidth = width - centerX - state.RightWidth - gap;
    const float bodyHeight = height - toolbar - status;
    const float worldHeight = bodyHeight - state.ConsoleHeight -
        (state.ShowConsole ? gap : 0.f);

    ImGui::SetNextWindowPos({0, menuHeight});
    ImGui::SetNextWindowSize({width, toolbarHeight - gap});
    ImGui::Begin("##toolbar", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoSavedSettings);
    const auto title = state.Root.empty() ? std::string("No project") :
        state.Root.filename().string();
    ImGui::TextDisabled("%s", title.c_str());
    ImGui::SameLine(width * .44f);
    ImGui::BeginDisabled(true);
    ImGui::Button("Play"); ImGui::SameLine();
    ImGui::Button("Pause"); ImGui::SameLine();
    ImGui::Button("Step");
    ImGui::EndDisabled();
    ImGui::SameLine(width - 160.f);
    ImGui::TextDisabled("No active World");
    ImGui::End();

    if (state.ShowHierarchy) {
        BeginPanel("Hierarchy", {0, toolbar}, {state.LeftWidth, worldHeight});
        ImGui::TextDisabled("No active World");
        ImGui::SetNextItemWidth(-1);
        static char hierarchySearch[96]{};
        ImGui::BeginDisabled();
        ImGui::InputTextWithHint("##hierarchy-search", "Search entities",
            hierarchySearch, sizeof(hierarchySearch));
        ImGui::EndDisabled();
        ImGui::Separator();
        ImGui::End();
    }

    BeginPanel("World", {centerX, toolbar}, {centerWidth, worldHeight});
    bool gameView = false;
    if (ImGui::BeginTabBar("##views")) {
        if (ImGui::BeginTabItem("World")) ImGui::EndTabItem();
        const auto flags = state.SelectCapturedFrame && !frame.Path.empty() ?
            ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem("Game", nullptr, flags)) {
            gameView = true;
            ImGui::EndTabItem();
        }
        state.SelectCapturedFrame = false;
        ImGui::EndTabBar();
    }
    const auto p = ImGui::GetCursorScreenPos();
    const auto area = ImGui::GetContentRegionAvail();
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(p, {p.x + area.x, p.y + area.y}, IM_COL32(24, 24, 24, 255));
    if (gameView && frame.Texture) {
        const float scale = std::min(area.x / frame.Width, area.y / frame.Height);
        const ImVec2 size{frame.Width * scale, frame.Height * scale};
        const ImVec2 imagePos{p.x + (area.x - size.x) * .5f,
                              p.y + (area.y - size.y) * .5f};
        draw->AddImage(frame.Texture, imagePos,
            {imagePos.x + size.x, imagePos.y + size.y});
        constexpr const char* label = "Captured third-person frame - not live";
        const auto labelSize = ImGui::CalcTextSize(label);
        draw->AddRectFilled({p.x + 12, p.y + 12},
            {p.x + labelSize.x + 28, p.y + labelSize.y + 22},
            IM_COL32(15, 17, 18, 215), 2);
        draw->AddText({p.x + 20, p.y + 17}, IM_COL32(225, 225, 225, 255), label);
    } else {
        const char* empty = gameView && !frame.Error.empty() ?
            frame.Error.c_str() : "No active World";
        const auto textSize = ImGui::CalcTextSize(empty);
        draw->AddText({p.x + (area.x - textSize.x) * .5f,
                       p.y + (area.y - textSize.y) * .5f},
            IM_COL32(155, 160, 164, 255), empty);
    }
    ImGui::End();

    if (state.ShowInspector) {
    BeginPanel("Inspector", {width - state.RightWidth, toolbar},
        {state.RightWidth, bodyHeight});
    if (state.Selected.empty()) {
        ImGui::TextDisabled("No selection");
    } else {
        const auto name = state.Selected.filename().string();
        ImGui::TextWrapped("%s", name.c_str());
        ImGui::Separator();
        std::error_code error;
        const bool directory = fs::is_directory(state.Selected, error);
        ImGui::TextDisabled("TYPE");
        ImGui::TextUnformatted(directory ? "Folder" : "File");
        ImGui::Spacing(); ImGui::TextDisabled("PROJECT PATH");
        const auto relative = state.Selected.lexically_relative(state.Root).string();
        ImGui::TextWrapped("%s", relative.c_str());
        if (!directory) {
            const auto size = fs::file_size(state.Selected, error);
            if (!error) {
                ImGui::Spacing(); ImGui::TextDisabled("SIZE");
                ImGui::Text("%llu bytes", static_cast<unsigned long long>(size));
            }
        }
    }
    ImGui::End();
    }

    if (state.ShowConsole) {
    ImGui::SetNextWindowPos({0, toolbar + worldHeight + gap});
    ImGui::SetNextWindowSize({width - state.RightWidth - gap, state.ConsoleHeight});
    ImGui::Begin("##bottom", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
    if (ImGui::BeginTabBar("##bottom-tabs")) {
        if (ImGui::BeginTabItem("Project", nullptr,
                state.ProjectFront ? ImGuiTabItemFlags_SetSelected : 0)) {
            state.ProjectFront = true;
            if (state.Root.empty()) {
                ImGui::TextDisabled("No project open");
                if (ImGui::Button("Open Project...")) state.Choose(window);
            } else {
                const auto relative = state.CurrentFolder.lexically_relative(state.Root);
                const auto path = relative.empty() || relative == "." ?
                    state.Root.filename().string() :
                    state.Root.filename().string() + "/" + relative.generic_string();
                ImGui::TextDisabled("Path: %s", path.c_str());
                ImGui::SameLine();
                const float searchWidth = std::min(220.f,
                    std::max(140.f, ImGui::GetContentRegionAvail().x * .45f));
                ImGui::SetNextItemWidth(searchWidth);
                if (ImGui::InputTextWithHint("##search", "Search project...",
                        state.Search, sizeof(state.Search))) state.UpdateSearch();
                ImGui::SameLine();
                if (ImGui::SmallButton("Refresh")) {
                    state.InvalidateProject();
                    state.UpdateSearch();
                }
                ImGui::SameLine();
                if (ImGui::Checkbox("Hidden", &state.ShowHidden)) {
                    state.InvalidateProject();
                    state.UpdateSearch();
                }
                ImGui::Separator();
                const float browserHeight = ImGui::GetContentRegionAvail().y;
                const float treeWidth = std::min(200.f,
                    std::max(135.f, ImGui::GetContentRegionAvail().x * .28f));
                ImGui::BeginChild("##folders", {treeWidth, browserHeight});
                if (ImGui::Selectable(state.Root.filename().string().c_str(),
                        state.CurrentFolder == state.Root)) state.Navigate(state.Root);
                state.Tree(state.Root);
                ImGui::EndChild();
                ImGui::SameLine();
                ImGui::BeginChild("##files", {0, browserHeight});
                if (state.SearchCursor) ImGui::TextDisabled("Searching...");
                const auto& entries = state.Search[0] ? state.SearchResults :
                    state.Children(state.CurrentFolder);
                if (state.CurrentFolder != state.Root && !state.Search[0] &&
                    ImGui::SmallButton("[..]"))
                    state.Navigate(state.CurrentFolder.parent_path());
                const float tileWidth = 90.f;
                const int columns = std::max(1, static_cast<int>(
                    ImGui::GetContentRegionAvail().x / tileWidth));
                for (std::size_t i = 0; i < entries.size(); ++i) {
                    DrawProjectItem(state, entries[i], tileWidth);
                    if (static_cast<int>(i % columns) != columns - 1 &&
                        i + 1 < entries.size()) ImGui::SameLine();
                }
                ImGui::EndChild();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Console", nullptr,
                !state.ProjectFront ? ImGuiTabItemFlags_SetSelected : 0)) {
            state.ProjectFront = false;
            if (ImGui::Button("Clear")) state.Log.clear();
            ImGui::Separator();
            for (const auto& message : state.Log)
                ImGui::TextWrapped("%s", message.c_str());
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
    }

    if (state.ShowHierarchy)
        DragDivider("##left-divider", {state.LeftWidth - 2, toolbar},
            {6, worldHeight}, state.LeftWidth, 1, 190,
            width * .32f, false);
    if (state.ShowInspector)
        DragDivider("##right-divider", {width - state.RightWidth - 2, toolbar},
            {6, bodyHeight}, state.RightWidth, -1, 245,
            width * .38f, false);
    if (state.ShowConsole)
        DragDivider("##console-divider", {0, toolbar + worldHeight - 2},
            {width - state.RightWidth - gap, 8}, state.ConsoleHeight, -1, 170,
            (height - toolbar - status) * .46f, true);

    ImGui::SetNextWindowPos({0, height - status});
    ImGui::SetNextWindowSize({width, status});
    ImGui::Begin("##status", nullptr, ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextDisabled("TYE Editor preview  |  Project browser");
    ImGui::SameLine(width - 250.f);
    ImGui::TextDisabled("World / build not connected");
    ImGui::End();
}

class Preview final {
public:
    explicit Preview(CapturedFrame frame) : _frame(std::move(frame)) {}

    void Initialize() {
        if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        _sdl = true;
        _window = SDL_CreateWindow("Take Your Engine - Editor", 1440, 900,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!_window) throw std::runtime_error(SDL_GetError());
        _device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, true, "metal");
        if (!_device || !SDL_ClaimWindowForGPUDevice(_device, _window))
            throw std::runtime_error(SDL_GetError());
        _claimed = true;
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;
        io.Fonts->AddFontFromFileTTF("/System/Library/Fonts/Helvetica.ttc", 14);
        SetTheme();
        if (!ImGui_ImplSDL3_InitForSDLGPU(_window))
            throw std::runtime_error("ImGui SDL3 initialization failed");
        _platform = true;
        ImGui_ImplSDLGPU3_InitInfo info{};
        info.Device = _device;
        info.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(_device, _window);
        if (!ImGui_ImplSDLGPU3_Init(&info))
            throw std::runtime_error("ImGui GPU initialization failed");
        _renderer = true;
        _frame.Load(_device);
    }

    ~Preview() {
        if (_device) SDL_WaitForGPUIdle(_device);
        if (_frame.Texture) SDL_ReleaseGPUTexture(_device, _frame.Texture);
        if (_renderer) ImGui_ImplSDLGPU3_Shutdown();
        if (_platform) ImGui_ImplSDL3_Shutdown();
        if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
        if (_claimed) SDL_ReleaseWindowFromGPUDevice(_device, _window);
        if (_device) SDL_DestroyGPUDevice(_device);
        if (_window) SDL_DestroyWindow(_window);
        if (_sdl) SDL_Quit();
    }

    void Run(Workbench& state, int frameLimit) {
        bool running = true;
        int frames = 0;
        while (running && (frameLimit < 0 || frames < frameLimit)) {
            SDL_Event event{};
            while (SDL_PollEvent(&event)) {
                ImGui_ImplSDL3_ProcessEvent(&event);
                if (event.type == SDL_EVENT_QUIT ||
                    event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) running = false;
            }
            ImGui_ImplSDL3_NewFrame();
            ImGui_ImplSDLGPU3_NewFrame();
            ImGui::NewFrame();
            Draw(state, _window, _frame);
            ImGui::Render();
            auto* command = SDL_AcquireGPUCommandBuffer(_device);
            if (!command) throw std::runtime_error(SDL_GetError());
            SDL_GPUTexture* swapchain = nullptr;
            Uint32 width = 0, height = 0;
            if (!SDL_WaitAndAcquireGPUSwapchainTexture(command, _window,
                    &swapchain, &width, &height)) {
                SDL_CancelGPUCommandBuffer(command);
                throw std::runtime_error(SDL_GetError());
            }
            if (swapchain) {
                auto* data = ImGui::GetDrawData();
                ImGui_ImplSDLGPU3_PrepareDrawData(data, command);
                SDL_GPUColorTargetInfo target{};
                target.texture = swapchain;
                target.load_op = SDL_GPU_LOADOP_CLEAR;
                target.store_op = SDL_GPU_STOREOP_STORE;
                target.clear_color = SDL_FColor{.11f, .12f, .13f, 1};
                auto* pass = SDL_BeginGPURenderPass(command, &target, 1, nullptr);
                if (!pass) {
                    SDL_CancelGPUCommandBuffer(command);
                    throw std::runtime_error(SDL_GetError());
                }
                ImGui_ImplSDLGPU3_RenderDrawData(data, command, pass);
                SDL_EndGPURenderPass(pass);
            }
            if (!SDL_SubmitGPUCommandBuffer(command))
                throw std::runtime_error(SDL_GetError());
            ++frames;
        }
    }

private:
    CapturedFrame _frame;
    SDL_Window* _window = nullptr;
    SDL_GPUDevice* _device = nullptr;
    bool _sdl = false, _claimed = false, _platform = false, _renderer = false;
};
}  // namespace

int main(int argc, char** argv) {
    try {
        Workbench state;
        CapturedFrame frame;
        int frames = -1;
        for (int i = 1; i < argc; ++i) {
            if (std::string_view(argv[i]) == "--frames" && i + 1 < argc)
                frames = std::stoi(argv[++i]);
            else if (std::string_view(argv[i]) == "--captured-frame" && i + 1 < argc)
                frame.Path = argv[++i];
            else if (std::string_view(argv[i]) == "--captured-crop" && i + 4 < argc) {
                frame.Crop = SDL_Rect{std::stoi(argv[++i]), std::stoi(argv[++i]),
                                      std::stoi(argv[++i]), std::stoi(argv[++i])};
            }
            else state.Open(argv[i]);
        }
        Preview preview(std::move(frame));
        preview.Initialize();
        preview.Run(state, frames);
        return 0;
    } catch (const std::exception& error) {
        SDL_Log("Workbench preview failed: %s", error.what());
        return 1;
    }
}
