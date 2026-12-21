#include "data/Parsers.h"
#include "data/SampleDatasets.h"
#include "quant/CommandEngine.h"
#include "ui/AppState.h"
#include "ui/Theme.h"
#include "ui/WorkbenchShell.h"

#include <imgui.h>
#include <implot.h>
#include <raylib.h>
#include <rlImGui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace {

float queryMonitorDpiScale() {
    const Vector2 dpi = GetWindowScaleDPI();
    float scale = (dpi.y > 0.1f) ? dpi.y : ((dpi.x > 0.1f) ? dpi.x : 1.0f);
    return std::clamp(scale, 0.75f, 3.0f);
}

void fitWindowToMonitor(float dpi_scale) {
    const int mon = GetCurrentMonitor();
    const int mon_w = GetMonitorWidth(mon);
    const int mon_h = GetMonitorHeight(mon);
    if (mon_w <= 0 || mon_h <= 0) return;

    const int desired_w = static_cast<int>(std::round(1460.0f * dpi_scale));
    const int desired_h = static_cast<int>(std::round(880.0f * dpi_scale));
    const int max_w = static_cast<int>(mon_w * 0.92f);
    const int max_h = static_cast<int>(mon_h * 0.88f);

    const int win_w = std::clamp(desired_w, std::min(920, max_w), max_w);
    const int win_h = std::clamp(desired_h, std::min(600, max_h), max_h);

    SetWindowSize(win_w, win_h);

    const Vector2 mon_pos = GetMonitorPosition(mon);
    const int pos_x = static_cast<int>(mon_pos.x) + std::max(0, (mon_w - win_w) / 2);
    const int pos_y = static_cast<int>(mon_pos.y) + std::max(32, (mon_h - win_h) / 2);
    SetWindowPosition(pos_x, pos_y);

    const int min_w = std::min(static_cast<int>(std::round(880.0f * dpi_scale)), std::max(640, mon_w - 40));
    const int min_h = std::min(static_cast<int>(std::round(560.0f * dpi_scale)), std::max(480, mon_h - 80));
    SetWindowMinSize(min_w, min_h);
}

float computeEffectiveScale(float dpi_scale, float user_zoom, int screen_w) {
    // On high Windows DPI scaling with compact logical widths (e.g. 1080p @ 150% = 1280 logical px),
    // gently dampen scale so labels and panels never overflow off-screen.
    const float logical_w = (dpi_scale > 0.1f) ? (static_cast<float>(screen_w) / dpi_scale) : static_cast<float>(screen_w);
    const float viewport_fit = (logical_w > 100.0f && logical_w < 1360.0f)
                                   ? std::clamp(logical_w / 1360.0f, 0.80f, 1.0f)
                                   : 1.0f;
    return std::clamp(dpi_scale * viewport_fit * user_zoom, 0.72f, 2.75f);
}

