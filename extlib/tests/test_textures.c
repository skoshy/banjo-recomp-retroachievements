#include "modding.h"
#include "ra_bridge.h"
#include "ra_textures.h"
#include "recompui.h"

#include <stdio.h>
#include <stdlib.h>

#define TEST_CHECK(cond)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "TEST_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
              #cond);                                                          \
      abort();                                                                 \
    }                                                                          \
  } while (0)

static int g_create_calls = 0;
static int g_destroy_calls = 0;
static int g_fetch_calls = 0;
static RecompuiTextureHandle g_next_handle = 100;

RecompuiTextureHandle recompui_create_texture_rgba32(void *data,
                                                   unsigned long width,
                                                   unsigned long height) {
  (void)data;
  (void)width;
  (void)height;
  ++g_create_calls;
  return g_next_handle++;
}

void recompui_destroy_texture(RecompuiTextureHandle texture) {
  (void)texture;
  ++g_destroy_calls;
}

ra_i32 ra_ext_fetch_badge_rgba32(const char *badge_key, void *dst_rgba32) {
  (void)badge_key;
  if (dst_rgba32) {
    ((u8 *)dst_rgba32)[0] = 0xAA;
  }
  ++g_fetch_calls;
  return RA_BADGE_FETCH_READY;
}

int main(void) {
  s32 ready = 0;
  RecompuiTextureHandle h1, h1_again, h2_deferred, h2;
  RecompuiTextureHandle placeholder;
  int i;

  ra_textures_init();
  placeholder = ra_textures_placeholder();
  TEST_CHECK(placeholder != 0);
  TEST_CHECK(g_create_calls == 1); /* placeholder texture */

  g_create_calls = 0;
  g_destroy_calls = 0;
  g_fetch_calls = 0;

  /* 1. First uncached badge in a frame uploads immediately. */
  ra_textures_begin_frame();
  h1 = ra_textures_get("badge_1", &ready);
  TEST_CHECK(ready == 1);
  TEST_CHECK(h1 != placeholder);
  TEST_CHECK(g_create_calls == 1);
  TEST_CHECK(g_fetch_calls == 1);

  /* 2. Second uncached badge in the same frame hits the 1-per-frame cap. */
  h2_deferred = ra_textures_get("badge_2", &ready);
  TEST_CHECK(ready == 0);
  TEST_CHECK(h2_deferred == placeholder);
  TEST_CHECK(g_create_calls == 1);
  TEST_CHECK(g_fetch_calls == 1);

  /* 3. Cached hit in the same frame succeeds without using upload budget. */
  h1_again = ra_textures_get("badge_1", &ready);
  TEST_CHECK(ready == 1);
  TEST_CHECK(h1_again == h1);
  TEST_CHECK(g_create_calls == 1);
  TEST_CHECK(g_fetch_calls == 1);

  /* 4. Next frame resets budget and uploads the deferred badge. */
  ra_textures_begin_frame();
  h2 = ra_textures_get("badge_2", &ready);
  TEST_CHECK(ready == 1);
  TEST_CHECK(h2 != placeholder && h2 != h1);
  TEST_CHECK(g_create_calls == 2);
  TEST_CHECK(g_fetch_calls == 2);
  printf("[PASS] per_frame_upload_budget_and_cache_hit\n");

  /* 5. Cache holds >64 (up to 256) badges with 0 evictions; 257th evicts 1. */
  for (i = 3; i <= 128; ++i) {
    char key[32];
    snprintf(key, sizeof(key), "badge_%d", i);
    ra_textures_begin_frame();
    ra_textures_get(key, &ready);
    TEST_CHECK(ready == 1);
  }
  TEST_CHECK(g_destroy_calls == 0);

  for (i = 129; i <= 256; ++i) {
    char key[32];
    snprintf(key, sizeof(key), "badge_%d", i);
    ra_textures_begin_frame();
    ra_textures_get(key, &ready);
    TEST_CHECK(ready == 1);
  }
  TEST_CHECK(g_destroy_calls == 0);

  ra_textures_begin_frame();
  ra_textures_get("badge_257", &ready);
  TEST_CHECK(ready == 1);
  TEST_CHECK(g_destroy_calls == 1);
  printf("[PASS] lru_cache_capacity_256_no_early_eviction\n");

  ra_textures_shutdown();
  printf("All texture cache tests passed!\n");
  return 0;
}
