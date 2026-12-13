// Session tab — the unique browser hub (M2.5).
#include "session_tab.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

#include "app_state.h"
#include "config.h"
#include "file_stream.h"
#include "multi_workspace_store.h"
#include "environment_session.h"
#include "file_browser.h"
#include "layout_persistence.h"
#include "popup_utils.h"
#include "theme.h"
#include "workspace_reader.h"   // captureViewState (live-tab recipe capture)
#include "workspace_session.h"
#include "wrap_text.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include "imgui_internal.h"   // DockBuilder + ImGuiWindow::DockNode

// Stable window names of the Session tab's docked panels. These MUST stay in
// sync with the renderSessionPanel call sites and app_loop.cpp's pre-DockSpace
// forced-selection list.
bool isSessionPanelName(const char* name) {
    return name &&
           (std::strcmp(name, "Datasets") == 0 ||
            std::strcmp(name, "Active Experiments") == 0 ||
            std::strcmp(name, "Available Experiments") == 0 ||
            std::strcmp(name, "Batch Processing") == 0);
}

namespace {

ImVec4 modalAccent() {
    return GetAccentBase(StringToAccentColor(appState.currentAccentColor));
}

// Confirm-before-remove modal for the Datasets panel rows.
bool g_showRemoveConfirm = false;
std::string g_removeSourceId;
// Resolve a source id → current display name (manifest-derived; defined with
// the rename helpers below the remove modal — forward-declared for it).
std::string currentSourceName(const std::string& id);

// Batch panel: edge-triggered Import/Export requests (the FileBrowser dialogs
// run inside renderBatchImportExport, once per flag).
bool g_batchImportRequested = false;
bool g_batchExportRequested = false;

void renderRemoveConfirm() {
    static int focus = 0;
    static bool wasOpen = false;
    if (!g_showRemoveConfirm) {
        wasOpen = false;
        return;
    }
    ImGui::OpenPopup("Remove Dataset##session");
    beginModal(460.0f, modalAccent());
    if (ImGui::BeginPopupModal("Remove Dataset##session", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::Text("Remove Dataset");
        ImGui::Spacing();
        // Show the CURRENT display name (a renamed source no longer matches
        // its stable id slug) — same resolution the Datasets list / tabs use.
        const std::string removeName = currentSourceName(g_removeSourceId);
        ImGui::TextWrapped("Remove \"%s\" from this multi-workspace? Its workspace tab "
                           "(if open) will be closed. The source file on disk is "
                           "not affected.", removeName.c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        int pressed = modalButtonRow({"Remove", "Cancel"}, focus, wasOpen, modalAccent());
        if (pressed == 0) {
            std::string err;
            const std::string id = g_removeSourceId;
            if (multiWorkspaceRemoveSource(appState.sessionTab.multiWorkspacePath, id, err)) {
                // Discard any open tab for this source, then refresh the list.
                // Direct removeTab (never closeTab): the source group is
                // already gone from the file, so a dirty-tab "Save" via
                // multiWorkspaceSaveSource would resurrect it as an orphaned group.
                const std::string key =
                    appState.sessionTab.multiWorkspacePath + "#" + id;
                for (int i = 0; i < static_cast<int>(appState.sessions.size()); ++i) {
                    if (appState.sessions[i]->key == key) {
                        removeTab(appState, i);
                        break;   // sessions vector changed
                    }
                }
                std::string err2;
                multiWorkspaceLoad(appState, appState.sessionTab.multiWorkspacePath, err2);
                refreshBatchRecipes(appState);
            } else {
                appState.errorMsg = "Remove failed:\n" + err;
                appState.showErrorPopup = true;
            }
            g_showRemoveConfirm = false;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        } else if (pressed == 1 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            g_showRemoveConfirm = false;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        wasOpen = true;
    } else {
        wasOpen = false;
    }
    endModal();
}

// ── Rename dataset / experiment (context-menu "Rename") ─────────────────────
// One shared target state + modal so future renamable entities need only a new
// RenameKind case and a "seed current name / apply" pair.
enum class RenameKind : int { None, Dataset, Experiment };
RenameKind g_renameKind = RenameKind::None;
std::string g_renameDatasetId;   // kind == Dataset: the source id
int g_renameExpIdx = -1;         // kind == Experiment: experiments[] index
char g_renameBuf[128] = {};

std::string currentSourceName(const std::string& id) {
    for (const auto& src : appState.sessionTab.sources)
        if (src.id == id) return src.name;
    return id;
}

// Default file name for the dataset-export save dialog: sanitized display
// name (spaces/paths → '_', matching the app's export filename convention) + .h5.
std::string exportDefaultName(const std::string& id) {
    std::string out = currentSourceName(id);
    for (auto& ch : out)
        if (ch == ' ' || ch == '/' || ch == '\\' || ch == ':') ch = '_';
    return out + ".h5";
}

// Seed the rename modal for a dataset source (manifest-derived display name).
void beginRenameDataset(const std::string& id) {
    g_renameKind = RenameKind::Dataset;
    g_renameDatasetId = id;
    g_renameExpIdx = -1;
    std::snprintf(g_renameBuf, sizeof(g_renameBuf), "%s", currentSourceName(id).c_str());
    appState.needsRedraw = true;
}

// Seed the rename modal for an active experiment (instanceName).
void beginRenameExperiment(int idx) {
    g_renameKind = RenameKind::Experiment;
    g_renameDatasetId.clear();
    g_renameExpIdx = idx;
    if (idx >= 0 && idx < static_cast<int>(appState.experiments.size()))
        std::snprintf(g_renameBuf, sizeof(g_renameBuf), "%s",
                      appState.experiments[idx]->instanceName.c_str());
    appState.needsRedraw = true;
}

// Dock-selection fallback: if the window is docked but its node's tab bar is
// showing another tab (background-tab render), force this window's tab to the
// front. Only fires when the node's current tab is a NON-session window —
// never overrides the user's tab choice among stacked session panels
// (Available Experiments / Batch Processing share a node when stacked, and
// the unconditional force made the tab selector unclickable).
void forceDockSelection() {
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (!(w->DockNode && w->DockNode->SelectedTabId != w->TabId)) return;
    if (ImGuiWindow* sel = nodeSelectedWindow(w->DockNode))
        if (isSessionPanelName(sel->Name)) return;
    w->DockNode->SelectedTabId = w->TabId;
    if (w->DockNode->TabBar)
        w->DockNode->TabBar->NextSelectedTabId = w->TabId;
    appState.needsRedraw = true;
}

// Resolve the MAIN dock space id. Must be computed from the "DockSpace"
// window's ID stack (the same context the DockSpace() call uses) — a bare
// ImGui::GetID here would hash against a different window and miss.
ImGuiID mainDockSpaceId() {
    if (ImGuiWindow* ds = ImGui::FindWindowByName("DockSpace"))
        return ds->GetID("MainDockSpace_v2");
    return 0;
}

// One dockable panel window of the Session tab, docked DIRECTLY in the main
// dock space (no intermediate host window — bugfix: the old nested "Session"
// dock was redundant). FirstUseEver lets the default layout (rebuildDefault-
// Layout) or the user's imgui.ini decide the position; afterwards the panel
// is freely draggable/redockable like every other panel.
void renderSessionPanel(const char* name, const std::function<void()>& content) {
    ImGui::SetNextWindowDockID(mainDockSpaceId(), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(name)) {
        forceDockSelection();
        content();
    }
    ImGui::End();
}

// ── Session panel styling (polish 2026-08) ────────────────────────────────
// All colors from theme.h; no new fonts, textures, or dependencies. Sticks to
// the app's accent language (modalAccent is reused throughout).

// File-browser → embed flow (shared by the pinned footer button).
void addDatasetFromFileDialog() {
    std::string defaultFolder;
    if (appState.active && std::filesystem::is_directory(appState.active->currentDirectory))
        defaultFolder = appState.active->currentDirectory;
    std::string path = FileBrowser::showFileOpenDialog(
        "Add Dataset to Multi-Workspace", "HDF5 files", "*.h5",
        glfwGetCurrentContext(), defaultFolder);
    if (!path.empty()) {
        std::string err, newId;
        if (multiWorkspaceAddSource(appState.sessionTab.multiWorkspacePath, path, newId, err)) {
            std::string err2;
            multiWorkspaceLoad(appState, appState.sessionTab.multiWorkspacePath, err2);
            refreshBatchRecipes(appState);
            appState.needsRedraw = true;
        } else {
            appState.errorMsg = "Add failed:\n" + err;
            appState.showErrorPopup = true;
        }
    }
}

// Accent-tinted, full-width pinned footer button (2x frame height).
void renderAddDatasetButton() {
    const AccentColor ac = StringToAccentColor(appState.currentAccentColor);
    ImGui::PushStyleColor(ImGuiCol_Button, GetAccentMuted(ac));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetAccentHovered(ac));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, GetAccentActive(ac));
    if (ImGui::Button("+ Add Dataset",
                      ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 2.0f))) {
        addDatasetFromFileDialog();
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Embeds a copy of the dataset into the multi-workspace file.");
}

// Accent-framed identity card: filename, shortened path (tooltip = full),
// dataset count + on-disk size in MB. Path wraps (clamped to 2 lines) instead
// of the old manual "…" truncation.
void renderMultiWorkspaceCard(const std::string& path) {
    const AccentColor ac = StringToAccentColor(appState.currentAccentColor);
    const float cardW =
        ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x * 2.0f - 2.0f;
    const std::vector<std::string> nameLines =
        wrapToLines("Name: " + std::filesystem::path(path).filename().string(),
                    cardW - 20.0f, 2);
    const std::vector<std::string> pathLines = wrapToLines(path, cardW - 20.0f, 2);
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, GetAccentVeryMuted(ac));
    ImGui::PushStyleColor(ImGuiCol_Border, GetAccentSubtle(ac));
    const bool open = ImGui::BeginChild(
        "##multiWorkspaceCard",
        ImVec2(0.0f, 16.0f + (nameLines.size() + pathLines.size() + 1) * lineH),
        true);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (open) {
        for (const auto& l : nameLines) ImGui::TextUnformatted(l.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        for (const auto& l : pathLines) ImGui::TextUnformatted(l.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", path.c_str());
        const size_t datasets = appState.sessionTab.sources.size();
        std::error_code ec;
        const auto fileBytes =
            std::filesystem::file_size(appState.sessionTab.multiWorkspacePath, ec);
        const double sizeMB = ec ? 0.0
                                 : static_cast<double>(fileBytes) / (1024.0 * 1024.0);
        ImGui::Text("%zu dataset%s · %.1f MB",
                    datasets, datasets == 1 ? "" : "s", sizeMB);
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::Spacing();
}

// Centered dim message inside a scrollable panel (empty state).
void renderCenteredEmptyLine(const char* line, float offsetFrac) {
    const float avail = ImGui::GetContentRegionAvail().y;
    if (avail > 90.0f)
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + avail * offsetFrac);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
        (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(line).x) * 0.5f);
    ImGui::TextDisabled("%s", line);
}

// One clickable row whose content is pre-wrapped lines drawn manually inside
// the Selectable's rect (Selectable labels never wrap — hidden ##row label).
// The first `titleLines` lines are the title (default color), the rest are
// metadata (dim) — the whole title stays highlighted across wrap lines.
struct WrappedRow {
    bool clicked = false;
    bool hovered = false;
    ImVec2 min = {0.0f, 0.0f};
    ImVec2 max = {0.0f, 0.0f};
    ImVec2 content = {0.0f, 0.0f};   // list child's content origin (bar/text anchor)
};

// Shared left-accent layout for every session-tab list (rows AND the
// experiment-type cards), anchored to each list child's CONTENT ORIGIN.
// Borderless row children have zero padding, so their content origin is the
// child edge; the Selectable's item rect sits FramePadding.x (4px) LEFT of
// it — these offsets preserve the pre-existing row pixels exactly.
// The gap between the bar's right edge and the text is 4px.
constexpr float kRowAccentIndent = 12.0f;
constexpr float kRowTextIndent = 20.0f;

WrappedRow renderWrappedRow(int id, const std::vector<std::string>& lines,
                            int titleLines, float indentX = kRowTextIndent,
                            bool selected = false) {
    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float padY = 4.0f;
    const float height = padY * 2.0f + static_cast<float>(lines.size()) * lineH;
    WrappedRow out;
    ImGui::PushID(id);
    // Content origin: the bar/text anchor (the Selectable's item rect sits
    // FramePadding.x left of it, so it must NOT be the reference).
    out.content = ImGui::GetCursorScreenPos();
    // The Selectable spans the full row (including the Delete button's right
    // zone) and is submitted BEFORE the button. Without AllowOverlap, its
    // ButtonBehavior captures the mouse-down first and the Delete button is
    // never clickable (clicking it opens the record instead). AllowOverlap
    // makes the later-submitted button win the hit-test.
    ImGui::SetNextItemAllowOverlap();
    out.clicked = ImGui::Selectable("##row", selected, 0, ImVec2(0.0f, height));
    out.hovered = ImGui::IsItemHovered();
    const ImVec2 rmin = ImGui::GetItemRectMin();
    const ImVec2 rmax = ImGui::GetItemRectMax();
    out.min = rmin;
    out.max = rmax;
    // Text drawn via the draw list — SetCursorScreenPos inside/after the
    // Selectable trips ImGui's boundary guard (items never registered there).
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 normal = ImGui::GetColorU32(ImGuiCol_Text);
    // Meta lines: dim gray, brightened on row hover — TextDisabled is nearly
    // unreadable on the Selectable's HeaderHovered fill.
    const ImU32 dim = out.hovered
        ? ImGui::GetColorU32(ImVec4(0.80f, 0.80f, 0.80f, 1.0f))
        : ImGui::GetColorU32(ImGuiCol_TextDisabled);
    ImVec2 pos(out.content.x + indentX, rmin.y + padY);
    for (size_t l = 0; l < lines.size(); ++l) {
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), pos,
                    static_cast<int>(l) < titleLines ? normal : dim,
                    lines[l].c_str());
        pos.y += lineH;
    }
    ImGui::PopID();
    return out;
}

