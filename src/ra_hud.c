#include "ra_hud.h"
#include "ra_bridge.h"
#include "ra_str.h"
#include "ra_textures.h"
#include "recompui.h"

#define RA_TOAST_QUEUE_CAP 16
#define RA_MAX_CHALLENGE_HUD 6

typedef struct {
  s32 event_type;
  u32 points;
  s32 ach_type;
  s32 rarity_x100;
  char tag[48];
  char title[RA_MAX_TITLE_LEN];
  char desc[RA_MAX_DESC_LEN];
  char footer[96];
  char badge_key[RA_MAX_BADGE_KEY_LEN];
} RaToastItem;

static RecompuiContext s_hud_ctx = RECOMPUI_NULL_CONTEXT;
static s32 s_hud_shown = 0;

/* Flex wrapper for corner toast + progress pill */
static RecompuiResource s_corner_wrap = RECOMPUI_NULL_RESOURCE;

/* Toast Card */
static RecompuiResource s_toast_card = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_toast_img = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_toast_tag = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_toast_title = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_toast_desc = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_toast_footer = RECOMPUI_NULL_RESOURCE;

/* Progress Indicator Pill */
static RecompuiResource s_prog_card = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_prog_img = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_prog_title = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_prog_text = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_prog_bar_fill = RECOMPUI_NULL_RESOURCE;

/* Challenge Indicator Strip (bottom-right / bottom-left away from toast) */
static RecompuiResource s_chal_row = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_chal_imgs[RA_MAX_CHALLENGE_HUD];
static char s_chal_keys[RA_MAX_CHALLENGE_HUD][RA_MAX_BADGE_KEY_LEN];
static s32 s_chal_img_ready[RA_MAX_CHALLENGE_HUD];
static s32 s_chal_count = 0;

/* Rich Presence Strip */
static RecompuiResource s_rp_card = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_rp_label = RECOMPUI_NULL_RESOURCE;
static char s_last_rp[RA_MAX_RP_LEN];

static RaHudConfig s_cfg;
static RaToastItem s_queue[RA_TOAST_QUEUE_CAP];
static s32 s_q_head = 0;
static s32 s_q_count = 0;
static s32 s_toast_active = 0;
static f32 s_toast_timer = 0.0f;
static RaToastItem s_active_toast;
static s32 s_toast_badge_ready = 0;

static s32 s_prog_active = 0;
static s32 s_prog_badge_ready = 0;
static char s_prog_badge_key[RA_MAX_BADGE_KEY_LEN];
static char s_prog_last_title[RA_MAX_TITLE_LEN];
static char s_prog_last_text[RA_MAX_PROGRESS_LEN];
static s32 s_prog_last_pct = -1;
static f32 s_demo_timer = 0.0f;
static s32 s_offline_active = 0;
static s32 s_rp_visible = 0;
static f32 s_last_toast_opacity = -1.0f;

static void ensure_hud_open(s32 *ctx_open) {
  if (!(*ctx_open)) {
    recompui_open_context(s_hud_ctx);
    *ctx_open = 1;
  }
}

static const RecompuiColor COL_CARD_BG = {16, 20, 32, 238};
static const RecompuiColor COL_GOLD = {244, 196, 48, 255};
static const RecompuiColor COL_CYAN = {64, 212, 255, 255};
static const RecompuiColor COL_EMERALD = {72, 224, 144, 255};
static const RecompuiColor COL_AMBER = {255, 168, 64, 255};
static const RecompuiColor COL_TEXT_WHITE = {245, 247, 252, 255};
static const RecompuiColor COL_TEXT_MUTED = {184, 196, 218, 255};
static const RecompuiColor COL_TRACK_BG = {40, 48, 70, 255};
static const RecompuiColor COL_RP_BG = {14, 18, 28, 210};
static const RecompuiColor COL_RP_BORDER = {80, 120, 175, 220};

static void apply_corner_alignment(void) {
  if (s_corner_wrap == RECOMPUI_NULL_RESOURCE) {
    return;
  }
  switch (s_cfg.toast_position) {
  case 1: /* Top-Left */
    recompui_set_justify_content(s_corner_wrap, JUSTIFY_CONTENT_FLEX_START);
    recompui_set_align_items(s_corner_wrap, ALIGN_ITEMS_FLEX_START);
    break;
  case 2: /* Bottom-Right */
    recompui_set_justify_content(s_corner_wrap, JUSTIFY_CONTENT_FLEX_END);
    recompui_set_align_items(s_corner_wrap, ALIGN_ITEMS_FLEX_END);
    break;
  case 3: /* Bottom-Left */
    recompui_set_justify_content(s_corner_wrap, JUSTIFY_CONTENT_FLEX_END);
    recompui_set_align_items(s_corner_wrap, ALIGN_ITEMS_FLEX_START);
    break;
  case 0: /* Top-Right */
  default:
    recompui_set_justify_content(s_corner_wrap, JUSTIFY_CONTENT_FLEX_START);
    recompui_set_align_items(s_corner_wrap, ALIGN_ITEMS_FLEX_END);
    break;
  }
}

