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

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <algorithm>
#include <atomic>
#include <vector>

#include <rex/input/input_system.h>
#include <rex/input/wheel.h>
#include <rex/kernel/xboxkrnl/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xboxkrnl {

// ── XInputdFF*: force feedback for a steering wheel (ordinals 642..649) ──────
// The Xbox library's XInput force-feedback calls end here, with the device
// context XamUserGetDeviceContext handed out. That context is 0 for every user
// in this runtime, and the one wheel the input system knows belongs to
// rex::input::kWheelUserIndex, so every call is taken to be for that wheel.
// The calls that take an XOVERLAPPED are asynchronous on the console: they
// answer STATUS_PENDING and the overlapped completes, which is the only
// sequence a title's state machine accepts. With no force-feedback wheel they
// all answer STATUS_NOT_SUPPORTED (a title does not get this far then: the
// library refuses first, on the capability flags).
//
// Layouts, read from a title's calls (Daytona USA, 2026-12): an effect is 116
// bytes of big-endian words: +0 id, +4 type (the USB PID effect list), +8
// flags, +44 magnitude of a constant force (0..127), +48 and +52 the two
// coefficients of a condition effect (-127..127), +56 and +60 its two
// saturations (0..255). An operation is two words, {effect id, 2 = start /
// 1 = stop}. The gain runs 0..31. Device control 4 is "reset"; the other
// commands are rex::input::FFDeviceCommand.
//
// More of the effect, from the library of a second title (SEGA Rally Online
// Arcade, 2026-12): the words at +12 (always 255), +16 and +20 (a duration and a
// delay, by their place; always 0), and for a constant force +28 / +32 the
// envelope's attack and fade levels (0..255) and +36 / +40 their lengths (the
// title's 0..1 times 4080, so milliseconds by the look of it; always 0). That
// title sends one constant force and updates it at every step of a race, with a
// signed magnitude (-127..127) and flags 0xC.
namespace {

constexpr u32 kFFEffectSize = 116;

rex::input::InputSystem* FFInput() {
  auto* emulator = REX_KERNEL_STATE()->emulator();
  return emulator ? static_cast<rex::input::InputSystem*>(emulator->input_system()) : nullptr;
}

// The wheel that the XInputdFF* calls go to, or null.
rex::input::InputSystem* FFWheel() {
  auto* input = FFInput();
  rex::input::WheelState wheel;
  if (!input || input->GetWheelState(rex::input::kWheelUserIndex, &wheel) != X_ERROR_SUCCESS ||
      !wheel.force_feedback) {
    return nullptr;
  }
  return input;
}

// With an XOVERLAPPED the call is "pending" and the overlapped carries the
// result; without one it is synchronous and the result is the return value.
u32 FFCompleteAsync(u32 overlapped_ptr) {
  if (overlapped_ptr) {
    REX_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr, X_ERROR_SUCCESS);
    return X_STATUS_PENDING;
  }
  return X_STATUS_SUCCESS;
}

// The fields every use of an effect has been seen to need.
rex::input::FFEffect FFReadEffect(mapped_void guest) {
  const auto* words = guest.as_array<uint32_t>();
  rex::input::FFEffect effect;
  effect.id = static_cast<uint32_t>(words[0]);
  effect.type = static_cast<uint32_t>(words[1]);
  effect.flags = static_cast<uint32_t>(words[2]);
  effect.magnitude = static_cast<int32_t>(static_cast<uint32_t>(words[11]));
  effect.positive_coefficient = static_cast<int32_t>(static_cast<uint32_t>(words[12]));
  effect.negative_coefficient = static_cast<int32_t>(static_cast<uint32_t>(words[13]));
  effect.positive_saturation = static_cast<uint32_t>(words[14]);
  effect.negative_saturation = static_cast<uint32_t>(words[15]);
  return effect;
}

}  // namespace