// "Delete"-labeled row button, styled like the absorbance curve Delete
// (transparent fill, white outline; bright-red fill + black text on hover,
// darker red while clicked). Placed at the record's right edge, with the
// left accent line (shared kRowAccentIndent; white on hover over the record)
// — absorbance-curve-list look. Renders AFTER the row so the button sits on
// top of the row rect. Returns the button's width so callers can reserve the
// right zone in the wrap width.
float rowDeleteButtonWidth() {
    return ImGui::CalcTextSize("Delete").x +
           ImGui::GetStyle().FramePadding.x * 2.0f + 2.0f;
}

bool renderRowRemoveButton(int id, const WrappedRow& row, bool rowHovered) {
    const ImVec2& rowMin = row.min;
    const ImVec2& rowMax = row.max;
    const float delW = rowDeleteButtonWidth();
    const float delH = ImGui::GetFrameHeight();
    const float padX = 10.0f, padY = 4.0f;
    const ImVec2 saveCursor = ImGui::GetCursorScreenPos();   // below the row
    ImGui::PushID(id);
    ImGui::SetCursorScreenPos(ImVec2(rowMax.x - delW - padX, rowMin.y + padY));
    // The text color must be known before Button() renders, so probe the
    // exact rect directly (matches ImGui's own hover hit-test modulo rounding).
    const ImVec2 delMin = ImGui::GetCursorScreenPos();
    const bool delHovered = ImGui::IsMouseHoveringRect(
        delMin, ImVec2(delMin.x + delW, delMin.y + delH));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.2f, 0.2f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.1f, 0.1f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.8f));
    ImGui::PushStyleColor(ImGuiCol_Text,
        delHovered ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
    const bool pressed = ImGui::Button("Delete", ImVec2(delW, delH));
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    // Vertical accent line on the left, anchored to the row's content origin
    // at the shared kRowAccentIndent (white while hovered) — the same inset
    // every session-tab list uses, so all accent bars look identical.
    const ImU32 lineCol = rowHovered
        ? ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f))
        : ImGui::ColorConvertFloat4ToU32(modalAccent());
    ImGui::GetWindowDrawList()->AddRectFilled(
        ImVec2(row.content.x + kRowAccentIndent, rowMin.y + 2.0f),
        ImVec2(row.content.x + kRowAccentIndent + 4.0f, rowMax.y - 2.0f),
        lineCol);
    // Restore the cursor below the row (in-bounds) and submit a zero-size
    // Dummy: it clears the SetCursorScreenPos flag (implicitly set above),
    // which otherwise trips ImGui's "extend window/parent boundaries" assert
    // at EndChild when this is the last row (no item follows the restore).
    // The Dummy's ItemSize also yields the original one-ItemSpacing gap.
    ImGui::SetCursorScreenPos(ImVec2(saveCursor.x, rowMax.y));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
    return pressed;
}

