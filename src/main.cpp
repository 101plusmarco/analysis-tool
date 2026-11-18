#include "ui/AppState.h"
#include "ui/Theme.h"
#include "ui/WorkbenchShell.h"

#include <imgui.h>
#include <implot.h>
#include <raylib.h>
#include <rlImGui.h>

#include <filesystem>
#include <string>

int main() {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    InitWindow(1540, 920, "Fiskal's Analysis Tool");
    SetWindowMinSize(1080, 680);
    SetTargetFPS(60);

    rlImGuiBeginInitImGui();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr;
    fiskal::ui::loadObsidianFonts();
    rlImGuiEndInitImGui();

    ImPlot::CreateContext();
    fiskal::ui::applyObsidianTheme();

    fiskal::ui::AppState state;
    state.initWithDefaultSample();

    const Color obsidian_clear = {12, 15, 20, 255};

    while (!WindowShouldClose()) {
        // Native Raylib Drag-and-Drop ingestion (.xlsx, .csv, .tsv, .json)
        if (IsFileDropped()) {
            FilePathList dropped = LoadDroppedFiles();
            if (dropped.count > 0 && dropped.paths[0] != nullptr) {
                state.loadFileAsync(std::string(dropped.paths[0]));
            }
            UnloadDroppedFiles(dropped);
        }

        state.tick(GetFrameTime());

        BeginDrawing();
        ClearBackground(obsidian_clear);

        rlImGuiBegin();
        fiskal::ui::drawWorkbenchShell(
            state,
            static_cast<float>(GetScreenWidth()),
            static_cast<float>(GetScreenHeight()));
        rlImGuiEnd();

        EndDrawing();

        // PNG snapshot export via Raylib after frame buffer is drawn
        if (!state.pending_png_export_path.empty()) {
            const std::string out_path = state.pending_png_export_path;
            state.pending_png_export_path.clear();
            const auto parent = std::filesystem::path(out_path).parent_path();
            if (!parent.empty() && !std::filesystem::exists(parent)) {
                std::filesystem::create_directories(parent);
            }
            TakeScreenshot(out_path.c_str());
            state.setToast("Saved PNG snapshot to " + std::filesystem::path(out_path).filename().string(), false);
        }
    }

    ImPlot::DestroyContext();
    rlImGuiShutdown();
    CloseWindow();
    return 0;
}
