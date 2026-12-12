#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "welcome.h"
#include "app_state.h"
#include "config.h"
#include "file_browser.h"
#include "theme.h"
#include "about.h"
#include "user_manual.h"
#include "updater.h"
#include "session/multi_workspace_store.h"
#include "session/workspace_session.h"

#include "imgui.h"
#include <GLFW/glfw3.h>
#include <GL/gl.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <sstream>
#include <vector>

// xxd-generated header from assets/interferogram_curve.png
#include "interferogram_curve.h"

struct ScatterCopy {
    float vpX, vpY;      // position as fraction of viewport (0-1)
    float scale;          // size multiplier relative to original image
    int alpha;            // opacity (0-255)
};

struct WelcomeBg {
    GLuint textureID = 0;
    int width = 0;
    int height = 0;
    std::vector<ScatterCopy> scatterCopies;
};
static WelcomeBg g_bg;

void initWelcomeBackground() {
    int w, h, n;
    unsigned char* rgba = stbi_load_from_memory(
        assets_interferogram_curve_png,
        assets_interferogram_curve_png_len,
        &w, &h, &n, 4);
    if (!rgba) {
        std::cerr << "Failed to decode interferogram curve PNG" << std::endl;
        return;
    }

    // Replace all non-transparent pixel RGB with white so the tint color
    // (accent-colored via IM_COL32) completely controls the pattern appearance.
    int totalPixels = w * h;
    for (int i = 0; i < totalPixels; i++) {
        int idx = i * 4;
        if (rgba[idx + 3] > 0) {
            rgba[idx] = 255;
            rgba[idx + 1] = 255;
            rgba[idx + 2] = 255;
        }
    }

    glGenTextures(1, &g_bg.textureID);
    glBindTexture(GL_TEXTURE_2D, g_bg.textureID);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    stbi_image_free(rgba);

    g_bg.width = w;
    g_bg.height = h;

    // ── Scatter copy layout ────────────────────────────────────────────────
    // Each entry: { viewportX (0-1), viewportY (0-1), scale, alpha }
    // (vpX, vpY) is the top-left corner as a fraction of the viewport size.
    // scale is relative to the original 2400×900 texture (0.10 ≈ 240×90 px).
    // Alpha values reduced to 30-80 for subtle decorative effect.
    g_bg.scatterCopies = {
        {0.03f, 0.02f, 0.18f, 90},
        {0.28f, 0.01f, 0.12f, 83},
        {0.52f, 0.04f, 0.22f, 98},
        {0.72f, 0.02f, 0.15f, 75},
        {0.02f, 0.20f, 0.24f, 105},
        {0.32f, 0.22f, 0.10f, 83},
        {0.55f, 0.18f, 0.18f, 98},
        {0.80f, 0.22f, 0.20f, 90},
        {0.05f, 0.40f, 0.14f, 90},
        {0.30f, 0.42f, 0.20f, 83},
        {0.50f, 0.38f, 0.16f, 105},
        {0.75f, 0.42f, 0.22f, 90},
        {0.08f, 0.58f, 0.20f, 90},
        {0.35f, 0.60f, 0.14f, 98},
        {0.55f, 0.56f, 0.22f, 83},
        {0.78f, 0.58f, 0.12f, 90},
        {0.05f, 0.90f, 0.18f, 105},
        {0.30f, 0.74f, 0.24f, 90},
        {0.55f, 0.78f, 0.12f, 83},
        {0.78f, 0.86f, 0.18f, 98},
    };
}

void destroyWelcomeBackground() {
    if (g_bg.textureID) {
        glDeleteTextures(1, &g_bg.textureID);
        g_bg.textureID = 0;
    }
}

void addToRecentDatasets(AppConfig& config, const std::string& configFilePath,
                         const std::string& datasetPath) {
    config.addRecentDataset(datasetPath);
    config.saveToFile(configFilePath);
}

