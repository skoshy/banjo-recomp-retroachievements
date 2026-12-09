#ifndef __RA_STR_H__
#define __RA_STR_H__

#include <PR/ultratypes.h>

static inline void ra_memzero(void* dst, u32 size) {
    u8* p = (u8*)dst;
    u32 i;
    for (i = 0; i < size; i++) {
        p[i] = 0;
    }
}

static inline void ra_memcpy_bytes(void* dst, const void* src, u32 size) {
    u8* d = (u8*)dst;
    const u8* s = (const u8*)src;
    u32 i;
    for (i = 0; i < size; i++) {
        d[i] = s[i];
    }
}

static inline u32 ra_strlen(const char* s) {
    u32 n = 0;
    if (!s) {
        return 0;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static inline s32 ra_strcmp(const char* a, const char* b) {
    u32 i = 0;
    if (!a && !b) {
        return 0;
    }
    if (!a) {
        return -1;
    }
    if (!b) {
        return 1;
    }
    while (a[i] != '\0' && b[i] != '\0') {
        if (a[i] != b[i]) {
            return (s32)((u8)a[i]) - (s32)((u8)b[i]);
        }
        i++;
    }
    return (s32)((u8)a[i]) - (s32)((u8)b[i]);
}

static inline void ra_strcpy_cap(char* dst, u32 cap, const char* src) {
    u32 i = 0;
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (i + 1 < cap && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static inline void ra_strcat_cap(char* dst, u32 cap, const char* src) {
    u32 dlen;
    u32 i = 0;
    if (!dst || cap == 0 || !src) {
        return;
    }
    dlen = ra_strlen(dst);
    if (dlen >= cap) {
        return;
    }
    while (dlen + i + 1 < cap && src[i] != '\0') {
        dst[dlen + i] = src[i];
        i++;
    }
    dst[dlen + i] = '\0';
}

static inline void ra_append_u32(char* dst, u32 cap, u32 val) {
    char rev[16];
    u32 rlen = 0;
    u32 dlen;
    if (!dst || cap == 0) {
        return;
    }
    if (val == 0) {
        ra_strcat_cap(dst, cap, "0");
        return;
    }
    while (val > 0 && rlen < 15) {
        rev[rlen++] = (char)('0' + (val % 10));
        val /= 10;
    }
    dlen = ra_strlen(dst);
    while (rlen > 0 && dlen + 1 < cap) {
        dst[dlen++] = rev[--rlen];
    }
    dst[dlen] = '\0';
}

static inline void ra_append_x100(char* dst, u32 cap, s32 x100) {
    u32 whole;
    u32 frac;
    if (x100 < 0) {
        ra_strcat_cap(dst, cap, "-");
        x100 = -x100;
    }
    whole = (u32)x100 / 100;
    frac = (u32)x100 % 100;
    ra_append_u32(dst, cap, whole);
    ra_strcat_cap(dst, cap, ".");
    if (frac < 10) {
        ra_strcat_cap(dst, cap, "0");
    }
    ra_append_u32(dst, cap, frac);
}

#endif /* __RA_STR_H__ */
