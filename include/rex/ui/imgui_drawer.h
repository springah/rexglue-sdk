/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#ifndef REX_UI_IMGUI_DRAWER_H_
#define REX_UI_IMGUI_DRAWER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <rex/ui/immediate_drawer.h>
#include <rex/ui/presenter.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

struct ImDrawData;
struct ImFontAtlas;
struct ImGuiContext;
struct ImGuiIO;
enum ImGuiKey : int;

namespace rex {
namespace ui {

class ImGuiDialog;
class Window;

class ImGuiDrawer : public WindowInputListener, public UIDrawer {
 public:
  using FontSetupCallback = std::function<void(ImFontAtlas*)>;
  ImGuiDrawer(Window* window, size_t z_order, FontSetupCallback font_setup = nullptr);
  ~ImGuiDrawer();

  // For the thread that draws, or while nothing draws: up to date with the window's events then.
  ImGuiIO& GetIO();
  // Safe from any thread.
  bool HasDialogs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !dialogs_.empty();
  }
  // ImGui wanted the mouse or the keyboard for itself in the last frame drawn. Safe from any
  // thread (the input drivers ask from guest threads).
  bool WantsInput() const { return wants_input_.load(std::memory_order_relaxed); }
  // A dialog that wants gamepad AND keyboard navigation is up (ImGuiDialog::WantsGamepadNavigation
  // with WantsKeyboardNavigation, the default): it owns all the input. Safe from any thread (the
  // input drivers ask from guest threads): a flag the UI thread keeps.
  bool HasNavigationDialog() const { return navigation_dialog_up_.load(std::memory_order_relaxed); }
  // A dialog that wants gamepad navigation is up, with or without the keyboard: the gamepads are
  // the dialog's, not the guest's. Safe from any thread, as above.
  bool HasGamepadNavigation() const {
    return gamepad_navigation_up_.load(std::memory_order_relaxed);
  }

  Window* window() const { return window_; }

  // The list itself is safe from any thread. The dialog is not: made or deleted on another thread
  // than the one that draws, it must be kept from being drawn meanwhile (these do not wait for a
  // frame that is under way, which may be waiting for this very thread to present).
  void AddDialog(ImGuiDialog* dialog);
  void RemoveDialog(ImGuiDialog* dialog);

  // SetPresenter may be called from the destructor.
  void SetPresenter(Presenter* new_presenter);
  void SetImmediateDrawer(ImmediateDrawer* new_immediate_drawer);
  void SetPresenterAndImmediateDrawer(Presenter* new_presenter,
                                      ImmediateDrawer* new_immediate_drawer) {
    SetPresenter(new_presenter);
    SetImmediateDrawer(new_immediate_drawer);
  }

  void Draw(UIDrawContext& ui_draw_context) override;

 protected:
  void OnKeyDown(KeyEvent& e) override;
  void OnKeyUp(KeyEvent& e) override;
  void OnKeyChar(KeyEvent& e) override;
  void OnMouseDown(MouseEvent& e) override;
  void OnMouseMove(MouseEvent& e) override;
  void OnMouseUp(MouseEvent& e) override;
  void OnMouseWheel(MouseEvent& e) override;
  void OnTouchEvent(TouchEvent& e) override;
  // For now, no need for OnDpiChanged because redrawing is done continuously.

 private:
  void Initialize();

  void DrawLocked(UIDrawContext& ui_draw_context);  // with imgui_mutex_ held

  void SetupFontTexture();

  void RenderDrawLists(ImDrawData* data, UIDrawContext& ui_draw_context);

  // What the window told, kept until the next frame: the window's events come on its own thread,
  // ImGui is the drawing thread's.
  struct InputEvent {
    enum class Type {
      kKey,
      kCharacter,
      kMouseMove,
      kMouseButton,
      kMouseWheel,
      kMouseButtonsUp,  // all of them: from the mouse to touch input or back
      kTouch,
    };
    Type type;
    bool down = false;
    VirtualKey key = VirtualKey::kNone;
    unsigned int character = 0;
    int button = 0;
    float wheel = 0.0f;
    float x = 0.0f, y = 0.0f;  // in ImGui's units
  };
  // Both with mutex_ held.
  void QueueMousePosition(InputEvent::Type type, float x, float y, bool down = false);
  void SwitchToPhysicalMouseAndUpdateMousePosition(const MouseEvent& e);
  // With imgui_mutex_ held, outside a frame.
  void ApplyInput();
  // That, unless another thread draws or this one is inside a frame.
  void TryApplyInput();
  void OnKey(KeyEvent& e, bool is_down);
  void OnMouseButton(const MouseEvent& e, bool is_down);

  // With mutex_ held.
  bool IsDrawingDialogs() const { return dialog_loop_next_index_ != SIZE_MAX; }
  void DetachIfLastDialogRemoved();

