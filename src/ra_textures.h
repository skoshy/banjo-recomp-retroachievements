#ifndef __RA_TEXTURES_H__
#define __RA_TEXTURES_H__

#include <PR/ultratypes.h>
#include "recompui.h"

void ra_textures_init(void);
void ra_textures_shutdown(void);
void ra_textures_begin_frame(void);

RecompuiTextureHandle ra_textures_placeholder(void);

/*
 * Returns the cached RecompuiTextureHandle for badge_key, or checks the extlib
 * cache to upload it to RecompUI. If still downloading/pending, returns the
 * placeholder texture and sets *out_is_real = 0 so callers can retry later.
 */
RecompuiTextureHandle ra_textures_get(const char* badge_key, s32* out_is_real);

#endif /* __RA_TEXTURES_H__ */
