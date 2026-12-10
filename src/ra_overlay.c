#include "ra_overlay.h"
#include "ra_bridge.h"
#include "ra_str.h"
#include "ra_textures.h"
#include "recompui.h"
#include "recomputils.h"

#define RA_CARDS_PER_PAGE 6

enum RaOverlayTab { RA_TAB_ACHIEVEMENTS = 0, RA_TAB_ACCOUNT = 1 };

enum RaPendingAction {
  RA_ACT_NONE = 0,
  RA_ACT_CLOSE = 1,
  RA_ACT_TAB_ACH = 2,
  RA_ACT_TAB_ACC = 3,
  RA_ACT_SIGN_IN = 4,
  RA_ACT_FILTER_CHANGED = 5,
  RA_ACT_PREV_PAGE = 6,
  RA_ACT_NEXT_PAGE = 7,
  RA_ACT_RELOAD_GAME = 8,
  RA_ACT_SIGN_OUT = 9,
  RA_ACT_TEST_NOTIFS = 10,
  RA_ACT_START_OFFLINE = 11,
  RA_ACT_SYNC_NOW = 12,
  RA_ACT_CLEAR_LEDGER = 13
};

typedef struct {
  RecompuiResource card;
  RecompuiResource badge;
  RecompuiResource title;
  RecompuiResource meta;
  RecompuiResource desc;
  RecompuiResource progress;
  char badge_key[RA_MAX_BADGE_KEY_LEN];
  s32 badge_ready;
  u32 shown_id;
  s32 shown_unlocked;
  s32 shown_visible;
  s32 shown_progress_vis;
  char shown_progress[64];
} RaCardRow;

static RecompuiContext s_ctx = RECOMPUI_NULL_CONTEXT;
static s32 s_is_open = 0;
static s32 s_dirty = 1;
static s32 s_dirty_cards = 0;
static u32 s_filter_poll_div = 0;
static s32 s_last_empty_vis = -1;
static s32 s_active_tab = RA_TAB_ACHIEVEMENTS;
static s32 s_filter = RA_FILTER_ALL;
static s32 s_page = 0;
static volatile s32 s_pending_action = RA_ACT_NONE;
static s32 s_test_notifs_requested = 0;

/* Header resources */
static RecompuiResource s_game_icon = RECOMPUI_NULL_RESOURCE;
static char s_game_icon_key[RA_MAX_BADGE_KEY_LEN];
static s32 s_game_icon_ready = 0;
static RecompuiResource s_hdr_user = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_hdr_rp = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_tab_row = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_tab_ach = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_tab_acc = RECOMPUI_NULL_RESOURCE;

/* Login panel */
static RecompuiResource s_login_panel = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_input_user = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_input_pass = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_login_status = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_play_offline = RECOMPUI_NULL_RESOURCE;
static volatile s32 s_user_focused = 0;
static volatile s32 s_pass_focused = 0;
static s32 s_enter_armed = 0;

/* Achievements panel */
static RecompuiResource s_ach_panel = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_summary_label = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_summary_badge = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_summary_fill = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_filter_radio = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_empty_label = RECOMPUI_NULL_RESOURCE;
static RaCardRow s_rows[RA_CARDS_PER_PAGE];
static RecompuiResource s_page_label = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_prev = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_next = RECOMPUI_NULL_RESOURCE;

/* Account panel */
static RecompuiResource s_acc_panel = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_user = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_conn = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_offline = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_game = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_ua = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_acc_err = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_sync_now = RECOMPUI_NULL_RESOURCE;
static RecompuiResource s_btn_clear_ledger = RECOMPUI_NULL_RESOURCE;

static s32 s_last_logged_in = -1;
static s32 s_last_game_loaded = -1;
static u32 s_last_unlocked = 0xFFFFFFFFU;
static s32 s_last_offline_active = -1;
static s32 s_last_syncing = -1;
static u32 s_last_pending_sync = 0xFFFFFFFFU;
static s32 s_last_ledger_corrupted = -1;
static s32 s_last_has_offline_cache = -1;
static char s_last_rp_hdr[RA_MAX_RP_LEN];

static const RecompuiColor COL_BACKDROP = {8, 10, 18, 205};
static const RecompuiColor COL_PANEL_BG = {18, 22, 34, 248};
static const RecompuiColor COL_SUB_BG = {26, 32, 48, 245};
static const RecompuiColor COL_CARD_LOCK = {24, 28, 42, 235};
static const RecompuiColor COL_CARD_UNLK = {26, 36, 44, 245};
static const RecompuiColor COL_GOLD = {244, 196, 48, 255};
static const RecompuiColor COL_CYAN = {64, 212, 255, 255};
static const RecompuiColor COL_CYAN_BG = {18, 62, 84, 255};
static const RecompuiColor COL_EMERALD = {72, 224, 144, 255};
static const RecompuiColor COL_AMBER = {255, 168, 64, 255};
static const RecompuiColor COL_BORDER_DIM = {62, 74, 104, 255};
static const RecompuiColor COL_TEXT_WHITE = {245, 247, 252, 255};
static const RecompuiColor COL_TEXT_MUTED = {176, 188, 212, 255};
static const RecompuiColor COL_TRACK_BG = {40, 48, 70, 255};

/* UI Callbacks ONLY record pending actions (context is already open during
 * callbacks). */
static void on_btn_action(RecompuiResource resource,
                          const RecompuiEventData *event, void *userdata) {
  (void)resource;
  if (event->type == UI_EVENT_CLICK) {
    s_pending_action = (s32)(unsigned long)userdata;
  }
}

static void on_filter_event(RecompuiResource resource,
                            const RecompuiEventData *event, void *userdata) {
  (void)userdata;
  if (event->type == UI_EVENT_CLICK || event->type == UI_EVENT_FOCUS) {
    s32 new_val = (s32)recompui_get_input_value_u32(resource);
    if (new_val != s_filter) {
      s_filter = new_val;
      s_pending_action = RA_ACT_FILTER_CHANGED;
    }
  }
}

static void on_login_input_focus(RecompuiResource resource,
                                 const RecompuiEventData *event,
                                 void *userdata) {
  (void)resource;
  if (event->type == UI_EVENT_FOCUS) {
    s32 is_pass = (s32)(unsigned long)userdata;
    s32 active = event->data.focus.active ? 1 : 0;
    if (is_pass) {
      s_pass_focused = active;
    } else {
      s_user_focused = active;
    }
  }
}

static RecompuiResource make_row_box(RecompuiResource parent, f32 gap,
                                     RecompuiAlignItems align) {
  RecompuiResource r = recompui_create_element(s_ctx, parent);
  recompui_set_display(r, DISPLAY_FLEX);
  recompui_set_flex_direction(r, FLEX_DIRECTION_ROW);
  recompui_set_align_items(r, align);
  recompui_set_gap(r, gap, UNIT_DP);
  return r;
}

