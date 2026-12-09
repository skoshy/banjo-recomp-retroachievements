#ifndef __RA_OVERLAY_H__
#define __RA_OVERLAY_H__

#include <PR/ultratypes.h>
#include "ra_ipc.h"

void ra_overlay_init(void);
s32  ra_overlay_is_open(void);
void ra_overlay_toggle(void);
void ra_overlay_open(void);
void ra_overlay_close(void);
void ra_overlay_mark_dirty(void);
s32  ra_overlay_consume_test_notifs_request(void);
void ra_overlay_tick(const RaStatusSnapshot* status);

#endif /* __RA_OVERLAY_H__ */