// "2026-08-15T12:30:45Z" (or any "YYYY-MM-DD hh:mm…" / short form) →
// "2026-08-15 12:30". Display-only; stored archives keep ISO-8601.
std::string prettyTimestamp(const std::string& iso) {
    if (iso.size() < 16) return iso;
    std::string out = iso;
    if (out[10] == 'T') out[10] = ' ';
    return out.substr(0, 16);
}

// "12.3 MB" from bytes; "" when sizeBytes is 0 (unknown).
std::string formatSizeMB(uint64_t sizeBytes) {
    if (sizeBytes == 0) return "";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f MB",
                  static_cast<double>(sizeBytes) / (1024.0 * 1024.0));
    return buf;
}

// Create Multi-Workspace button (single-file mode): accent-tinted, with the
// disabled/hint variants of the original flow.
void renderCreateMultiWorkspaceButton() {
    const AccentColor ac = StringToAccentColor(appState.currentAccentColor);
    const bool anyWorkspace = !appState.sessions.empty();
    const int src = (appState.activeTabKind == ActiveTabKind::Workspace &&
                     appState.activeSessionIdx >= 0)
                        ? appState.activeSessionIdx
                        : appState.lastActiveSessionIdx;
    const bool refEmbedded = anyWorkspace && src >= 0 &&
                             appState.sessions[src]->path.empty();
    if (anyWorkspace && !refEmbedded) {
        ImGui::PushStyleColor(ImGuiCol_Button, GetAccentMuted(ac));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetAccentHovered(ac));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, GetAccentActive(ac));
        if (ImGui::Button("Create Multi-Workspace", ImVec2(-FLT_MIN, 0))) {
            std::string defaultFolder;
            if (appState.active && std::filesystem::is_directory(appState.active->currentDirectory))
                defaultFolder = appState.active->currentDirectory;
            else if (appState.configPtr && !appState.configPtr->lastMultiWorkspacePath.empty())
                defaultFolder = std::filesystem::path(
                    appState.configPtr->lastMultiWorkspacePath).parent_path().string();
            std::string path = FileBrowser::showFileSaveDialog(
                "New Multi-Workspace", "HDF5 files", "*.h5",
                defaultFolder, "workspace.h5", glfwGetCurrentContext());
            if (!path.empty()) {
                // Autosave FIRST (before the archive is created): the embed is
                // a copy from disk, so unsaved edits must reach `srcPath` —
                // otherwise they would be lost when the dataset tab is
                // dropped below. Stale categories are written verbatim
                // (Ctrl+S semantics — never a mid-flow §1.5 prompt).
                // proceed-flag, NOT an early return: this code runs between
                // the button's PushStyleColor/PopStyleColor pair — an early
                // return would skip the pop and corrupt the style stack.
                auto& srcSess = *appState.sessions[src];
                bool proceed = true;
                if (srcSess.isDirty()) {
                    try {
                        saveSessionToDisk(appState, srcSess);
                    } catch (const std::exception& e) {
                        appState.errorMsg = std::string("Autosave failed:\n") + e.what();
                        appState.showErrorPopup = true;
                        proceed = false;
                    }
                }
                if (proceed) {
                    // Embed a copy of the most relevant open dataset from disk.
                    const std::string srcPath = srcSess.path;
                    std::string newId, err;
                    if (multiWorkspaceCreateFromDataset(path, srcPath, newId, err)) {
                        multiWorkspaceOpenProject(appState, path, err);
                        // Drop the standalone session: the embedded copy takes
                        // its place (Option B). The autosave above left the
                        // session clean, so the parked-tab close removes it
                        // directly.
                        for (int i = 0;
                             i < static_cast<int>(appState.sessions.size()); ++i) {
                            if (appState.sessions[i]->path == srcPath) {
                                closeTab(appState, i);
                                break;
                            }
                        }
                        // The embedded source is immediately opened in a tab
                        // (queued swap + deferred load at frame top).
                        openEmbeddedInNewTab(appState, path, newId);
                        rememberMultiWorkspace(appState, path);
                        appState.needsRedraw = true;
                    } else {
                        appState.errorMsg = "Create failed:\n" + err;
                        appState.showErrorPopup = true;
                    }
                }
            }
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Creates an empty multi-workspace .h5 and embeds the currently "
                              "open dataset into it. The dataset tab is replaced by the "
                              "embedded copy, opened as a tab.");
    } else if (refEmbedded) {
        ImGui::BeginDisabled(true);
        ImGui::Button("Create Multi-Workspace", ImVec2(-FLT_MIN, 0));
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The reference tab is embedded in a multi-workspace. "
                              "Create from a filesystem dataset instead.");
    } else {
        ImGui::TextDisabled("Open a workspace first — the Session tab can then "
                            "turn it into a multi-workspace.");
    }
}

}  // namespace