// Draw scattered copies of the decorative curve on the viewport background (full screen)
static void drawWelcomeBackgroundScatter(ImDrawList* drawList, const ImVec2& vpSize,
                                         const ImVec4& accentColor) {
    if (!g_bg.textureID) return;

    const float baseW = static_cast<float>(g_bg.width);
    const float baseH = static_cast<float>(g_bg.height);

    for (const auto& copy : g_bg.scatterCopies) {
        float w = baseW * copy.scale;
        float h = baseH * copy.scale;
        float x = copy.vpX * vpSize.x;
        float y = copy.vpY * vpSize.y;

        drawList->AddImage(
            (ImTextureID)g_bg.textureID,
            ImVec2(x, y),
            ImVec2(x + w, y + h),
            ImVec2(0, 0), ImVec2(1, 1),
            IM_COL32(
                (int)(accentColor.x * 255.0f),
                (int)(accentColor.y * 255.0f),
                (int)(accentColor.z * 255.0f),
                copy.alpha));
    }
}

// Truncate text to fit maxTextWidth px, keeping equal-length head and tail
// portions separated by "...". Only for the welcome-screen list rows.
static std::string truncateToWidth(const std::string& text, float maxTextWidth) {
    if (text.empty() || ImGui::CalcTextSize(text.c_str()).x <= maxTextWidth)
        return text;
    const char* ellipsis = "...";
    const float ellipsisW = ImGui::CalcTextSize(ellipsis).x;
    const float innerW = maxTextWidth - ellipsisW;
    if (innerW <= 0.0f) return ellipsis;
    const size_t half = text.length() / 2;
    size_t lo = 0, hi = half;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        const std::string candidate = text.substr(0, mid) + text.substr(text.length() - mid);
        if (ImGui::CalcTextSize(candidate.c_str()).x <= innerW)
            lo = mid;
        else
            hi = mid - 1;
    }
    if (lo == 0) return ellipsis;
    return text.substr(0, lo) + ellipsis + text.substr(text.length() - lo);
}

void renderWelcomeCornerButtons(AppState& appState) {
    (void)appState;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    // Margin scales with the UI size setting (ItemSpacing is style-scaled).
    const float margin = ImGui::GetStyle().ItemSpacing.x * 2.0f;

    // Pivot (1, 0) pins the window's top-right corner to the viewport corner.
    ImGui::SetNextWindowPos(
        ImVec2(vp->Pos.x + vp->Size.x - margin, vp->Pos.y + margin),
        ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.6f);

    // NoNavFocus / NoFocusOnAppearing: never steal focus from the welcome
    // list's Up/Down/Enter keyboard navigation. NoSavedSettings keeps it out
    // of imgui.ini; NoDocking keeps it out of the dockspace.
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNavFocus;

    if (ImGui::Begin("##welcomeCornerButtons", nullptr, flags)) {
        // Equal-width stack: "User manual" is the longer label.
        const float btnW = ImGui::CalcTextSize("User manual").x +
                           ImGui::GetStyle().FramePadding.x * 2.0f;
        if (ImGui::Button("User manual", ImVec2(btnW, 0))) {
            openUserManual();
        }
        if (ImGui::Button("About", ImVec2(btnW, 0))) {
            openAboutPopup();
        }
        if (ImGui::Button("Update", ImVec2(btnW, 0))) {
            updater::requestManualCheck();
        }
    }
    ImGui::End();
}

