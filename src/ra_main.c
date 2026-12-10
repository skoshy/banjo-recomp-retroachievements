#include "modding.h"
#include "recompconfig.h"
#include "recomputils.h"

#include "enums.h"
#include "functions.h"

#include "PR/os_cont.h"

#include "ra_bridge.h"
#include "ra_hud.h"
#include "ra_ipc.h"
#include "ra_overlay.h"
#include "ra_str.h"
#include "ra_textures.h"

/* Raw N64 controller pad array from bk-decomp core1/pfsmanager.c (unaffected by
 * L+R zeroing) */
extern OSContPad pfsManagerContPadData[4];
extern f32 time_getDelta(void);

static s32 s_initialized = 0;
static s32 s_prev_hotkey = 0;
static u32 s_cfg_refresh_counter = 0;
static s32 s_overlay_hotkey_mode = 0;
static s32 s_unlock_sound_mode = 0;
static s32 s_startup_prompt_mode = 0;
static s32 s_startup_prompt_frames = -1;
static RaStatusSnapshot s_status;
static s32 s_last_opt_synced = 0;
static s32 s_last_encore = 0;
static s32 s_last_unofficial = 0;
static s32 s_last_debug_log = 0;
static s32 s_last_offline_en = 0;

static const char *hotkey_label_for_mode(s32 mode) {
  switch (mode) {
  case 1:
    return "L + D-Up (E+I)";
  case 2:
    return "L + Z (E+Q)";
  case 3:
    return "L + R + D-Up (E+R+I)";
  case 0:
  default:
    return "D-Up (I key)";
  }
}

static void sync_mod_config(void) {
  RaHudConfig hud_cfg;
  s32 encore;
  s32 unofficial;
  s32 debug_log;
  s32 offline_en;

  s_overlay_hotkey_mode = (s32)recomp_get_config_u32("overlay_hotkey");
  s_unlock_sound_mode = (s32)recomp_get_config_u32("unlock_sound");
  s_startup_prompt_mode = (s32)recomp_get_config_u32("startup_login_prompt");

  ra_memzero(&hud_cfg, sizeof(hud_cfg));
  hud_cfg.toast_position = (s32)recomp_get_config_u32("toast_position");
  hud_cfg.toast_duration_sec = (f32)recomp_get_config_double("toast_duration");
  hud_cfg.show_game_load_banner =
      (recomp_get_config_u32("show_game_load_banner") == 0) ? 1 : 0;
  hud_cfg.show_challenges =
      (recomp_get_config_u32("show_challenge_indicators") == 0) ? 1 : 0;
  hud_cfg.show_progress =
      (recomp_get_config_u32("show_progress_indicators") == 0) ? 1 : 0;
  hud_cfg.show_rich_presence =
      (s32)recomp_get_config_u32("show_rich_presence_hud");
  ra_hud_set_config(&hud_cfg);

  encore = (recomp_get_config_u32("encore_mode") == 1) ? 1 : 0;
  unofficial = (recomp_get_config_u32("show_unofficial") == 1) ? 1 : 0;
  debug_log = (recomp_get_config_u32("debug_logging") == 1) ? 1 : 0;
  offline_en = (recomp_get_config_u32("offline_mode") == 0) ? 1 : 0;
  if (!s_last_opt_synced || encore != s_last_encore ||
      unofficial != s_last_unofficial || debug_log != s_last_debug_log ||
      offline_en != s_last_offline_en) {
    s_last_opt_synced = 1;
    s_last_encore = encore;
    s_last_unofficial = unofficial;
    s_last_debug_log = debug_log;
    s_last_offline_en = offline_en;
    ra_ext_set_options(encore, unofficial, debug_log, offline_en);
  }
}

static void play_unlock_sound(s32 is_completion) {
  if (s_unlock_sound_mode == 3) { /* Silent */
    return;
  }
  if (is_completion) {
    coMusicPlayer_playMusic(COMUSIC_2D_PUZZLE_SOLVED_FANFARE, 0x7FFF);
    return;
  }
  switch (s_unlock_sound_mode) {
  case 1: /* Note Chime */
    coMusicPlayer_playMusic(COMUSIC_9_NOTE_COLLECTED, 0x7FFF);
    break;
  case 2: /* Jinjo Chime */
    coMusicPlayer_playMusic(COMUSIC_A_JINJO_COLLECTED, 0x7FFF);
    break;
  case 0: /* Jiggy Fanfare */
  default:
    coMusicPlayer_playMusic(COMUSIC_3D_JIGGY_SPAWN, 0x7FFF);
    break;
  }
}