static RecompuiResource make_col_box(RecompuiResource parent, f32 gap) {
  RecompuiResource r = recompui_create_element(s_ctx, parent);
  recompui_set_display(r, DISPLAY_FLEX);
  recompui_set_flex_direction(r, FLEX_DIRECTION_COLUMN);
  recompui_set_gap(r, gap, UNIT_DP);
  return r;
}

void ra_overlay_init(void) {
  RecompuiResource root;
  RecompuiResource backdrop;
  RecompuiResource modal;
  RecompuiResource hdr_row;
  RecompuiResource hdr_left;
  RecompuiResource hdr_text;
  RecompuiResource hdr_title_row;
  RecompuiResource hdr_title;
  RecompuiResource casual_pill;
  RecompuiResource casual_lbl;
  RecompuiResource btn_close;
  RecompuiResource login_box;
  RecompuiResource lbl_u;
  RecompuiResource lbl_p;
  RecompuiResource login_btns;
  RecompuiResource btn_signin;
  RecompuiResource btn_login_test;
  RecompuiResource login_note;
  RecompuiResource sum_top;
  RecompuiResource sum_track;
  RecompuiResource cards_col;
  RecompuiResource pager_row;
  RecompuiResource acc_box;
  RecompuiResource acc_policy;
  RecompuiResource acc_btns;
  RecompuiResource acc_offline_btns;
  RecompuiResource btn_reload;
  RecompuiResource btn_acc_test;
  RecompuiResource btn_signout;
  const char *filter_opts[6];
  char saved_user[RA_MAX_USERNAME_LEN];
  s32 i;

  filter_opts[0] = "All";
  filter_opts[1] = "Locked";
  filter_opts[2] = "Unlocked";
  filter_opts[3] = "Active";
  filter_opts[4] = "Missable";
  filter_opts[5] = "Progression";

  ra_memzero(s_game_icon_key, sizeof(s_game_icon_key));
  ra_memzero(s_last_rp_hdr, sizeof(s_last_rp_hdr));
  ra_memzero(s_rows, sizeof(s_rows));
  for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
    s_rows[i].shown_unlocked = -1;
    s_rows[i].shown_visible = -1;
    s_rows[i].shown_progress_vis = -1;
  }
  ra_memzero(saved_user, sizeof(saved_user));

  s_ctx = recompui_create_context();
  recompui_set_context_captures_input(s_ctx, 1);
  recompui_set_context_captures_mouse(s_ctx, 1);

  recompui_open_context(s_ctx);
  root = recompui_context_root(s_ctx);

  /* Fullscreen backdrop centering the modal */
  backdrop = recompui_create_element(s_ctx, root);
  recompui_set_position(backdrop, POSITION_ABSOLUTE);
  recompui_set_left(backdrop, 0.0f, UNIT_DP);
  recompui_set_top(backdrop, 0.0f, UNIT_DP);
  recompui_set_width(backdrop, 100.0f, UNIT_PERCENT);
  recompui_set_height(backdrop, 100.0f, UNIT_PERCENT);
  recompui_set_display(backdrop, DISPLAY_FLEX);
  recompui_set_justify_content(backdrop, JUSTIFY_CONTENT_CENTER);
  recompui_set_align_items(backdrop, ALIGN_ITEMS_CENTER);
  recompui_set_background_color(backdrop, &COL_BACKDROP);

  /* Modal container */
  modal = make_col_box(backdrop, 12.0f);
  recompui_set_width(modal, 1140.0f, UNIT_DP);
  recompui_set_max_height(modal, 960.0f, UNIT_DP);
  recompui_set_padding(modal, 22.0f, UNIT_DP);
  recompui_set_background_color(modal, &COL_PANEL_BG);
  recompui_set_border_width(modal, 2.0f, UNIT_DP);
  recompui_set_border_color(modal, &COL_GOLD);
  recompui_set_border_radius(modal, 14.0f, UNIT_DP);

  /* Top Header */
  hdr_row = make_row_box(modal, 16.0f, ALIGN_ITEMS_CENTER);
  recompui_set_justify_content(hdr_row, JUSTIFY_CONTENT_SPACE_BETWEEN);

  hdr_left = make_row_box(hdr_row, 14.0f, ALIGN_ITEMS_CENTER);
  s_game_icon =
      recompui_create_imageview(s_ctx, hdr_left, ra_textures_placeholder());
  recompui_set_width(s_game_icon, 64.0f, UNIT_DP);
  recompui_set_height(s_game_icon, 64.0f, UNIT_DP);
  recompui_set_border_radius(s_game_icon, 8.0f, UNIT_DP);
  recompui_set_flex_shrink(s_game_icon, 0.0f);

  hdr_text = make_col_box(hdr_left, 3.0f);
  hdr_title_row = make_row_box(hdr_text, 10.0f, ALIGN_ITEMS_CENTER);

  hdr_title = recompui_create_label(s_ctx, hdr_title_row,
                                    "Banjo-Kazooie  —  RetroAchievements",
                                    LABELSTYLE_LARGE);
  recompui_set_font_size(hdr_title, 24.0f, UNIT_DP);
  recompui_set_font_weight(hdr_title, 700);
  recompui_set_color(hdr_title, &COL_GOLD);

  casual_pill = recompui_create_element(s_ctx, hdr_title_row);
  recompui_set_padding_left(casual_pill, 10.0f, UNIT_DP);
  recompui_set_padding_right(casual_pill, 10.0f, UNIT_DP);
  recompui_set_padding_top(casual_pill, 3.0f, UNIT_DP);
  recompui_set_padding_bottom(casual_pill, 3.0f, UNIT_DP);
  recompui_set_background_color(casual_pill, &COL_CYAN_BG);
  recompui_set_border_width(casual_pill, 1.5f, UNIT_DP);
  recompui_set_border_color(casual_pill, &COL_CYAN);
  recompui_set_border_radius(casual_pill, 12.0f, UNIT_DP);

  casual_lbl = recompui_create_label(s_ctx, casual_pill, "CASUAL MODE",
                                     LABELSTYLE_ANNOTATION);
  recompui_set_font_size(casual_lbl, 12.0f, UNIT_DP);
  recompui_set_font_weight(casual_lbl, 700);
  recompui_set_color(casual_lbl, &COL_CYAN);

  s_hdr_user =
      recompui_create_label(s_ctx, hdr_text, "Not signed in", LABELSTYLE_SMALL);
  recompui_set_font_size(s_hdr_user, 15.0f, UNIT_DP);
  recompui_set_color(s_hdr_user, &COL_TEXT_WHITE);

  s_hdr_rp = recompui_create_label(s_ctx, hdr_text, "", LABELSTYLE_ANNOTATION);
  recompui_set_font_size(s_hdr_rp, 14.0f, UNIT_DP);
  recompui_set_color(s_hdr_rp, &COL_CYAN);

  btn_close =
      recompui_create_button(s_ctx, hdr_row, "Close", BUTTONSTYLE_SECONDARY);
  recompui_register_callback(btn_close, on_btn_action,
                             (void *)(unsigned long)RA_ACT_CLOSE);

  /* Tab Bar (visible when signed in) */
  s_tab_row = make_row_box(modal, 10.0f, ALIGN_ITEMS_CENTER);
  s_btn_tab_ach = recompui_create_button(s_ctx, s_tab_row, "Achievements",
                                         BUTTONSTYLE_PRIMARY);
  recompui_register_callback(s_btn_tab_ach, on_btn_action,
                             (void *)(unsigned long)RA_ACT_TAB_ACH);
  s_btn_tab_acc = recompui_create_button(s_ctx, s_tab_row, "Account & Session",
                                         BUTTONSTYLE_SECONDARY);
  recompui_register_callback(s_btn_tab_acc, on_btn_action,
                             (void *)(unsigned long)RA_ACT_TAB_ACC);

  /* Login Panel */
  s_login_panel = make_col_box(modal, 12.0f);
  login_box = make_col_box(s_login_panel, 10.0f);
  recompui_set_padding(login_box, 20.0f, UNIT_DP);
  recompui_set_background_color(login_box, &COL_SUB_BG);
  recompui_set_border_width(login_box, 1.5f, UNIT_DP);
  recompui_set_border_color(login_box, &COL_BORDER_DIM);
  recompui_set_border_radius(login_box, 10.0f, UNIT_DP);

  lbl_u = recompui_create_label(s_ctx, login_box, "RetroAchievements Username",
                                LABELSTYLE_SMALL);
  recompui_set_color(lbl_u, &COL_TEXT_WHITE);
  s_input_user = recompui_create_textinput(s_ctx, login_box);
  recompui_set_width(s_input_user, 420.0f, UNIT_DP);
  recompui_register_callback(s_input_user, on_login_input_focus, (void *)0UL);
  if (ra_ext_get_saved_username(saved_user, sizeof(saved_user))) {
    recompui_set_input_text(s_input_user, saved_user);
  }

  lbl_p = recompui_create_label(s_ctx, login_box, "Password", LABELSTYLE_SMALL);
  recompui_set_color(lbl_p, &COL_TEXT_WHITE);
  s_input_pass = recompui_create_passwordinput(s_ctx, login_box);
  recompui_set_width(s_input_pass, 420.0f, UNIT_DP);
  recompui_register_callback(s_input_pass, on_login_input_focus, (void *)1UL);

  login_btns = make_row_box(login_box, 12.0f, ALIGN_ITEMS_CENTER);
  btn_signin = recompui_create_button(
      s_ctx, login_btns, "Sign In to RetroAchievements", BUTTONSTYLE_PRIMARY);
  recompui_register_callback(btn_signin, on_btn_action,
                             (void *)(unsigned long)RA_ACT_SIGN_IN);

  btn_login_test = recompui_create_button(
      s_ctx, login_btns, "Test Notifications", BUTTONSTYLE_SECONDARY);
  recompui_register_callback(btn_login_test, on_btn_action,
                             (void *)(unsigned long)RA_ACT_TEST_NOTIFS);

  s_btn_play_offline = recompui_create_button(
      s_ctx, login_btns, "Play Offline (Cached)", BUTTONSTYLE_SECONDARY);
  recompui_register_callback(s_btn_play_offline, on_btn_action,
                             (void *)(unsigned long)RA_ACT_START_OFFLINE);
  recompui_set_display(s_btn_play_offline, DISPLAY_NONE);

  s_login_status =
      recompui_create_label(s_ctx, login_box, "", LABELSTYLE_SMALL);
  recompui_set_color(s_login_status, &COL_AMBER);

  login_note = recompui_create_label(
      s_ctx, login_box,
      "Casual Mode Only: Hardcore unlocks are strictly disabled per "
      "RetroAchievements recompilation policy. "
      "Your password is sent only once to obtain a session token and is never "
      "stored on disk.",
      LABELSTYLE_ANNOTATION);
  recompui_set_color(login_note, &COL_TEXT_MUTED);

  /* Achievements Browser Panel */
  s_ach_panel = make_col_box(modal, 10.0f);
  recompui_set_display(s_ach_panel, DISPLAY_NONE);

  sum_top = make_row_box(s_ach_panel, 12.0f, ALIGN_ITEMS_CENTER);
  recompui_set_justify_content(sum_top, JUSTIFY_CONTENT_SPACE_BETWEEN);
  s_summary_label = recompui_create_label(
      s_ctx, sum_top, "Loading achievement set...", LABELSTYLE_NORMAL);
  recompui_set_font_size(s_summary_label, 16.0f, UNIT_DP);
  recompui_set_font_weight(s_summary_label, 700);
  recompui_set_color(s_summary_label, &COL_TEXT_WHITE);

  s_summary_badge = recompui_create_label(s_ctx, sum_top, "", LABELSTYLE_SMALL);
  recompui_set_font_size(s_summary_badge, 14.0f, UNIT_DP);
  recompui_set_font_weight(s_summary_badge, 700);
  recompui_set_color(s_summary_badge, &COL_EMERALD);

  sum_track = recompui_create_element(s_ctx, s_ach_panel);
  recompui_set_width(sum_track, 100.0f, UNIT_PERCENT);
  recompui_set_height(sum_track, 10.0f, UNIT_DP);
  recompui_set_background_color(sum_track, &COL_TRACK_BG);
  recompui_set_border_radius(sum_track, 5.0f, UNIT_DP);

  s_summary_fill = recompui_create_element(s_ctx, sum_track);
  recompui_set_width(s_summary_fill, 0.0f, UNIT_PERCENT);
  recompui_set_height(s_summary_fill, 100.0f, UNIT_PERCENT);
  recompui_set_background_color(s_summary_fill, &COL_GOLD);
  recompui_set_border_radius(s_summary_fill, 5.0f, UNIT_DP);

  s_filter_radio =
      recompui_create_labelradio(s_ctx, s_ach_panel, filter_opts, 6);
  recompui_set_input_value_u32(s_filter_radio, 0);
  recompui_register_callback(s_filter_radio, on_filter_event, NULL);

  cards_col = make_col_box(s_ach_panel, 8.0f);
  s_empty_label = recompui_create_label(s_ctx, cards_col,
                                        "No achievements match this filter.",
                                        LABELSTYLE_NORMAL);
  recompui_set_color(s_empty_label, &COL_TEXT_MUTED);
  recompui_set_display(s_empty_label, DISPLAY_NONE);

  for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
    RecompuiResource text_col;
    RecompuiResource top_line;
    s_rows[i].card = make_row_box(cards_col, 12.0f, ALIGN_ITEMS_CENTER);
    recompui_set_display(s_rows[i].card, DISPLAY_NONE);
    recompui_set_padding(s_rows[i].card, 10.0f, UNIT_DP);
    recompui_set_background_color(s_rows[i].card, &COL_CARD_LOCK);
    recompui_set_border_width(s_rows[i].card, 1.5f, UNIT_DP);
    recompui_set_border_color(s_rows[i].card, &COL_BORDER_DIM);
    recompui_set_border_radius(s_rows[i].card, 8.0f, UNIT_DP);

    s_rows[i].badge = recompui_create_imageview(s_ctx, s_rows[i].card,
                                                ra_textures_placeholder());
    recompui_set_width(s_rows[i].badge, 56.0f, UNIT_DP);
    recompui_set_height(s_rows[i].badge, 56.0f, UNIT_DP);
    recompui_set_flex_shrink(s_rows[i].badge, 0.0f);
    recompui_set_border_radius(s_rows[i].badge, 6.0f, UNIT_DP);

    text_col = make_col_box(s_rows[i].card, 2.0f);
    recompui_set_flex_grow(text_col, 1.0f);

    top_line = make_row_box(text_col, 10.0f, ALIGN_ITEMS_CENTER);
    recompui_set_justify_content(top_line, JUSTIFY_CONTENT_SPACE_BETWEEN);

    s_rows[i].title =
        recompui_create_label(s_ctx, top_line, "", LABELSTYLE_NORMAL);
    recompui_set_font_size(s_rows[i].title, 17.0f, UNIT_DP);
    recompui_set_font_weight(s_rows[i].title, 700);
    recompui_set_color(s_rows[i].title, &COL_TEXT_WHITE);

    s_rows[i].meta =
        recompui_create_label(s_ctx, top_line, "", LABELSTYLE_ANNOTATION);
    recompui_set_font_size(s_rows[i].meta, 13.0f, UNIT_DP);
    recompui_set_color(s_rows[i].meta, &COL_GOLD);

    s_rows[i].desc =
        recompui_create_label(s_ctx, text_col, "", LABELSTYLE_SMALL);
    recompui_set_font_size(s_rows[i].desc, 14.0f, UNIT_DP);
    recompui_set_color(s_rows[i].desc, &COL_TEXT_MUTED);

    s_rows[i].progress =
        recompui_create_label(s_ctx, text_col, "", LABELSTYLE_ANNOTATION);
    recompui_set_font_size(s_rows[i].progress, 13.0f, UNIT_DP);
    recompui_set_color(s_rows[i].progress, &COL_CYAN);
  }

  pager_row = make_row_box(s_ach_panel, 12.0f, ALIGN_ITEMS_CENTER);
  recompui_set_justify_content(pager_row, JUSTIFY_CONTENT_SPACE_BETWEEN);

  s_btn_prev = recompui_create_button(s_ctx, pager_row, "Prev Page",
                                      BUTTONSTYLE_SECONDARY);
  recompui_register_callback(s_btn_prev, on_btn_action,
                             (void *)(unsigned long)RA_ACT_PREV_PAGE);

  s_page_label =
      recompui_create_label(s_ctx, pager_row, "Page 1 of 1", LABELSTYLE_SMALL);
  recompui_set_color(s_page_label, &COL_TEXT_WHITE);

  s_btn_next = recompui_create_button(s_ctx, pager_row, "Next Page",
                                      BUTTONSTYLE_SECONDARY);
  recompui_register_callback(s_btn_next, on_btn_action,
                             (void *)(unsigned long)RA_ACT_NEXT_PAGE);

  /* Account & Session Panel */
  s_acc_panel = make_col_box(modal, 12.0f);
  recompui_set_display(s_acc_panel, DISPLAY_NONE);

  acc_box = make_col_box(s_acc_panel, 8.0f);
  recompui_set_padding(acc_box, 18.0f, UNIT_DP);
  recompui_set_background_color(acc_box, &COL_SUB_BG);
  recompui_set_border_width(acc_box, 1.5f, UNIT_DP);
  recompui_set_border_color(acc_box, &COL_BORDER_DIM);
  recompui_set_border_radius(acc_box, 10.0f, UNIT_DP);

  s_acc_user = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_NORMAL);
  recompui_set_color(s_acc_user, &COL_TEXT_WHITE);
  s_acc_conn = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_SMALL);
  recompui_set_color(s_acc_conn, &COL_CYAN);
  s_acc_offline = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_SMALL);
  recompui_set_color(s_acc_offline, &COL_AMBER);
  s_acc_game = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_SMALL);
  recompui_set_color(s_acc_game, &COL_TEXT_MUTED);
  s_acc_ua = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_ANNOTATION);
  recompui_set_color(s_acc_ua, &COL_TEXT_MUTED);
  s_acc_err = recompui_create_label(s_ctx, acc_box, "", LABELSTYLE_ANNOTATION);
  recompui_set_color(s_acc_err, &COL_AMBER);

  acc_policy = recompui_create_label(
      s_ctx, acc_box,
      "Policy Compliance: Running Banjo-Kazooie Set #10210 as-is in Casual "
      "Mode (softcore only). "
      "Hardcore unlock submissions are permanently disabled.",
      LABELSTYLE_ANNOTATION);
  recompui_set_color(acc_policy, &COL_EMERALD);

  acc_btns = make_row_box(s_acc_panel, 12.0f, ALIGN_ITEMS_CENTER);
  btn_reload = recompui_create_button(s_ctx, acc_btns, "Reload Achievement Set",
                                      BUTTONSTYLE_PRIMARY);
  recompui_register_callback(btn_reload, on_btn_action,
                             (void *)(unsigned long)RA_ACT_RELOAD_GAME);

  btn_acc_test = recompui_create_button(s_ctx, acc_btns, "Test Notifications",
                                        BUTTONSTYLE_SECONDARY);
  recompui_register_callback(btn_acc_test, on_btn_action,
                             (void *)(unsigned long)RA_ACT_TEST_NOTIFS);

  btn_signout = recompui_create_button(s_ctx, acc_btns, "Sign Out",
                                       BUTTONSTYLE_SECONDARY);
  recompui_register_callback(btn_signout, on_btn_action,
                             (void *)(unsigned long)RA_ACT_SIGN_OUT);

  acc_offline_btns = make_row_box(s_acc_panel, 12.0f, ALIGN_ITEMS_CENTER);
  s_btn_sync_now = recompui_create_button(
      s_ctx, acc_offline_btns, "Reconnect & Sync", BUTTONSTYLE_PRIMARY);
  recompui_register_callback(s_btn_sync_now, on_btn_action,
                             (void *)(unsigned long)RA_ACT_SYNC_NOW);
  recompui_set_display(s_btn_sync_now, DISPLAY_NONE);

  s_btn_clear_ledger = recompui_create_button(
      s_ctx, acc_offline_btns, "Clear Offline Queue", BUTTONSTYLE_SECONDARY);
  recompui_register_callback(s_btn_clear_ledger, on_btn_action,
                             (void *)(unsigned long)RA_ACT_CLEAR_LEDGER);
  recompui_set_display(s_btn_clear_ledger, DISPLAY_NONE);

  recompui_close_context(s_ctx);
}