// The title's library wants bit 2 of the word at +8 and bit 0 of the word at
// +12; what else the 16 bytes hold is not known.
u32 XInputdFFGetDeviceInfo_entry(u32 device_context, mapped_void info) {
  if (!FFWheel()) {
    return X_STATUS_NOT_SUPPORTED;
  }
  if (info.guest_address()) {
    auto* words = info.as_array<uint32_t>();
    words[0] = 0;
    words[1] = 0;
    words[2] = 0x4;
    words[3] = 0x1;
  }
  return X_STATUS_SUCCESS;
}

u32 XInputdFFSetEffect_entry(u32 device_context, mapped_void effects, u32 count,
                             u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input) {
    return X_STATUS_NOT_SUPPORTED;
  }
  std::vector<rex::input::FFEffect> list;
  if (effects.guest_address()) {
    count = std::min<u32>(count, 32);
    for (u32 i = 0; i < count; ++i) {
      list.push_back(FFReadEffect(effects + i * kFFEffectSize));
    }
  }
  if (input->WheelFFSetEffects(rex::input::kWheelUserIndex, list.data(), list.size()) !=
      X_ERROR_SUCCESS) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return FFCompleteAsync(overlapped_ptr);
}

// One effect, whole: the title keeps its 116 bytes and changes them before each
// call. `changed` is a mask of what it changed (0x504 for a constant force,
// 0x500 for the other types); it is not needed, as nothing in the structure is
// left out. The overlapped, and the event in it, are the caller's: the event is
// signalled here and never closed.
u32 XInputdFFUpdateEffect_entry(u32 device_context, mapped_void effect, u32 changed,
                                u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input) {
    return X_STATUS_NOT_SUPPORTED;
  }
  if (effect.guest_address()) {
    rex::input::FFEffect update = FFReadEffect(effect);
    const auto* words = effect.as_array<uint32_t>();
    update.duration_ms = static_cast<uint32_t>(words[4]);
    if (update.duration_ms == 0xFFFF || update.duration_ms == 0xFFFFFFFF) {
      update.duration_ms = 0;  // two usual ways to write "endless"
    }
    if (update.type == rex::input::kFFEffectConstant) {
      update.attack_level = static_cast<uint32_t>(words[7]);
      update.fade_level = static_cast<uint32_t>(words[8]);
      update.attack_ms = static_cast<uint32_t>(words[9]);
      update.fade_ms = static_cast<uint32_t>(words[10]);
    }
    if (input->WheelFFUpdateEffect(rex::input::kWheelUserIndex, update) != X_ERROR_SUCCESS) {
      return X_STATUS_NOT_SUPPORTED;
    }
    static std::atomic<bool> said{false};
    if (!said.exchange(true)) {
      REXLOG_WARN(
          "XInputdFFUpdateEffect: first call: effect {}, type {}, flags {:X}, magnitude {}, "
          "duration {}, changed {:X}",
          update.id, update.type, update.flags, update.magnitude, update.duration_ms, changed);
    }
  } else if (!FFWheel()) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return FFCompleteAsync(overlapped_ptr);
}

u32 XInputdFFEffectOperation_entry(u32 device_context, mapped_void operations, u32 count, u32 unk,
                                   u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input) {
    return X_STATUS_NOT_SUPPORTED;
  }
  std::vector<rex::input::FFOperation> list;
  if (operations.guest_address()) {
    count = std::min<u32>(count, 64);
    const auto* words = operations.as_array<uint32_t>();
    for (u32 i = 0; i < count; ++i) {
      list.push_back(
          {static_cast<uint32_t>(words[i * 2]), static_cast<uint32_t>(words[i * 2 + 1])});
    }
  }
  if (input->WheelFFOperate(rex::input::kWheelUserIndex, list.data(), list.size()) !=
      X_ERROR_SUCCESS) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return FFCompleteAsync(overlapped_ptr);
}