void renderWelcomeScreen(AppState& appState, AppConfig& config,
                         const std::string& configFilePath, bool showPopup) {
    // Keep the recent list clean: drop stale/non-.h5 entries (files deleted on
    // disk, legacy dataset directories) and persist when anything changed.
    if (config.pruneRecentToH5()) {
        config.saveToFile(configFilePath);
    }

    // Draw decorative background scatter on viewport background draw list (full screen, every frame)
    ImVec2 vpSize = ImGui::GetMainViewport()->Size;
    AccentColor accentScatter = StringToAccentColor(appState.currentAccentColor);
    ImVec4 scatterColor = GetAccentBase(accentScatter);
    float scatterMax = std::max({scatterColor.x, scatterColor.y, scatterColor.z});
    if (scatterMax > 0.0f) {
        float inv = 1.0f / scatterMax;
        scatterColor.x *= inv;
        scatterColor.y *= inv;
        scatterColor.z *= inv;
    }
    drawWelcomeBackgroundScatter(ImGui::GetBackgroundDrawList(), vpSize, scatterColor);

    if (!showPopup) return;

    // Launch-only welcome (M2.6): a plain window with three stacked rows —
    // (1) two equal list columns: recent single-dataset workspaces | recent
    // multi-workspace files, (2) Convert Dataset | New Multi-Workspace button
    // strip, (3) a bottom bar with the UI size selector and the Open .h5
    // button. Arrow keys navigate the lists (Up/Down within the active list,
    // Left/Right jump between the lists, Enter opens the selection). Not a
    // modal: the Session tab takes over after the first open/create and is
    // never closable afterwards.
    // Size tracks the app window the same way the Convert modal does
    // (conversion_screen.cpp): a proportional share of the work viewport with
    // clamped bounds, re-applied every frame so it scales with the viewport
    // and the UI size setting instead of hitting fixed pixel caps. The height
    // is 1/4 shorter than the Convert modal.
    const char* title = "Welcome to FTS Data Explorer";
    const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
    const float winW = std::clamp(work.x * 0.85f, 720.0f, 2000.0f);
    const float winH = std::clamp(work.y * 0.85f, 700.0f, 1600.0f) * 0.75f;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(winW, winH), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(720.0f, 525.0f),
                                        ImVec2(2000.0f, 1200.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.09f, 0.09f, 0.12f, 0.96f));
    ImGui::Begin(title, nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoSavedSettings);

    // Semi-transparent dark fill (matches the old popup look).
    ImDrawList* winDl = ImGui::GetWindowDrawList();
    ImVec2 winPos = ImGui::GetWindowPos();
    winDl->AddRectFilled(winPos, ImVec2(winPos.x + winW, winPos.y + winH),
                         IM_COL32(0, 0, 0, 100));

    // ── Selection / focus state for keyboard navigation ─────────────────────
    // One active side owns Up/Down/Enter; Left/Right jumps between the lists.
    static bool recentSideLeft = true;
    static int selectedIdx = 0;      // recent datasets (left)
    static int recentMwSelectedIdx = 0; // recent multi-workspaces (right)

    const int leftCount = (int)config.recentDatasets.size();
    const int rightCount = (int)config.recentMultiWorkspaces.size();

    // Keep stored indices valid, and keep focus on a non-empty list.
    if (leftCount > 0 && selectedIdx >= leftCount) selectedIdx = leftCount - 1;
    if (rightCount > 0 && recentMwSelectedIdx >= rightCount) recentMwSelectedIdx = rightCount - 1;
    if (leftCount == 0 && rightCount > 0 && recentSideLeft) recentSideLeft = false;
    if (rightCount == 0 && leftCount > 0 && !recentSideLeft) recentSideLeft = true;

    const int leftBefore = selectedIdx;
    const int recentMwBefore = recentMwSelectedIdx;

    // Skip keyboard navigation while the UI-size combo popup is open: its
    // Up/Down/Enter select combo items, not list rows.
    const bool uiComboOpen = ImGui::IsPopupOpen("##UISizeCombo");

    if (!uiComboOpen) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
            if (recentSideLeft) { if (selectedIdx > 0) selectedIdx--; }
            else { if (recentMwSelectedIdx > 0) recentMwSelectedIdx--; }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) {
            if (recentSideLeft) { if (selectedIdx < leftCount - 1) selectedIdx++; }
            else { if (recentMwSelectedIdx < rightCount - 1) recentMwSelectedIdx++; }
        }
        // Jump to the other list only when it has entries.
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && recentSideLeft && rightCount > 0) {
            recentSideLeft = false;
            if (recentMwSelectedIdx >= rightCount) recentMwSelectedIdx = rightCount - 1;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && !recentSideLeft && leftCount > 0) {
            recentSideLeft = true;
            if (selectedIdx >= leftCount) selectedIdx = leftCount - 1;
        }
    }

    // One-shot scroll-to-selection flags (SetScrollHereY applies next frame,
    // so calling it every frame would fight manual scrolling).
    const bool scrollLeft = selectedIdx != leftBefore;
    const bool scrollRecentMw = recentMwSelectedIdx != recentMwBefore;

    // Enter opens only the active list's selection (a single flag per side so
    // one key press can never open two workspaces in the same frame).
    bool openLeftSelection = false, openRightSelection = false;
    if (!uiComboOpen && ImGui::IsKeyPressed(ImGuiKey_Enter)) {
        if (recentSideLeft && leftCount > 0) openLeftSelection = true;
        else if (!recentSideLeft && rightCount > 0) openRightSelection = true;
    }

    // ── Layout: two equal list columns, a button strip, a bottom bar ────────
    // Two side-by-side child windows (NOT ImGui::Columns — columns corrupt
    // their cursor when a BeginChild runs inside one, which pushed the right
    // column down to the left column's cursor and broke the whole layout).
    const float colGap = ImGui::GetStyle().ItemSpacing.x;
    const float colW = (ImGui::GetContentRegionAvail().x - colGap) * 0.5f;
    const float rowH = ImGui::GetFrameHeightWithSpacing();
    // Reserve the button strip + bottom bar (plus separators) for the
    // columns. The Open .h5 button is double-height (bottom bar) — reserve
    // its extra frame height too so the columns shrink instead of the
    // fixed-size window overflowing.
    const float openBtnExtraH = ImGui::GetFrameHeight();
    const float bottomAreaH = rowH * 2.0f + openBtnExtraH +
                              ImGui::GetStyle().ItemSpacing.y * 4.0f + 6.0f;
    const float colH = std::max(120.0f, ImGui::GetContentRegionAvail().y - bottomAreaH);

    // ── Left: recent single-dataset workspaces ──────────────────────────────
    ImGui::BeginChild("##welcomeLeft", ImVec2(colW, colH), true);
    ImGui::Text("Recent Datasets");
    ImGui::Separator();
    if (ImGui::BeginChild("RecentDatasetsChild", ImVec2(0, 0), true)) {
        if (config.recentDatasets.empty()) {
            float childHeight = ImGui::GetContentRegionAvail().y;
            float textHeight = ImGui::GetTextLineHeightWithSpacing() * 3;
            float offsetY = (childHeight - textHeight) * 0.5f;
            if (offsetY > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + offsetY);

            ImGui::Text("No recent datasets found.");
            ImGui::Text("Use the button below to select a dataset directory.");
        } else {
            for (size_t i = 0; i < config.recentDatasets.size(); ) {
                const auto& entry = config.recentDatasets[i];
                const auto& datasetPath = entry.path;
                bool exists = std::filesystem::exists(datasetPath)
                    || std::filesystem::is_directory(datasetPath);
                bool isH5 = std::filesystem::path(datasetPath).extension() == ".h5";

                std::string displayName = datasetPath;
                size_t last_slash = displayName.find_last_of("/\\");
                if (last_slash != std::string::npos) {
                    displayName = displayName.substr(last_slash + 1);
                    if (displayName == "raw_data" && last_slash > 0) {
                        size_t parent_slash = datasetPath.substr(0, last_slash).find_last_of("/\\");
                        if (parent_slash != std::string::npos) {
                            displayName = datasetPath.substr(parent_slash + 1, last_slash - parent_slash - 1);
                        }
                    }
                }

                ImGui::PushID(datasetPath.c_str());

                float btnH = ImGui::GetFrameHeight();

                // Highlight selected row (bright when the left list is active)
                if ((int)i == selectedIdx) {
                    ImVec2 rowMin = ImGui::GetCursorScreenPos();
                    float rowH = ImGui::GetFrameHeight();
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        rowMin,
                        ImVec2(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + rowH),
                        IM_COL32(80, 80, 200, recentSideLeft ? 120 : 60));
                }

                // Cross (×) button — delete from recent list (always active)
                if (ImGui::Button("×", ImVec2(btnH, btnH))) {
                    config.recentDatasets.erase(config.recentDatasets.begin() + i);
                    config.saveToFile(configFilePath);
                    if (selectedIdx > (int)i) selectedIdx--;
                    ImGui::PopID();
                    continue;
                }
                ImGui::SameLine();

                {
                    float availW = ImGui::GetContentRegionAvail().x;
                    float maxTextW = availW - 2.0f * ImGui::GetStyle().FramePadding.x;
                    if (!exists)
                        maxTextW -= ImGui::CalcTextSize("(unreachable)").x +
                                    ImGui::GetStyle().ItemInnerSpacing.x;
                    displayName = truncateToWidth(displayName, maxTextW);
                }

                if (!exists) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.15f, 0.15f, 0.5f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.15f, 0.15f, 0.15f, 0.5f));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.15f, 0.15f, 0.15f, 0.5f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
                    ImGui::BeginDisabled(true);
                }

                // Dataset name button (mouse click or Enter on selected row).
                // A click also drives the selection, so Enter re-opens the
                // row the user last interacted with.
                bool shouldOpen = false;
                if (ImGui::Button(displayName.c_str(), ImVec2(-FLT_MIN, 0))) {
                    shouldOpen = true;
                    selectedIdx = (int)i;
                    recentSideLeft = true;
                }
                if (!shouldOpen && exists && (int)i == selectedIdx && openLeftSelection) {
                    shouldOpen = true;
                }
                if (shouldOpen) {
                    if (isH5) {
                        requestWorkspaceDiscard(appState, PendingWorkspaceAction::OpenPath, datasetPath);
                        appState.needsRedraw = true;
                    }
                    // Non-.h5 entries are pruned on render; any forced open
                    // of such a path fails silently in openWorkspace().
                }

                if (!exists && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip("Path not reachable: %s", datasetPath.c_str());
                }

                if (!exists) {
                    ImGui::EndDisabled();
                    ImGui::PopStyleColor(4);
                    ImGui::SameLine();
                    ImGui::TextDisabled("(unreachable)");
                } else {
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", datasetPath.c_str());
                    }
                }

                if ((int)i == selectedIdx && scrollLeft) ImGui::SetScrollHereY(0.5f);
                ImGui::PopID();
                i++;
            }
        }
        ImGui::EndChild();
    }

    ImGui::EndChild();   // ##welcomeLeft
    ImGui::SameLine();

    // ── Right: recent multi-workspace files ────────────────────────────────
    ImGui::BeginChild("##welcomeRight", ImVec2(colW, colH), true);
    ImGui::Text("Recent Multi-Workspaces");
    ImGui::Separator();
    if (ImGui::BeginChild("RecentMultiWorkspaceChild", ImVec2(0, 0), true)) {
        if (config.recentMultiWorkspaces.empty()) {
            float childHeight = ImGui::GetContentRegionAvail().y;
            float textHeight = ImGui::GetTextLineHeightWithSpacing() * 3;
            float offsetY = (childHeight - textHeight) * 0.5f;
            if (offsetY > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + offsetY);
            ImGui::Text("No multi-workspaces yet.");
            ImGui::Text("Create one below, or embed datasets later from the Session tab.");
        } else {
            for (size_t i = 0; i < config.recentMultiWorkspaces.size(); ) {
                const auto& path = config.recentMultiWorkspaces[i];
                bool exists = std::filesystem::exists(path);
                ImGui::PushID(path.c_str());
                float btnH = ImGui::GetFrameHeight();

                // Highlight selected row (bright when the right list is active)
                if ((int)i == recentMwSelectedIdx) {
                    ImVec2 rowMin = ImGui::GetCursorScreenPos();
                    float rowH = ImGui::GetFrameHeight();
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        rowMin,
                        ImVec2(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + rowH),
                        IM_COL32(80, 80, 200, recentSideLeft ? 60 : 120));
                }

                if (ImGui::Button("×", ImVec2(btnH, btnH))) {
                    config.recentMultiWorkspaces.erase(config.recentMultiWorkspaces.begin() + i);
                    config.saveToFile(configFilePath);
                    if (recentMwSelectedIdx > (int)i) recentMwSelectedIdx--;
                    ImGui::PopID();
                    continue;
                }
                ImGui::SameLine();
                std::string displayName = std::filesystem::path(path).filename().string();
                {
                    float availW = ImGui::GetContentRegionAvail().x;
                    float maxTextW = availW - 2.0f * ImGui::GetStyle().FramePadding.x;
                    if (!exists)
                        maxTextW -= ImGui::CalcTextSize("(unreachable)").x +
                                    ImGui::GetStyle().ItemInnerSpacing.x;
                    displayName = truncateToWidth(displayName, maxTextW);
                }
                if (exists) {
                    bool shouldOpen = false;
                    if (ImGui::Button(displayName.c_str(), ImVec2(-FLT_MIN, 0))) {
                        shouldOpen = true;
                        recentMwSelectedIdx = (int)i;
                        recentSideLeft = false;
                    }
                    if (!shouldOpen && (int)i == recentMwSelectedIdx && openRightSelection) {
                        shouldOpen = true;
                    }
                    if (shouldOpen) {
                        requestWorkspaceDiscard(appState, PendingWorkspaceAction::OpenPath, path);
                        appState.needsRedraw = true;
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", path.c_str());
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
                    ImGui::BeginDisabled(true);
                    ImGui::Button(displayName.c_str(), ImVec2(-FLT_MIN, 0));
                    ImGui::EndDisabled();
                    ImGui::PopStyleColor();
                    ImGui::SameLine();
                    ImGui::TextDisabled("(unreachable)");
                }
                if ((int)i == recentMwSelectedIdx && scrollRecentMw) ImGui::SetScrollHereY(0.5f);
                ImGui::PopID();
                i++;
            }
        }
        ImGui::EndChild();
    }

    ImGui::EndChild();   // ##welcomeRight

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ── Button strip: Convert Dataset under the left column, New
    // Multi-Workspace under the right column ─────────────────────────────────
    // Secondary action: convert foreign formats (legacy/non-.h5 datasets
    // enter via the Conversion screen — phase5 decision 6).
    if (ImGui::Button("Convert Dataset", ImVec2(colW, 0))) {
        openConversionScreen(appState);
    }
    ImGui::SameLine();

    // [New Multi-Workspace…]: empty multi-workspace .h5; only the Session tab
    // exists — start populating via its column (a).
    if (ImGui::Button("New Multi-Workspace...", ImVec2(colW, 0))) {
        std::string defaultFolder;
        if (std::filesystem::is_directory(config.lastWorkingDirectory))
            defaultFolder = config.lastWorkingDirectory;
        else if (!config.lastMultiWorkspacePath.empty())
            defaultFolder = std::filesystem::path(config.lastMultiWorkspacePath).parent_path().string();
        std::string path = FileBrowser::showFileSaveDialog(
            "New Multi-Workspace", "HDF5 files", "*.h5",
            defaultFolder, "workspace.h5", glfwGetCurrentContext());
        if (!path.empty()) {
            ensureSessionTab(appState);
            std::string err;
            if (multiWorkspaceCreate(path, err)) {
                if (multiWorkspaceOpenProject(appState, path, err)) {
                    focusSessionTab(appState);
                    config.lastMultiWorkspacePath = path;
                    config.addRecentMultiWorkspace(path);
                    config.saveToFile(configFilePath);
                    appState.showWelcomeScreen = false;
                    appState.welcomeScreenInitialized = true;
                }
            }
            if (!err.empty()) {
                appState.errorMsg = "Create failed:\n" + err;
                appState.showErrorPopup = true;
            }
            appState.needsRedraw = true;
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Creates an empty multi-workspace .h5. Datasets are embedded from "
                          "the Session tab's column (a).");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // ── Bottom bar: Open .h5 (left, ~2/3 width) + UI size selector ──────────
    AccentColor accent = StringToAccentColor(appState.currentAccentColor);
    ImVec4 btnBg = GetAccentMuted(accent);
    btnBg.w = 1.0f;
    ImGui::PushStyleColor(ImGuiCol_Button, btnBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetAccentHovered(accent));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, GetAccentActive(accent));
    const float openW = ImGui::GetContentRegionAvail().x * (2.0f / 3.0f);
    const float openH = 2.0f * ImGui::GetFrameHeight();
    if (ImGui::Button("Open .h5", ImVec2(openW, openH))) {
        std::string defaultFolder;
        if (std::filesystem::is_directory(config.lastWorkingDirectory))
            defaultFolder = config.lastWorkingDirectory;
        std::string path = FileBrowser::showFileOpenDialog(
            "Open HDF5 Workspace", "HDF5 files", "*.h5",
            glfwGetCurrentContext(), defaultFolder);
        if (!path.empty()) {
            requestWorkspaceDiscard(appState, PendingWorkspaceAction::OpenPath, path);
            appState.needsRedraw = true;
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    // Vertically center the UI-size label + combo against the double-height
    // button. SameLine inherits the button line's text-base offset (its
    // vertically-centered text makes it ~half the button height), which
    // pushes Text() below the combo and no public API can lower it — so the
    // label is drawn via the draw list at an explicitly centered position
    // (a Dummy reserves its footprint) and the combo frame is centered
    // directly.
    const float uiFrameH = ImGui::GetFrameHeight();
    const float uiTextH = ImGui::GetTextLineHeight();
    const float btnTopY = ImGui::GetItemRectMin().y;   // still the button
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(ImGui::GetCursorScreenPos().x,
               btnTopY + (openH - uiTextH) * 0.5f),
        ImGui::GetColorU32(ImGuiCol_Text), "UI Size:");
    ImGui::Dummy(ImGui::CalcTextSize("UI Size:"));
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() +
                         (openH - uiFrameH) * 0.5f);
    if (ImGui::BeginCombo("##UISizeCombo", appState.currentUiSize.c_str())) {
        if (ImGui::Selectable("tiny", appState.currentUiSize == "tiny")) {
            appState.currentUiSize = "tiny";
            appState.uiSizeChanged = true;
        }
        if (ImGui::Selectable("small", appState.currentUiSize == "small")) {
            appState.currentUiSize = "small";
            appState.uiSizeChanged = true;
        }
        if (ImGui::Selectable("normal", appState.currentUiSize == "normal")) {
            appState.currentUiSize = "normal";
            appState.uiSizeChanged = true;
        }
        if (ImGui::Selectable("large", appState.currentUiSize == "large")) {
            appState.currentUiSize = "large";
            appState.uiSizeChanged = true;
        }
        if (ImGui::Selectable("huge", appState.currentUiSize == "huge")) {
            appState.currentUiSize = "huge";
            appState.uiSizeChanged = true;
        }
        ImGui::EndCombo();
    }

    ImGui::End();
    ImGui::PopStyleColor(); // WindowBg
}