// Rename dataset / experiment modal (state + seed helpers live in the
// anonymous namespace above; this member function is defined at file scope).
void SessionTab::renderRenameModal() {
    static int focus = 0;
    static bool wasOpen = false;
    if (g_renameKind == RenameKind::None) {
        wasOpen = false;
        return;
    }
    ImGui::OpenPopup("Rename##session");
    beginModal(420.0f, modalAccent());
    if (ImGui::BeginPopupModal("Rename##session", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        const char* kindText =
            (g_renameKind == RenameKind::Dataset) ? "Dataset" : "Experiment";
        ImGui::Text("Rename %s", kindText);
        ImGui::Spacing();
        const std::string current =
            (g_renameKind == RenameKind::Dataset)
                ? currentSourceName(g_renameDatasetId)
                : ((g_renameExpIdx >= 0 &&
                    g_renameExpIdx < static_cast<int>(appState.experiments.size()))
                       ? appState.experiments[g_renameExpIdx]->instanceName
                       : std::string());
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
        ImGui::TextWrapped("Current: %s", current.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        // No EnterReturnsTrue: modalButtonRow below already treats Enter/Space
        // as a button activation — combining them would double-fire Confirm on
        // one Enter (same pattern as the New-Recipe-From-Dataset form).
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("New name", g_renameBuf, sizeof(g_renameBuf),
                         ImGuiInputTextFlags_AutoSelectAll);
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        int pressed = modalButtonRow({"Rename", "Cancel"}, focus, wasOpen, modalAccent());
        if (pressed == 0) {
            std::string name = g_renameBuf;
            const size_t b = name.find_first_not_of(" \t");
            const size_t e = name.find_last_not_of(" \t");
            name = (b == std::string::npos) ? std::string() : name.substr(b, e - b + 1);
            if (!name.empty()) {
                std::string err;
                if (g_renameKind == RenameKind::Dataset) {
                    renameDatasetSource(appState, g_renameDatasetId, name, err);
                    if (!err.empty()) {
                        appState.errorMsg = "Rename failed:\n" + err;
                        appState.showErrorPopup = true;
                    }
                } else if (g_renameExpIdx >= 0 &&
                           g_renameExpIdx < static_cast<int>(appState.experiments.size())) {
                    appState.experiments[g_renameExpIdx]->rename(name);
                    appState.needsRedraw = true;
                }
            }
            g_renameKind = RenameKind::None;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        } else if (pressed == 1 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            g_renameKind = RenameKind::None;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        wasOpen = true;
    } else {
        wasOpen = false;
    }
    endModal();
}

// One experiment-type card (column c) — defined below (file scope, after
// the anonymous namespace), used by renderAvailableExperimentsPanel.
static void renderExperimentTypeCard(const char* title, const char* desc, EnvType type);

std::string SessionTab::title() const {
    return titleCache_;
}

void SessionTab::render() {
    renderRemoveConfirm();
    renderRenameModal();
    renderBatchConfirmModal();
    renderBatchDeleteModal();
    renderBatchProgressModal();
    renderNewFromDatasetModals();
    renderBatchImportExport();
    if (appState.sessionTab.multiWorkspaceOpen) {
        renderMultiWorkspace();
    } else {
        renderSingleFile();
    }
}

void SessionTab::tickAsync() {
    batchTick(appState);   // no-op unless a batch is Running
}

// Single-file mode: hero card + [Create Multi-Workspace…] (HL §3.5), hosted in
// the Datasets panel (the natural home — the other two panels keep their
// empty states so the dock layout is stable across the mode switch).
void SessionTab::renderSingleFile() {
    renderSessionPanel("Datasets", [this]() {
        const AccentColor ac = StringToAccentColor(appState.currentAccentColor);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 10.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, GetAccentVeryMuted(ac));
        ImGui::PushStyleColor(ImGuiCol_Border, GetAccentSubtle(ac));
        const bool open = ImGui::BeginChild("##singleCard", ImVec2(0.0f, 0.0f), true);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        if (open) {
            ImGui::TextUnformatted("Single dataset session");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
            ImGui::TextWrapped("This session holds a single dataset. Create a "
                               "multi-workspace file to embed datasets and open "
                               "them side by side as tabs.");
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            ImGui::Spacing();
            renderCreateMultiWorkspaceButton();
        }
        ImGui::EndChild();
    });
    renderSessionPanel("Active Experiments", [this]() { renderActiveExperimentsPanel(); });
    renderSessionPanel("Available Experiments", [this]() { renderAvailableExperimentsPanel(); });
}

// Multi-workspace mode: four dockable panels docked DIRECTLY in the main
// dock space — Datasets (left), Active Experiments, Available Experiments and
// Batch Processing (stacked right) per the default layout in
// rebuildDefaultLayout.
void SessionTab::renderMultiWorkspace() {
    renderSessionPanel("Datasets", [this]() {
        renderMultiWorkspaceCard(appState.sessionTab.multiWorkspacePath);
        renderDatasetsPanel();
    });
    renderSessionPanel("Active Experiments", [this]() { renderActiveExperimentsPanel(); });
    renderSessionPanel("Available Experiments", [this]() { renderAvailableExperimentsPanel(); });
    renderSessionPanel("Batch Processing", [this]() { renderBatchProcessingPanel(); });
}

// (a) embedded datasets: wrapped two-line rows (name + metadata) in a
// scrollable list, [+ Add Dataset] pinned at the bottom.
void SessionTab::renderDatasetsPanel() {
    const float rowH = ImGui::GetFrameHeight();
    ImGui::BeginChild("##datasetsList",
                      ImVec2(0.0f, -(rowH * 2.0f + ImGui::GetStyle().ItemSpacing.y * 2.0f)),
                      false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (appState.sessionTab.sources.empty()) {
        renderCenteredEmptyLine("No datasets embedded yet.", 0.25f);
        renderCenteredEmptyLine("Use \"+ Add Dataset\" below to embed one.", 0.05f);
    }
    for (size_t i = 0; i < appState.sessionTab.sources.size(); ++i) {
        const auto& src = appState.sessionTab.sources[i];

        // Right zone: Delete button + accent line; wrap text must stop short.
        const float availW = ImGui::GetContentRegionAvail().x - 10.0f -
                             rowDeleteButtonWidth() - 14.0f;
        const std::vector<std::string> nameLines =
            wrapToLines(src.name, availW, 2);
        std::string meta =
            std::to_string(src.memberCount) + " measurement" +
            (src.memberCount == 1 ? "" : "s") + " · created " +
            prettyTimestamp(src.createdIso);
        const std::string sizeMB = formatSizeMB(src.sizeBytes);
        if (!sizeMB.empty()) meta += " · " + sizeMB;
        std::vector<std::string> lines = nameLines;
        for (auto& l : wrapToLines(meta, availW, 2)) lines.push_back(std::move(l));
        const WrappedRow row =
            renderWrappedRow(static_cast<int>(i), lines,
                             static_cast<int>(nameLines.size()), kRowTextIndent);
        // Right-click menu (attached to the row Selectable — the no-arg
        // BeginPopupContextItem derives its id from that item, per-row unique).
        // Export writes the stored source to a standalone .h5 (deferred,
        // "Exporting..." overlay, non-destructive). Delete mirrors the row
        // Delete button below; Rename opens the shared modal.
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem("Rename")) {
                beginRenameDataset(src.id);
            }
            if (ImGui::MenuItem("Export")) {
                // Default folder: beside the multi-workspace archive (or the
                // last remembered one). Default name: sanitized display name + .h5.
                std::string folder;
                if (!appState.sessionTab.multiWorkspacePath.empty())
                    folder = std::filesystem::path(
                        appState.sessionTab.multiWorkspacePath).parent_path().string();
                else if (appState.configPtr &&
                         !appState.configPtr->lastMultiWorkspacePath.empty())
                    folder = std::filesystem::path(
                        appState.configPtr->lastMultiWorkspacePath).parent_path().string();
                std::string path = FileBrowser::showFileSaveDialog(
                    "Export Dataset", "HDF5 files", "*.h5", folder,
                    exportDefaultName(src.id), glfwGetCurrentContext());
                if (!path.empty()) {
                    requestExportDataset(appState, src.id, path);
                    appState.needsRedraw = true;
                }
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem("Delete")) {
                g_removeSourceId = src.id;
                g_showRemoveConfirm = true;
                appState.needsRedraw = true;
            }
            ImGui::EndPopup();
        }
        if (renderRowRemoveButton(static_cast<int>(i), row, row.hovered)) {
            g_removeSourceId = src.id;
            g_showRemoveConfirm = true;
            appState.needsRedraw = true;
        }
        if (row.clicked) {
            openEmbeddedInNewTab(appState, appState.sessionTab.multiWorkspacePath,
                                 src.id);
        }
    }
    ImGui::EndChild();
    renderAddDatasetButton();
}

// (b) active experiments: live instances (Phase 3). Rows match the Datasets
// list style (right-aligned Delete + wrapped title/metadata, accent dot when
// active). The comment (if any) is shown grey below the name. Click →
// activate tab.
void SessionTab::renderActiveExperimentsPanel() {
    ImGui::BeginChild("##activeEnvsList", ImVec2(0.0f, 0.0f), false,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (appState.experiments.empty()) {
        renderCenteredEmptyLine("No experiments open.", 0.45f);
    }
    for (size_t i = 0; i < appState.experiments.size(); ++i) {
        auto* env = appState.experiments[i].get();

        // Right zone: Delete button + accent line; wrap text must stop short.
        const float availW = ImGui::GetContentRegionAvail().x - 10.0f -
                             rowDeleteButtonWidth() - 14.0f;
        const std::vector<std::string> titleLines =
            wrapToLines(env->tabLabel(), availW, 2);
        // Absorbance: picked samples. Comparator: the artifact type. Type
        // first, then the count (Absorbance) or artifact (Comparator), then
        // the persisted archive size (Absorbance only — comparator archives
        // hold no per-experiment results).
        std::string meta = std::string(experimentTypeName(env->type)) + " · ";
        if (env->type == EnvType::Absorbance) {
            meta += std::to_string(env->curves.size()) + " curve" +
                    (env->curves.size() == 1 ? "" : "s");
        } else {
            meta += artifactLabel(static_cast<ComparatorArtifact>(env->artifactSelector));
        }
        const std::string sizeMB = formatSizeMB(env->sizeBytes);
        if (!sizeMB.empty() && env->type == EnvType::Absorbance)
            meta += " · " + sizeMB;
        std::vector<std::string> lines = titleLines;
        for (auto& l : wrapToLines(meta, availW, 1)) lines.push_back(std::move(l));
        if (!env->comment.empty())
            for (auto& l : wrapToLines(env->comment, availW, 2))
                lines.push_back(std::move(l));
        const WrappedRow row =
            renderWrappedRow(static_cast<int>(i), lines,
                             static_cast<int>(titleLines.size()), kRowTextIndent);
        // Right-click menu: Rename / Delete (Delete ≡ the row Delete button;
        // transient removal shifts experiments[], so break AFTER EndPopup).
        if (ImGui::BeginPopupContextItem()) {
            bool doitBreak = false;
            if (ImGui::MenuItem("Rename")) {
                beginRenameExperiment(static_cast<int>(i));
            }
            if (ImGui::MenuItem("Delete")) {
                env->requestDelete();
                doitBreak = true;
            }
            ImGui::EndPopup();
            if (doitBreak) break;
        }
        if (renderRowRemoveButton(static_cast<int>(i), row, row.hovered)) {
            // Deletion happens HERE (the tab selector's close only
            // deactivates). Dirty/persisted instances confirm via the modal.
            env->requestDelete();
            break;   // experiments vector changed
        }
        if (row.clicked) {
            activateExperiment(appState, static_cast<int>(i));
        }
    }
    ImGui::EndChild();
}

// (c) available experiment types: clickable cards → create instance (Phase 3).
void SessionTab::renderAvailableExperimentsPanel() {
    ImGui::BeginChild("##availableEnvsList", ImVec2(0.0f, 0.0f), false,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    renderExperimentTypeCard("Absorbance",
                      "Calculate absorbance and transmission spectra.",
                      EnvType::Absorbance);
    renderExperimentTypeCard("Comparator", "Compare information from multiple datasets",
                      EnvType::Comparator);
    ImGui::EndChild();
}

// One experiment-type card: accent-framed, clickable — creates a new
// instance (auto-name, activated).
static void renderExperimentTypeCard(const char* title, const char* desc, EnvType type) {
    const AccentColor ac = StringToAccentColor(appState.currentAccentColor);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    // Zero X padding: the row lists' children are borderless (padding 0), so
    // this child's content origin must coincide with theirs for the shared
    // content-anchored accent offsets to land on the same pixels.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 8.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, GetAccentSubtle(ac));
    // First row: title + 2x-size "+ New" (drawn via the draw list — no second
    // font is loaded; AddText scales the default font's glyphs). The band is
    // tall enough for the big label; the description starts below it.
    const float bigH = ImGui::GetFontSize() * 1.5f;
    const bool open = ImGui::BeginChild(title,
        ImVec2(0.0f, 8.0f + bigH + 6.0f + ImGui::GetTextLineHeightWithSpacing() + 8.0f), true);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (open) {
        const ImVec2 wpos = ImGui::GetWindowPos();
        const ImVec2 wsize = ImGui::GetWindowSize();
        // Content origin (zero X padding → == child edge): the shared anchor
        // for the accent line and text offsets.
        const ImVec2 contentMin = ImGui::GetCursorScreenPos();
        // Hover highlight matching the Active Experiments rows (Selectable
        // hover = ImGuiCol_HeaderHovered). Child windows share the parent's
        // draw list, so the fill lands under the text, inside the child rect.
        const bool hovered = ImGui::IsWindowHovered();
        if (hovered) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y),
                ImGui::ColorConvertFloat4ToU32(GetAccentHovered(ac)), 6.0f);
        }
        // Vertical accent line (white on hover) at the shared content-origin
        // inset (kRowAccentIndent) — same position as every row list.
        {
            const ImU32 lineCol = hovered
                ? ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f))
                : ImGui::ColorConvertFloat4ToU32(modalAccent());
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(contentMin.x + kRowAccentIndent, wpos.y + 2.0f),
                ImVec2(contentMin.x + kRowAccentIndent + 4.0f,
                       wpos.y + wsize.y - 2.0f),
                lineCol);
        }
        // Title (and description below) start at the shared text indent,
        // matching the row lists. Indent() (not SetCursorPosX): ItemSize
        // resets the cursor X to the window's line start after every item,
        // which would throw the description back to the left edge.
        ImGui::Indent(kRowTextIndent);
        ImGui::TextUnformatted(title);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const char* newLabel = "+ New";
            const float newW = ImGui::CalcTextSize(newLabel).x * 1.5f;
            dl->AddText(ImGui::GetFont(), bigH,
                        ImVec2(wpos.x + ImGui::GetWindowWidth() -
                                   ImGui::GetStyle().WindowPadding.x - newW,
                               wpos.y + 8.0f),
                        ImGui::ColorConvertFloat4ToU32(modalAccent()), newLabel);
        }
        ImGui::SetCursorPosY(8.0f + bigH + 6.0f);
        // Description: dim gray, brightened on hover (TextDisabled is nearly
        // unreadable on the accent hover fill).
        ImGui::PushStyleColor(ImGuiCol_Text, hovered
            ? ImVec4(0.80f, 0.80f, 0.80f, 1.0f)
            : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
        ImGui::TextWrapped("%s", desc);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::Unindent(kRowTextIndent);
    }
    ImGui::EndChild();
    if (ImGui::IsItemClicked()) {
        createExperiment(appState, type);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Create a new %s experiment.", title);
    ImGui::Spacing();
}