int runHeadlessCli(const std::string& script_path,
                   const std::string& data_path,
                   const std::string& sample_name,
                   const std::string& out_log_path) {
    fiskal::data::Workbook wb;
    if (!data_path.empty()) {
        auto loaded = fiskal::data::loadWorkbookFromFile(data_path);
        if (!loaded.ok()) {
            std::cerr << "[Fiskal CLI] Failed to load dataset '" << data_path << "': " << loaded.error << "\n";
            return 1;
        }
        wb = std::move(loaded.workbook);
    } else {
        auto id = fiskal::data::SampleDatasetId::PanelEconometricsLab;
        const std::string low = fiskal::data::toLowerAscii(sample_name);
        if (low == "market") id = fiskal::data::SampleDatasetId::MultiAssetBasket;
        else if (low == "corp" || low == "corporate") id = fiskal::data::SampleDatasetId::CorporateFinancials;
        else if (low == "saas") id = fiskal::data::SampleDatasetId::SaasRevenueSeasonality;
        else if (low == "macro" || low == "yield") id = fiskal::data::SampleDatasetId::SovereignYieldMacro;
        wb = fiskal::data::createSampleDataset(id);
    }

    auto* sheet = wb.activeSheet();
    if (!sheet) {
        std::cerr << "[Fiskal CLI] Loaded workbook has no active sheet.\n";
        return 1;
    }

    std::ifstream in(script_path);
    if (!in) {
        std::cerr << "[Fiskal CLI] Unable to open script file: " << script_path << "\n";
        return 1;
    }
    std::ostringstream ss;
    ss << in.rdbuf();

    fiskal::quant::CommandSession session;
    auto res = fiskal::quant::executeScriptText(ss.str(), *sheet, session);

    if (!out_log_path.empty()) {
        std::ofstream fout(out_log_path, std::ios::binary | std::ios::trunc);
        if (fout) fout << res.text;
    }
    std::cout << res.text;
    if (!res.ok) {
        std::cerr << "[Fiskal CLI] Script aborted: " << res.error << "\n";
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::string cli_script;
    std::string cli_data;
    std::string cli_sample = "panel";
    std::string cli_out;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if ((arg == "--run" || arg == "-r") && i + 1 < argc) {
            cli_script = argv[++i];
        } else if ((arg == "--data" || arg == "-d") && i + 1 < argc) {
            cli_data = argv[++i];
        } else if ((arg == "--sample" || arg == "-s") && i + 1 < argc) {
            cli_sample = argv[++i];
        } else if ((arg == "--out" || arg == "-o") && i + 1 < argc) {
            cli_out = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Fiskal's Analysis Tool\n"
                      << "Usage:\n"
                      << "  FiskalsAnalysisTool.exe                       Launch desktop GUI\n"
                      << "  FiskalsAnalysisTool.exe --run <script.fk> [--data <file.csv|.xlsx|.dta>] [--sample panel|market|corp|saas|macro] [--out <log.txt>]\n";
            return 0;
        }
    }
    if (!cli_script.empty()) {
        return runHeadlessCli(cli_script, cli_data, cli_sample, cli_out);
    }
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT);
    InitWindow(1280, 760, "Fiskal's Analysis Tool");
    SetTargetFPS(60);

    float active_dpi = queryMonitorDpiScale();
    float user_zoom = 1.0f;
    fitWindowToMonitor(active_dpi);
    float applied_scale = computeEffectiveScale(active_dpi, user_zoom, GetScreenWidth());

    rlImGuiBeginInitImGui();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = nullptr;
    fiskal::ui::loadObsidianFonts();
    rlImGuiEndInitImGui();

    ImPlot::CreateContext();
    fiskal::ui::applyObsidianTheme(applied_scale);

    fiskal::ui::AppState state;
    state.initWithDefaultSample();

    const Color obsidian_clear = {12, 15, 20, 255};

    while (!WindowShouldClose()) {
        // Track Windows DPI changes dynamically (e.g. dragging between monitors)
        // plus Ctrl +/-/0 manual zoom adjustments.
        const float current_dpi = queryMonitorDpiScale();
        bool zoom_changed_by_user = false;
        const bool ctrl_down = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
        if (ctrl_down) {
            if (IsKeyPressed(KEY_EQUAL) || IsKeyPressed(KEY_KP_ADD)) {
                user_zoom = std::clamp(user_zoom + 0.10f, 0.75f, 1.50f);
                zoom_changed_by_user = true;
            } else if (IsKeyPressed(KEY_MINUS) || IsKeyPressed(KEY_KP_SUBTRACT)) {
                user_zoom = std::clamp(user_zoom - 0.10f, 0.75f, 1.50f);
                zoom_changed_by_user = true;
            } else if (IsKeyPressed(KEY_ZERO) || IsKeyPressed(KEY_KP_0)) {
                user_zoom = 1.0f;
                zoom_changed_by_user = true;
            }
        }

        const float desired_scale = computeEffectiveScale(current_dpi, user_zoom, GetScreenWidth());
        if (std::abs(desired_scale - applied_scale) > 0.015f) {
            active_dpi = current_dpi;
            applied_scale = desired_scale;
            fiskal::ui::applyObsidianTheme(applied_scale);
            if (zoom_changed_by_user) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "UI Scale: %.0f%% (Windows DPI %.0f%%)",
                              applied_scale * 100.0f, current_dpi * 100.0f);
                state.setToast(buf, false, 2.5f);
            }
        }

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
            const std::filesystem::path p(out_path);
            const auto parent = p.parent_path();
            std::error_code ec;
            if (!parent.empty() && !std::filesystem::exists(parent, ec)) {
                std::filesystem::create_directories(parent, ec);
            }
            if (ec) {
                state.setToast("Failed to create export directory: " + ec.message(), true, 6.0f);
            } else {
                TakeScreenshot(out_path.c_str());
                if (std::filesystem::is_regular_file(p, ec) && !ec) {
                    state.setToast("Saved PNG snapshot to " + p.filename().string(), false);
                } else {
                    state.setToast("Failed to save PNG snapshot to " + out_path, true, 6.0f);
                }
            }
        }
    }

    ImPlot::DestroyContext();
    rlImGuiShutdown();
    CloseWindow();
    return 0;
}