  std::optional<ImGuiKey> VirtualKeyToImGuiKey(VirtualKey vkey);

  // Gamepad navigation (futari_recomp, 2026-11-04): while a dialog wants it, SDL3's gamepad
  // subsystem is held open here and every pad's buttons and left stick are fed to ImGui as
  // ImGuiKey_Gamepad* events, once per frame. Released (the subsystem's reference dropped) as soon
  // as no such dialog remains, so a later SDL input driver sees its own GAMEPAD_ADDED events. A
  // button held when navigation starts is ignored until it is released. ImGui's keyboard
  // navigation is on only while one of those dialogs wants the keyboard too, and the left stick
  // is the D-pad while one of them asks for that (ImGuiDialog::WantsKeyboardNavigation,
  // GamepadStickMovesCursor). A test run's scripted pad (rex/input/pad_script.h) counts as a pad.
  // Update: imgui_mutex_ held. Release: finding that lock taken, it leaves the work to whoever
  // holds it (gamepad_release_owed_), who does it as soon as the lock is free again
  // (ReleaseGamepadNavigationIfOwed), whether or not a dialog is left to draw.
  void UpdateGamepadNavigation();
  void ReleaseGamepadNavigation();
  void ReleaseGamepadNavigationIfOwed();
  std::vector<ImGuiDialog*> Dialogs() const;  // a copy, to ask them something with no lock held
  bool AnyDialogWantsGamepadNavigation() const;

  Window* window_;
  size_t z_order_;
  FontSetupCallback font_setup_;

  // Two locks, always taken in this order, and the window's lock on its listeners after them:
  // - imgui_mutex_: ImGui's state and the pads. Draw holds it for the whole frame, so everybody
  //   else only TRIES it and goes without: nobody waits for a frame. What they do under it is
  //   short and waits for nothing, so a frame does not wait for them either. Recursive, for what a
  //   dialog calls while it is drawn.
  // - mutex_: the list of dialogs and the queued input. Never held while a dialog or a listener is
  //   called; of the window only its list of listeners is changed under it.
  // They are this drawer's own, and ImGui's current context is one for the whole program: two
  // drawers, or a drawer and a context of the app's, still have to stay on one thread.
  std::recursive_mutex imgui_mutex_;
  mutable std::mutex mutex_;

  ImGuiContext* internal_state_ = nullptr;
  bool in_frame_ = false;  // with imgui_mutex_: from ImGui::NewFrame to the end of Draw
  std::atomic<bool> wants_input_{false};

  std::vector<InputEvent> input_events_;
  std::vector<InputEvent> input_events_applying_;  // with imgui_mutex_
  bool clear_input_ = false;                       // before input_events_
  uint32_t mouse_buttons_down_ = 0;                // a bit per ImGui button, as the window told
  bool attached_ = false;                          // to the window, for its input

  // All currently-attached dialogs that get drawn.
  std::vector<ImGuiDialog*> dialogs_;
  // Using an index, not an iterator, because after the erasure, the adjustment
  // must be done for the vector element indices that would be in the iterator
  // range that would be invalidated.
  // SIZE_MAX if not currently in the dialog loop.
  size_t dialog_loop_next_index_ = SIZE_MAX;

  Presenter* presenter_ = nullptr;

  ImmediateDrawer* immediate_drawer_ = nullptr;
  // Resources specific to an immediate drawer - must be destroyed before
  // detaching the presenter.
  std::unique_ptr<ImmediateTexture> font_texture_;

  // If there's an active pointer, the ImGui mouse is controlled by this touch.
  // If it's TouchEvent::kPointerIDNone, the ImGui mouse is controlled by the
  // mouse. With mutex_.
  uint32_t touch_pointer_id_ = TouchEvent::kPointerIDNone;
  // Whether after the next frame (since the mouse up event needs to be handled
  // with the correct mouse position still), the ImGui mouse position should be
  // reset (for instance, after releasing a touch), so it's not hovering over
  // anything.
  bool reset_mouse_position_after_next_frame_ = false;

  double frame_time_tick_frequency_;
  uint64_t last_frame_time_ticks_;

  std::atomic<bool> navigation_dialog_up_{false};
  std::atomic<bool> gamepad_navigation_up_{false};
  std::atomic<bool> gamepad_release_owed_{false};
  bool gamepad_nav_active_ = false;
  bool gamepad_subsystem_held_ = false;
  std::vector<void*> nav_gamepads_;  // SDL_Gamepad*
  uint64_t nav_keys_down_ =
      0;  // bit per entry of the drawer's gamepad key table, as last fed to ImGui
  uint64_t nav_keys_armed_ = 0;  // seen released since navigation started
};

}  // namespace ui
}  // namespace rex

#endif  // REX_UI_IMGUI_DRAWER_H_