// ══════════════════════════════════════════════════════════════════════════
// Batch Processing panel (M-batch) — recipes left, datasets right, modals
// below. All modals use the shared beginModal/endModal/modalButtonRow/
// drawModalAccentFrame styling.
// ══════════════════════════════════════════════════════════════════════════

void SessionTab::renderBatchProcessingPanel() {
    BatchPanelState& b = appState.sessionTab.batch;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float leftW = avail * 0.45f;
    // Bottom area below the columns holds the 4 small recipe buttons
    // (New from dataset / Import / Export / Delete) — "Batch process" lives
    // pinned inside the right column.
    const float bottomH = 4.0f * ImGui::GetFrameHeight() + 5.0f * ImGui::GetStyle().ItemSpacing.y;
    const AccentColor ac = StringToAccentColor(appState.currentAccentColor);

    // ── dataset list state + keyboard nav (panel level: current window is the
    // panel root, so ChildWindows covers the root AND both columns — arrows
    // work without first clicking a dataset row). Manual per app convention
    // (SetKeyboardFocusHere is banned).
    const size_t n = appState.sessionTab.sources.size();
    if (b.datasetChecks.size() != n) {   // defensive: refreshBatchRecipes keeps these in sync
        b.datasetChecks.assign(n, false);
        b.datasetFocus = 0;
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && n > 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && b.datasetFocus > 0) {
            b.datasetFocus--;
            appState.needsRedraw = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && b.datasetFocus < static_cast<int>(n) - 1) {
            b.datasetFocus++;
            appState.needsRedraw = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
            b.datasetChecks[b.datasetFocus] = !b.datasetChecks[b.datasetFocus];
            appState.needsRedraw = true;
        }
    }

    // ── left column: recipes ────────────────────────────────────────────────
    ImGui::BeginChild("##batchRecipes", ImVec2(leftW, -bottomH), false,
                      ImGuiWindowFlags_AlwaysVerticalScrollbar);
    if (b.recipes.empty()) {
        renderCenteredEmptyLine("No recipes available.", 0.25f);
    }
    for (size_t i = 0; i < b.recipes.size(); ++i) {
        const Recipe& r = b.recipes[i];
        const bool builtin = i < builtinRecipes().size();
        const float availW = ImGui::GetContentRegionAvail().x - 10.0f;
        std::vector<std::string> lines =
            wrapToLines(builtin ? r.name + " (built-in)" : r.name, availW, 1);
        std::string meta = builtin ? "Built-in" : "In workspace";
        if (!r.comment.empty()) meta += "  " + r.comment;
        for (auto& l : wrapToLines(meta, availW, 2)) lines.push_back(std::move(l));
        const WrappedRow row = renderWrappedRow(
            static_cast<int>(i), lines, 1, kRowTextIndent,
            b.selectedRecipe == static_cast<int>(i));
        if (row.clicked) {
            b.selectedRecipe = static_cast<int>(i);
            appState.needsRedraw = true;
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // ── right column: Select header, scrollable dataset list, pinned
    // "Batch process" button at the bottom (header and button never scroll) ──
    ImGui::BeginChild("##batchDatasets", ImVec2(0.0f, -bottomH), false);
    {
        ImGui::TextUnformatted("Select:");
        ImGui::SameLine();
        if (ImGui::Button("All##batchSelect")) {
            for (size_t i = 0; i < b.datasetChecks.size(); ++i) b.datasetChecks[i] = true;
            appState.needsRedraw = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("None##batchSelect")) {
            for (size_t i = 0; i < b.datasetChecks.size(); ++i) b.datasetChecks[i] = false;
            appState.needsRedraw = true;
        }
        const float listH = ImGui::GetContentRegionAvail().y
                          - ImGui::GetFrameHeight() * 2.0f
                          - ImGui::GetStyle().ItemSpacing.y * 2.0f;
        ImGui::BeginChild("##batchDatasetList", ImVec2(0.0f, listH), false,
                          ImGuiWindowFlags_AlwaysVerticalScrollbar);
        if (n == 0) {
            renderCenteredEmptyLine("No datasets embedded yet.", 0.25f);
        }
        for (size_t i = 0; i < n; ++i) {
            ImGui::PushID(static_cast<int>(i));
            bool checked = b.datasetChecks[i];
            // Checkbox first, then a labelled selectable filling the rest of the
            // row. An empty-label selectable's hit rect spans the full row width
            // and swallows the checkbox clicks (only its bottom 4px worked).
            if (ImGui::Checkbox("", &checked)) {
                b.datasetFocus = static_cast<int>(i);
                appState.needsRedraw = true;
            }
            ImGui::SameLine();
            if (ImGui::Selectable(appState.sessionTab.sources[i].name.c_str(),
                                  b.datasetFocus == static_cast<int>(i))) {
                b.datasetFocus = static_cast<int>(i);
                appState.needsRedraw = true;
            }
            b.datasetChecks[i] = checked;
            ImGui::PopID();
        }
        ImGui::EndChild();

        // Pinned "Batch process" button → confirm modal. Disabled while
        // nothing is selected or a batch runs.
        bool anyChecked = false;
        for (bool c : b.datasetChecks)
            if (c) { anyChecked = true; break; }
        const bool enabled = b.selectedRecipe >= 0 && anyChecked && b.phase == BatchPhase::Idle;
        if (!enabled) ImGui::BeginDisabled();
        ImGui::PushStyleColor(ImGuiCol_Button, GetAccentMuted(ac));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetAccentHovered(ac));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, GetAccentActive(ac));
        if (ImGui::Button("Batch process", ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 2.0f))) {
            b.showConfirm = true;
            appState.needsRedraw = true;
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Apply the selected recipe to all checked datasets.");
        if (!enabled) ImGui::EndDisabled();
    }
    ImGui::EndChild();

    // three bottom buttons (bottom-left, under the recipes column):
    // New from dataset / Import / Export
    ImGui::PushStyleColor(ImGuiCol_Button, GetAccentMuted(ac));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GetAccentHovered(ac));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, GetAccentActive(ac));
    if (ImGui::Button("New from dataset", ImVec2(leftW, 0)))
        b.showNewFromDataset = true;
    if (ImGui::Button("Import", ImVec2(leftW, 0))) {
        g_batchImportRequested = true;
        appState.needsRedraw = true;
    }
    ImGui::PopStyleColor(3);
    if (b.selectedRecipe < 0) ImGui::BeginDisabled();
    if (ImGui::Button("Export", ImVec2(leftW, 0))) {
        g_batchExportRequested = true;
        appState.needsRedraw = true;
    }
    if (b.selectedRecipe < 0) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Select a recipe to export.");
    }

    // Delete (very bottom of the left column): disabled for built-ins — they
    // cannot be removed. Same base style, bright-red fill on hover (the
    // session-tab delete look, renderRowRemoveButton).
    const bool delEnabled = b.selectedRecipe >= 0 &&
                            b.selectedRecipe >= static_cast<int>(builtinRecipes().size());
    if (!delEnabled) ImGui::BeginDisabled();
    ImGui::PushStyleColor(ImGuiCol_Button, GetAccentMuted(ac));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.0f, 0.2f, 0.2f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.1f, 0.1f, 1.0f));
    if (ImGui::Button("Delete", ImVec2(leftW, 0))) {
        b.showDeleteConfirm = true;
        appState.needsRedraw = true;
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Delete the selected recipe from this workspace.");
    if (!delEnabled) {
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Select a workspace recipe to delete — built-in "
                              "recipes cannot be removed.");
    }
}

