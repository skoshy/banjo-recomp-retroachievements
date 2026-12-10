#include "ra_textures.h"
#include "ra_bridge.h"
#include "ra_ipc.h"
#include "ra_str.h"

#define RA_TEX_CACHE_SLOTS 256
#define RA_TEX_MAX_UPLOADS_PER_FRAME 1

typedef struct {
    u8 used;
    u32 last_used_tick;
    char key[RA_MAX_BADGE_KEY_LEN];
    RecompuiTextureHandle handle;
} RaTexSlot;

static RecompuiTextureHandle s_placeholder_tex = 0;
static RaTexSlot s_slots[RA_TEX_CACHE_SLOTS];
static u32 s_lru_clock = 1;
static s32 s_uploads_this_frame = 0;
static u8 s_rgba_scratch[RA_BADGE_RGBA_BYTES];

static void build_placeholder_rgba32(u8* buf) {
    s32 y, x;
    for (y = 0; y < RA_BADGE_DIM; y++) {
        for (x = 0; x < RA_BADGE_DIM; x++) {
            u8* px = buf + (y * RA_BADGE_DIM + x) * 4;
            s32 border = (x < 3 || x >= RA_BADGE_DIM - 3 || y < 3 || y >= RA_BADGE_DIM - 3);
            s32 dx = x - 32;
            s32 dy = y - 32;
            s32 in_body = (x >= 16 && x < 48 && y >= 16 && y < 48);
            s32 top_knob = ((dx * dx + (y - 14) * (y - 14)) <= 49);
            s32 bot_knob = ((dx * dx + (y - 50) * (y - 50)) <= 49);
            s32 left_knob = (((x - 14) * (x - 14) + dy * dy) <= 49);
            s32 right_knob = (((x - 50) * (x - 50) + dy * dy) <= 49);

            if (border) {
                /* Gold border frame */
                px[0] = 240;
                px[1] = 192;
                px[2] = 64;
                px[3] = 255;
            } else if (in_body || top_knob || bot_knob || left_knob || right_knob) {
                /* Warm Banjo Jiggy gold gradient */
                s32 shine = 255 - ((x + y) / 2);
                if (shine < 180) shine = 180;
                px[0] = (u8)shine;
                px[1] = (u8)((shine * 4) / 5);
                px[2] = 36;
                px[3] = 255;
            } else {
                /* Deep navy background */
                px[0] = 22;
                px[1] = 30;
                px[2] = 52;
                px[3] = 255;
            }
        }
    }
}

void ra_textures_init(void) {
    s32 i;
    for (i = 0; i < RA_TEX_CACHE_SLOTS; i++) {
        ra_memzero(&s_slots[i], sizeof(s_slots[i]));
    }
    s_lru_clock = 1;
    s_uploads_this_frame = 0;
    build_placeholder_rgba32(s_rgba_scratch);
    s_placeholder_tex = recompui_create_texture_rgba32(s_rgba_scratch, RA_BADGE_DIM, RA_BADGE_DIM);
}

void ra_textures_shutdown(void) {
    s32 i;
    for (i = 0; i < RA_TEX_CACHE_SLOTS; i++) {
        if (s_slots[i].used) {
            recompui_destroy_texture(s_slots[i].handle);
            ra_memzero(&s_slots[i], sizeof(s_slots[i]));
        }
    }
    if (s_placeholder_tex != 0) {
        recompui_destroy_texture(s_placeholder_tex);
        s_placeholder_tex = 0;
    }
    s_uploads_this_frame = 0;
}

void ra_textures_begin_frame(void) {
    s_uploads_this_frame = 0;
}

RecompuiTextureHandle ra_textures_placeholder(void) {
    return s_placeholder_tex;
}

RecompuiTextureHandle ra_textures_get(const char* badge_key, s32* out_is_real) {
    s32 i;
    s32 free_idx = -1;
    s32 oldest_idx = 0;
    u32 oldest_tick = 0xFFFFFFFFU;
    ra_i32 fetch_res;

    if (out_is_real) {
        *out_is_real = 0;
    }
    if (!badge_key || badge_key[0] == '\0') {
        return s_placeholder_tex;
    }

    for (i = 0; i < RA_TEX_CACHE_SLOTS; i++) {
        if (s_slots[i].used) {
            if (ra_strcmp(s_slots[i].key, badge_key) == 0) {
                s_slots[i].last_used_tick = s_lru_clock++;
                if (out_is_real) {
                    *out_is_real = 1;
                }
                return s_slots[i].handle;
            }
            if (s_slots[i].last_used_tick < oldest_tick) {
                oldest_tick = s_slots[i].last_used_tick;
                oldest_idx = i;
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }

    if (s_uploads_this_frame >= RA_TEX_MAX_UPLOADS_PER_FRAME) {
        return s_placeholder_tex;
    }

    fetch_res = ra_ext_fetch_badge_rgba32(badge_key, s_rgba_scratch);
    if (fetch_res != RA_BADGE_FETCH_READY) {
        return s_placeholder_tex;
    }

    if (free_idx < 0) {
        free_idx = oldest_idx;
        if (s_slots[free_idx].used) {
            recompui_destroy_texture(s_slots[free_idx].handle);
        }
    }

    s_slots[free_idx].used = 1;
    s_slots[free_idx].last_used_tick = s_lru_clock++;
    ra_strcpy_cap(s_slots[free_idx].key, RA_MAX_BADGE_KEY_LEN, badge_key);
    s_slots[free_idx].handle = recompui_create_texture_rgba32(s_rgba_scratch, RA_BADGE_DIM, RA_BADGE_DIM);
    s_uploads_this_frame++;

    if (out_is_real) {
        *out_is_real = 1;
    }
    return s_slots[free_idx].handle;
}
