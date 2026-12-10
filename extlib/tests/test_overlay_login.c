#include "ra_bridge.h"
#include "ra_overlay.h"
#include "ra_textures.h"
#include "recompui.h"
#include "recomputils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
              #cond);                                                          \
      abort();                                                                 \
    }                                                                          \
  } while (0)

#define MAX_RESOURCES 256
#define MAX_INPUT_TEXT 256

typedef struct {
  RecompuiEventHandler *handler;
  void *userdata;
  int registered;
} CallbackSlot;

static RecompuiResource g_next_res = 10;
static CallbackSlot g_callbacks[MAX_RESOURCES];
static char g_input_texts[MAX_RESOURCES][MAX_INPUT_TEXT];

static RecompuiResource g_user_input = RECOMPUI_NULL_RESOURCE;
static RecompuiResource g_pass_input = RECOMPUI_NULL_RESOURCE;
static RecompuiResource g_signin_btn = RECOMPUI_NULL_RESOURCE;
static RecompuiResource g_filter_radio = RECOMPUI_NULL_RESOURCE;
static unsigned long g_filter_radio_val = 0;

static int g_open_context_calls = 0;
static int g_total_set_text_calls = 0;
static int g_total_set_bg_calls = 0;
static int g_total_set_img_tex_calls = 0;
static int g_mock_ach_enabled = 0;
static int g_tex_ready_budget = -1;
static int g_tex_get_calls = 0;

static int g_login_calls = 0;
static char g_last_login_user[RA_MAX_USERNAME_LEN];
static char g_last_login_pass[MAX_INPUT_TEXT];

static int g_enter_pending = 0;
static int g_consume_enter_calls = 0;
static int g_last_consume_armed = -1;

static RecompuiResource alloc_res(void) {
  TEST_CHECK(g_next_res < MAX_RESOURCES);
  return g_next_res++;
}

static char *dup_str(const char *s) {
  size_t len = s ? strlen(s) : 0;
  char *out = (char *)malloc(len + 1);
  TEST_CHECK(out != NULL);
  if (s && len > 0) {
    memcpy(out, s, len);
  }
  out[len] = '\0';
  return out;
}

/* --- recomputils stubs --- */
void *recomp_alloc(unsigned long size) { return calloc(1, size); }
void recomp_free(void *memory) { free(memory); }
int recomp_printf(const char *fmt, ...) {
  (void)fmt;
  return 0;
}

/* --- ra_textures stubs --- */
void ra_textures_init(void) {}
void ra_textures_shutdown(void) {}
RecompuiTextureHandle ra_textures_placeholder(void) { return 1; }
RecompuiTextureHandle ra_textures_get(const char *badge_key, s32 *out_is_real) {
  (void)badge_key;
  ++g_tex_get_calls;
  if (g_tex_ready_budget >= 0) {
    if (g_tex_ready_budget > 0) {
      --g_tex_ready_budget;
      if (out_is_real) {
        *out_is_real = 1;
      }
      return 2;
    }
    if (out_is_real) {
      *out_is_real = 0;
    }
    return 1;
  }
  if (out_is_real) {
    *out_is_real = 1;
  }
  return 1;
}

/* --- recompui stubs --- */
RecompuiContext recompui_create_context(void) { return 1; }
void recompui_open_context(RecompuiContext context) {
  (void)context;
  ++g_open_context_calls;
}
void recompui_close_context(RecompuiContext context) { (void)context; }
RecompuiResource recompui_context_root(RecompuiContext context) {
  (void)context;
  return 1;
}
void recompui_show_context(RecompuiContext context) { (void)context; }
void recompui_hide_context(RecompuiContext context) { (void)context; }
void recompui_set_context_captures_input(RecompuiContext context,
                                         int captures_input) {
  (void)context;
  (void)captures_input;
}
void recompui_set_context_captures_mouse(RecompuiContext context,
                                         int captures_mouse) {
  (void)context;
  (void)captures_mouse;
}

