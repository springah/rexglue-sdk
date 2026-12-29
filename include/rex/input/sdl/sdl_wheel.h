/**
 * @file        input/sdl/sdl_wheel.h
 * @brief       A steering wheel found through SDL, for the SDL input driver
 *
 * One wheel, given to player 1 (rex::input::kWheelUserIndex). The SDL input
 * driver owns the object and calls it with its controller lock held; nothing
 * here locks.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/input/wheel.h>

#include <SDL3/SDL.h>

namespace rex::input::sdl {

class SDLWheel {
 public:
  SDLWheel() = default;
  ~SDLWheel();
  SDLWheel(const SDLWheel&) = delete;
  SDLWheel& operator=(const SDLWheel&) = delete;

  // A joystick appeared (SDL_EVENT_JOYSTICK_ADDED or SDL_EVENT_GAMEPAD_ADDED;
  // both may arrive for one device, in either order). True when this call took
  // it as the wheel.
  bool OnJoystickAdded(SDL_JoystickID id);
  // True when `id` was the wheel; it is closed. Another device that went (a
  // pedal set the settings name, a device a capture watched) is let go.
  bool OnJoystickRemoved(SDL_JoystickID id);
  // A joystick that is not the wheel appeared: it may be the pedals a setting
  // names ("1DD2:100C/1-"), opened at the next read.
  void OnOtherJoystickAdded(SDL_JoystickID /*id*/) { extras_dirty_ = true; }
  // `id` is the open wheel: the gamepad path must leave that device alone.
  bool Owns(SDL_JoystickID id) const { return joystick_ != nullptr && id == instance_id_; }
  void Close();
  // Close, and let go of SDL's haptic subsystem (before the driver quits SDL).
  void Shutdown();
  // Every force off and the force feedback closed, for good: the process is
  // about to end. The wheel can still be read.
  void FFClose();

  // Wheel mode is on and there is a wheel: a device, or the dry run.
  bool present() const;
  // Wheel mode is on and a device is open.
  bool has_device() const;
  // The XInputdFF* calls have somewhere to go.
  bool has_force_feedback() const;

  // False when there is no wheel. `out` may be null.
  bool GetState(WheelState* out);
  // The wheel's buttons as XInput gamepad button bits (menus, view change).
  uint16_t Buttons();

  // Force feedback, as a title sends it through XInputdFF* (rex/input/wheel.h).
  // Each is a no-op that returns false when has_force_feedback() is false. A
  // device that lacks an effect type, or refuses an effect, simply does not
  // play it: none of these can fail in a way that touches input.
  bool FFReset();
  bool FFSetEffects(const FFEffect* effects, size_t count);
  bool FFOperate(const FFOperation* operations, size_t count);
  // A new value for an effect the title defined, changed in place: never
  // stopped, removed or made again, so it can come at every step of a race.
  // What reaches the device is limited (SendUpdate). A constant force updated
  // like this has effect only while updates keep coming: it goes to none when
  // they stop (FFWatch), when an update is refused, and through a pause, a hold,
  // a new start, a replug or a reopening; the next update then brings it back,
  // fading in. A spring or the like keeps its last values without more updates.
  bool FFUpdateEffect(const FFEffect& def);
  // Takes the force off effects whose updates have stopped, and tries again what
  // the device refused. Called at every look at the wheel and, so that a title
  // that hangs is covered, from a thread of the driver's own. True while there
  // is an updated force to watch.
  bool FFWatch();
  // FFDeviceCommand, all but the reset (that is FFReset). False without force
  // feedback; a command that is not one of them does nothing.
  bool FFDeviceControl(uint32_t command);
  // The title's rumble motors as a small vibration of the wheel, scaled by
  // wheel_force_feedback_rumble (0, the default = none) and by everything that
  // scales the other forces.
  bool FFSetRumble(uint16_t left, uint16_t right);
  bool FFSetGain(uint32_t gain);
  // The title held still by the app: every effect is updated in place to no
  // force (as at a gain of 0), and back to the title's gain and the player's
  // settings when released. The title's effects, running state and gain are
  // left as they were.
  void FFHold(bool held);

  // A settings screen (rex/input/wheel.h). False without a wheel device.
  bool GetSetupInfo(WheelSetupInfo* out);
  bool CaptureStart(WheelCaptureKind kind);
  // Fills `out`; false when there is no capture to report.
  bool CapturePoll(WheelCaptureResult* out);
  void CaptureCancel();

  // Force-feedback tests from a settings screen (rex/input/wheel.h). False
  // without a wheel; FFTest is false when nothing was sent.
  bool GetFFTestInfo(WheelFFTestInfo* out);
  bool FFTest(WheelFFTestKind kind);

 private:
  // A device besides the wheel: 0 = the wheel, else vendor << 16 | product.
  using DeviceKey = uint32_t;
  struct AxisSpec {
    bool automatic = true;
    int index = -1;
    int direction = 0;  // 0 not said, +1 as it is, -1 runs backwards
    bool half = false;  // rests at the centre: read from there toward `direction`
    DeviceKey device = 0;
  };
  struct ButtonRef {
    int number = -1;
    DeviceKey device = 0;
    bool operator==(const ButtonRef&) const = default;
  };
  // The buttons of each name (none, one or up to kWheelButtonsPerName), in the
  // order of kWheelButtonNames.
  using ButtonMap = std::array<std::vector<ButtonRef>, kWheelButtonNames.size()>;
  // A joystick opened besides the wheel because a setting names it.
  struct Extra {
    DeviceKey key = 0;
    SDL_Joystick* joystick = nullptr;
    SDL_JoystickID id = 0;
    std::string name;
    int axes = 0;
    int buttons = 0;
  };
  // A device a capture watches, with where its axes and buttons began.
  struct CaptureDevice {
    SDL_Joystick* joystick = nullptr;
    bool opened = false;  // this capture holds a reference on it
    SDL_JoystickID id = 0;
    DeviceKey key = 0;
    std::string name;
    uint16_t vendor = 0;
    uint16_t product = 0;
    std::vector<int> rest, low, high, peak_value;
    std::vector<uint8_t> held_at_start;  // buttons: still down since the start
  };
  struct Inputs {
    uint16_t xbuttons = 0;
    bool shift_up = false;
    bool shift_down = false;
    uint8_t gear = 0;
  };

  void RefreshConfig();
  // Opens the devices the settings name and lets go of the rest.
  void SyncExtras();
  const Extra* FindExtra(DeviceKey key) const;
  // The joystick an axis or button setting reads, and its axis / button count.
  SDL_Joystick* Device(DeviceKey key, int* axes, int* buttons) const;
  DeviceKey KeyOf(SDL_Joystick* joystick) const;
  float ReadSteering() const;
  // `setting`: the cvar's name, for a warning about a pedal that rests at the
  // centre of its range on auto.
  float ReadPedal(const AxisSpec& spec, int default_index, SDL_GamepadAxis mapped_axis,
                  const char* setting);
  WheelAxisInfo DescribeAxis(const AxisSpec& spec, int default_index, bool pedal) const;
  Inputs ReadInputs() const;
  bool RawButton(const ButtonRef& button) const;
  // Any of the name's buttons is held.
  bool SlotHeld(size_t slot) const;
  // The button map in force as name:number pairs ("auto" spelled out).
  std::string EffectiveButtons() const;
  static std::string ButtonText(const ButtonRef& button);
  // Those of button_map_ that are held now, in the same form.
  std::string HeldButtons() const;
  void LogInputs(const WheelState& state, const Inputs& inputs);
  void CaptureStep();
  void CaptureFinish(WheelCaptureStatus status);

  SDL_Joystick* joystick_ = nullptr;
  SDL_Gamepad* gamepad_ = nullptr;  // the same device, when SDL has a gamepad mapping for it
  SDL_JoystickID instance_id_ = 0;
  std::string name_;
  // The pedal axes auto reads on a plain joystick (kPedalLayouts in the .cpp),
  // and why, for the log.
  int auto_accelerator_ = 1;
  int auto_brake_ = 2;
  std::string auto_pedals_why_;
  int num_axes_ = 0;
  int num_buttons_ = 0;
  int num_hats_ = 0;

  // The settings as last parsed, and the text they were parsed from.
  std::string steering_text_, accelerator_text_, brake_text_, buttons_text_;
  bool config_parsed_ = false;
  AxisSpec steering_spec_, accelerator_spec_, brake_spec_;
  bool buttons_automatic_ = true;
  ButtonMap button_map_;
  bool has_h_shifter_ = false;

  std::vector<Extra> extras_;
  bool extras_dirty_ = true;
  std::vector<DeviceKey> missing_logged_;  // named but not connected: said once
  uint32_t centre_warned_ = 0;             // bit per wheel axis: the auto warning was given
  // A pedal axis's first value that was not a plain 0, by joystick id and axis
  // (ReadPedal): until there is one, the device has not reported that axis yet.
  std::unordered_map<uint64_t, int16_t> axis_first_real_;

  // The capture a settings screen runs (CaptureStart).
  struct Capture {
    bool active = false;
    WheelCaptureKind kind = WheelCaptureKind::kPedal;
    uint64_t start_ms = 0;
    std::vector<CaptureDevice> devices;
    int best_device = -1;
    int best_axis = -1;
    int best_peak = 0;          // the largest distance from rest any axis reached
    uint64_t crossed_ms = 0;    // when it first passed the threshold
    WheelCaptureResult result;  // a finished capture, until it is reported
    bool result_pending = false;
    uint8_t hat_at_start = 0;  // the wheel's own d-pad as the capture began (a button capture)
  };
  Capture capture_;

  uint64_t last_log_ms_ = 0;
  std::string last_log_line_;

  // ── Force feedback ──
  struct Effect {
    FFEffect def;                 // as the title defined it
    int sdl_id = -1;              // on the device; -1 = not there (type it lacks, refused, dry run)
    bool wanted = false;          // the title's last word: playing?
    bool running = false;         // what the device was last told, as the title's word
    bool playing = false;         // running and not left out by a setting: playing on the device
    bool update_refused = false;  // the last update in place was refused (said once)
    // A constant force the title updates in place (FFUpdateEffect): its size is
    // only right for the moment, so it lasts only while updates come. Never set
    // for a spring or the like, which holds by itself.
    bool streamed = false;
    bool start_again = false;  // a start came for an effect with an end of its own
    bool pending = false;      // the rate limit held a new value back
    bool waiting = false;      // streamed: no force until the title's next update
    uint64_t started_ms = 0;   // when the device was last told to play it
    uint64_t update_ms = 0;    // the title's last update
    uint64_t fade_in_ms = 0;   // when the present fade-in began
    // Stopped on the device because it refused an update (or a start): no force
    // until it takes one again.
    bool halted = false;
    bool sent_valid = false;  // `sent` is what the device (or the dry run) has
    SDL_HapticEffect sent = {};
    uint64_t sent_ms = 0;
    uint64_t refused_ms = 0;  // when an update was last refused
    // streamed: see KeepUpdatedPlaying.
    bool start_due = false;  // it began from no force: started with its next one
    uint64_t ask_ms = 0;     // when the device is asked next whether it plays
    bool said_no = false;    // it said no, and is asked once more
    uint32_t repairs = 0;    // started again, with no "yes" since
  };
  // The settings besides the strength that go into the effects (or leave one
  // out); a change updates them in place.
  struct FFSettings {
    bool flip = false;
    int centring = 100;
    int dead_zone = 0;
    bool light_steering = true;
    bool ignore_flag = false;
    int updated_limit = 25;
    bool operator==(const FFSettings&) const = default;
  };
  FFSettings CurrentFFSettings() const;

  void OpenHaptic();
  void CloseHaptic();
  bool RecoverHaptic(const char* what, bool by_player = false);
  void RecoverResult(bool helped);
  uint64_t haptic_recovered_ms_ = 0;
  int haptic_recover_fruitless_ = 0;  // reopenings in a row that did not help
  int haptic_recover_total_ = 0;      // reopenings for the game's own effects, this device
  bool haptic_opening_ = false;       // inside OpenHaptic's own loop: no reopening from there
  bool haptic_lost_ = false;          // a reopening could not open it: tried again from FFTick
  uint64_t haptic_retry_ms_ = 0;
  int haptic_retries_ = 0;
  // One reopening has been spent on a refused update and no update has
  // succeeded since: a driver that refuses updates but accepts new effects
  // must not have its device reopened at every change of the game's gain.
  bool update_recover_spent_ = false;
  bool button_layout_said_ = false;
  // The title's effect as an SDL effect at `scale` (0..1) of its strength.
  // False for a type that has no SDL counterpart. `what` gets a description.
  // `limit`: a sideways push at most this strong, 0..1 of the wheel's force.
  bool Translate(const FFEffect& def, float scale, SDL_HapticEffect* out, std::string* what,
                 float limit = 1.0f) const;
  // The same for an effect as it should be on the device now.
  bool TranslateNow(const Effect& effect, SDL_HapticEffect* out, std::string* what) const;
  // Of a streamed effect's force, how much is let through now: 0..1.
  float StreamFactor(const Effect& effect) const;
  // applied_fraction_, and no streamed force until an update after it was 0.
  void SetAppliedFraction(float fraction);
  // A sideways push as SDL's level on the steering axis: `rightward` -1..1,
  // + = the rim turns to the right. The one place that decides the sign, for
  // the title's pushes and the tests alike (wheel_force_feedback_flip_push).
  Sint16 PushLevel(float rightward) const;
  // The test running, if any, ended: removed from the device, gain given back.
  void EndTest(const char* why);
  void TestTick();
  bool DeviceHasType(const SDL_HapticEffect& effect) const;
  // The title's gain times the player's strength setting, 0..1.
  float GainFraction() const;
  // The scale put into every effect (the device's own gain stays at 100 %): 0..1.
  float EffectScale() const;
  // `by_player`: the strength setting changed (logged in any log), not the
  // title's gain (logged with wheel_log or in the dry run).
  void ApplyGain(bool by_player = false);
  void CreateOnDevice(Effect& effect);
  // `why`: for the log line of each effect; `always`: that line in any log.
  void UpdateDeviceEffects(const char* why, bool always);
  void StartStop(Effect& effect, bool run);
  // Starts an effect that has played for a very long time once more, where the
  // device would otherwise end it: only in a build whose SDL sends no endless
  // length (kEndlessEnds).
  void KeepPlaying();
  // The device was told to play it, and took it: for its time, and the log.
  void MarkStarted(Effect& effect, uint64_t now);
  // An effect's present value to the device, if the rate limit allows it now
  // (else at the next update or look at the wheel).
  void SendUpdate(Effect& effect, bool may_reopen);
  // After an update: an updated force that begins from none is started once
  // more, and one that should be felt is started again if the device says that
  // it is not playing.
  void KeepUpdatedPlaying(Effect& effect);
  // What a race's force came to, in any log: when it is held off.
  void SayTally();
  // The device refused the effect an update or a start: stopped, then one
  // reopening if allowed.
  void Refused(Effect& effect, bool may_reopen);
  void Halt(Effect& effect);
  void ResumeHalted(Effect& effect, bool may_reopen);
  // `sdl_effect` is what the device has now.
  static void MarkSent(Effect& effect, const SDL_HapticEffect& sdl_effect);
  // The log of a streamed force: a line when it changed by a step, and one
  // summary a second (wheel_log or the dry run only).
  void StreamSay(const Effect& effect);
  void StreamSummary(bool flush);
  void StreamLine(const std::string& line);
  bool StreamLogOn() const;
  // The player's settings may change while the game runs (the overlay).
  void FFTick();
  // May a force-feedback line be logged? `always` = worth a line in any log
  // (an effect as it is defined, a refusal); the rest only with wheel_log or
  // in the dry run. Counts the lines and stops them at a limit.
  bool FFSay(bool always);

  SDL_Haptic* haptic_ = nullptr;
  bool haptic_subsystem_ = false;  // this object holds a reference on SDL_INIT_HAPTIC
  uint32_t haptic_features_ = 0;
  std::vector<Effect> effects_;
  uint32_t gain_ = kFFGainMax;
  int device_gain_percent_ = -1;    // last SDL_SetHapticGain, -1 = none yet
  float applied_fraction_ = -1.0f;  // GainFraction() when gain was last applied
  bool ff_held_ = false;            // FFHold: no force while the title is held
  bool ff_paused_ = false;          // the title's own pause (kFFDevicePause)
  bool ff_actuators_on_ = true;     // the title's kFFDeviceActuatorsOn / Off
  bool update_unknown_said_ = false;
  FFSettings applied_settings_;  // the settings when the effects were last built
  uint32_t ff_log_lines_ = 0;
  std::string haptic_why_not_;  // a wheel without force feedback: why, for a settings screen
  bool retired_reverse_said_ = false;

  // What the title's updates came to since the last summary line. Levels are
  // SDL's, + = to the left (PushLevel).
  struct Stream {
    uint32_t updates = 0;
    uint32_t sent = 0;
    uint64_t since_ms = 0;
    int low = 0, high = 0;            // the title's magnitudes
    float left = 0.0f, right = 0.0f;  // strongest push each way, 0..1 of the wheel's force
    float now = 0.0f;                 // + = to the right
    float said = 0.0f;                // `now` of the last line
    bool said_any = false;
    uint64_t said_ms = 0;
    uint32_t lines = 0;
  };
  Stream stream_;
  // The same since the force was last let through (SayTally).
  struct Tally {
    uint32_t updates = 0, sent = 0;
    int low = 0, high = 0;    // the title's magnitudes
    int left = 0, right = 0;  // strongest level sent each way, 0..32767
    uint32_t restarts = 0;    // the device said that it was not playing
    uint32_t starts = 0;      // every start of an updated force, those included
    uint64_t last_start_ms = 0;
    uint64_t longest_ms = 0;  // the longest it was updated without a start
  };
  Tally tally_;
  // The device has said of an effect that it plays: only then is its "no" worth
  // anything.
  bool status_said_yes_ = false;

  // The rumble effect: made on the device the first time there is something to
  // play. `level` is what the title asked for, 0..1.
  struct Rumble {
    float level = 0.0f;
    int sdl_id = -1;
    bool running = false;
    bool refused = false;  // the device would not make, change or start it
    uint64_t refused_ms = 0;
    Sint16 sent = 0;  // the magnitude the device (or the dry run) has
    uint64_t sent_ms = 0;
    bool said_playing = false;
    uint64_t said_ms = 0;
    bool said_dropped = false;
  };
  Rumble rumble_;
  // Brings the device to what rumble_.level and the settings come to now.
  void SyncRumble();
  void SayRumble();

  // The force-feedback test a settings screen started (FFTest).
  struct Test {
    bool active = false;
    WheelFFTestKind kind = WheelFFTestKind::kStop;
    int sdl_id = -1;  // on the device; -1 = none (dry run, refused)
    uint64_t end_ms = 0;
  };
  Test test_;
  std::string test_last_;
};

}  // namespace rex::input::sdl
