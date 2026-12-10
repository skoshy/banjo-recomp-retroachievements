#include "keyboard_input.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ra {
namespace {

struct SdlVersion {
  uint8_t major;
  uint8_t minor;
  uint8_t patch;
};

using SdlGetVersionFn = void (*)(SdlVersion *);
using SdlEventFilterFn = int (*)(void *, void *);
using SdlAddEventWatchFn = void (*)(SdlEventFilterFn, void *);
using SdlDelEventWatchFn = void (*)(SdlEventFilterFn, void *);
using SdlGetKeyboardStateFn = const uint8_t *(*)(int *);

constexpr uint32_t kSdlKeyDown = 0x300u;
constexpr int32_t kSdlScancodeReturn = 40;
constexpr int32_t kSdlScancodeKpEnter = 88;

std::mutex g_kbd_mutex;
bool g_initialized = false;
bool g_watch_registered = false;
bool g_prev_polled_down = false;
bool g_use_test_hooks = false;
HostSdlHooks g_test_hooks{};

SdlGetVersionFn g_get_version = nullptr;
SdlAddEventWatchFn g_add_event_watch = nullptr;
SdlDelEventWatchFn g_del_event_watch = nullptr;
SdlGetKeyboardStateFn g_get_keyboard_state = nullptr;

std::atomic<bool> g_armed{false};
std::atomic<bool> g_enter_latched{false};

template <typename Fn> Fn resolve_host_symbol(const char *name) {
#ifdef _WIN32
  HMODULE mod = GetModuleHandleA("SDL2.dll");
  FARPROC proc = mod ? GetProcAddress(mod, name) : nullptr;
  if (!proc) {
    HMODULE exe = GetModuleHandleA(nullptr);
    proc = exe ? GetProcAddress(exe, name) : nullptr;
  }
  if (!proc) {
    HMODULE sdl3 = GetModuleHandleA("SDL3.dll");
    proc = sdl3 ? GetProcAddress(sdl3, name) : nullptr;
  }
  return reinterpret_cast<Fn>(proc);
#else
  return reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, name));
#endif
}

int on_sdl_event(void *userdata, void *raw_event) {
  (void)userdata;
  if (!raw_event) {
    return 1;
  }

  const auto *bytes = static_cast<const uint8_t *>(raw_event);
  uint32_t type = 0;
  std::memcpy(&type, bytes, sizeof(type));

  if (type == kSdlKeyDown) {
    uint8_t repeat = bytes[13];
    int32_t scancode = 0;
    std::memcpy(&scancode, bytes + 16, sizeof(scancode));
    if (repeat == 0 &&
        (scancode == kSdlScancodeReturn || scancode == kSdlScancodeKpEnter)) {
      if (g_armed.load(std::memory_order_acquire)) {
        g_enter_latched.store(true, std::memory_order_release);
      }
    }
  }
  return 1;
}

void ensure_initialized_locked() {
  if (g_initialized) {
    return;
  }
  g_initialized = true;

  if (g_use_test_hooks) {
    g_get_version =
        reinterpret_cast<SdlGetVersionFn>(g_test_hooks.get_version);
    g_add_event_watch = g_test_hooks.add_event_watch;
    g_del_event_watch = g_test_hooks.del_event_watch;
    g_get_keyboard_state = g_test_hooks.get_keyboard_state;
  } else {
    g_get_version = resolve_host_symbol<SdlGetVersionFn>("SDL_GetVersion");
    g_add_event_watch =
        resolve_host_symbol<SdlAddEventWatchFn>("SDL_AddEventWatch");
    g_del_event_watch =
        resolve_host_symbol<SdlDelEventWatchFn>("SDL_DelEventWatch");
    g_get_keyboard_state =
        resolve_host_symbol<SdlGetKeyboardStateFn>("SDL_GetKeyboardState");
  }

  if (g_get_version && g_add_event_watch && g_del_event_watch) {
    SdlVersion ver{};
    g_get_version(&ver);
    if (ver.major == 2) {
      g_add_event_watch(on_sdl_event, nullptr);
      g_watch_registered = true;
    }
  }
}

bool poll_enter_down_locked() {
  if (g_get_keyboard_state) {
    int numkeys = 0;
    const uint8_t *state = g_get_keyboard_state(&numkeys);
    return (state && numkeys > kSdlScancodeKpEnter) &&
           (state[kSdlScancodeReturn] != 0 || state[kSdlScancodeKpEnter] != 0);
  }
#ifdef _WIN32
  HWND fg = GetForegroundWindow();
  DWORD pid = 0;
  if (fg) {
    GetWindowThreadProcessId(fg, &pid);
  }
  if (pid == GetCurrentProcessId()) {
    return (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0;
  }
#endif
  return false;
}

} // namespace

bool consume_enter_press(bool armed) {
  std::lock_guard<std::mutex> lk(g_kbd_mutex);
  ensure_initialized_locked();

  if (g_watch_registered) {
    if (!armed) {
      g_armed.store(false, std::memory_order_release);
      g_enter_latched.store(false, std::memory_order_release);
      return false;
    }
    g_armed.store(true, std::memory_order_release);
    return g_enter_latched.exchange(false, std::memory_order_acq_rel);
  }

  bool down = poll_enter_down_locked();
  bool rising = armed && down && !g_prev_polled_down;
  g_prev_polled_down = down;
  return rising;
}

void shutdown_keyboard_input() {
  std::lock_guard<std::mutex> lk(g_kbd_mutex);
  g_armed.store(false, std::memory_order_release);
  g_enter_latched.store(false, std::memory_order_release);
  g_prev_polled_down = false;

  if (g_watch_registered && g_del_event_watch) {
    g_del_event_watch(on_sdl_event, nullptr);
    g_watch_registered = false;
  }
  g_initialized = false;
}

void set_host_sdl_hooks_for_test(const HostSdlHooks *hooks) {
  shutdown_keyboard_input();
  std::lock_guard<std::mutex> lk(g_kbd_mutex);
  if (hooks) {
    g_use_test_hooks = true;
    g_test_hooks = *hooks;
  } else {
    g_use_test_hooks = false;
    g_test_hooks = HostSdlHooks{};
  }
}

} // namespace ra