s32 ra_overlay_is_open(void) { return s_is_open; }

void ra_overlay_open(void) {
  if (!s_is_open && s_ctx != RECOMPUI_NULL_CONTEXT) {
    s_is_open = 1;
    s_dirty = 1;
    s_user_focused = 0;
    s_pass_focused = 0;
    if (s_enter_armed) {
      s_enter_armed = 0;
      ra_ext_consume_enter_press(0);
    }
    recompui_show_context(s_ctx);
  }
}

void ra_overlay_close(void) {
  if (s_is_open && s_ctx != RECOMPUI_NULL_CONTEXT) {
    s_is_open = 0;
    s_user_focused = 0;
    s_pass_focused = 0;
    if (s_enter_armed) {
      s_enter_armed = 0;
      ra_ext_consume_enter_press(0);
    }
    recompui_hide_context(s_ctx);
  }
}

void ra_overlay_toggle(void) {
  if (s_is_open) {
    ra_overlay_close();
  } else {
    ra_overlay_open();
  }
}

void ra_overlay_mark_dirty(void) { s_dirty = 1; }

s32 ra_overlay_consume_test_notifs_request(void) {
  s32 val = s_test_notifs_requested;
  s_test_notifs_requested = 0;
  return val;
}

static void refresh_badge_slot(RecompuiResource img_res, const char *key,
                               char *stored_key, s32 *stored_ready) {
  s32 key_changed;
  if (!key || key[0] == '\0') {
    if (stored_key[0] != '\0') {
      stored_key[0] = '\0';
      *stored_ready = 0;
      recompui_set_imageview_texture(img_res, ra_textures_placeholder());
    }
    return;
  }
  key_changed = (ra_strcmp(stored_key, key) != 0);
  if (key_changed || !(*stored_ready)) {
    s32 ready = 0;
    RecompuiTextureHandle tex = ra_textures_get(key, &ready);
    ra_strcpy_cap(stored_key, RA_MAX_BADGE_KEY_LEN, key);
    *stored_ready = ready;
    if (key_changed || ready) {
      recompui_set_imageview_texture(img_res, tex);
    }
  }
}