static void enqueue_toast(const RaToastItem *item) {
  s32 tail;
  if (s_q_count >= RA_TOAST_QUEUE_CAP) {
    /* Drop oldest queued item if full */
    s_q_head = (s_q_head + 1) % RA_TOAST_QUEUE_CAP;
    s_q_count--;
  }
  tail = (s_q_head + s_q_count) % RA_TOAST_QUEUE_CAP;
  ra_memcpy_bytes(&s_queue[tail], item, sizeof(RaToastItem));
  s_q_count++;
}

static void show_next_toast_locked(void) {
  const RecompuiColor *accent = &COL_GOLD;
  RecompuiTextureHandle tex;
  s32 is_real = 0;

  if (s_q_count <= 0) {
    s_toast_active = 0;
    s_last_toast_opacity = -1.0f;
    recompui_set_display(s_toast_card, DISPLAY_NONE);
    return;
  }

  ra_memcpy_bytes(&s_active_toast, &s_queue[s_q_head], sizeof(RaToastItem));
  s_q_head = (s_q_head + 1) % RA_TOAST_QUEUE_CAP;
  s_q_count--;
  s_toast_active = 1;
  s_toast_timer = 0.0f;

  if (s_active_toast.event_type == RA_EVT_GAME_LOADED ||
      s_active_toast.event_type == RA_EVT_LOGIN_OK) {
    accent = &COL_CYAN;
  } else if (s_active_toast.event_type == RA_EVT_GAME_COMPLETED ||
             s_active_toast.event_type == RA_EVT_SUBSET_COMPLETED ||
               s_active_toast.event_type == RA_EVT_RECONNECTED ||
               s_active_toast.event_type == RA_EVT_SYNC_COMPLETE) {
                 accent = &COL_EMERALD;
               }
               else if (s_active_toast.event_type == RA_EVT_DISCONNECTED ||
                        s_active_toast.event_type == RA_EVT_SERVER_ERROR ||
               s_active_toast.event_type == RA_EVT_LOGIN_FAIL ||
               s_active_toast.event_type == RA_EVT_OFFLINE_LOADED ||
               s_active_toast.event_type == RA_EVT_LEDGER_CORRUPTED) {
                 accent = &COL_AMBER;
               }

               recompui_set_border_color(s_toast_card, accent);
               recompui_set_color(s_toast_tag, accent);
               recompui_set_text(s_toast_tag, s_active_toast.tag);
               recompui_set_text(s_toast_title, s_active_toast.title);
               recompui_set_text(s_toast_desc, s_active_toast.desc);
               recompui_set_text(s_toast_footer, s_active_toast.footer);
               recompui_set_display(s_toast_footer, s_active_toast.footer[0]
                                                        ? DISPLAY_BLOCK
                                                        : DISPLAY_NONE);

               tex = ra_textures_get(s_active_toast.badge_key, &is_real);
               s_toast_badge_ready = is_real;
               recompui_set_imageview_texture(s_toast_img, tex);
               s_last_toast_opacity = 0.0f;
               recompui_set_opacity(s_toast_card, 0.0f);
               recompui_set_display(s_toast_card, DISPLAY_FLEX);
               }

               void ra_hud_init(void) {
                 RecompuiResource root;
                 RecompuiResource text_col;
                 RecompuiResource prog_text_col;
                 RecompuiResource prog_track;
                 s32 i;

                 ra_memzero(&s_cfg, sizeof(s_cfg));
                 s_cfg.toast_position = 0;
                 s_cfg.toast_duration_sec = 4.5f;
                 s_cfg.show_game_load_banner = 1;
                 s_cfg.show_challenges = 1;
                 s_cfg.show_progress = 1;
                 s_cfg.show_rich_presence = 0;

                 ra_memzero(s_chal_keys, sizeof(s_chal_keys));
                 ra_memzero(s_chal_img_ready, sizeof(s_chal_img_ready));
                 ra_memzero(s_last_rp, sizeof(s_last_rp));
                 ra_memzero(s_prog_badge_key, sizeof(s_prog_badge_key));
                 ra_memzero(s_prog_last_title, sizeof(s_prog_last_title));
                 ra_memzero(s_prog_last_text, sizeof(s_prog_last_text));

                 s_hud_ctx = recompui_create_context();
                 recompui_set_context_captures_input(s_hud_ctx, 0);
                 recompui_set_context_captures_mouse(s_hud_ctx, 0);

                 recompui_open_context(s_hud_ctx);
                 root = recompui_context_root(s_hud_ctx);

                 /* Fullscreen flex anchor for toast & progress pill */
                 s_corner_wrap = recompui_create_element(s_hud_ctx, root);
                 recompui_set_position(s_corner_wrap, POSITION_ABSOLUTE);
                 recompui_set_left(s_corner_wrap, 0.0f, UNIT_DP);
                 recompui_set_top(s_corner_wrap, 0.0f, UNIT_DP);
                 recompui_set_width(s_corner_wrap, 100.0f, UNIT_PERCENT);
                 recompui_set_height(s_corner_wrap, 100.0f, UNIT_PERCENT);
                 recompui_set_padding(s_corner_wrap, 28.0f, UNIT_DP);
                 recompui_set_display(s_corner_wrap, DISPLAY_FLEX);
                 recompui_set_flex_direction(s_corner_wrap,
                                             FLEX_DIRECTION_COLUMN);
                 recompui_set_gap(s_corner_wrap, 12.0f, UNIT_DP);
                 apply_corner_alignment();

                 /* Toast Card */
                 s_toast_card =
                     recompui_create_element(s_hud_ctx, s_corner_wrap);
                 recompui_set_display(s_toast_card, DISPLAY_NONE);
                 recompui_set_flex_direction(s_toast_card, FLEX_DIRECTION_ROW);
                 recompui_set_align_items(s_toast_card, ALIGN_ITEMS_CENTER);
                 recompui_set_width(s_toast_card, 470.0f, UNIT_DP);
                 recompui_set_padding(s_toast_card, 14.0f, UNIT_DP);
                 recompui_set_gap(s_toast_card, 14.0f, UNIT_DP);
                 recompui_set_background_color(s_toast_card, &COL_CARD_BG);
                 recompui_set_border_width(s_toast_card, 2.5f, UNIT_DP);
                 recompui_set_border_radius(s_toast_card, 10.0f, UNIT_DP);
                 recompui_set_border_color(s_toast_card, &COL_GOLD);

                 s_toast_img = recompui_create_imageview(
                     s_hud_ctx, s_toast_card, ra_textures_placeholder());
                 recompui_set_width(s_toast_img, 64.0f, UNIT_DP);
                 recompui_set_height(s_toast_img, 64.0f, UNIT_DP);
                 recompui_set_flex_shrink(s_toast_img, 0.0f);
                 recompui_set_border_radius(s_toast_img, 6.0f, UNIT_DP);

                 text_col = recompui_create_element(s_hud_ctx, s_toast_card);
                 recompui_set_display(text_col, DISPLAY_FLEX);
                 recompui_set_flex_direction(text_col, FLEX_DIRECTION_COLUMN);
                 recompui_set_flex_grow(text_col, 1.0f);
                 recompui_set_gap(text_col, 3.0f, UNIT_DP);

                 s_toast_tag = recompui_create_label(s_hud_ctx, text_col,
                                                     "ACHIEVEMENT UNLOCKED",
                                                     LABELSTYLE_ANNOTATION);
                 recompui_set_font_size(s_toast_tag, 13.0f, UNIT_DP);
                 recompui_set_font_weight(s_toast_tag, 700);
                 recompui_set_color(s_toast_tag, &COL_GOLD);

                 s_toast_title = recompui_create_label(s_hud_ctx, text_col, "",
                                                       LABELSTYLE_NORMAL);
                 recompui_set_font_size(s_toast_title, 20.0f, UNIT_DP);
                 recompui_set_font_weight(s_toast_title, 700);
                 recompui_set_color(s_toast_title, &COL_TEXT_WHITE);

                 s_toast_desc = recompui_create_label(s_hud_ctx, text_col, "",
                                                      LABELSTYLE_SMALL);
                 recompui_set_font_size(s_toast_desc, 15.0f, UNIT_DP);
                 recompui_set_color(s_toast_desc, &COL_TEXT_MUTED);

                 s_toast_footer = recompui_create_label(s_hud_ctx, text_col, "",
                                                        LABELSTYLE_ANNOTATION);
                 recompui_set_font_size(s_toast_footer, 13.0f, UNIT_DP);
                 recompui_set_color(s_toast_footer, &COL_CYAN);

                 /* Progress Indicator Pill */
                 s_prog_card =
                     recompui_create_element(s_hud_ctx, s_corner_wrap);
                 recompui_set_display(s_prog_card, DISPLAY_NONE);
                 recompui_set_flex_direction(s_prog_card, FLEX_DIRECTION_ROW);
                 recompui_set_align_items(s_prog_card, ALIGN_ITEMS_CENTER);
                 recompui_set_width(s_prog_card, 340.0f, UNIT_DP);
                 recompui_set_padding(s_prog_card, 10.0f, UNIT_DP);
                 recompui_set_gap(s_prog_card, 10.0f, UNIT_DP);
                 recompui_set_background_color(s_prog_card, &COL_CARD_BG);
                 recompui_set_border_width(s_prog_card, 2.0f, UNIT_DP);
                 recompui_set_border_radius(s_prog_card, 8.0f, UNIT_DP);
                 recompui_set_border_color(s_prog_card, &COL_CYAN);

                 s_prog_img = recompui_create_imageview(
                     s_hud_ctx, s_prog_card, ra_textures_placeholder());
                 recompui_set_width(s_prog_img, 44.0f, UNIT_DP);
                 recompui_set_height(s_prog_img, 44.0f, UNIT_DP);
                 recompui_set_flex_shrink(s_prog_img, 0.0f);
                 recompui_set_border_radius(s_prog_img, 5.0f, UNIT_DP);

                 prog_text_col =
                     recompui_create_element(s_hud_ctx, s_prog_card);
                 recompui_set_display(prog_text_col, DISPLAY_FLEX);
                 recompui_set_flex_direction(prog_text_col,
                                             FLEX_DIRECTION_COLUMN);
                 recompui_set_flex_grow(prog_text_col, 1.0f);
                 recompui_set_gap(prog_text_col, 4.0f, UNIT_DP);

                 s_prog_title = recompui_create_label(s_hud_ctx, prog_text_col,
                                                      "", LABELSTYLE_SMALL);
                 recompui_set_font_size(s_prog_title, 15.0f, UNIT_DP);
                 recompui_set_font_weight(s_prog_title, 700);
                 recompui_set_color(s_prog_title, &COL_TEXT_WHITE);

                 s_prog_text = recompui_create_label(s_hud_ctx, prog_text_col,
                                                     "", LABELSTYLE_ANNOTATION);
                 recompui_set_font_size(s_prog_text, 14.0f, UNIT_DP);
                 recompui_set_color(s_prog_text, &COL_CYAN);

                 prog_track = recompui_create_element(s_hud_ctx, prog_text_col);
                 recompui_set_width(prog_track, 100.0f, UNIT_PERCENT);
                 recompui_set_height(prog_track, 6.0f, UNIT_DP);
                 recompui_set_background_color(prog_track, &COL_TRACK_BG);
                 recompui_set_border_radius(prog_track, 3.0f, UNIT_DP);

                 s_prog_bar_fill =
                     recompui_create_element(s_hud_ctx, prog_track);
                 recompui_set_width(s_prog_bar_fill, 0.0f, UNIT_PERCENT);
                 recompui_set_height(s_prog_bar_fill, 100.0f, UNIT_PERCENT);
                 recompui_set_background_color(s_prog_bar_fill, &COL_CYAN);
                 recompui_set_border_radius(s_prog_bar_fill, 3.0f, UNIT_DP);

                 /* Challenge Indicator Strip (bottom-right) */
                 s_chal_row = recompui_create_element(s_hud_ctx, root);
                 recompui_set_position(s_chal_row, POSITION_ABSOLUTE);
                 recompui_set_right(s_chal_row, 28.0f, UNIT_DP);
                 recompui_set_bottom(s_chal_row, 28.0f, UNIT_DP);
                 recompui_set_display(s_chal_row, DISPLAY_NONE);
                 recompui_set_flex_direction(s_chal_row, FLEX_DIRECTION_ROW);
                 recompui_set_gap(s_chal_row, 8.0f, UNIT_DP);
                 recompui_set_padding(s_chal_row, 8.0f, UNIT_DP);
                 recompui_set_background_color(s_chal_row, &COL_RP_BG);
                 recompui_set_border_width(s_chal_row, 1.5f, UNIT_DP);
                 recompui_set_border_color(s_chal_row, &COL_GOLD);
                 recompui_set_border_radius(s_chal_row, 8.0f, UNIT_DP);

                 for (i = 0; i < RA_MAX_CHALLENGE_HUD; i++) {
                   s_chal_imgs[i] = recompui_create_imageview(
                       s_hud_ctx, s_chal_row, ra_textures_placeholder());
                   recompui_set_width(s_chal_imgs[i], 44.0f, UNIT_DP);
                   recompui_set_height(s_chal_imgs[i], 44.0f, UNIT_DP);
                   recompui_set_border_radius(s_chal_imgs[i], 4.0f, UNIT_DP);
                   recompui_set_display(s_chal_imgs[i], DISPLAY_NONE);
                 }

                 /* Rich Presence Strip (left side, configurable top or bottom)
                  */
                 s_rp_card = recompui_create_element(s_hud_ctx, root);
                 recompui_set_position(s_rp_card, POSITION_ABSOLUTE);
                 recompui_set_left(s_rp_card, 28.0f, UNIT_DP);
                 recompui_set_top(s_rp_card, 24.0f, UNIT_DP);
                 recompui_set_display(s_rp_card, DISPLAY_NONE);
                 recompui_set_padding(s_rp_card, 10.0f, UNIT_DP);
                 recompui_set_max_width(s_rp_card, 460.0f, UNIT_DP);
                 recompui_set_background_color(s_rp_card, &COL_RP_BG);
                 recompui_set_border_width(s_rp_card, 1.5f, UNIT_DP);
                 recompui_set_border_color(s_rp_card, &COL_RP_BORDER);
                 recompui_set_border_radius(s_rp_card, 8.0f, UNIT_DP);

                 s_rp_label = recompui_create_label(s_hud_ctx, s_rp_card, "",
                                                    LABELSTYLE_SMALL);
                 recompui_set_font_size(s_rp_label, 15.0f, UNIT_DP);
                 recompui_set_color(s_rp_label, &COL_TEXT_WHITE);

                 recompui_close_context(s_hud_ctx);
               }

               void ra_hud_set_config(const RaHudConfig *cfg) {
                 s32 pos_changed;
                 if (!cfg || s_hud_ctx == RECOMPUI_NULL_CONTEXT) {
                   return;
                 }
                 pos_changed =
                     (cfg->toast_position != s_cfg.toast_position) ||
                     (cfg->show_rich_presence != s_cfg.show_rich_presence);
                 ra_memcpy_bytes(&s_cfg, cfg, sizeof(RaHudConfig));

                 if (pos_changed) {
                   recompui_open_context(s_hud_ctx);
                   apply_corner_alignment();
                   if (s_cfg.show_rich_presence == 2) {
                     recompui_set_top(s_rp_card, 990.0f, UNIT_DP);
                   } else {
                     recompui_set_top(s_rp_card, 24.0f, UNIT_DP);
                   }
                   recompui_close_context(s_hud_ctx);
                 }
               }

               void ra_hud_handle_event(const RaUiEvent *evt) {
                 RaToastItem t;
                 if (!evt) {
                   return;
                 }

                 switch (evt->type) {
                 case RA_EVT_ACHIEVEMENT_UNLOCKED:
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   t.points = evt->points;
                   t.ach_type = evt->ach_type;
                   t.rarity_x100 = evt->rarity_x100;
                   ra_strcpy_cap(
                       t.tag, sizeof(t.tag),
                       s_offline_active
                           ? "ACHIEVEMENT UNLOCKED  •  OFFLINE (QUEUED)"
                           : "ACHIEVEMENT UNLOCKED  •  CASUAL");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   ra_strcpy_cap(t.badge_key, sizeof(t.badge_key),
                                 evt->badge_key);
                   ra_append_u32(t.footer, sizeof(t.footer), evt->points);
                   ra_strcat_cap(t.footer, sizeof(t.footer), " pts");
                   if (evt->rarity_x100 > 0) {
                     ra_strcat_cap(t.footer, sizeof(t.footer), "  •  ");
                     ra_append_x100(t.footer, sizeof(t.footer),
                                    evt->rarity_x100);
                     ra_strcat_cap(t.footer, sizeof(t.footer), "% rarity");
                   }
                   if (evt->total_count > 0) {
                     ra_strcat_cap(t.footer, sizeof(t.footer), "  •  ");
                     ra_append_u32(t.footer, sizeof(t.footer),
                                   evt->unlocked_count);
                     ra_strcat_cap(t.footer, sizeof(t.footer), "/");
                     ra_append_u32(t.footer, sizeof(t.footer),
                                   evt->total_count);
                   }
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_GAME_LOADED:
                   if (!s_cfg.show_game_load_banner) {
                     break;
                   }
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag),
                                 "RETROACHIEVEMENTS  •  CASUAL MODE");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   ra_strcpy_cap(t.footer, sizeof(t.footer),
                                 "Set #10210  •  Softcore unlocks active");
                   ra_strcpy_cap(t.badge_key, sizeof(t.badge_key),
                                 evt->badge_key);
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_OFFLINE_LOADED:
                   s_offline_active = 1;
                   if (!s_cfg.show_game_load_banner) {
                     break;
                   }
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag),
                                 "RETROACHIEVEMENTS  •  OFFLINE MODE");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   ra_strcpy_cap(
                       t.footer, sizeof(t.footer),
                       "Set #10210  •  Softcore unlocks queued locally");
                   ra_strcpy_cap(t.badge_key, sizeof(t.badge_key),
                                 evt->badge_key);
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_SYNC_COMPLETE:
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag),
                                 "RETROACHIEVEMENTS  •  SYNC COMPLETE");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_LEDGER_CORRUPTED:
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag),
                                 "RETROACHIEVEMENTS  •  OFFLINE ERROR");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_GAME_COMPLETED:
                 case RA_EVT_SUBSET_COMPLETED:
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag),
                                 "BANJO-KAZOOIE  •  100% CASUAL");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   ra_strcpy_cap(t.badge_key, sizeof(t.badge_key),
                                 evt->badge_key);
                   enqueue_toast(&t);
                   break;

                 case RA_EVT_DISCONNECTED:
                 case RA_EVT_RECONNECTED:
                 case RA_EVT_SERVER_ERROR:
                 case RA_EVT_LOGIN_FAIL:
                   ra_memzero(&t, sizeof(t));
                   t.event_type = evt->type;
                   ra_strcpy_cap(t.tag, sizeof(t.tag), "RETROACHIEVEMENTS");
                   ra_strcpy_cap(t.title, sizeof(t.title), evt->title);
                   ra_strcpy_cap(t.desc, sizeof(t.desc), evt->description);
                   enqueue_toast(&t);
                   break;

                 default:
                   break;
                 }
               }

               void ra_hud_show_startup_hint(const char *hotkey_label) {
                 RaToastItem t;
                 ra_memzero(&t, sizeof(t));
                 t.event_type = RA_EVT_GAME_LOADED;
                 ra_strcpy_cap(t.tag, sizeof(t.tag),
                               "RETROACHIEVEMENTS  •  CASUAL MODE");
                 ra_strcpy_cap(t.title, sizeof(t.title),
                               "Sign In to Track Achievements");
                 ra_strcpy_cap(t.desc, sizeof(t.desc), "Press ");
                 ra_strcat_cap(t.desc, sizeof(t.desc),
                               hotkey_label ? hotkey_label : "D-Up");
                 ra_strcat_cap(t.desc, sizeof(t.desc),
                               " to open the RetroAchievements menu.");
                 ra_strcpy_cap(t.footer, sizeof(t.footer),
                               "Banjo-Kazooie Set #10210  •  Casual Mode only");
                 enqueue_toast(&t);
               }

               void ra_hud_trigger_demo(void) {
                 RaToastItem t;
                 ra_memzero(&t, sizeof(t));
                 t.event_type = RA_EVT_ACHIEVEMENT_UNLOCKED;
                 t.points = 10;
                 t.rarity_x100 = 4250;
                 ra_strcpy_cap(t.tag, sizeof(t.tag),
                               "TEST NOTIFICATION  •  CASUAL MODE");
                 ra_strcpy_cap(t.title, sizeof(t.title),
                               "Jiggy Hunter (Test Unlock)");
                 ra_strcpy_cap(t.desc, sizeof(t.desc),
                               "Toast, progress bar, challenge icon, and audio "
                               "are working!");
                 ra_strcpy_cap(t.footer, sizeof(t.footer),
                               "10 pts  •  42.50% rarity  •  Preview");
                 enqueue_toast(&t);
                 s_demo_timer = 4.5f;
               }

               void ra_hud_sync_status(const RaStatusSnapshot *status) {
                 RaChallengeEntry ch;
                 RaProgressInfo pr;
                 s32 i;
                 s32 new_chal_count = 0;
                 s32 ctx_open = 0;

                 if (!status || s_hud_ctx == RECOMPUI_NULL_CONTEXT) {
                   return;
                 }

                 s_offline_active = status->offline_active;

                 /* Sync Challenges (or temporary demo preview) */
                 if (s_cfg.show_challenges && status->game_loaded &&
                     status->active_challenge_count > 0) {
                   ensure_hud_open(&ctx_open);
                   new_chal_count = status->active_challenge_count;
                   if (new_chal_count > RA_MAX_CHALLENGE_HUD) {
                     new_chal_count = RA_MAX_CHALLENGE_HUD;
                   }
                   for (i = 0; i < new_chal_count; i++) {
                     ra_memzero(&ch, sizeof(ch));
                     if (ra_ext_get_challenge(i, &ch)) {
                       if (ra_strcmp(s_chal_keys[i], ch.badge_key) != 0 ||
                           !s_chal_img_ready[i]) {
                         s32 ready = 0;
                         RecompuiTextureHandle tex =
                             ra_textures_get(ch.badge_key, &ready);
                         ra_strcpy_cap(s_chal_keys[i], RA_MAX_BADGE_KEY_LEN,
                                       ch.badge_key);
                         s_chal_img_ready[i] = ready;
                         recompui_set_imageview_texture(s_chal_imgs[i], tex);
                       }
                       recompui_set_display(s_chal_imgs[i], DISPLAY_BLOCK);
                     } else {
                       recompui_set_display(s_chal_imgs[i], DISPLAY_NONE);
                     }
                   }
                   for (i = new_chal_count; i < RA_MAX_CHALLENGE_HUD; i++) {
                     recompui_set_display(s_chal_imgs[i], DISPLAY_NONE);
                     s_chal_keys[i][0] = '\0';
                     s_chal_img_ready[i] = 0;
                   }
                   s_chal_count = new_chal_count;
                   recompui_set_display(s_chal_row, DISPLAY_FLEX);
                 } else if (s_demo_timer > 0.0f) {
                   ensure_hud_open(&ctx_open);
                   s_chal_keys[0][0] = '\0';
                   s_chal_img_ready[0] = 0;
                   recompui_set_imageview_texture(s_chal_imgs[0],
                                                  ra_textures_placeholder());
                   recompui_set_display(s_chal_imgs[0], DISPLAY_BLOCK);
                   for (i = 1; i < RA_MAX_CHALLENGE_HUD; i++) {
                     recompui_set_display(s_chal_imgs[i], DISPLAY_NONE);
                   }
                   s_chal_count = 1;
                   recompui_set_display(s_chal_row, DISPLAY_FLEX);
                 } else if (s_chal_count > 0) {
                   ensure_hud_open(&ctx_open);
                   s_chal_count = 0;
                   recompui_set_display(s_chal_row, DISPLAY_NONE);
                 }

                 /* Sync Measured Progress Indicator (or temporary demo preview)
                  */
                 if (s_cfg.show_progress && status->game_loaded &&
                     status->progress_active) {
                   ra_memzero(&pr, sizeof(pr));
                   if (ra_ext_get_progress(&pr) && pr.active) {
                     s32 pct = pr.percent_x100 / 100;
                     if (pct < 0)
                       pct = 0;
                     if (pct > 100)
                       pct = 100;

                     ensure_hud_open(&ctx_open);
                     if (ra_strcmp(s_prog_last_title, pr.title) != 0) {
                       ra_strcpy_cap(s_prog_last_title,
                                     sizeof(s_prog_last_title), pr.title);
                       recompui_set_text(s_prog_title, pr.title);
                     }
                     if (ra_strcmp(s_prog_last_text, pr.progress_text) != 0) {
                       ra_strcpy_cap(s_prog_last_text, sizeof(s_prog_last_text),
                                     pr.progress_text);
                       recompui_set_text(s_prog_text, pr.progress_text);
                     }
                     if (pct != s_prog_last_pct) {
                       s_prog_last_pct = pct;
                       recompui_set_width(s_prog_bar_fill, (f32)pct,
                                          UNIT_PERCENT);
                     }
                     if (ra_strcmp(s_prog_badge_key, pr.badge_key) != 0 ||
                         !s_prog_badge_ready) {
                       s32 ready = 0;
                       RecompuiTextureHandle tex =
                           ra_textures_get(pr.badge_key, &ready);
                       ra_strcpy_cap(s_prog_badge_key, sizeof(s_prog_badge_key),
                                     pr.badge_key);
                       s_prog_badge_ready = ready;
                       recompui_set_imageview_texture(s_prog_img, tex);
                     }
                     if (!s_prog_active) {
                       s_prog_active = 1;
                       recompui_set_display(s_prog_card, DISPLAY_FLEX);
                     }
                   }
                 } else if (s_demo_timer > 0.0f) {
                   ensure_hud_open(&ctx_open);
                   if (ra_strcmp(s_prog_last_title,
                                 "Test Progress: Music Notes") != 0) {
                     ra_strcpy_cap(s_prog_last_title, sizeof(s_prog_last_title),
                                   "Test Progress: Music Notes");
                     recompui_set_text(s_prog_title, s_prog_last_title);
                   }
                   if (ra_strcmp(s_prog_last_text, "42 / 100") != 0) {
                     ra_strcpy_cap(s_prog_last_text, sizeof(s_prog_last_text),
                                   "42 / 100");
                     recompui_set_text(s_prog_text, s_prog_last_text);
                   }
                   if (s_prog_last_pct != 42) {
                     s_prog_last_pct = 42;
                     recompui_set_width(s_prog_bar_fill, 42.0f, UNIT_PERCENT);
                   }
                   recompui_set_imageview_texture(s_prog_img,
                                                  ra_textures_placeholder());
                   if (!s_prog_active) {
                     s_prog_active = 1;
                     recompui_set_display(s_prog_card, DISPLAY_FLEX);
                   }
                 } else if (s_prog_active) {
                   ensure_hud_open(&ctx_open);
                   s_prog_active = 0;
                   recompui_set_display(s_prog_card, DISPLAY_NONE);
                 }

                 /* Sync Rich Presence HUD */
                 if (s_cfg.show_rich_presence != 0 && status->game_loaded &&
                     status->rich_presence[0] != '\0') {
                   if (ra_strcmp(s_last_rp, status->rich_presence) != 0) {
                     ensure_hud_open(&ctx_open);
                     ra_strcpy_cap(s_last_rp, sizeof(s_last_rp),
                                   status->rich_presence);
                     recompui_set_text(s_rp_label, s_last_rp);
                   }
                   if (!s_rp_visible) {
                     ensure_hud_open(&ctx_open);
                     s_rp_visible = 1;
                     recompui_set_display(s_rp_card, DISPLAY_BLOCK);
                   }
                 } else if (s_rp_visible) {
                   ensure_hud_open(&ctx_open);
                   s_rp_visible = 0;
                   recompui_set_display(s_rp_card, DISPLAY_NONE);
                 }

                 if (ctx_open) {
                   recompui_close_context(s_hud_ctx);
                 }
               }

               void ra_hud_tick(f32 dt_sec, s32 overlay_open) {
                 s32 any_visible;
                 f32 total_dur;
                 f32 fade_dur = 0.25f;
                 f32 opacity = 1.0f;

                 if (s_hud_ctx == RECOMPUI_NULL_CONTEXT) {
                   return;
                 }

                 total_dur = s_cfg.toast_duration_sec;
                 if (total_dur < 1.5f) {
                   total_dur = 1.5f;
                 }

                 if (s_demo_timer > 0.0f && !overlay_open) {
                   s_demo_timer -= dt_sec;
                   if (s_demo_timer < 0.0f) {
                     s_demo_timer = 0.0f;
                   }
                 }

                 if ((!s_toast_active && s_q_count > 0) || s_toast_active) {
                   recompui_open_context(s_hud_ctx);

                   if (!s_toast_active && s_q_count > 0) {
                     show_next_toast_locked();
                   }

                   if (s_toast_active) {
                     s_toast_timer += dt_sec;
                     if (!s_toast_badge_ready &&
                         s_active_toast.badge_key[0] != '\0') {
                       s32 ready = 0;
                       RecompuiTextureHandle tex =
                           ra_textures_get(s_active_toast.badge_key, &ready);
                       if (ready) {
                         s_toast_badge_ready = 1;
                         recompui_set_imageview_texture(s_toast_img, tex);
                       }
                     }

                     if (s_toast_timer >= total_dur) {
                       show_next_toast_locked();
                     } else {
                       if (s_toast_timer < fade_dur) {
                         opacity = s_toast_timer / fade_dur;
                       } else if (s_toast_timer > (total_dur - fade_dur)) {
                         opacity = (total_dur - s_toast_timer) / fade_dur;
                       }
                       if (opacity < 0.0f)
                         opacity = 0.0f;
                       if (opacity > 1.0f)
                         opacity = 1.0f;
                       if (opacity != s_last_toast_opacity) {
                         s_last_toast_opacity = opacity;
                         recompui_set_opacity(s_toast_card, opacity);
                       }
                     }
                   }

                   recompui_close_context(s_hud_ctx);
                 }

                 any_visible =
                     (!overlay_open) &&
                     (s_toast_active || (s_demo_timer > 0.0f) ||
                      (s_cfg.show_challenges && s_chal_count > 0) ||
                      (s_cfg.show_progress && s_prog_active) ||
                      (s_cfg.show_rich_presence != 0 && s_last_rp[0] != '\0'));

                 if (any_visible && !s_hud_shown) {
                   s_hud_shown = 1;
                   recompui_show_context(s_hud_ctx);
                 } else if (!any_visible && s_hud_shown) {
                   s_hud_shown = 0;
                   recompui_hide_context(s_hud_ctx);
                 }
               }