RecompuiResource recompui_create_element(RecompuiContext context,
                                         RecompuiResource parent) {
  (void)context;
  (void)parent;
  return alloc_res();
}
RecompuiResource recompui_create_button(RecompuiContext context,
                                        RecompuiResource parent,
                                        const char *text,
                                        RecompuiButtonStyle style) {
  RecompuiResource id = alloc_res();
  (void)context;
  (void)parent;
  (void)style;
  if (text && strcmp(text, "Sign In to RetroAchievements") == 0) {
    g_signin_btn = id;
  }
  return id;
}
RecompuiResource recompui_create_label(RecompuiContext context,
                                       RecompuiResource parent,
                                       const char *text,
                                       RecompuiLabelStyle label_style) {
  (void)context;
  (void)parent;
  (void)text;
  (void)label_style;
  return alloc_res();
}
RecompuiResource recompui_create_textinput(RecompuiContext context,
                                           RecompuiResource parent) {
  RecompuiResource id = alloc_res();
  (void)context;
  (void)parent;
  g_user_input = id;
  return id;
}
RecompuiResource recompui_create_passwordinput(RecompuiContext context,
                                               RecompuiResource parent) {
  RecompuiResource id = alloc_res();
  (void)context;
  (void)parent;
  g_pass_input = id;
  return id;
}
RecompuiResource recompui_create_labelradio(RecompuiContext context,
                                            RecompuiResource parent,
                                            const char **options,
                                            unsigned long num_options) {
  RecompuiResource id = alloc_res();
  (void)context;
  (void)parent;
  (void)options;
  (void)num_options;
  g_filter_radio = id;
  return id;
}
RecompuiResource recompui_create_imageview(RecompuiContext context,
                                           RecompuiResource parent,
                                           RecompuiTextureHandle texture) {
  (void)context;
  (void)parent;
  (void)texture;
  return alloc_res();
}

void recompui_set_position(RecompuiResource id, RecompuiPosition position) {
  (void)id;
  (void)position;
}
void recompui_set_left(RecompuiResource id, float left, RecompuiUnit unit) {
  (void)id;
  (void)left;
  (void)unit;
}
void recompui_set_top(RecompuiResource id, float top, RecompuiUnit unit) {
  (void)id;
  (void)top;
  (void)unit;
}
void recompui_set_width(RecompuiResource id, float width, RecompuiUnit unit) {
  (void)id;
  (void)width;
  (void)unit;
}
void recompui_set_height(RecompuiResource id, float height, RecompuiUnit unit) {
  (void)id;
  (void)height;
  (void)unit;
}
void recompui_set_max_height(RecompuiResource id, float height,
                             RecompuiUnit unit) {
  (void)id;
  (void)height;
  (void)unit;
}
void recompui_set_padding(RecompuiResource id, float padding,
                          RecompuiUnit unit) {
  (void)id;
  (void)padding;
  (void)unit;
}
void recompui_set_padding_left(RecompuiResource id, float padding,
                               RecompuiUnit unit) {
  (void)id;
  (void)padding;
  (void)unit;
}
void recompui_set_padding_top(RecompuiResource id, float padding,
                              RecompuiUnit unit) {
  (void)id;
  (void)padding;
  (void)unit;
}
void recompui_set_padding_right(RecompuiResource id, float padding,
                                RecompuiUnit unit) {
  (void)id;
  (void)padding;
  (void)unit;
}
void recompui_set_padding_bottom(RecompuiResource id, float padding,
                                 RecompuiUnit unit) {
  (void)id;
  (void)padding;
  (void)unit;
}
void recompui_set_border_width(RecompuiResource id, float width,
                               RecompuiUnit unit) {
  (void)id;
  (void)width;
  (void)unit;
}
void recompui_set_border_radius(RecompuiResource id, float radius,
                                RecompuiUnit unit) {
  (void)id;
  (void)radius;
  (void)unit;
}
void recompui_set_background_color(RecompuiResource id,
                                   const RecompuiColor *color) {
  (void)id;
  (void)color;
  ++g_total_set_bg_calls;
}
void recompui_set_border_color(RecompuiResource id,
                               const RecompuiColor *color) {
  (void)id;
  (void)color;
}
void recompui_set_color(RecompuiResource id, const RecompuiColor *color) {
  (void)id;
  (void)color;
}
void recompui_set_display(RecompuiResource id, RecompuiDisplay display) {
  (void)id;
  (void)display;
}
void recompui_set_justify_content(RecompuiResource id,
                                  RecompuiJustifyContent justify_content) {
  (void)id;
  (void)justify_content;
}
void recompui_set_flex_grow(RecompuiResource id, float grow) {
  (void)id;
  (void)grow;
}
void recompui_set_flex_shrink(RecompuiResource id, float shrink) {
  (void)id;
  (void)shrink;
}
void recompui_set_flex_direction(RecompuiResource id,
                                 RecompuiFlexDirection flex_direction) {
  (void)id;
  (void)flex_direction;
}
void recompui_set_align_items(RecompuiResource id,
                              RecompuiAlignItems align_items) {
  (void)id;
  (void)align_items;
}
void recompui_set_text(RecompuiResource id, const char *text) {
  (void)id;
  (void)text;
  ++g_total_set_text_calls;
}
void recompui_set_font_size(RecompuiResource id, float size,
                            RecompuiUnit unit) {
  (void)id;
  (void)size;
  (void)unit;
}
void recompui_set_font_weight(RecompuiResource id, unsigned long weight) {
  (void)id;
  (void)weight;
}
void recompui_set_gap(RecompuiResource id, float size, RecompuiUnit unit) {
  (void)id;
  (void)size;
  (void)unit;
}
unsigned long recompui_get_input_value_u32(RecompuiResource id) {
  if (id == g_filter_radio) {
    return g_filter_radio_val;
  }
  return 0;
}
char *recompui_get_input_text(RecompuiResource id) {
  TEST_CHECK(id < MAX_RESOURCES);
  return dup_str(g_input_texts[id]);
}
void recompui_set_input_value_u32(RecompuiResource id, unsigned long val) {
  if (id == g_filter_radio) {
    g_filter_radio_val = val;
  }
}
void recompui_set_input_text(RecompuiResource id, const char *text) {
  TEST_CHECK(id < MAX_RESOURCES);
  if (!text) {
    g_input_texts[id][0] = '\0';
    return;
  }
  snprintf(g_input_texts[id], sizeof(g_input_texts[id]), "%s", text);
}
void recompui_set_imageview_texture(RecompuiResource id,
                                    RecompuiTextureHandle texture) {
  (void)id;
  (void)texture;
  ++g_total_set_img_tex_calls;
}
void recompui_register_callback(RecompuiResource id,
                                RecompuiEventHandler *handler, void *userdata) {
  TEST_CHECK(id < MAX_RESOURCES);
  g_callbacks[id].handler = handler;
  g_callbacks[id].userdata = userdata;
  g_callbacks[id].registered = 1;
}

