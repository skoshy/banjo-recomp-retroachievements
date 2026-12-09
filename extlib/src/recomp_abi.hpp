#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#if defined(_WIN32)
#define RA_EXT_EXPORT __declspec(dllexport)
#else
#define RA_EXT_EXPORT __attribute__((visibility("default")))
#endif

// Exact ABI layout matching N64Recomp/include/recomp.h
typedef uint64_t recomp_gpr;

typedef union {
    double d;
    struct {
        float fl;
        float fh;
    };
    struct {
        uint32_t u32l;
        uint32_t u32h;
    };
    uint64_t u64;
} recomp_fpr;

typedef struct {
    recomp_gpr r0,  r1,  r2,  r3,  r4,  r5,  r6,  r7,
               r8,  r9,  r10, r11, r12, r13, r14, r15,
               r16, r17, r18, r19, r20, r21, r22, r23,
               r24, r25, r26, r27, r28, r29, r30, r31;
    recomp_fpr f0,  f1,  f2,  f3,  f4,  f5,  f6,  f7,
               f8,  f9,  f10, f11, f12, f13, f14, f15,
               f16, f17, f18, f19, f20, f21, f22, f23,
               f24, f25, f26, f27, f28, f29, f30, f31;
    uint64_t hi, lo;
    uint32_t* f_odd;
    uint32_t status_reg;
    uint8_t mips3_float_mode;
} recomp_context;

namespace ra::abi {

constexpr uint32_t kMipsKseg0Base = 0x80000000u;
constexpr uint32_t kMipsKseg0Limit = 0x90000000u; // 256 MB window inside 512 MB rdram

inline bool vaddr_to_phys(uint32_t vaddr, uint32_t size_needed, uint32_t& phys_out) {
    if (vaddr < kMipsKseg0Base || vaddr >= kMipsKseg0Limit) {
        return false;
    }
    uint32_t phys = vaddr - kMipsKseg0Base;
    if (phys > (kMipsKseg0Limit - kMipsKseg0Base) - size_needed) {
        return false;
    }
    phys_out = phys;
    return true;
}

template <int Index>
inline uint32_t arg_u32(const uint8_t* rdram, const recomp_context* ctx) {
    if constexpr (Index < 4) {
        return static_cast<uint32_t>((&ctx->r4)[Index]);
    } else {
        uint32_t sp_vaddr = static_cast<uint32_t>(ctx->r29) + static_cast<uint32_t>(Index * 4);
        uint32_t phys = 0;
        if (!vaddr_to_phys(sp_vaddr, 4, phys)) {
            return 0;
        }
        uint32_t val = 0;
        std::memcpy(&val, rdram + phys, sizeof(val));
        return val;
    }
}

template <int Index>
inline int32_t arg_s32(const uint8_t* rdram, const recomp_context* ctx) {
    return static_cast<int32_t>(arg_u32<Index>(rdram, ctx));
}

template <int Index>
inline uint32_t arg_ptr(const uint8_t* rdram, const recomp_context* ctx) {
    return arg_u32<Index>(rdram, ctx);
}

inline void ret_s32(recomp_context* ctx, int32_t val) {
    ctx->r2 = static_cast<recomp_gpr>(static_cast<int64_t>(val));
}

inline void ret_u32(recomp_context* ctx, uint32_t val) {
    ctx->r2 = static_cast<recomp_gpr>(static_cast<int64_t>(static_cast<int32_t>(val)));
}

inline uint8_t read_mips_u8(const uint8_t* rdram, uint32_t vaddr) {
    uint32_t phys = 0;
    if (!rdram || !vaddr_to_phys(vaddr, 1, phys)) {
        return 0;
    }
    return rdram[phys ^ 3u];
}

inline void write_mips_u8(uint8_t* rdram, uint32_t vaddr, uint8_t val) {
    uint32_t phys = 0;
    if (!rdram || !vaddr_to_phys(vaddr, 1, phys)) {
        return;
    }
    rdram[phys ^ 3u] = val;
}

inline uint32_t read_mips_u32(const uint8_t* rdram, uint32_t vaddr) {
    uint32_t phys = 0;
    if (!rdram || (vaddr & 3u) != 0 || !vaddr_to_phys(vaddr, 4, phys)) {
        return 0;
    }
    uint32_t val = 0;
    std::memcpy(&val, rdram + phys, sizeof(val));
    return val;
}

inline void write_mips_u32(uint8_t* rdram, uint32_t vaddr, uint32_t val) {
    uint32_t phys = 0;
    if (!rdram || (vaddr & 3u) != 0 || !vaddr_to_phys(vaddr, 4, phys)) {
        return;
    }
    std::memcpy(rdram + phys, &val, sizeof(val));
}

inline void write_mips_i32(uint8_t* rdram, uint32_t vaddr, int32_t val) {
    write_mips_u32(rdram, vaddr, static_cast<uint32_t>(val));
}

inline std::string read_mips_string(const uint8_t* rdram, uint32_t vaddr, size_t max_len = 1024) {
    if (!rdram || vaddr == 0) {
        return {};
    }
    uint32_t phys = 0;
    if (!vaddr_to_phys(vaddr, 1, phys)) {
        return {};
    }
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        uint32_t cur_phys = phys + static_cast<uint32_t>(i);
        if (cur_phys >= (kMipsKseg0Limit - kMipsKseg0Base)) {
            break;
        }
        char ch = static_cast<char>(rdram[cur_phys ^ 3u]);
        if (ch == '\0') {
            break;
        }
        out.push_back(ch);
    }
    return out;
}

inline void write_mips_string(uint8_t* rdram, uint32_t vaddr, size_t cap, const char* str) {
    if (!rdram || vaddr == 0 || cap == 0) {
        return;
    }
    uint32_t phys = 0;
    if (!vaddr_to_phys(vaddr, static_cast<uint32_t>(cap), phys)) {
        return;
    }
    const char* src = str ? str : "";
    size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; ++i) {
        rdram[(phys + static_cast<uint32_t>(i)) ^ 3u] = static_cast<uint8_t>(src[i]);
    }
    for (; i < cap; ++i) {
        rdram[(phys + static_cast<uint32_t>(i)) ^ 3u] = 0;
    }
}

inline void write_mips_bytes(uint8_t* rdram, uint32_t vaddr, const uint8_t* src, size_t len) {
    if (!rdram || !src || vaddr == 0 || len == 0) {
        return;
    }
    uint32_t phys = 0;
    if (!vaddr_to_phys(vaddr, static_cast<uint32_t>(len), phys)) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        rdram[(phys + static_cast<uint32_t>(i)) ^ 3u] = src[i];
    }
}

} // namespace ra::abi