void SessionTab::renderBatchConfirmModal() {
    BatchPanelState& b = appState.sessionTab.batch;
    static int focus = 0;
    static bool wasOpen = false;
    if (!b.showConfirm) {
        wasOpen = false;
        return;
    }
    ImGui::OpenPopup("Batch Confirm##session");
    beginModal(460.0f, modalAccent());
    if (ImGui::BeginPopupModal("Batch Confirm##session", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::Text("Apply recipe");
        ImGui::Spacing();
        int count = 0;
        for (bool c : b.datasetChecks)
            if (c) count++;
        const std::string name =
            (b.selectedRecipe >= 0 && b.selectedRecipe < static_cast<int>(b.recipes.size()))
                ? b.recipes[b.selectedRecipe].name
                : "";
        ImGui::TextWrapped("Apply \"%s\" to %d dataset%s? All existing derivatives "
                           "will be stripped before calculation.",
                           name.c_str(), count, count == 1 ? "" : "s");
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text,
                              ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
        ImGui::TextWrapped("Open dataset tabs are updated immediately: their results "
                           "and settings match the recipe.");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        int pressed = modalButtonRow({"Run", "Cancel"}, focus, wasOpen, modalAccent());
        if (pressed == 0) {
            beginBatch(appState);
            b.showConfirm = false;
            ImGui::CloseCurrentPopup();
        } else if (pressed == 1 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            b.showConfirm = false;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        wasOpen = true;
    } else {
        wasOpen = false;
    }
    endModal();
}

void SessionTab::renderBatchDeleteModal() {
    BatchPanelState& b = appState.sessionTab.batch;
    static int focus = 0;
    static bool wasOpen = false;
    static std::string error;
    if (!b.showDeleteConfirm) {
        wasOpen = false;
        error.clear();
        return;
    }
    ImGui::OpenPopup("Batch Delete Recipe##session");
    beginModal(460.0f, modalAccent());
    if (ImGui::BeginPopupModal("Batch Delete Recipe##session", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::Text("Delete recipe");
        ImGui::Spacing();
        const std::string name =
            (b.selectedRecipe >= 0 && b.selectedRecipe < static_cast<int>(b.recipes.size()))
                ? b.recipes[b.selectedRecipe].name
                : "";
        ImGui::TextWrapped("Delete \"%s\" from this workspace?", name.c_str());
        ImGui::Spacing();
        if (!error.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.4f, 1.0f));
            ImGui::TextWrapped("%s", error.c_str());
            ImGui::PopStyleColor();
            ImGui::Spacing();
        }
        ImGui::Separator();
        ImGui::Spacing();
        int pressed = modalButtonRow({"Cancel", "Delete"}, focus, wasOpen, modalAccent());
        if (pressed == 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            b.showDeleteConfirm = false;
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        } else if (pressed == 1) {
            std::string err;
            if (multiWorkspaceRecipeRemove(appState.sessionTab.multiWorkspacePath, name, err)) {
                refreshBatchRecipes(appState);
                b.showDeleteConfirm = false;
                appState.needsRedraw = true;
                ImGui::CloseCurrentPopup();
            } else {
                error = err;
                appState.needsRedraw = true;
            }
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        wasOpen = true;
    } else {
        wasOpen = false;
    }
    endModal();
}

void SessionTab::renderBatchProgressModal() {
    BatchPanelState& b = appState.sessionTab.batch;
    if (b.phase == BatchPhase::Idle) return;
    static int focus = 0;
    static bool wasOpen = false;
    ImGui::OpenPopup("Batch Progress##session");
    beginModal(480.0f, modalAccent());
    if (ImGui::BeginPopupModal("Batch Progress##session", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::Text("Batch Processing");
        ImGui::Spacing();
        const BatchJob& j = b.job;
        const float barW = ImGui::GetContentRegionAvail().x;
        const int total = j.totalDatasets();
        if (b.phase == BatchPhase::Running) {
            // Deep accent fills (GetAccentDark) so the white overlay text in
            // each bar stays readable on every accent color — the theme's
            // default PlotHistogram yellow would wash it out.
            ImGui::PushStyleColor(
                ImGuiCol_PlotHistogram,
                GetAccentDark(StringToAccentColor(appState.currentAccentColor)));
            ImGui::PushStyleColor(
                ImGuiCol_PlotHistogramHovered,
                GetAccentDark(StringToAccentColor(appState.currentAccentColor)));
            // top bar — datasets
            char topBuf[48];
            const float topPct = total > 0 ? static_cast<float>(j.completedDatasets) / total : 0.0f;
            std::snprintf(topBuf, sizeof(topBuf), "%d/%d datasets",
                          j.completedDatasets, total);
            ImGui::ProgressBar(topPct, ImVec2(barW, 0.0f), topBuf);
            // bottom bar — granular work of the current dataset (files + allan)
            float granPct = 0.0f;
            char granBuf[64];
            if (j.submitted > 0) {
                double done = j.completed;
                double units = j.submitted;
                if (j.allanTotal > 0) {
                    done += static_cast<double>(j.allanCompleted) / j.allanTotal;
                    units += 1.0;
                }
                granPct = static_cast<float>(done / units);
            }
            std::snprintf(granBuf, sizeof(granBuf), "Dataset %d/%d (%d/%d files)",
                          j.currentIdx + 1, total, j.completed, j.submitted);
            ImGui::ProgressBar(granPct, ImVec2(barW, 0.0f), granBuf);
            ImGui::PopStyleColor(2);
            // dim error lines (last 5)
            if (!j.errors.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                const size_t start = j.errors.size() > 5 ? j.errors.size() - 5 : 0;
                for (size_t i = start; i < j.errors.size(); ++i) {
                    ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
                    ImGui::TextWrapped("%s", j.errors[i].c_str());
                    ImGui::PopTextWrapPos();
                }
                ImGui::PopStyleColor();
            }
        } else {   // Done: OK button (modal blocks tab switching, so it stays up)
            ImGui::TextWrapped("%d/%d dataset%s processed.", j.completedDatasets,
                               total, total == 1 ? "" : "s");
            if (!j.errors.empty()) {
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text,
                                      ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("%zu dataset(s) with warnings or errors.",
                                   j.errors.size());
                const size_t start = j.errors.size() > 5 ? j.errors.size() - 5 : 0;
                for (size_t i = start; i < j.errors.size(); ++i) {
                    ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
                    ImGui::TextWrapped("%s", j.errors[i].c_str());
                    ImGui::PopTextWrapPos();
                }
                ImGui::PopStyleColor();
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            int pressed = modalButtonRow({"OK"}, focus, wasOpen, modalAccent());
            if (pressed == 0) {
                b.phase = BatchPhase::Idle;
                appState.needsRedraw = true;
                ImGui::CloseCurrentPopup();
            }
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        wasOpen = true;
    } else {
        wasOpen = false;
    }
    endModal();
}

// Capture source for "New recipe from dataset": an OPEN tab's LIVE workspace
// wins over the on-disk copy — its unsaved edits (notably the interferogram
// trim, which only reaches workspaceJson through captureViewState) must land in
// the recipe. captureViewState() refreshes live->workspace.workspaceJson from
// the CURRENT session fields (exactly what Save writes), then the workspace is
// copied out (members included). With no open tab for that source the dataset
// is read from disk as before.
static Workspace captureRecipeSource(const std::string& multiPath,
                                     const std::string& datasetId, std::string& err) {
    err.clear();
    const std::string srcKey = multiPath + "#" + datasetId;
    for (const auto& sess : appState.sessions) {
        if (!sess || sess->key != srcKey) continue;
        captureViewState(*sess);          // session fields -> workspaceJson
        return sess->workspace;           // copy
    }
    return multiWorkspaceLoadSource(multiPath, datasetId, err);
}

void SessionTab::renderNewFromDatasetModals() {
    BatchPanelState& b = appState.sessionTab.batch;
    // ── step 1: dataset picker ───────────────────────────────────────────────
    if (b.showNewFromDataset) {
        ImGui::OpenPopup("New Recipe from Dataset##batch");
        beginModal(520.0f, modalAccent(), false);
        if (ImGui::BeginPopupModal("New Recipe from Dataset##batch", nullptr,
                                   ImGuiWindowFlags_NoTitleBar)) {
            ImGui::Text("New recipe from dataset");
            ImGui::Spacing();
            ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
            ImGui::TextWrapped("Mirror the selected dataset's derivative artifacts "
                               "and processing settings into a new recipe.");
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::BeginChild("##newRecipePick", ImVec2(0.0f, 180.0f), false,
                              ImGuiWindowFlags_AlwaysVerticalScrollbar);
            for (size_t i = 0; i < appState.sessionTab.sources.size(); ++i) {
                const auto& src = appState.sessionTab.sources[i];
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::Selectable(src.name.c_str(), false, 0,
                                      ImVec2(ImGui::GetContentRegionAvail().x, 0.0f))) {
                    b.pickedDatasetId = src.id;
                    b.showNewFromDataset = false;
                    b.showNewFromDatasetForm = true;
                    b.importError.clear();
                    b.nameBuffer[0] = '\0';
                    b.commentBuffer[0] = '\0';
                    b.overrideRefLaser = false;
                    b.overrideSensitivity = false;
                    ImGui::CloseCurrentPopup();
                    appState.needsRedraw = true;
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::Spacing();
            if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                b.showNewFromDataset = false;
                appState.needsRedraw = true;
                ImGui::CloseCurrentPopup();
            }
            drawModalAccentFrame(modalAccent());
            ImGui::EndPopup();
        }
        endModal();
    }
    // ── step 2: name / comment / override checkboxes ─────────────────────────
    if (!b.showNewFromDatasetForm) return;
    static int formFocus = 0;
    static bool formWasOpen = false;
    ImGui::OpenPopup("New Recipe Settings##batch");
    beginModal(520.0f, modalAccent(), false);
    if (ImGui::BeginPopupModal("New Recipe Settings##batch", nullptr,
                               ImGuiWindowFlags_NoTitleBar)) {
        std::string srcName = b.pickedDatasetId;
        for (const auto& src : appState.sessionTab.sources)
            if (src.id == b.pickedDatasetId) { srcName = src.name; break; }
        ImGui::Text("Recipe from \"%s\"", srcName.c_str());
        ImGui::Spacing();
        ImGui::InputText("Name", b.nameBuffer, sizeof(b.nameBuffer));
        ImGui::InputText("Comment", b.commentBuffer, sizeof(b.commentBuffer));
        ImGui::Spacing();
        ImGui::Checkbox("Override reference laser wavelength", &b.overrideRefLaser);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Pin the captured dataset's ref-laser value into the "
                              "recipe; otherwise every target dataset uses its own.");
        ImGui::Checkbox("Override detector sensitivity", &b.overrideSensitivity);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Pin the captured dataset's sensitivity into the "
                              "recipe; otherwise every target dataset uses its own.");
        if (!b.importError.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.4f, 1.0f));
            ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
            ImGui::TextWrapped("%s", b.importError.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        int pressed = modalButtonRow({"Create", "Cancel"}, formFocus, formWasOpen,
                                     modalAccent());
        if (pressed == 0) {
            std::string name(b.nameBuffer);
            while (!name.empty() && name.back() == ' ') name.pop_back();
            while (!name.empty() && name.front() == ' ') name.erase(0, 1);
            if (name.empty()) {
                b.importError = "Recipe name is required.";
            } else {
                bool collision = false;
                for (const auto& r : b.recipes)
                    if (r.name == name) { collision = true; break; }
                // Disk-aware: the in-memory list is a snapshot, so a recipe
                // written by an earlier session would be silently overwritten
                // (multiWorkspaceRecipeWrite replaces by name).
                std::vector<std::string> diskNames;
                std::string lerr;
                if (multiWorkspaceRecipeList(appState.sessionTab.multiWorkspacePath,
                                             diskNames, lerr)) {
                    for (const auto& dn : diskNames)
                        if (dn == name) { collision = true; break; }
                }
                if (collision) {
                    b.importError = "A recipe named \"" + name + "\" already exists.";
                } else {
                    std::string err;
                    Workspace ws = captureRecipeSource(
                        appState.sessionTab.multiWorkspacePath, b.pickedDatasetId, err);
                    if (!err.empty() || ws.format.empty()) {
                        b.importError = "load failed: " + err;
                    } else {
                        Recipe r = recipeFromWorkspace(ws, b.overrideRefLaser,
                                                       b.overrideSensitivity, err);
                        if (!err.empty()) {
                            b.importError = err;
                        } else {
                            r.name = name;
                            r.comment = b.commentBuffer;
                            // Validate-before-write: a recipe that
                            // refreshBatchRecipes would skip must never be
                            // written silently.
                            const nlohmann::json rj = recipeToJson(r);
                            std::string verr;
                            recipeFromJson(rj, verr);
                            if (!verr.empty()) {
                                b.importError =
                                    "internal: recipe failed self-validation: " + verr;
                            } else if (multiWorkspaceRecipeWrite(
                                           appState.sessionTab.multiWorkspacePath,
                                           name, rj, err)) {
                                refreshBatchRecipes(appState);
                                b.showNewFromDatasetForm = false;
                                b.pickedDatasetId.clear();
                                b.importError.clear();
                                ImGui::CloseCurrentPopup();
                                appState.needsRedraw = true;
                            } else {
                                b.importError = "save failed: " + err;
                            }
                        }
                    }
                }
            }
            appState.needsRedraw = true;
        } else if (pressed == 1 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            b.showNewFromDatasetForm = false;
            b.pickedDatasetId.clear();
            b.importError.clear();
            appState.needsRedraw = true;
            ImGui::CloseCurrentPopup();
        }
        drawModalAccentFrame(modalAccent());
        ImGui::EndPopup();
        formWasOpen = true;
    } else {
        formWasOpen = false;
    }
    endModal();
}

void SessionTab::renderBatchImportExport() {
    BatchPanelState& b = appState.sessionTab.batch;

    // Import: FileBrowser → recipeFromJson → multiWorkspaceRecipeWrite (no overwrite).
    if (g_batchImportRequested) {
        g_batchImportRequested = false;
        std::string path = FileBrowser::showFileOpenDialog(
            "Import Recipe", "JSON files", "*.json", glfwGetCurrentContext());
        if (!path.empty()) {
            auto ifsPtr = openInputFile(path);
            std::stringstream ss;
            if (ifsPtr) ss << ifsPtr->rdbuf();
            nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
            if (j.is_discarded()) {
                b.importError = "Not valid JSON: " + path;
                b.showImportError = true;
                appState.needsRedraw = true;
            } else {
                std::string err;
                Recipe r = recipeFromJson(j, err);
                if (!err.empty()) {
                    b.importError = err;
                    b.showImportError = true;
                    appState.needsRedraw = true;
                } else {
                    bool collision = false;
                    for (const auto& e : b.recipes)
                        if (e.name == r.name) { collision = true; break; }
                    if (collision) {
                        b.importError = "A recipe named \"" + r.name +
                                        "\" already exists.";
                        b.showImportError = true;
                        appState.needsRedraw = true;
                    } else if (!multiWorkspaceRecipeWrite(appState.sessionTab.multiWorkspacePath,
                                                 r.name, recipeToJson(r), err)) {
                        b.importError = "save failed: " + err;
                        b.showImportError = true;
                        appState.needsRedraw = true;
                    } else {
                        refreshBatchRecipes(appState);
                        appState.needsRedraw = true;
                    }
                }
            }
        }
    }
    // Export: recipeToJson → .json file.
    if (g_batchExportRequested) {
        g_batchExportRequested = false;
        if (b.selectedRecipe >= 0 && b.selectedRecipe < static_cast<int>(b.recipes.size())) {
            const Recipe& r = b.recipes[b.selectedRecipe];
            std::string path = FileBrowser::showFileSaveDialog(
                "Export Recipe", "JSON files", "*.json", "", "recipe.json",
                glfwGetCurrentContext());
            if (!path.empty()) {
                auto ofsPtr = openOutputFile(path);
                if (ofsPtr) *ofsPtr << recipeToJson(r).dump(2);
                if (!ofsPtr || !ofsPtr->good()) {
                    b.exportError = "Could not write: " + path;
                    b.showExportError = true;
                    appState.needsRedraw = true;
                }
            }
        }
    }

    // ── error modals ─────────────────────────────────────────────────────────
    auto renderErrorModal = [](const char* id, const char* title, bool& show,
                               std::string& msg) {
        static int focus = 0;
        static bool wasOpen = false;
        if (!show) { wasOpen = false; return; }
        ImGui::OpenPopup(id);
        beginModal(440.0f, modalAccent());
        if (ImGui::BeginPopupModal(id, nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
            ImGui::Text("%s", title);
            ImGui::Spacing();
            ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
            ImGui::TextWrapped("%s", msg.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            int pressed = modalButtonRow({"OK"}, focus, wasOpen, modalAccent());
            if (pressed == 0 || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                show = false;
                msg.clear();
                appState.needsRedraw = true;
                ImGui::CloseCurrentPopup();
            }
            drawModalAccentFrame(modalAccent());
            ImGui::EndPopup();
            wasOpen = true;
        } else {
            wasOpen = false;
        }
        endModal();
    };
    renderErrorModal("Import Failed##batch", "Import Failed",
                     b.showImportError, b.importError);
    renderErrorModal("Export Failed##batch", "Export Failed",
                     b.showExportError, b.exportError);
}