/* --- ra_ext_* stubs --- */
void ra_ext_login_password(const char *username, const char *password) {
  ++g_login_calls;
  snprintf(g_last_login_user, sizeof(g_last_login_user), "%s",
           username ? username : "");
  snprintf(g_last_login_pass, sizeof(g_last_login_pass), "%s",
           password ? password : "");
}
ra_i32 ra_ext_get_saved_username(char *out_buf, ra_i32 buf_size) {
  (void)out_buf;
  (void)buf_size;
  return 0;
}
void ra_ext_logout(void) {}
void ra_ext_reload_game(void) {}
ra_i32 ra_ext_sync_now(void) { return 0; }
ra_i32 ra_ext_start_offline_session(void) { return 0; }
void ra_ext_clear_offline_ledger(void) {}
ra_i32 ra_ext_get_achievement_count(ra_i32 filter) {
  if (!g_mock_ach_enabled) {
    return 0;
  }
  switch (filter) {
  case RA_FILTER_ALL:
    return 3;
  case RA_FILTER_LOCKED:
    return 2;
  case RA_FILTER_UNLOCKED:
    return 1;
  case RA_FILTER_MISSABLE:
    return 1;
  default:
    return 0;
  }
}
ra_i32 ra_ext_get_achievement(ra_i32 filter, ra_i32 index,
                              RaAchievementEntry *out_entry) {
  static const RaAchievementEntry kMock[3] = {
      {101, 10, 3, RA_CAT_CORE, RA_TYPE_MISSABLE, 0, 500, 0, 0,
       "Missable Jiggy", "Get it early", "", "b101", "b101_l"},
      {102, 25, 3, RA_CAT_CORE, RA_TYPE_PROGRESSION, 1, 2500, 0, 0,
       "Story Clear", "Beat Grunty", "", "b102", "b102_l"},
      {103, 5, 3, RA_CAT_CORE, RA_TYPE_STANDARD, 0, 1200, 0, 0, "Honeycomb",
       "Find a honeycomb", "", "b103", "b103_l"},
  };
  if (!g_mock_ach_enabled || !out_entry || index < 0) {
    return 0;
  }
  if (filter == RA_FILTER_ALL && index < 3) {
    *out_entry = kMock[index];
    return 1;
  }
  if (filter == RA_FILTER_LOCKED) {
    if (index == 0) {
      *out_entry = kMock[0];
      return 1;
    }
    if (index == 1) {
      *out_entry = kMock[2];
      return 1;
    }
  }
  if (filter == RA_FILTER_UNLOCKED && index == 0) {
    *out_entry = kMock[1];
    return 1;
  }
  if (filter == RA_FILTER_MISSABLE && index == 0) {
    *out_entry = kMock[0];
    return 1;
  }
  return 0;
}
ra_i32 ra_ext_consume_enter_press(ra_i32 armed) {
  ++g_consume_enter_calls;
  g_last_consume_armed = armed;
  if (!armed) {
    g_enter_pending = 0;
    return 0;
  }
  if (g_enter_pending) {
    g_enter_pending = 0;
    return 1;
  }
  return 0;
}

