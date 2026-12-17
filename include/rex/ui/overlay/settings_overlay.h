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

// A section of the app's own (there can be several, one per category, drawn
// in the order they were set), listed in the category tree under `category`
// ("Input/Steering wheel"; it need not have any cvars) and drawn below that
// category's cvar rows whenever it is shown (the category itself, a parent of
// it, or the root), not while searching. `draw` lays out its own widgets (its
// own tables); after each widget that can be the first the gamepad's cursor
// lands on in the settings pane it calls `item_drawn`. A null `draw` removes
// that category's section; an empty category removes them all. (B on the gamepad reaches the
// dialog's OnGamepadBack as before: a subclass backs out of a step of the section's there.)
using OverlaySectionDraw = std::function<void(const std::function<void()>& item_drawn)>;
void SetSettingsOverlaySection(std::string category, OverlaySectionDraw draw);

// Called after "Reset all to defaults" has reset the cvars, so the app can put
// the settings behind its own rows back to their defaults too.
void SetSettingsOverlayResetHandler(std::function<void()> on_reset);

// "May these two binds share a key?" The key rows mark a key that two binds
// hold (and refuse it while rebinding), which is right for a clash and wrong
// for a layout that puts one key on two controls on purpose (a racing game's
// Up on the accelerator and on the stick's up, which only the menus read).
// Asked with the two binds' cvar names, in either order; true means that pair
// is never a conflict. Without a handler no pair may share.
using OverlayKeybindSharing = std::function<bool(std::string_view bind_a, std::string_view bind_b)>;
void SetSettingsOverlayKeybindSharing(OverlayKeybindSharing may_share);

class SettingsDialog : public ImGuiDialog {
 public:
  // config_path: where "Save to config" writes (e.g. exe_dir / "app.toml")
  SettingsDialog(ImGuiDrawer* imgui_drawer, std::filesystem::path config_path);
  ~SettingsDialog();

  // Replaces what the "Save to config" button does (default: cvar::SaveConfig
  // to config_path). For apps whose config file has a format of its own.
  void SetSaveHandler(std::function<void()> handler) { save_handler_ = std::move(handler); }

  // What the save had to say, shown under the buttons for a few seconds ("Saved",
  // or why the file could not be written). For a save handler to call.
  void SetSaveNotice(std::string text, bool is_error);

  // Called when the player closes the dialog from the gamepad: B with nothing
  // left to back out of (no open drop-down, no active item). The owner closes
  // the dialog its usual way AFTER this frame; the dialog must not be destroyed
  // inside the call. Without a handler B only backs out.
  void SetCloseHandler(std::function<void()> handler) { close_handler_ = std::move(handler); }

  // The dialog is navigated with a gamepad (the drawer feeds the pads to ImGui
  // and the guest's gamepad drivers go quiet while it is up): D-pad or left
  // stick moves, A activates, B backs out and then closes, LB / RB step from
  // pane to pane. The keyboard and the mouse work on it as before, and the
  // guest keeps the keyboard.
  bool WantsGamepadNavigation() const override { return true; }
  bool WantsKeyboardNavigation() const override { return false; }
  bool GamepadStickMovesCursor() const override { return true; }

 protected:
  void OnDraw(ImGuiIO& io) override;

  // The panes LB / RB step through. A subclass that draws windows of its own
  // after OnDraw adds them with SetExtraPanes; for each (kPaneCount + n) it
  // gives its window the focus when TakePaneFocusRequest answers true (once
  // per request; FocusLastItem after the item to land on) and calls
  // MarkPaneFocused while its window has ImGui's focus.
  enum Pane : int { kPaneCategories = 0, kPaneSettings, kPaneButtons, kPaneCount };
  void SetExtraPanes(int count) { extra_panes_ = count; }
  bool TakePaneFocusRequest(int pane);
  void MarkPaneFocused(int pane) { focused_pane_ = pane; }
  // Puts the gamepad's cursor on the item just drawn and shows it.
  static void FocusLastItem();
  // B on the gamepad with nothing of the dialog's own to back out of. A
  // subclass that used the press (a confirm step of its own) answers true;
  // otherwise the close handler is called.
  virtual bool OnGamepadBack() { return false; }

  // The dialog's size and its gap to the viewport's top left corner before it
  // is fitted to the viewport, in layout units (the font's size / 10).
  static constexpr float kNaturalWidth = 620.0f;
  static constexpr float kNaturalHeight = 480.0f;
  static constexpr float kNaturalMargin = 6.0f;
  // Pixels at the viewport's right edge that the dialog stays out of, for a
  // subclass's own window there. Set before OnDraw; 0 (the default) = none.
  void SetReservedRight(float pixels) { reserved_right_ = pixels > 0.0f ? pixels : 0.0f; }

 private:
  // Quick-access display settings (resolution preset, fullscreen, vsync) shown
  // above the generic cvar list when the root category is selected.
  void DrawDisplaySection();

  // Render one settings row into the currently-open 2-column table.
  // DrawCvarRow handles the generic value widget (+ modified marker / Reset);
  // DrawKeybindRow handles key capture, rebind/reset, and conflict detection.
  void DrawCvarRow(const rex::cvar::FlagEntry& entry);
  void DrawKeybindRow(const rex::cvar::FlagEntry& entry);

  // After an item that can be the first of `pane`: the gamepad's cursor goes to
  // it when LB / RB (or the dialog's first frames) asked for that pane.
  void FocusLastItemIfPaneRequested(int pane);

  std::filesystem::path config_path_;
  std::function<void()> save_handler_;
  std::string save_notice_;
  bool save_notice_is_error_ = false;
  double save_notice_until_ = 0.0;  // ImGui time
  std::function<void()> close_handler_;
  float reserved_right_ = 0.0f;  // SetReservedRight

  // Gamepad navigation. pane_request_: the pane the cursor is to go to this
  // frame (-1 none). focused_pane_: the pane ImGui's focus was last seen in;
  // cycle_pane_: where LB / RB count from (the focused pane, or the pane last
  // asked for when that one had nothing to land on).
  int extra_panes_ = 0;
  int pane_request_ = -1;
  int focused_pane_ = kPaneSettings;
  int focused_pane_seen_ = kPaneSettings;
  int cycle_pane_ = kPaneSettings;
  int frames_drawn_ = 0;
  // Something was open or active at the end of the last frame (a drop-down, a
  // text box, a key capture): B belongs to that, not to closing the dialog.
  bool back_is_taken_ = false;
  // The category tree: the item the cursor was last seen on (the settings pane
  // follows it), and whether the selected category's item was drawn last frame.
  unsigned int tree_focus_seen_ = 0;
  bool tree_focus_closed_node_ = false;
  bool selected_item_drawn_ = false;
  char search_buf_[128] = {};
  std::string selected_category_;
  std::string capturing_bind_name_;
  // Why the last captured key was rejected (already bound elsewhere); shown
  // below the capture button until a free key is pressed or capture ends.
  std::string capture_conflict_;
};

}  // namespace rex::ui