static void rebuild_overlay_ui_locked(const RaStatusSnapshot *st) {
  char buf[384];
  s32 i;

  /* Header */
  refresh_badge_slot(s_game_icon, st->game_badge_key, s_game_icon_key,
                     &s_game_icon_ready);

  ra_memzero(buf, sizeof(buf));
  if (st->logged_in) {
    ra_strcpy_cap(buf, sizeof(buf), "Signed in as ");
    ra_strcat_cap(buf, sizeof(buf), st->username);
    ra_strcat_cap(buf, sizeof(buf), "  •  Softcore Score: ");
    ra_append_u32(buf, sizeof(buf), st->user_score_softcore);
    if (st->ledger_corrupted) {
      ra_strcat_cap(buf, sizeof(buf), "  •  [LEDGER CORRUPTED]");
    } else if (st->offline_active) {
      ra_strcat_cap(buf, sizeof(buf), "  •  [OFFLINE");
      if (st->pending_sync_count > 0) {
        ra_strcat_cap(buf, sizeof(buf), " • ");
        ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
        ra_strcat_cap(buf, sizeof(buf), " QUEUED");
      }
      ra_strcat_cap(buf, sizeof(buf), "]");
    } else if (st->syncing) {
      ra_strcat_cap(buf, sizeof(buf), "  •  [SYNCING • ");
      ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
      ra_strcat_cap(buf, sizeof(buf), " LEFT]");
    } else if (st->pending_sync_count > 0) {
      ra_strcat_cap(buf, sizeof(buf), "  •  [");
      ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
      ra_strcat_cap(buf, sizeof(buf), " PENDING SYNC]");
    } else if (st->disconnected) {
      ra_strcat_cap(buf, sizeof(buf), "  •  [OFFLINE - QUEUED]");
    }
  } else if (st->logging_in) {
    ra_strcpy_cap(buf, sizeof(buf), "Signing in to RetroAchievements...");
  } else {
    ra_strcpy_cap(
        buf, sizeof(buf),
        "Not signed in  •  Open Account tab or enter credentials below");
  }
  recompui_set_text(s_hdr_user, buf);

  if (st->game_loaded && st->rich_presence[0] != '\0') {
    recompui_set_text(s_hdr_rp, st->rich_presence);
    recompui_set_display(s_hdr_rp, DISPLAY_BLOCK);
  } else if (st->loading_game) {
    recompui_set_text(s_hdr_rp,
                      "Loading Banjo-Kazooie achievement set #10210...");
    recompui_set_display(s_hdr_rp, DISPLAY_BLOCK);
  } else {
    recompui_set_display(s_hdr_rp, DISPLAY_NONE);
  }

  if (!st->logged_in) {
    recompui_set_display(s_tab_row, DISPLAY_NONE);
    recompui_set_display(s_ach_panel, DISPLAY_NONE);
    recompui_set_display(s_acc_panel, DISPLAY_NONE);
    recompui_set_display(s_login_panel, DISPLAY_FLEX);
    recompui_set_display(
        s_btn_play_offline,
        (st->offline_enabled && st->has_offline_cache && !st->logging_in)
            ? DISPLAY_BLOCK
            : DISPLAY_NONE);

    if (st->logging_in) {
      recompui_set_color(s_login_status, &COL_CYAN);
      recompui_set_text(s_login_status, "Connecting to RetroAchievements...");
    } else if (st->last_error[0] != '\0') {
      recompui_set_color(s_login_status, &COL_AMBER);
      recompui_set_text(s_login_status, st->last_error);
    } else {
      recompui_set_text(s_login_status, "");
    }
    return;
  }

  recompui_set_display(s_login_panel, DISPLAY_NONE);
  recompui_set_display(s_tab_row, DISPLAY_FLEX);

  if (s_active_tab == RA_TAB_ACCOUNT) {
    recompui_set_display(s_ach_panel, DISPLAY_NONE);
    recompui_set_display(s_acc_panel, DISPLAY_FLEX);

    ra_memzero(buf, sizeof(buf));
    ra_strcpy_cap(buf, sizeof(buf), "User: ");
    ra_strcat_cap(buf, sizeof(buf), st->username);
    ra_strcat_cap(buf, sizeof(buf), "   |   Softcore Points: ");
    ra_append_u32(buf, sizeof(buf), st->user_score_softcore);
    recompui_set_text(s_acc_user, buf);

    ra_memzero(buf, sizeof(buf));
    ra_strcpy_cap(buf, sizeof(buf), "Status: ");
    if (st->offline_active) {
      ra_strcat_cap(buf, sizeof(buf),
                    "Offline Mode (Casual unlocks queued locally)");
    } else if (st->disconnected) {
      ra_strcat_cap(buf, sizeof(buf),
                    "Connection interrupted (unlocks queued)");
    } else if (st->game_loaded) {
      ra_strcat_cap(buf, sizeof(buf), "Connected & Active (Casual Mode)");
    } else if (st->loading_game) {
      ra_strcat_cap(buf, sizeof(buf), "Loading Banjo-Kazooie set...");
    } else {
      ra_strcat_cap(buf, sizeof(buf), "Signed in (set not loaded)");
    }
    if (st->encore_enabled) {
      ra_strcat_cap(buf, sizeof(buf), "  •  Encore ON");
    }
    if (st->unofficial_enabled) {
      ra_strcat_cap(buf, sizeof(buf), "  •  Unofficial ON");
    }
    recompui_set_text(s_acc_conn, buf);

    ra_memzero(buf, sizeof(buf));
    if (!st->offline_enabled) {
      recompui_set_color(s_acc_offline, &COL_TEXT_MUTED);
      ra_strcpy_cap(buf, sizeof(buf),
                    "Offline Cache & Sync: Disabled in Mod Config");
    } else if (st->ledger_corrupted) {
      recompui_set_color(s_acc_offline, &COL_AMBER);
      ra_strcpy_cap(buf, sizeof(buf), "Offline Ledger: CORRUPTED at entry #");
      ra_append_u32(buf, sizeof(buf),
                    (u32)(st->ledger_corrupted_index >= 0
                              ? st->ledger_corrupted_index
                              : 0));
      ra_strcat_cap(buf, sizeof(buf), " — clear queue to reset");
    } else if (st->offline_active) {
      recompui_set_color(s_acc_offline, &COL_AMBER);
      ra_strcpy_cap(buf, sizeof(buf), "Offline Mode Active  •  ");
      ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
      ra_strcat_cap(buf, sizeof(buf), " queued casual unlock(s) pending sync");
    } else if (st->syncing) {
      recompui_set_color(s_acc_offline, &COL_CYAN);
      ra_strcpy_cap(buf, sizeof(buf),
                    "Syncing queued offline unlocks to RetroAchievements (");
      ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
      ra_strcat_cap(buf, sizeof(buf), " remaining)...");
    } else if (st->pending_sync_count > 0) {
      recompui_set_color(s_acc_offline, &COL_AMBER);
      ra_strcpy_cap(buf, sizeof(buf), "Offline Queue: ");
      ra_append_u32(buf, sizeof(buf), st->pending_sync_count);
      ra_strcat_cap(buf, sizeof(buf), " casual unlock(s) pending sync");
    } else if (st->has_offline_cache) {
      recompui_set_color(s_acc_offline, &COL_EMERALD);
      ra_strcpy_cap(buf, sizeof(buf),
                    "Offline Cache: Ready (Banjo-Kazooie #10210 cached  •  "
                    "0 pending)");
    } else {
      recompui_set_color(s_acc_offline, &COL_TEXT_MUTED);
      ra_strcpy_cap(
          buf, sizeof(buf),
          "Offline Cache: Not yet cached (will cache after game loads)");
    }
    recompui_set_text(s_acc_offline, buf);

    recompui_set_display(s_btn_sync_now,
                         ((st->offline_active || st->pending_sync_count > 0) &&
                          st->offline_enabled && !st->ledger_corrupted &&
                          !st->syncing)
                             ? DISPLAY_BLOCK
                             : DISPLAY_NONE);
    recompui_set_display(s_btn_clear_ledger,
                         (st->ledger_corrupted || st->pending_sync_count > 0)
                             ? DISPLAY_BLOCK
                             : DISPLAY_NONE);

    ra_memzero(buf, sizeof(buf));
    ra_strcpy_cap(buf, sizeof(buf), "Game: ");
    ra_strcat_cap(buf, sizeof(buf), st->game_title);
    ra_strcat_cap(buf, sizeof(buf), " (ID #");
    ra_append_u32(buf, sizeof(buf), st->game_id);
    ra_strcat_cap(buf, sizeof(buf), ")  •  ROM Hash: ");
    ra_strcat_cap(buf, sizeof(buf), RA_BK_US_REV0_HASH);
    recompui_set_text(s_acc_game, buf);

    ra_memzero(buf, sizeof(buf));
    ra_strcpy_cap(buf, sizeof(buf), "User-Agent: ");
    ra_strcat_cap(buf, sizeof(buf), st->user_agent);
    recompui_set_text(s_acc_ua, buf);

    if (st->last_error[0] != '\0') {
      ra_memzero(buf, sizeof(buf));
      ra_strcpy_cap(buf, sizeof(buf), "Last notice: ");
      ra_strcat_cap(buf, sizeof(buf), st->last_error);
      recompui_set_text(s_acc_err, buf);
      recompui_set_display(s_acc_err, DISPLAY_BLOCK);
    } else {
      recompui_set_display(s_acc_err, DISPLAY_NONE);
    }
    return;
  }

  /* Achievements Tab */
  recompui_set_display(s_acc_panel, DISPLAY_NONE);
  recompui_set_display(s_ach_panel, DISPLAY_FLEX);

  if (!st->game_loaded) {
    recompui_set_text(
        s_summary_label,
        st->loading_game
            ? "Downloading Banjo-Kazooie achievement definitions..."
            : "Game set not loaded. Check Account & Session tab to "
              "reload.");
    recompui_set_text(s_summary_badge, "");
    recompui_set_width(s_summary_fill, 0.0f, UNIT_PERCENT);
    if (s_last_empty_vis != 0) {
      recompui_set_display(s_empty_label, DISPLAY_NONE);
      s_last_empty_vis = 0;
    }
    for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
      if (s_rows[i].shown_visible != 0) {
        recompui_set_display(s_rows[i].card, DISPLAY_NONE);
        s_rows[i].shown_visible = 0;
      }
      s_rows[i].shown_id = 0;
      s_rows[i].badge_key[0] = '\0';
      s_rows[i].badge_ready = 0;
    }
    recompui_set_text(s_page_label, "Page 1 of 1");
    return;
  }

  {
    u32 pct =
        (st->num_core > 0) ? ((st->num_unlocked * 100U) / st->num_core) : 0;
    if (pct > 100)
      pct = 100;

    ra_memzero(buf, sizeof(buf));
    ra_append_u32(buf, sizeof(buf), st->num_unlocked);
    ra_strcat_cap(buf, sizeof(buf), " / ");
    ra_append_u32(buf, sizeof(buf), st->num_core);
    ra_strcat_cap(buf, sizeof(buf), " Achievements (");
    ra_append_u32(buf, sizeof(buf), pct);
    ra_strcat_cap(buf, sizeof(buf), "%)  •  ");
    ra_append_u32(buf, sizeof(buf), st->points_unlocked);
    ra_strcat_cap(buf, sizeof(buf), " / ");
    ra_append_u32(buf, sizeof(buf), st->points_core);
    ra_strcat_cap(buf, sizeof(buf), " pts");
    recompui_set_text(s_summary_label, buf);
    recompui_set_width(s_summary_fill, (f32)pct, UNIT_PERCENT);

    if (st->is_completed) {
      recompui_set_color(s_summary_badge, &COL_GOLD);
      recompui_set_text(s_summary_badge, "COMPLETED (CASUAL)");
    } else if (st->is_beaten) {
      recompui_set_color(s_summary_badge, &COL_EMERALD);
      recompui_set_text(s_summary_badge, "BEATEN (CASUAL)");
    } else {
      recompui_set_color(s_summary_badge, &COL_CYAN);
      recompui_set_text(s_summary_badge, "IN PROGRESS");
    }
  }
}