/* --- test helpers --- */
static void send_focus(RecompuiResource id, int active) {
  RecompuiEventData ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = UI_EVENT_FOCUS;
  ev.data.focus.active = active;
  TEST_CHECK(id < MAX_RESOURCES && g_callbacks[id].registered);
  g_callbacks[id].handler(id, &ev, g_callbacks[id].userdata);
}

static void send_click(RecompuiResource id) {
  RecompuiEventData ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = UI_EVENT_CLICK;
  TEST_CHECK(id < MAX_RESOURCES && g_callbacks[id].registered);
  g_callbacks[id].handler(id, &ev, g_callbacks[id].userdata);
}

static void reset_test_counters(void) {
  g_login_calls = 0;
  g_last_login_user[0] = '\0';
  g_last_login_pass[0] = '\0';
  g_enter_pending = 0;
  g_consume_enter_calls = 0;
  g_last_consume_armed = -1;
}

int main(void) {
  RaStatusSnapshot st;
  memset(&st, 0, sizeof(st));

  ra_overlay_init();
  TEST_CHECK(g_user_input != RECOMPUI_NULL_RESOURCE);
  TEST_CHECK(g_pass_input != RECOMPUI_NULL_RESOURCE);
  TEST_CHECK(g_signin_btn != RECOMPUI_NULL_RESOURCE);
  TEST_CHECK(g_callbacks[g_user_input].registered);
  TEST_CHECK(g_callbacks[g_pass_input].registered);

  /* 1. Tab from username to password, then press Enter -> triggers sign-in. */
  ra_overlay_open();
  reset_test_counters();
  recompui_set_input_text(g_user_input, "BanjoFan");
  recompui_set_input_text(g_pass_input, "JiggySecret123");

  send_focus(g_user_input, 1);
  send_focus(g_user_input, 0);
  send_focus(g_pass_input, 1);
  g_enter_pending = 1;
  ra_overlay_tick(&st);

  TEST_CHECK(g_last_consume_armed == 1);
  TEST_CHECK(g_login_calls == 1);
  TEST_CHECK(strcmp(g_last_login_user, "BanjoFan") == 0);
  TEST_CHECK(strcmp(g_last_login_pass, "JiggySecret123") == 0);
  TEST_CHECK(g_input_texts[g_pass_input][0] == '\0');
  printf("[PASS] tab_to_password_and_enter_signs_in\n");

  /* 2. Press Enter while focused on username -> triggers sign-in. */
  reset_test_counters();
  recompui_set_input_text(g_user_input, "KazooieUser");
  recompui_set_input_text(g_pass_input, "FeatherPass");
  send_focus(g_pass_input, 0);
  send_focus(g_user_input, 1);
  g_enter_pending = 1;
  ra_overlay_tick(&st);

  TEST_CHECK(g_login_calls == 1);
  TEST_CHECK(strcmp(g_last_login_user, "KazooieUser") == 0);
  TEST_CHECK(strcmp(g_last_login_pass, "FeatherPass") == 0);
  printf("[PASS] username_focus_and_enter_signs_in\n");

  /* 3. Neither input focused -> Enter does NOT trigger sign-in. */
  reset_test_counters();
  send_focus(g_user_input, 0);
  g_enter_pending = 1;
  ra_overlay_tick(&st);

  TEST_CHECK(g_last_consume_armed == 1);
  TEST_CHECK(g_login_calls == 0);
  printf("[PASS] unfocused_enter_does_not_sign_in\n");

  /* 4. When logging_in == 1 or logged_in == 1 -> disarms and ignores Enter. */
  reset_test_counters();
  send_focus(g_pass_input, 1);
  st.logging_in = 1;
  g_enter_pending = 1;
  ra_overlay_tick(&st);
  TEST_CHECK(g_last_consume_armed == 0);
  TEST_CHECK(g_login_calls == 0);

  st.logging_in = 0;
  st.logged_in = 1;
  g_enter_pending = 1;
  ra_overlay_tick(&st);
  TEST_CHECK(g_login_calls == 0);
  st.logged_in = 0;
  printf("[PASS] logging_in_and_logged_in_disarm_enter\n");

  /* 5. Closing and reopening overlay clears focus and disarms. */
  reset_test_counters();
  send_focus(g_pass_input, 1);
  ra_overlay_tick(&st); /* ensure s_enter_armed = 1 */
  ra_overlay_close();
  TEST_CHECK(g_last_consume_armed == 0);
  ra_overlay_open();
  g_enter_pending = 1;
  ra_overlay_tick(&st);
  TEST_CHECK(g_login_calls == 0);
  printf("[PASS] close_reopen_clears_focus_and_disarms\n");

  /* 6. Simultaneous click + Enter on same frame only signs in once. */
  reset_test_counters();
  recompui_set_input_text(g_user_input, "Mumbo");
  recompui_set_input_text(g_pass_input, "TokenPass");
  send_focus(g_pass_input, 1);
  send_click(g_signin_btn);
  g_enter_pending = 1;
  ra_overlay_tick(&st);
  TEST_CHECK(g_login_calls == 1);
  printf("[PASS] simultaneous_click_and_enter_signs_in_once\n");

  /* 7. Filter switch only updates cards/pager without full header/summary
   * rebuild. */
  g_mock_ach_enabled = 1;
  g_tex_ready_budget = -1;
  memset(&st, 0, sizeof(st));
  st.logged_in = 1;
  st.game_loaded = 1;
  st.num_core = 3;
  st.num_unlocked = 1;
  st.points_core = 40;
  st.points_unlocked = 25;
  snprintf(st.username, sizeof(st.username), "BanjoFan");
  snprintf(st.game_title, sizeof(st.game_title), "Banjo-Kazooie");
  snprintf(st.game_badge_key, sizeof(st.game_badge_key), "game_10210");
  ra_overlay_tick(&st); /* initial full build */

  g_open_context_calls = 0;
  g_total_set_text_calls = 0;
  g_total_set_bg_calls = 0;
  g_filter_radio_val = RA_FILTER_UNLOCKED;
  send_click(g_filter_radio);
  ra_overlay_tick(&st);
  TEST_CHECK(g_open_context_calls == 1);
  /* 3 card texts (title, desc, meta) + 1 page label = 4 (no header/summary) */
  TEST_CHECK(g_total_set_text_calls == 4);
  TEST_CHECK(g_total_set_bg_calls == 1);
  printf("[PASS] filter_switch_updates_only_cards_and_pager\n");

  /* 8. Idle Achievements tab does not open UI context every frame. */
  g_open_context_calls = 0;
  g_total_set_text_calls = 0;
  for (int f = 0; f < 8; ++f) {
    ra_overlay_tick(&st);
  }
  TEST_CHECK(g_open_context_calls < 8);
  TEST_CHECK(g_total_set_text_calls == 0);
  printf("[PASS] idle_achievements_tab_skips_per_frame_context_lock\n");

  /* 9. Deferred badge upgrades do not rebind placeholder while pending. */
  g_tex_ready_budget =
      1; /* 1 badge ready on frame 1, 2nd deferred to frame 2 */
  g_total_set_img_tex_calls = 0;
  g_filter_radio_val = RA_FILTER_LOCKED; /* 2 locked items: 101 and 103 */
  send_click(g_filter_radio);
  ra_overlay_tick(&st);
  /* Frame 1: row 0 gets real tex (1), row 1 gets placeholder (1) = 2 binds */
  TEST_CHECK(g_total_set_img_tex_calls == 2);

  g_tex_ready_budget = 0; /* still waiting -> must NOT rebind placeholder */
  ra_overlay_tick(&st);
  TEST_CHECK(g_total_set_img_tex_calls == 2);

  g_tex_ready_budget = 1; /* now ready -> upgrades row 1 once */
  ra_overlay_tick(&st);
  TEST_CHECK(g_total_set_img_tex_calls == 3);
  printf("[PASS] deferred_badge_upgrades_without_placeholder_spam\n");

  printf("All overlay login & optimization tests passed!\n");
  return 0;
}
