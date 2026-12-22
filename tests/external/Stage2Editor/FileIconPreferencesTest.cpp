#include <Editor/base/FileIconPreferences.hpp>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <fstream>
#include <stdexcept>
#include <unistd.h>

namespace {
void Check(bool value, const char* message) { if (!value) throw std::runtime_error(std::string(message)); }
std::string Read(const std::filesystem::path& path) {
    std::ifstream stream(path); return {std::istreambuf_iterator<char>(stream), {}};
}
}
int main() {
    using namespace tye::editor;
    const auto root = std::filesystem::temp_directory_path() /
        ("tye-file-icons-" + std::to_string(getpid()));
    struct Cleanup { std::filesystem::path Path; ~Cleanup() { std::error_code error; std::filesystem::remove_all(Path, error); } } cleanup{root};
    const auto path = root / ".editor/file-icons.json";
    std::string error;
    FileIconPreferences preferences;
    Check(preferences.Load(path, error) && preferences.Rules() == DefaultFileIconRules() &&
        !std::filesystem::exists(path), "missing preferences did not preserve defaults without writing");
    auto rules = preferences.Rules();
    Check(MatchFileIconRule(rules, {"Default.world", "Default.world", DirectoryPanelEntryKind::File})->Icon ==
        ProjectIconKind::World && FileIconName(ProjectIconKind::World) == "world",
        "default .world icon rule is missing");
    rules.push_back({"*.SHADER.JSON, SHADER", ProjectIconKind::Material, {}});
    Check(NormalizeFileIconRules(rules, error), "common suffix syntax was rejected");
    Check(rules.back().Suffixes == ".shader.json .shader", "suffixes were not canonicalized");
    Check(MatchFileIconRule(rules, {"x", "Body.SHADER.JSON", DirectoryPanelEntryKind::File})->Icon == ProjectIconKind::Material,
        "longest case-insensitive suffix was not matched");
    rules.push_back({".json", ProjectIconKind::Text, {}});
    Check(MatchFileIconRule(rules, {"x", "Body.shader.json", DirectoryPanelEntryKind::File})->Icon == ProjectIconKind::Material,
        "short suffix hid the longer match");
    Check(MatchFileIconRule(rules, {"x", "Folder.cpp", DirectoryPanelEntryKind::Directory})->Icon == ProjectIconKind::Folder &&
        MatchFileIconRule(rules, {"x", "Link.cpp", DirectoryPanelEntryKind::Symlink})->Icon == ProjectIconKind::File &&
        MatchFileIconRule(rules, {"x", "foo.cpp.backup", DirectoryPanelEntryKind::File})->Icon == ProjectIconKind::File,
        "suffixes overrode directory, link, or unknown file behavior");
    auto duplicate = rules; duplicate.push_back({"CPP", ProjectIconKind::Audio, {}});
    Check(!NormalizeFileIconRules(duplicate, error) && duplicate.back().Suffixes == "CPP",
        "duplicate suffix accepted or rejected input mutated");
    auto escape = rules; escape.back().Image = "icons/../outside.png";
    Check(!NormalizeFileIconRules(escape, error), "escaping image path was accepted");
    Check(preferences.Save(rules, error), "could not save canonical rules");
    FileIconPreferences reload;
    Check(reload.Load(path, error) && reload.Rules() == rules, "JSON round trip lost rules");
    std::ofstream(path, std::ios::app) << "\n ";
    const auto changed = Read(path);
    Check(!preferences.Save(DefaultFileIconRules(), error) && Read(path) == changed && preferences.Rules() == rules,
        "external settings change was overwritten or active rules were lost");
    Check(preferences.Load(path, error), "reload did not resolve external change");
    std::string image;
    Check(preferences.ImportImage(TYE_EDITOR_ICON_FIXTURE, image, error), "could not import PNG fixture");
    FileIconRule imported{".test", ProjectIconKind::File, image};
    const auto copied = preferences.ImagePath(imported);
    Check(std::filesystem::exists(copied) && image.starts_with("icons/"), "icon was not copied into project settings");
    const auto png = Read(copied);
    auto* data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(png.data()), png.size());
    auto* source = CGImageSourceCreateWithData(data, nullptr);
    auto* rendered = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    Check(rendered && CGImageGetWidth(rendered) == 128 && CGImageGetHeight(rendered) == 128,
        "import did not produce the standard icon canvas");
    if (rendered) CGImageRelease(rendered); if (source) CFRelease(source); CFRelease(data);
    rules.push_back(imported);
    Check(preferences.Save(rules, error) && reload.Load(path, error) && reload.Rules() == rules,
        "custom icon association did not survive reload");
    std::ofstream(path) << "{bad json}";
    Check(!reload.Load(path, error) && reload.Rules() == rules, "invalid JSON destroyed active rules");
    Check(reload.Save(DefaultFileIconRules(), error), "explicit reset could not repair malformed JSON");
    Check(preferences.Load(path, error) && preferences.Rules() == DefaultFileIconRules(), "defaults were not restored");
}
