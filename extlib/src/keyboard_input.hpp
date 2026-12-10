#pragma once

#include <cstdint>

namespace ra {

struct HostSdlHooks {
  void (*get_version)(void *ver_out) = nullptr;
  void (*add_event_watch)(int (*filter)(void *, void *),
                          void *userdata) = nullptr;
  void (*del_event_watch)(int (*filter)(void *, void *),
                          void *userdata) = nullptr;
  const uint8_t *(*get_keyboard_state)(int *numkeys) = nullptr;
};

// Returns true once per Enter / Numpad Enter key press while armed.
// Passing armed=false disarms and clears any latched press.
bool consume_enter_press(bool armed);

// Unregisters any host event watch and resets keyboard tracking state.
void shutdown_keyboard_input();

// Test-only seam: overrides dynamic SDL symbol resolution.
// Pass nullptr to restore default host symbol resolution.
void set_host_sdl_hooks_for_test(const HostSdlHooks *hooks);

} // namespace ra