static s32 check_overlay_hotkey_pressed(void) {
  u16 btns = pfsManagerContPadData[0].button;
  s32 z_held = (btns & Z_TRIG) != 0;
  s32 l_held = (btns & L_TRIG) != 0;
  s32 r_held = (btns & R_TRIG) != 0;
  s32 dup_held = (btns & U_JPAD) != 0;
  s32 combo_held = 0;

  switch (s_overlay_hotkey_mode) {
  case 1: /* L + D-Up */
    combo_held = (l_held && dup_held);
    break;
  case 2: /* L + Z */
    combo_held = (l_held && z_held);
    break;
  case 3: /* L + R + D-Up */
    combo_held = (l_held && r_held && dup_held);
    break;
  case 0: /* D-Up (I key on keyboard) */
  default:
    combo_held = dup_held;
    break;
  }

  if (combo_held && !s_prev_hotkey) {
    s_prev_hotkey = 1;
    return 1;
  }
  if (!combo_held) {
    s_prev_hotkey = 0;
  }
  return 0;
}

RECOMP_CALLBACK("*", recomp_on_init) void ra_on_init(void) {
  unsigned char *mod_folder = NULL;
  ra_i32 ok;
  s32 auto_login_enabled;

  if (s_initialized) {
    return;
  }

  mod_folder = recomp_get_mod_folder_path();
  ok = ra_ext_init(mod_folder ? (const char *)mod_folder : ".");
  if (mod_folder) {
    recomp_free(mod_folder);
  }

  if (!ok) {
    recomp_printf(
        "[BanjoRecompRA] Failed to initialize RetroAchievements extlib.\n");
    return;
  }

  ra_textures_init();
  ra_hud_init();
  ra_overlay_init();
  sync_mod_config();

  auto_login_enabled = (recomp_get_config_u32("auto_login") == 0);
  if (auto_login_enabled && ra_ext_has_saved_session()) {
    ra_ext_auto_login("");
  } else {
    /* Prompt user to sign in shortly after boot */
    s_startup_prompt_frames = 45;
  }

  s_initialized = 1;
  recomp_printf("[BanjoRecompRA] Initialized RetroAchievements Casual Mode "
                "(Game ID %d).\n",
                RA_BK_GAME_ID);
}

RECOMP_HOOK("baMotor_80250C08") void ra_on_frame(void) {
  RaUiEvent evt;
  f32 dt;

  if (!s_initialized) {
    return;
  }

  if (check_overlay_hotkey_pressed()) {
    s_startup_prompt_frames = -1;
    ra_overlay_toggle();
  }

  if ((s_cfg_refresh_counter++ % 30U) == 0U) {
    sync_mod_config();
  }

  ra_ext_tick(ra_overlay_is_open());

  while (ra_ext_poll_event(&evt)) {
    ra_hud_handle_event(&evt);

    if (evt.type == RA_EVT_ACHIEVEMENT_UNLOCKED) {
      play_unlock_sound(0);
      ra_overlay_mark_dirty();
    } else if (evt.type == RA_EVT_GAME_COMPLETED ||
               evt.type == RA_EVT_SUBSET_COMPLETED) {
      play_unlock_sound(1);
      ra_overlay_mark_dirty();
    } else if (evt.type == RA_EVT_LOGIN_OK || evt.type == RA_EVT_LOGIN_FAIL ||
               evt.type == RA_EVT_GAME_LOADED ||
               evt.type == RA_EVT_OFFLINE_LOADED ||
               evt.type == RA_EVT_SYNC_COMPLETE ||
               evt.type == RA_EVT_LEDGER_CORRUPTED ||
               evt.type == RA_EVT_LOGGED_OUT ||
               evt.type == RA_EVT_DISCONNECTED ||
               evt.type == RA_EVT_RECONNECTED) {
      ra_overlay_mark_dirty();
      if (evt.type == RA_EVT_LOGIN_FAIL) {
        s_startup_prompt_frames = 1;
      }
    }
  }

  if (ra_overlay_consume_test_notifs_request()) {
    ra_hud_trigger_demo();
    play_unlock_sound(0);
  }

  ra_ext_get_status(&s_status);

  if (s_startup_prompt_frames > 0) {
    s_startup_prompt_frames--;
    if (s_startup_prompt_frames == 0) {
      s_startup_prompt_frames = -1;
        if (!s_status.logged_in && !s_status.logging_in &&
            !ra_overlay_is_open()) {
          if (s_startup_prompt_mode == 0) {
            ra_overlay_open();
          } else if (s_startup_prompt_mode == 1) {
            ra_hud_show_startup_hint(
                hotkey_label_for_mode(s_overlay_hotkey_mode));
          }
        }
      }
    }

    dt = time_getDelta();
    if (dt <= 0.0f || dt > 0.2f) {
      dt = 1.0f / 60.0f;
    }

    ra_textures_begin_frame();
    ra_hud_sync_status(&s_status);
    ra_hud_tick(dt, ra_overlay_is_open());
    ra_overlay_tick(&s_status);
  }
