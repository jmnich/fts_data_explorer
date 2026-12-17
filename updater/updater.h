#pragma once

#include <string>
#include <vector>

namespace updater {

// One-shot startup: removes stale update files and starts the automatic
// background check (honors its own cooldown/skip settings). Call once, as
// early as possible on the GUI path, before the window is created.
void startup();

// Menu entry: force a check now (ignores cooldown and the skipped version).
void requestManualCheck();

// Per-frame poll of the background worker (atomics only; safe before
// ImGui::NewFrame). Keeps the idle redraw gate informed.
void tick();

// Cancel the in-flight check/download when the user requests window close,
// so the service dtor's join at process exit is prompt. Idempotent and a
// no-op when no worker is in flight; the dtor join remains the safety net.
void cancelPendingUpdate();

// Draws the updater modal. Must be called first after ImGui::NewFrame(),
// before any other screen (the home screen included). Returns true when a
// modal was drawn this frame.
bool render();

// One-shot: true once, on the frame after the user chose "Restart Now" and
// the swap succeeded. The caller closes the window through its own path.
bool takeCloseRequest();

// True while the worker is in flight or the up-to-date toast is live
// (redraw gate). A static modal deliberately does NOT keep frames flowing;
// the frame loop kicks one frame on each modalVisible() edge instead.
bool busy();

// True while the update modal (or its up-to-date toast) is on screen. The app
// uses this to avoid opening other modal popups that would close it.
bool modalVisible();

// True when the user chose "Restart Now" and applyStaged() succeeded.
bool restartArmed();

// Record that the user vetoed a window close (exit-dirty modal Cancel)
// while a restart was armed. After this, relaunchPending() stays false so
// a later unrelated exit never surprise-relaunches. Cleared by every new
// check cycle and every new successful applyStaged().
void notifyUpdateCloseVetoed();

// True when main() should relaunch after the frame loop: a restart is
// armed AND its close was not vetoed.
bool relaunchPending();

// Relaunches the (already replaced) executable with the original argv.
// Used by main() after the frame loop has exited.
bool relaunch(const std::vector<std::string>& args);

// Best-effort removal of the <exe>.old update backup, called once at clean
// application exit. Implemented in updater_service.cpp (canonical
// declaration in updater_service.h); redeclared here with the identical
// signature so app code only needs updater.h.
void cleanupUpdateBackupAfterCleanExit();

// Settings menu toggle, persisted in the updater's own config file.
bool autoCheckEnabled();
void setAutoCheckEnabled(bool enabled);

} // namespace updater