static void rebuild_achievement_cards_locked(const RaStatusSnapshot *st) {
  char buf[384];
  s32 total_filtered = 0;
  s32 total_pages = 1;
  s32 start_idx;
  s32 empty_vis;
  s32 i;
  (void)st;

  total_filtered = ra_ext_get_achievement_count(s_filter);
  total_pages = (total_filtered + RA_CARDS_PER_PAGE - 1) / RA_CARDS_PER_PAGE;
  if (total_pages < 1) {
    total_pages = 1;
  }
  if (s_page >= total_pages) {
    s_page = total_pages - 1;
  }
  if (s_page < 0) {
    s_page = 0;
  }

  empty_vis = (total_filtered == 0) ? 1 : 0;
  if (s_last_empty_vis != empty_vis) {
    recompui_set_display(s_empty_label,
                         empty_vis ? DISPLAY_BLOCK : DISPLAY_NONE);
    s_last_empty_vis = empty_vis;
  }

  start_idx = s_page * RA_CARDS_PER_PAGE;
  for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
    RaAchievementEntry entry;
    s32 idx = start_idx + i;
    if (idx < total_filtered && ra_ext_get_achievement(s_filter, idx, &entry)) {
      const char *bkey =
          entry.unlocked ? entry.badge_key : entry.badge_locked_key;
      s32 id_changed = (s_rows[i].shown_id != entry.id);
      s32 unlock_changed = (s_rows[i].shown_unlocked != entry.unlocked);
      s32 prog_vis =
          (!entry.unlocked && entry.measured_progress[0] != '\0') ? 1 : 0;

      if (unlock_changed) {
        recompui_set_background_color(
            s_rows[i].card, entry.unlocked ? &COL_CARD_UNLK : &COL_CARD_LOCK);
        recompui_set_border_color(s_rows[i].card,
                                  entry.unlocked ? &COL_GOLD : &COL_BORDER_DIM);
        recompui_set_color(s_rows[i].title,
                           entry.unlocked ? &COL_GOLD : &COL_TEXT_WHITE);
        recompui_set_color(s_rows[i].meta,
                           entry.unlocked ? &COL_EMERALD : &COL_GOLD);
      }

      if (id_changed) {
        recompui_set_text(s_rows[i].title, entry.title);
        recompui_set_text(s_rows[i].desc, entry.description);
      }

      if (id_changed || unlock_changed) {
        char meta_buf[128];
        ra_memzero(meta_buf, sizeof(meta_buf));
        ra_append_u32(meta_buf, sizeof(meta_buf), entry.points);
        ra_strcat_cap(meta_buf, sizeof(meta_buf), " pts");
        if (entry.unlocked) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  UNLOCKED");
        }
        if (entry.ach_type == RA_TYPE_PROGRESSION) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  Progression");
        } else if (entry.ach_type == RA_TYPE_WIN) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  Win Condition");
        } else if (entry.ach_type == RA_TYPE_MISSABLE) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  Missable");
        }
        if (entry.category == RA_CAT_UNOFFICIAL) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  Unofficial");
        }
        if (entry.rarity_x100 > 0) {
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "  •  ");
          ra_append_x100(meta_buf, sizeof(meta_buf), entry.rarity_x100);
          ra_strcat_cap(meta_buf, sizeof(meta_buf), "%");
        }
        recompui_set_text(s_rows[i].meta, meta_buf);
      }

      if (prog_vis) {
        char pbuf[64];
        ra_memzero(pbuf, sizeof(pbuf));
        ra_strcpy_cap(pbuf, sizeof(pbuf), "Progress: ");
        ra_strcat_cap(pbuf, sizeof(pbuf), entry.measured_progress);
        if (s_rows[i].shown_progress_vis != 1 ||
            ra_strcmp(s_rows[i].shown_progress, pbuf) != 0) {
          recompui_set_text(s_rows[i].progress, pbuf);
          ra_strcpy_cap(s_rows[i].shown_progress,
                        sizeof(s_rows[i].shown_progress), pbuf);
        }
        if (s_rows[i].shown_progress_vis != 1) {
          recompui_set_display(s_rows[i].progress, DISPLAY_BLOCK);
          s_rows[i].shown_progress_vis = 1;
        }
      } else if (s_rows[i].shown_progress_vis != 0) {
        recompui_set_display(s_rows[i].progress, DISPLAY_NONE);
        s_rows[i].shown_progress_vis = 0;
        s_rows[i].shown_progress[0] = '\0';
      }

      refresh_badge_slot(s_rows[i].badge, bkey, s_rows[i].badge_key,
                         &s_rows[i].badge_ready);
      if (s_rows[i].shown_visible != 1) {
        recompui_set_display(s_rows[i].card, DISPLAY_FLEX);
        s_rows[i].shown_visible = 1;
      }
      s_rows[i].shown_id = entry.id;
      s_rows[i].shown_unlocked = entry.unlocked;
    } else {
      if (s_rows[i].shown_visible != 0) {
        recompui_set_display(s_rows[i].card, DISPLAY_NONE);
        s_rows[i].shown_visible = 0;
      }
      s_rows[i].shown_id = 0;
      s_rows[i].badge_key[0] = '\0';
      s_rows[i].badge_ready = 0;
    }
  }

  ra_memzero(buf, sizeof(buf));
  ra_strcpy_cap(buf, sizeof(buf), "Page ");
  ra_append_u32(buf, sizeof(buf), (u32)(s_page + 1));
  ra_strcat_cap(buf, sizeof(buf), " of ");
  ra_append_u32(buf, sizeof(buf), (u32)total_pages);
  ra_strcat_cap(buf, sizeof(buf), "  (");
  ra_append_u32(buf, sizeof(buf), (u32)total_filtered);
  ra_strcat_cap(buf, sizeof(buf), " shown)");
  recompui_set_text(s_page_label, buf);
}

