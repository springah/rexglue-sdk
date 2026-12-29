/**
 * @file        tests/unit/input/sdl_dinput_device.c
 * @brief       See sdl_dinput_device.h. In C, as SDL's internal headers are, and
 *              so that a DirectInput device is a table with only the calls used.
 *
 * @license     BSD 3-Clause License
 */

// clang-format off
#include "SDL_internal.h"
#include "haptic/windows/SDL_dinputhaptic_c.h"
// clang-format on

#include "sdl_dinput_device.h"

static DInputSaw saw;

static HRESULT STDMETHODCALLTYPE SetParameters(IDirectInputEffect* self, LPCDIEFFECT effect,
                                               DWORD flags) {
  saw.updated_duration = effect->dwDuration;
  saw.update_has_duration = (flags & DIEP_DURATION) != 0;
  saw.updated_delay = effect->dwStartDelay;
  saw.updated_attack = effect->lpEnvelope ? effect->lpEnvelope->dwAttackTime : 0;
  saw.updated_fade = effect->lpEnvelope ? effect->lpEnvelope->dwFadeTime : 0;
  return DI_OK;
}
static HRESULT STDMETHODCALLTYPE Start(IDirectInputEffect* self, DWORD iterations, DWORD flags) {
  saw.iterations = iterations;
  return DI_OK;
}
static HRESULT STDMETHODCALLTYPE Unload(IDirectInputEffect* self) {
  return DI_OK;
}
static ULONG STDMETHODCALLTYPE Release(IDirectInputEffect* self) {
  return 0;
}
static IDirectInputEffectVtbl effect_calls = {
    .SetParameters = SetParameters, .Start = Start, .Unload = Unload, .Release = Release};
static IDirectInputEffect the_effect = {&effect_calls};

static HRESULT STDMETHODCALLTYPE CreateEffect(IDirectInputDevice8W* self, REFGUID type,
                                              LPCDIEFFECT effect, LPDIRECTINPUTEFFECT* out,
                                              LPUNKNOWN outer) {
  saw.made_duration = effect->dwDuration;
  *out = &the_effect;
  return DI_OK;
}
static IDirectInputDevice8WVtbl device_calls = {.CreateEffect = CreateEffect};
static IDirectInputDevice8W the_device = {&device_calls};

DInputSaw DInputSees(const SDL_HapticEffect* made, const SDL_HapticEffect* updated) {
  struct haptic_hwdata hwdata;
  struct haptic_hweffect hweffect;
  struct haptic_effect effect;
  SDL_Haptic haptic;
  SDL_zero(hwdata);
  SDL_zero(hweffect);
  SDL_zero(effect);
  SDL_zero(haptic);
  SDL_zero(saw);
  hwdata.device = &the_device;
  haptic.hwdata = &hwdata;
  haptic.naxes = 1;
  effect.hweffect = &hweffect;
  effect.effect = *made;
  if (SDL_DINPUT_HapticNewEffect(&haptic, &effect, made)) {
    saw.ok = SDL_DINPUT_HapticRunEffect(&haptic, &effect, 1) &&
             SDL_DINPUT_HapticUpdateEffect(&haptic, &effect, updated);
    SDL_DINPUT_HapticDestroyEffect(&haptic, &effect);
  }
  return saw;
}
