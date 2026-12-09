#ifndef __RA_HUD_H__
#define __RA_HUD_H__

#include <PR/ultratypes.h>
#include "ra_ipc.h"

typedef struct {
    s32 toast_position;         /* 0=Top-Right, 1=Top-Left, 2=Bottom-Right, 3=Bottom-Left */
    f32 toast_duration_sec;     /* 2.0 .. 10.0 */
    s32 show_game_load_banner;  /* 0/1 */
    s32 show_challenges;        /* 0/1 */
    s32 show_progress;          /* 0/1 */
    s32 show_rich_presence;     /* 0=Disabled, 1=Top-Left, 2=Bottom-Left */
} RaHudConfig;

void ra_hud_init(void);
void ra_hud_set_config(const RaHudConfig* cfg);
void ra_hud_handle_event(const RaUiEvent* evt);
void ra_hud_show_startup_hint(const char* hotkey_label);
void ra_hud_trigger_demo(void);
void ra_hud_sync_status(const RaStatusSnapshot* status);
void ra_hud_tick(f32 dt_sec, s32 overlay_open);

#endif /* __RA_HUD_H__ */