u32 XInputdFFDeviceControl_entry(u32 device_context, u32 command, u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input) {
    return X_STATUS_NOT_SUPPORTED;
  }
  if (command == rex::input::kFFDeviceReset) {
    if (input->WheelFFReset(rex::input::kWheelUserIndex) != X_ERROR_SUCCESS) {
      return X_STATUS_NOT_SUPPORTED;
    }
  } else if (command >= rex::input::kFFDeviceActuatorsOn &&
             command <= rex::input::kFFDeviceContinue) {
    if (input->WheelFFDeviceControl(rex::input::kWheelUserIndex, command) != X_ERROR_SUCCESS) {
      return X_STATUS_NOT_SUPPORTED;
    }
  } else if (!FFWheel()) {
    return X_STATUS_NOT_SUPPORTED;
  } else {
    static std::atomic<uint32_t> said{0};
    if (said.fetch_add(1) < 4) {
      REXLOG_WARN("XInputdFFDeviceControl: command {} is not known, nothing done", command);
    }
  }
  return FFCompleteAsync(overlapped_ptr);
}

u32 XInputdFFSetDeviceGain_entry(u32 device_context, u32 gain, u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input || input->WheelFFSetGain(rex::input::kWheelUserIndex, gain) != X_ERROR_SUCCESS) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return FFCompleteAsync(overlapped_ptr);
}

// Nothing is ever left pending here, so there is nothing to cancel.
u32 XInputdFFCancelIo_entry() {
  return FFWheel() ? X_STATUS_SUCCESS : X_STATUS_NOT_SUPPORTED;
}

// A title's rumble motors while its pad is a wheel with force feedback (a pad's
// go through XamInputSetState). The same two words, passed on as they come.
u32 XInputdFFSetRumble_entry(u32 device_context, ppc_ptr_t<rex::input::X_INPUT_VIBRATION> vibration,
                             u32 overlapped_ptr) {
  auto* input = FFInput();
  if (!input || !vibration) {
    return X_STATUS_NOT_SUPPORTED;
  }
  if (input->WheelFFSetRumble(rex::input::kWheelUserIndex, vibration->left_motor_speed,
                              vibration->right_motor_speed) != X_ERROR_SUCCESS) {
    return X_STATUS_NOT_SUPPORTED;
  }
  return FFCompleteAsync(overlapped_ptr);
}

u32 HidReadKeys_entry(u32 unk1, u32 unk2, u32 unk3) {
  /* TODO(gibbed):
   * Games check for the following errors:
   *   0xC000009D - translated to 0x48F  - ERROR_DEVICE_NOT_CONNECTED
   *   0x103      - translated to 0x10D2 - ERROR_EMPTY
   * Other errors appear to be ignored?
   *
   * unk1 is 0
   * unk2 is a pointer to &unk3[2], possibly a 6-byte buffer
   * unk3 is a pointer to a 20-byte buffer
   */
  return 0xC000009D;
}

u32 HidGetCapabilities_entry(u32 unk1, u32 caps_ptr) {
  // HidGetCapabilities - ordinal 0x01EA
  // Returns capabilities for HID device (keyboard/mouse)
  // Not supported in rexglue - return unsuccessful
  return X_STATUS_UNSUCCESSFUL;
}

u32 HidGetLastInputTime_entry(mapped_u32 time_ptr) {
  // HidGetLastInputTime - ordinal 0x01F1
  // Returns the last time any HID input was received
  if (time_ptr) {
    *time_ptr = 0;
  }
  return X_STATUS_SUCCESS;
}

u32 HidReadMouseChanges_entry(u32 unk1, u32 unk2) {
  // HidReadMouseChanges - ordinal 0x0273
  // Reads mouse input changes - not supported in rexglue
  return X_STATUS_UNSUCCESSFUL;
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__HidReadKeys, rex::kernel::xboxkrnl::HidReadKeys_entry)
REX_EXPORT(__imp__HidGetCapabilities, rex::kernel::xboxkrnl::HidGetCapabilities_entry)
REX_EXPORT(__imp__HidGetLastInputTime, rex::kernel::xboxkrnl::HidGetLastInputTime_entry)
REX_EXPORT(__imp__HidReadMouseChanges, rex::kernel::xboxkrnl::HidReadMouseChanges_entry)

