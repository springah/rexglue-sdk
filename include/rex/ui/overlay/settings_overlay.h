/**
 * @file        rex/ui/overlay/settings_overlay.h
 *
 * @brief       ImGui settings overlay dialog for cvar editing with save-to-config.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <rex/ui/imgui_dialog.h>

namespace rex::cvar {
struct FlagEntry;
}

struct ImFont;

namespace rex::ui {

// The app's own font for the settings overlay, picked for the display height
// every frame (an ImFont the app baked into the drawer's atlas, at the size it
// wants). The overlay then draws with that font at its baked size and scales
// its layout with it, instead of the 10 px base font stretched by
// overlay_scale. A null picker, or nullptr from it, keeps the stretched base
// font. (Same hook as futari_recomp's SDK tree, 2026-11-07.)
using OverlayFontPicker = std::function<ImFont*(float display_height)>;
void SetSettingsOverlayFontPicker(OverlayFontPicker picker);

// The app's say over which cvars the overlay lists, by cvar name.
//
// Hidden: in neither view, and "Reset all to defaults" leaves them alone (the
// player cannot see them change). Hiding "resolution" also drops the Display
// section's Resolution row. (As in futari_recomp's SDK tree, 2026-11-10.)
//
// Advanced: listed only with "Show advanced settings" on, whatever category
// they are in.
using OverlayCvarFilter = std::function<bool(std::string_view name)>;
void SetSettingsOverlayHiddenCvars(OverlayCvarFilter filter);
void SetSettingsOverlayAdvancedCvars(OverlayCvarFilter filter);

// A row's label in place of the raw cvar name. An empty answer keeps the name.
using OverlayCvarLabeler = std::function<std::string_view(std::string_view name)>;
void SetSettingsOverlayCvarLabels(OverlayCvarLabeler labeler);

// Rows of the app's own at the end of the Display section. Called inside that
// section's two-column table: per row, TableNextRow, TableNextColumn + the
// label, TableNextColumn + the widget.
void SetSettingsOverlayDisplayRows(std::function<void()> draw);

// Called after "Reset all to defaults" has reset the cvars, so the app can put
// the settings behind its own rows back to their defaults too.
void SetSettingsOverlayResetHandler(std::function<void()> on_reset);

class SettingsDialog : public ImGuiDialog {
 public:
  // config_path: where "Save to config" writes (e.g. exe_dir / "app.toml")
  SettingsDialog(ImGuiDrawer* imgui_drawer, std::filesystem::path config_path);
  ~SettingsDialog();

  // Replaces what the "Save to config" button does (default: cvar::SaveConfig
  // to config_path). For apps whose config file has a format of its own.
  void SetSaveHandler(std::function<void()> handler) { save_handler_ = std::move(handler); }

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  // Quick-access display settings (resolution preset, fullscreen, vsync) shown
  // above the generic cvar list when the root category is selected.
  void DrawDisplaySection();

  // Render one settings row into the currently-open 2-column table.
  // DrawCvarRow handles the generic value widget (+ modified marker / Reset);
  // DrawKeybindRow handles key capture, rebind/reset, and conflict detection.
  void DrawCvarRow(const rex::cvar::FlagEntry& entry);
  void DrawKeybindRow(const rex::cvar::FlagEntry& entry);

  std::filesystem::path config_path_;
  std::function<void()> save_handler_;
  char search_buf_[128] = {};
  std::string selected_category_;
  std::string capturing_bind_name_;
  // Why the last captured key was rejected (already bound elsewhere); shown
  // below the capture button until a free key is pressed or capture ends.
  std::string capture_conflict_;
};

}  // namespace rex::ui