void ra_overlay_tick(const RaStatusSnapshot *status) {
  s32 action;
  s32 i;

  if (!status || s_ctx == RECOMPUI_NULL_CONTEXT) {
    return;
  }

  /* Handle pending UI button actions outside callback context */
  action = s_pending_action;
  s_pending_action = RA_ACT_NONE;

  {
    s32 login_visible =
        (s_is_open && !status->logged_in && !status->logging_in);
    if (login_visible) {
      s32 enter_pressed = ra_ext_consume_enter_press(1);
      s_enter_armed = 1;
      if (action == RA_ACT_NONE && enter_pressed &&
          (s_user_focused || s_pass_focused)) {
        action = RA_ACT_SIGN_IN;
      }
    } else if (s_enter_armed) {
      s_enter_armed = 0;
      ra_ext_consume_enter_press(0);
    }
  }

  if (action == RA_ACT_CLOSE) {
    ra_overlay_close();
    return;
  } else if (action == RA_ACT_TAB_ACH) {
    s_active_tab = RA_TAB_ACHIEVEMENTS;
    s_dirty = 1;
  } else if (action == RA_ACT_TAB_ACC) {
    s_active_tab = RA_TAB_ACCOUNT;
    s_dirty = 1;
  } else if (action == RA_ACT_SIGN_IN) {
    char *u = NULL;
    char *p = NULL;
    recompui_open_context(s_ctx);
    u = recompui_get_input_text(s_input_user);
    p = recompui_get_input_text(s_input_pass);
    recompui_set_input_text(s_input_pass, "");
    recompui_close_context(s_ctx);

    ra_ext_login_password(u ? u : "", p ? p : "");
    if (u)
      recomp_free(u);
    if (p)
      recomp_free(p);
    s_dirty = 1;
  } else if (action == RA_ACT_FILTER_CHANGED) {
    s_page = 0;
    s_dirty_cards = 1;
  } else if (action == RA_ACT_PREV_PAGE) {
    if (s_page > 0) {
      s_page--;
      s_dirty_cards = 1;
    }
  } else if (action == RA_ACT_NEXT_PAGE) {
    s_page++;
    s_dirty_cards = 1;
  } else if (action == RA_ACT_RELOAD_GAME) {
    ra_ext_reload_game();
    s_dirty = 1;
  } else if (action == RA_ACT_SIGN_OUT) {
    ra_ext_logout();
    s_active_tab = RA_TAB_ACHIEVEMENTS;
    s_page = 0;
    s_dirty = 1;
  } else if (action == RA_ACT_TEST_NOTIFS) {
    s_test_notifs_requested = 1;
    ra_overlay_close();
    return;
  } else if (action == RA_ACT_START_OFFLINE) {
    ra_ext_start_offline_session();
    s_dirty = 1;
  } else if (action == RA_ACT_SYNC_NOW) {
    ra_ext_sync_now();
    s_dirty = 1;
  } else if (action == RA_ACT_CLEAR_LEDGER) {
    ra_ext_clear_offline_ledger();
    s_dirty = 1;
  }

  if (!s_is_open) {
    return;
  }

  if (status->logged_in != s_last_logged_in ||
      status->game_loaded != s_last_game_loaded ||
      status->num_unlocked != s_last_unlocked ||
      status->offline_active != s_last_offline_active ||
      status->syncing != s_last_syncing ||
      status->pending_sync_count != s_last_pending_sync ||
      status->ledger_corrupted != s_last_ledger_corrupted ||
      status->has_offline_cache != s_last_has_offline_cache ||
      ra_strcmp(status->rich_presence, s_last_rp_hdr) != 0) {
    s_last_logged_in = status->logged_in;
    s_last_game_loaded = status->game_loaded;
    s_last_unlocked = status->num_unlocked;
    s_last_offline_active = status->offline_active;
    s_last_syncing = status->syncing;
    s_last_pending_sync = status->pending_sync_count;
    s_last_ledger_corrupted = status->ledger_corrupted;
    s_last_has_offline_cache = status->has_offline_cache;
    ra_strcpy_cap(s_last_rp_hdr, sizeof(s_last_rp_hdr), status->rich_presence);
    s_dirty = 1;
  }

  {
    s32 need_poll_ach =
        (status->logged_in && s_active_tab == RA_TAB_ACHIEVEMENTS);
    s32 poll_filter_now =
        (need_poll_ach && ((s_filter_poll_div++ & 3U) == 0U));
    s32 need_game_icon = (s_game_icon_key[0] != '\0' && !s_game_icon_ready);
    s32 has_pending_badges = need_game_icon;
    if (!has_pending_badges && need_poll_ach && status->game_loaded) {
      for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
        if (s_rows[i].shown_visible == 1 && s_rows[i].badge_key[0] != '\0' &&
            !s_rows[i].badge_ready) {
          has_pending_badges = 1;
          break;
        }
      }
    }
    if (s_dirty || s_dirty_cards || has_pending_badges || poll_filter_now) {
      recompui_open_context(s_ctx);
      if (poll_filter_now) {
        s32 cur_filter = (s32)recompui_get_input_value_u32(s_filter_radio);
        if (cur_filter >= 0 && cur_filter < RA_FILTER_COUNT &&
            cur_filter != s_filter) {
          s_filter = cur_filter;
          s_page = 0;
          s_dirty_cards = 1;
        }
      }
      if (s_dirty) {
        s_dirty = 0;
        s_dirty_cards = 0;
        rebuild_overlay_ui_locked(status);
        if (status->logged_in && s_active_tab == RA_TAB_ACHIEVEMENTS &&
            status->game_loaded) {
          rebuild_achievement_cards_locked(status);
        }
      } else if (s_dirty_cards) {
        s_dirty_cards = 0;
        if (need_game_icon) {
          refresh_badge_slot(s_game_icon, s_game_icon_key, s_game_icon_key,
                             &s_game_icon_ready);
        }
        if (need_poll_ach && status->game_loaded) {
          rebuild_achievement_cards_locked(status);
        }
      } else {
        /* Upgrade any placeholder badges that finished downloading or were
         * waiting for the per-frame upload budget */
        if (need_game_icon) {
          refresh_badge_slot(s_game_icon, s_game_icon_key, s_game_icon_key,
                             &s_game_icon_ready);
        }
        if (need_poll_ach && status->game_loaded) {
          for (i = 0; i < RA_CARDS_PER_PAGE; i++) {
            if (s_rows[i].shown_visible == 1 &&
                s_rows[i].badge_key[0] != '\0' && !s_rows[i].badge_ready) {
              refresh_badge_slot(s_rows[i].badge, s_rows[i].badge_key,
                                 s_rows[i].badge_key, &s_rows[i].badge_ready);
            }
          }
        }
      }
      recompui_close_context(s_ctx);
    }
  }
        }