// XInputd stubs
REX_EXPORT_STUB(__imp__XInputdGetCapabilities);
REX_EXPORT_STUB(__imp__XInputdReadState);
REX_EXPORT_STUB(__imp__XInputdWriteState);
REX_EXPORT_STUB(__imp__XInputdNotify);
REX_EXPORT_STUB(__imp__XInputdRawState);
REX_EXPORT_STUB(__imp__XInputdGetDeviceStats);
REX_EXPORT_STUB(__imp__XInputdResetDevice);
REX_EXPORT_STUB(__imp__XInputdSetRingOfLight);
REX_EXPORT_STUB(__imp__XInputdSetRFPowerMode);
REX_EXPORT_STUB(__imp__XInputdSetRadioFrequency);
REX_EXPORT_STUB(__imp__XInputdPassThroughRFCommand);
REX_EXPORT_STUB(__imp__XInputdPowerDownDevice);
REX_EXPORT_STUB(__imp__XInputdReadTextKeystroke);
REX_EXPORT_STUB(__imp__XInputdSendStayAliveRequest);
REX_EXPORT(__imp__XInputdFFGetDeviceInfo, rex::kernel::xboxkrnl::XInputdFFGetDeviceInfo_entry)
REX_EXPORT(__imp__XInputdFFSetEffect, rex::kernel::xboxkrnl::XInputdFFSetEffect_entry)
REX_EXPORT(__imp__XInputdFFUpdateEffect, rex::kernel::xboxkrnl::XInputdFFUpdateEffect_entry)
REX_EXPORT(__imp__XInputdFFEffectOperation, rex::kernel::xboxkrnl::XInputdFFEffectOperation_entry)
REX_EXPORT(__imp__XInputdFFDeviceControl, rex::kernel::xboxkrnl::XInputdFFDeviceControl_entry)
REX_EXPORT(__imp__XInputdFFSetDeviceGain, rex::kernel::xboxkrnl::XInputdFFSetDeviceGain_entry)
REX_EXPORT(__imp__XInputdFFCancelIo, rex::kernel::xboxkrnl::XInputdFFCancelIo_entry)
REX_EXPORT(__imp__XInputdFFSetRumble, rex::kernel::xboxkrnl::XInputdFFSetRumble_entry)
REX_EXPORT_STUB(__imp__XInputdGetLastTextInputTime);
REX_EXPORT_STUB(__imp__XInputdSetTextMessengerIndicator);
REX_EXPORT_STUB(__imp__XInputdSetTextDeviceKeyLocks);
REX_EXPORT_STUB(__imp__XInputdGetTextDeviceKeyLocks);
REX_EXPORT_STUB(__imp__XInputdControl);
REX_EXPORT_STUB(__imp__XInputdSetWifiChannel);
REX_EXPORT_STUB(__imp__XInputdGetDevicePid);
REX_EXPORT_STUB(__imp__XInputdGetFailedConnectionOrBind);
REX_EXPORT_STUB(__imp__XInputdSetFailedConnectionOrBindCallback);
REX_EXPORT_STUB(__imp__XInputdSetMinMaxAuthDelay);

// Drv stubs
REX_EXPORT_STUB(__imp__DrvSetSysReqCallback);
REX_EXPORT_STUB(__imp__DrvSetUserBindingCallback);
REX_EXPORT_STUB(__imp__DrvSetContentStorageCallback);
REX_EXPORT_STUB(__imp__DrvSetAutobind);
REX_EXPORT_STUB(__imp__DrvGetContentStorageNotification);
REX_EXPORT_STUB(__imp__DrvXenonButtonPressed);
REX_EXPORT_STUB(__imp__DrvBindToUser);
REX_EXPORT_STUB(__imp__DrvSetDeviceConfigChangeCallback);
REX_EXPORT_STUB(__imp__DrvDeviceConfigChange);
REX_EXPORT_STUB(__imp__DrvSetMicArrayStartCallback);
REX_EXPORT_STUB(__imp__DrvSetAudioLatencyCallback);
