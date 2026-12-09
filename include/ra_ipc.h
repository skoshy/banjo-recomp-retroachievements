#ifndef __RA_IPC_H__
#define __RA_IPC_H__

/*
 * Shared MIPS <-> Native Extlib ABI & Data Structures.
 *
 * Every struct uses exclusively 4-byte-aligned fields (ra_i32, ra_u32, and
 * 4-byte-multiple char arrays) so offsets match identically on MIPS32
 * (-mabi=32) and 64-bit host platforms (Windows/macOS/Linux).
 *
 * Note on byte order in N64: Recompiled RDRAM:
 *   - 32-bit aligned words (ra_i32 / ra_u32) are stored in native host endianness
 *     at rdram[phys_addr].
 *   - Byte arrays (char[]) written from MIPS use MEM_B (phys_addr ^ 3), so the
 *     native extlib reads/writes strings and byte buffers with (phys_addr + i) ^ 3.
 */

#ifdef MIPS
#include <PR/ultratypes.h>
typedef s32 ra_i32;
typedef u32 ra_u32;
#else
#include <stdint.h>
typedef int32_t ra_i32;
typedef uint32_t ra_u32;
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define RA_MOD_VERSION_STR          "1.0.0"
#define RA_BK_GAME_ID               10210
#define RA_BK_US_REV0_HASH          "b29599651a13f681c9923d69354bf4a3"

#define RA_BADGE_DIM                64
#define RA_BADGE_RGBA_BYTES         (RA_BADGE_DIM * RA_BADGE_DIM * 4)

#define RA_MAX_USERNAME_LEN         64
#define RA_MAX_TITLE_LEN            96
#define RA_MAX_DESC_LEN             256
#define RA_MAX_RP_LEN               256
#define RA_MAX_UA_LEN               128
#define RA_MAX_ERROR_LEN            192
#define RA_MAX_PROGRESS_LEN         32
#define RA_MAX_BADGE_KEY_LEN        32

/* Achievement list filter modes (matches UI radio labels) */
enum RaAchievementFilter {
    RA_FILTER_ALL = 0,
    RA_FILTER_LOCKED = 1,
    RA_FILTER_UNLOCKED = 2,
    RA_FILTER_ACTIVE = 3,
    RA_FILTER_MISSABLE = 4,
    RA_FILTER_PROGRESSION = 5,
    RA_FILTER_COUNT = 6
};

/* Achievement categories (aligned with rc_client) */
enum RaAchievementCategory {
    RA_CAT_CORE = 1,
    RA_CAT_UNOFFICIAL = 2
};

/* Achievement types (aligned with rc_client) */
enum RaAchievementType {
    RA_TYPE_STANDARD = 0,
    RA_TYPE_MISSABLE = 1,
    RA_TYPE_PROGRESSION = 2,
    RA_TYPE_WIN = 3
};

/* Events emitted from extlib to MIPS UI */
enum RaUiEventType {
    RA_EVT_NONE = 0,
    RA_EVT_LOGIN_OK = 1,
    RA_EVT_LOGIN_FAIL = 2,
    RA_EVT_GAME_LOADED = 3,
    RA_EVT_ACHIEVEMENT_UNLOCKED = 4,
    RA_EVT_GAME_COMPLETED = 5,
    RA_EVT_SUBSET_COMPLETED = 6,
    RA_EVT_CHALLENGE_SHOW = 7,
    RA_EVT_CHALLENGE_HIDE = 8,
    RA_EVT_PROGRESS_SHOW = 9,
    RA_EVT_PROGRESS_UPDATE = 10,
    RA_EVT_PROGRESS_HIDE = 11,
    RA_EVT_DISCONNECTED = 12,
    RA_EVT_RECONNECTED = 13,
    RA_EVT_SERVER_ERROR = 14,
    RA_EVT_LOGGED_OUT = 15
};

/* Badge cache return codes */
enum RaBadgeFetchResult {
    RA_BADGE_FETCH_PENDING = 0,
    RA_BADGE_FETCH_READY = 1,
    RA_BADGE_FETCH_FAILED = 2
};

typedef struct {
    ra_i32 logged_in;
    ra_i32 logging_in;
    ra_i32 game_loaded;
    ra_i32 loading_game;
    ra_i32 disconnected;
    ra_i32 hardcore_enabled;        /* Always 0: Casual Mode only */
    ra_i32 encore_enabled;
    ra_i32 unofficial_enabled;
    ra_i32 pending_events;
    ra_u32 user_score_softcore;
    ra_u32 game_id;
    ra_u32 num_core;
    ra_u32 num_unlocked;
    ra_u32 points_core;
    ra_u32 points_unlocked;
    ra_i32 is_beaten;
    ra_i32 is_completed;
    ra_i32 active_challenge_count;
    ra_i32 progress_active;
    char   username[RA_MAX_USERNAME_LEN];
    char   game_title[RA_MAX_TITLE_LEN];
    char   rich_presence[RA_MAX_RP_LEN];
    char   user_agent[RA_MAX_UA_LEN];
    char   last_error[RA_MAX_ERROR_LEN];
    char   game_badge_key[RA_MAX_BADGE_KEY_LEN];
} RaStatusSnapshot;

typedef struct {
    ra_i32 type;
    ra_u32 id;
    ra_u32 points;
    ra_i32 category;
    ra_i32 ach_type;
    ra_i32 rarity_x100;             /* e.g. 1234 -> 12.34% */
    ra_i32 percent_x100;            /* e.g. 7500 -> 75.00% */
    ra_u32 unlocked_count;
    ra_u32 total_count;
    char   title[RA_MAX_TITLE_LEN];
    char   description[RA_MAX_DESC_LEN];
    char   progress_text[RA_MAX_PROGRESS_LEN];
    char   badge_key[RA_MAX_BADGE_KEY_LEN];
} RaUiEvent;

typedef struct {
    ra_u32 id;
    ra_u32 points;
    ra_i32 state;
    ra_i32 category;
    ra_i32 ach_type;
    ra_i32 unlocked;
    ra_i32 rarity_x100;
    ra_i32 percent_x100;
    ra_u32 unlock_time_lo;
    char   title[RA_MAX_TITLE_LEN];
    char   description[RA_MAX_DESC_LEN];
    char   measured_progress[RA_MAX_PROGRESS_LEN];
    char   badge_key[RA_MAX_BADGE_KEY_LEN];
    char   badge_locked_key[RA_MAX_BADGE_KEY_LEN];
} RaAchievementEntry;

typedef struct {
    ra_u32 id;
    char   title[RA_MAX_TITLE_LEN];
    char   badge_key[RA_MAX_BADGE_KEY_LEN];
} RaChallengeEntry;

typedef struct {
    ra_i32 active;
    ra_u32 id;
    ra_i32 percent_x100;
    char   title[RA_MAX_TITLE_LEN];
    char   progress_text[RA_MAX_PROGRESS_LEN];
    char   badge_key[RA_MAX_BADGE_KEY_LEN];
} RaProgressInfo;

#ifdef __cplusplus
}
#endif

#endif /* __RA_IPC_H__ */
