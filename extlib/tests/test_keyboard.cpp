#include "keyboard_input.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__,       \
                   __LINE__, #cond);                                           \
      std::abort();                                                            \
    }                                                                          \
  } while (0)

namespace {

struct FakeSdlVersion {
  uint8_t major;
  uint8_t minor;
  uint8_t patch;
};

constexpr uint32_t kSdlKeyDown = 0x300u;
constexpr uint32_t kSdlKeyUp = 0x301u;
constexpr int32_t kScancodeReturn = 40;
constexpr int32_t kScancodeKpEnter = 88;
constexpr int32_t kScancodeA = 4;

int g_mock_major = 2;
int (*g_registered_filter)(void *, void *) = nullptr;
void *g_registered_userdata = nullptr;
int g_add_watch_calls = 0;
int g_del_watch_calls = 0;
std::array<uint8_t, 512> g_mock_key_state{};

void mock_get_version(void *ver_out) {
  auto *v = static_cast<FakeSdlVersion *>(ver_out);
  v->major = static_cast<uint8_t>(g_mock_major);
  v->minor = (g_mock_major == 2) ? 30 : 0;
  v->patch = 0;
}

void mock_add_event_watch(int (*filter)(void *, void *), void *userdata) {
  g_registered_filter = filter;
  g_registered_userdata = userdata;
  ++g_add_watch_calls;
}

void mock_del_event_watch(int (*filter)(void *, void *), void *userdata) {
  if (filter == g_registered_filter && userdata == g_registered_userdata) {
    g_registered_filter = nullptr;
    g_registered_userdata = nullptr;
  }
  ++g_del_watch_calls;
}

const uint8_t *mock_get_keyboard_state(int *numkeys) {
  if (numkeys) {
    *numkeys = static_cast<int>(g_mock_key_state.size());
  }
  return g_mock_key_state.data();
}

void dispatch_sdl2_key_event(uint32_t type, uint8_t repeat, int32_t scancode) {
  TEST_CHECK(g_registered_filter != nullptr);
  uint8_t ev[56]{};
  std::memcpy(ev + 0, &type, sizeof(type));
  ev[13] = repeat;
  std::memcpy(ev + 16, &scancode, sizeof(scancode));
  int rc = g_registered_filter(g_registered_userdata, ev);
  TEST_CHECK(rc == 1);
}

void test_sdl2_event_watch() {
  g_mock_major = 2;
  g_registered_filter = nullptr;
  g_registered_userdata = nullptr;
  g_add_watch_calls = 0;
  g_del_watch_calls = 0;

  ra::HostSdlHooks hooks{};
  hooks.get_version = mock_get_version;
  hooks.add_event_watch = mock_add_event_watch;
  hooks.del_event_watch = mock_del_event_watch;
  hooks.get_keyboard_state = mock_get_keyboard_state;
  ra::set_host_sdl_hooks_for_test(&hooks);

  // Arming registers the watch once and returns false when no key was pressed.
  TEST_CHECK(!ra::consume_enter_press(true));
  TEST_CHECK(g_add_watch_calls == 1);
  TEST_CHECK(g_registered_filter != nullptr);

  // Non-repeat Return latches and is consumed once.
  dispatch_sdl2_key_event(kSdlKeyDown, 0, kScancodeReturn);
  TEST_CHECK(ra::consume_enter_press(true));
  TEST_CHECK(!ra::consume_enter_press(true));
  TEST_CHECK(g_add_watch_calls == 1);

  // Non-repeat Numpad Enter latches and is consumed once.
  dispatch_sdl2_key_event(kSdlKeyDown, 0, kScancodeKpEnter);
  TEST_CHECK(ra::consume_enter_press(true));
  TEST_CHECK(!ra::consume_enter_press(true));

  // Key repeat, non-Enter key, and SDL_KEYUP are ignored.
  dispatch_sdl2_key_event(kSdlKeyDown, 1, kScancodeReturn);
  dispatch_sdl2_key_event(kSdlKeyDown, 0, kScancodeA);
  dispatch_sdl2_key_event(kSdlKeyUp, 0, kScancodeReturn);
  TEST_CHECK(!ra::consume_enter_press(true));

  // Pressing Enter while disarmed does not latch for future arming.
  TEST_CHECK(!ra::consume_enter_press(false));
  dispatch_sdl2_key_event(kSdlKeyDown, 0, kScancodeReturn);
  TEST_CHECK(!ra::consume_enter_press(true));

  // Disarming clears any previously latched press.
  dispatch_sdl2_key_event(kSdlKeyDown, 0, kScancodeReturn);
  TEST_CHECK(!ra::consume_enter_press(false));
  TEST_CHECK(!ra::consume_enter_press(true));

  // Shutdown unregisters the event watch.
  ra::shutdown_keyboard_input();
  TEST_CHECK(g_del_watch_calls == 1);
  TEST_CHECK(g_registered_filter == nullptr);
  std::printf("[PASS] test_sdl2_event_watch\n");
}

void test_keyboard_state_fallback() {
  g_mock_major = 3;
  g_registered_filter = nullptr;
  g_add_watch_calls = 0;
  g_del_watch_calls = 0;
  g_mock_key_state.fill(0);

  ra::HostSdlHooks hooks{};
  hooks.get_version = mock_get_version;
  hooks.add_event_watch = mock_add_event_watch;
  hooks.del_event_watch = mock_del_event_watch;
  hooks.get_keyboard_state = mock_get_keyboard_state;
  ra::set_host_sdl_hooks_for_test(&hooks);

  // SDL3 should not install the SDL2 event watch.
  TEST_CHECK(!ra::consume_enter_press(true));
  TEST_CHECK(g_add_watch_calls == 0);
  TEST_CHECK(g_registered_filter == nullptr);

  // Rising edge on Return triggers once; holding does not re-trigger.
  g_mock_key_state[kScancodeReturn] = 1;
  TEST_CHECK(ra::consume_enter_press(true));
  TEST_CHECK(!ra::consume_enter_press(true));

  // Release and press again triggers once.
  g_mock_key_state[kScancodeReturn] = 0;
  TEST_CHECK(!ra::consume_enter_press(true));
  g_mock_key_state[kScancodeReturn] = 1;
  TEST_CHECK(ra::consume_enter_press(true));
  g_mock_key_state[kScancodeReturn] = 0;
  TEST_CHECK(!ra::consume_enter_press(true));

  // Rising edge on Numpad Enter triggers once.
  g_mock_key_state[kScancodeKpEnter] = 1;
  TEST_CHECK(ra::consume_enter_press(true));
  TEST_CHECK(!ra::consume_enter_press(true));
  g_mock_key_state[kScancodeKpEnter] = 0;
  TEST_CHECK(!ra::consume_enter_press(true));

  // Pressing while disarmed and then arming while still held does not fire.
  g_mock_key_state[kScancodeReturn] = 1;
  TEST_CHECK(!ra::consume_enter_press(false));
  TEST_CHECK(!ra::consume_enter_press(true));

  // Releasing and pressing while armed fires.
  g_mock_key_state[kScancodeReturn] = 0;
  TEST_CHECK(!ra::consume_enter_press(true));
  g_mock_key_state[kScancodeReturn] = 1;
  TEST_CHECK(ra::consume_enter_press(true));
  g_mock_key_state[kScancodeReturn] = 0;

  ra::shutdown_keyboard_input();
  TEST_CHECK(g_del_watch_calls == 0);
  std::printf("[PASS] test_keyboard_state_fallback\n");
}

} // namespace

int main() {
  test_sdl2_event_watch();
  test_keyboard_state_fallback();
  ra::set_host_sdl_hooks_for_test(nullptr);
  std::printf("All keyboard tests passed!\n");
  return 0;
}
