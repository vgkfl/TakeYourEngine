#pragma once

#include <Editor/include/Support/tye/editor/EditorScript.hpp>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace workspace {

struct EditorHostProbe final : tye::editor::EditorScript {
    tye::WorldHandle World;

    tye::Result<void> Bind(tye::CommandBindContext& context) {
        World = context.Get<tye::WorldContext>().GetWorld();
        return tye::Result<void>::Success();
    }

    tye::CommandResult Run(tye::CommandRunContext&) noexcept {
        if (const auto* path = std::getenv("TYE_TEST_WORLD_HOST_TRACE")) {
            if (auto* file = std::fopen(path, "a")) {
                std::fprintf(file, "editor world=%u:%u\n", World.Index, World.Generation);
                std::fclose(file);
            }
        }
        return tye::CommandResult::Success();
    }
};

inline void RegisterEditorScripts(tye::EditorHost& editor) {
    tye::RuntimeHost misplaced("Wrong script host", editor.OwnerGeneration());
    auto wrong = misplaced.BeginUpdate();
    const auto rejected = wrong.Bind<tye::editor::EditorCommand<EditorHostProbe>>(
        {.Name = "Fixture.EditorCommandInRuntime"});
    if (rejected || rejected.GetError().Code() != "system_host.command_domain_mismatch")
        throw std::runtime_error("Editor command registration reached the RuntimeHost.");

    auto update = editor.BeginUpdate();
    auto command = tye::editor::BindEditorScript<EditorHostProbe>(update, {.Name = "Fixture.EditorHostProbe"});
    if (!command || !update.Commit()) throw std::runtime_error("Could not publish the editor script probe.");
}

} // namespace workspace
