/* recomp_vu1.h: operations of the VU1 programs `icorecomp vu1` writes by
 * default. The VU1 section of recomp_ops.h stays the definition: every
 * operation here gives the same bits as its rc_vu1_*_scalar counterpart as
 * long as the thread runs with FTZ+DAZ (MXCSR) or FZ (FPCR), which main.cpp
 * sets. That is what lets denormal operands and results go without a
 * correction, and why the U flag, which needs a denormal result, is never
 * set.
 *
 * A register is a local rc_vf in the generated function. The emitter calls
 * rc_vf_cap on an operand only when it could not prove the lanes free of
 * exponent 255. */
#ifndef RECOMP_VU1_H
#define RECOMP_VU1_H

#include "recomp_ops.h"

#if defined(__aarch64__)
#include <arm_neon.h>
typedef float32x4_t rc_vf;
#define RC_VF_REG "w"
#elif defined(__SSE4_1__) || defined(_M_X64)
#include <smmintrin.h>
typedef __m128 rc_vf;
#define RC_VF_REG "x"
#else
#error "generated VU1 code needs NEON or SSE4.1 (-msse4.1)"
#endif

/* The compiler folds x * 1.0f to x and x - 0.0f to x, which drops the flush
 * of a denormal x. Constant operands have to stay opaque to it. */
#if defined(__GNUC__)
#define RC_VF_OPAQUE(v) __asm__("" : "+" RC_VF_REG(v))
#else
#define RC_VF_OPAQUE(v) ((void)0)
#endif

#if defined(__aarch64__)

RC_INLINE rc_vf rc_vf_load(const void* p) {
    return vreinterpretq_f32_u8(vld1q_u8((const uint8_t*)p));
}
RC_INLINE void rc_vf_store(void* p, rc_vf v) {
    vst1q_u8((uint8_t*)p, vreinterpretq_u8_f32(v));
}
RC_INLINE rc_vf rc_vf_vf00(void) {
    const float32x4_t v = {0.0f, 0.0f, 0.0f, 1.0f};
    return v;
}
RC_INLINE rc_vf rc_vf_splat(float f) { return vdupq_n_f32(f); }
RC_INLINE rc_vf rc_vf_splat_bits(uint32_t b) {
    return vreinterpretq_f32_u32(vdupq_n_u32(b));
}
RC_INLINE uint32x4_t rc_vf_weights(uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    const uint32x4_t v = {x, y, z, w};
    return v;
}
RC_INLINE float rc_vf_lane(rc_vf v, int lane) {
    switch (lane) {
    case 0: return vgetq_lane_f32(v, 0);
    case 1: return vgetq_lane_f32(v, 1);
    case 2: return vgetq_lane_f32(v, 2);
    default: return vgetq_lane_f32(v, 3);
    }
}
RC_INLINE rc_vf rc_vf_bc(rc_vf v, int lane) {
    switch (lane) {
    case 0: return vdupq_laneq_f32(v, 0);
    case 1: return vdupq_laneq_f32(v, 1);
    case 2: return vdupq_laneq_f32(v, 2);
    default: return vdupq_laneq_f32(v, 3);
    }
}
RC_INLINE rc_vf rc_vf_rotate(rc_vf v) { return vextq_f32(v, v, 1); }

/* Lanes of n where the dest mask (x = 8) is set, lanes of o elsewhere. */
RC_INLINE rc_vf rc_vf_blend(rc_vf o, rc_vf n, int mask) {
    switch (mask) {
    case 0xF: return n;
    case 0x8: return vcopyq_laneq_f32(o, 0, n, 0);
    case 0x4: return vcopyq_laneq_f32(o, 1, n, 1);
    case 0x2: return vcopyq_laneq_f32(o, 2, n, 2);
    case 0x1: return vcopyq_laneq_f32(o, 3, n, 3);
    case 0x7: return vcopyq_laneq_f32(n, 0, o, 0);
    case 0xB: return vcopyq_laneq_f32(n, 1, o, 1);
    case 0xD: return vcopyq_laneq_f32(n, 2, o, 2);
    case 0xE: return vcopyq_laneq_f32(n, 3, o, 3);
    case 0xC: return vcombine_f32(vget_low_f32(n), vget_high_f32(o));
    case 0x3: return vcombine_f32(vget_low_f32(o), vget_high_f32(n));
    default:
        return vbslq_f32(rc_vf_weights(mask & 8 ? ~0u : 0u, mask & 4 ? ~0u : 0u,
                                       mask & 2 ? ~0u : 0u, mask & 1 ? ~0u : 0u), n, o);
    }
}

RC_INLINE rc_vf rc_vf_add(rc_vf a, rc_vf b) { return vaddq_f32(a, b); }
RC_INLINE rc_vf rc_vf_sub(rc_vf a, rc_vf b) { return vsubq_f32(a, b); }
RC_INLINE rc_vf rc_vf_mul(rc_vf a, rc_vf b) { return vmulq_f32(a, b); }
RC_INLINE rc_vf rc_vf_abs(rc_vf a) {
    return vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(a), vdupq_n_u32(0x7FFFFFFFu)));
}

RC_INLINE rc_vf rc_vf_smin(rc_vf a, rc_vf b) {
    return vreinterpretq_f32_s32(vminq_s32(vreinterpretq_s32_f32(a), vreinterpretq_s32_f32(b)));
}
RC_INLINE rc_vf rc_vf_smax(rc_vf a, rc_vf b) {
    return vreinterpretq_f32_s32(vmaxq_s32(vreinterpretq_s32_f32(a), vreinterpretq_s32_f32(b)));
}
RC_INLINE rc_vf rc_vf_umin(rc_vf a, rc_vf b) {
    return vreinterpretq_f32_u32(vminq_u32(vreinterpretq_u32_f32(a), vreinterpretq_u32_f32(b)));
}
/* The bijection of rc_vu_smkey, which is its own inverse. */
RC_INLINE rc_vf rc_vf_key(rc_vf a) {
    int32x4_t s = vreinterpretq_s32_f32(a);
    return vreinterpretq_f32_s32(veorq_s32(
        s, vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(s, 31)), 1))));
}

/* fcvtzs with fraction bits scales exactly and saturates on both sides. */
RC_INLINE rc_vf rc_vf_ftoi(rc_vf a, int shift) {
    int32x4_t r;
    switch (shift) {
    case 0: r = vcvtq_s32_f32(a); break;
    case 4: r = vcvtq_n_s32_f32(a, 4); break;
    case 12: r = vcvtq_n_s32_f32(a, 12); break;
    default: r = vcvtq_n_s32_f32(a, 15); break;
    }
    return vreinterpretq_f32_s32(r);
}
RC_INLINE rc_vf rc_vf_itof(rc_vf a, int shift) {
    int32x4_t s = vreinterpretq_s32_f32(a);
    switch (shift) {
    case 0: return vcvtq_f32_s32(s);
    case 4: return vcvtq_n_f32_s32(s, 4);
    case 12: return vcvtq_n_f32_s32(s, 12);
    default: return vcvtq_n_f32_s32(s, 15);
    }
}

RC_INLINE uint32_t rc_vf_clip(uint32_t clip, rc_vf a, rc_vf w) {
    uint32x4_t gt = vcgtq_f32(a, w);
    uint32x4_t lt = vcltq_f32(a, vnegq_f32(w));
    return ((clip << 6) |
            vaddvq_u32(vorrq_u32(vandq_u32(gt, rc_vf_weights(1, 4, 16, 0)),
                                 vandq_u32(lt, rc_vf_weights(2, 8, 32, 0))))) & 0xFFFFFFu;
}

#else /* SSE4.1 */

RC_INLINE rc_vf rc_vf_load(const void* p) { return _mm_loadu_ps((const float*)p); }
RC_INLINE void rc_vf_store(void* p, rc_vf v) { _mm_storeu_ps((float*)p, v); }
RC_INLINE rc_vf rc_vf_vf00(void) { return _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f); }
RC_INLINE rc_vf rc_vf_splat(float f) { return _mm_set1_ps(f); }
RC_INLINE rc_vf rc_vf_splat_bits(uint32_t b) {
    return _mm_castsi128_ps(_mm_set1_epi32((int)b));
}
RC_INLINE rc_vf rc_vf_bc(rc_vf v, int lane) {
    switch (lane) {
    case 0: return _mm_shuffle_ps(v, v, 0x00);
    case 1: return _mm_shuffle_ps(v, v, 0x55);
    case 2: return _mm_shuffle_ps(v, v, 0xAA);
    default: return _mm_shuffle_ps(v, v, 0xFF);
    }
}
RC_INLINE float rc_vf_lane(rc_vf v, int lane) { return _mm_cvtss_f32(rc_vf_bc(v, lane)); }
RC_INLINE rc_vf rc_vf_rotate(rc_vf v) { return _mm_shuffle_ps(v, v, 0x39); }

/* Lanes of n where the dest mask (x = 8) is set, lanes of o elsewhere. */
RC_INLINE rc_vf rc_vf_blend(rc_vf o, rc_vf n, int mask) {
#define RC_VF_BLEND(m) \
    case m: return _mm_blend_ps(o, n, ((m & 8) >> 3) | ((m & 4) >> 1) | ((m & 2) << 1) | ((m & 1) << 3))
    switch (mask) {
        RC_VF_BLEND(0x1); RC_VF_BLEND(0x2); RC_VF_BLEND(0x3); RC_VF_BLEND(0x4);
        RC_VF_BLEND(0x5); RC_VF_BLEND(0x6); RC_VF_BLEND(0x7); RC_VF_BLEND(0x8);
        RC_VF_BLEND(0x9); RC_VF_BLEND(0xA); RC_VF_BLEND(0xB); RC_VF_BLEND(0xC);
        RC_VF_BLEND(0xD); RC_VF_BLEND(0xE);
    case 0: return o;
    default: return n;
    }
#undef RC_VF_BLEND
}

RC_INLINE rc_vf rc_vf_add(rc_vf a, rc_vf b) { return _mm_add_ps(a, b); }
RC_INLINE rc_vf rc_vf_sub(rc_vf a, rc_vf b) { return _mm_sub_ps(a, b); }
RC_INLINE rc_vf rc_vf_mul(rc_vf a, rc_vf b) { return _mm_mul_ps(a, b); }
RC_INLINE rc_vf rc_vf_abs(rc_vf a) { return _mm_and_ps(a, rc_vf_splat_bits(0x7FFFFFFFu)); }

RC_INLINE rc_vf rc_vf_smin(rc_vf a, rc_vf b) {
    return _mm_castsi128_ps(_mm_min_epi32(_mm_castps_si128(a), _mm_castps_si128(b)));
}
RC_INLINE rc_vf rc_vf_smax(rc_vf a, rc_vf b) {
    return _mm_castsi128_ps(_mm_max_epi32(_mm_castps_si128(a), _mm_castps_si128(b)));
}
RC_INLINE rc_vf rc_vf_umin(rc_vf a, rc_vf b) {
    return _mm_castsi128_ps(_mm_min_epu32(_mm_castps_si128(a), _mm_castps_si128(b)));
}
/* The bijection of rc_vu_smkey, which is its own inverse. */
RC_INLINE rc_vf rc_vf_key(rc_vf a) {
    return _mm_castsi128_ps(rc_vu_smkey(_mm_castps_si128(a)));
}

RC_INLINE rc_vf rc_vf_ftoi(rc_vf a, int shift) {
    /* See rc_vu1_ftoi_calc: only the positive side of cvttps2dq differs. */
    __m128 g = shift ? _mm_mul_ps(a, _mm_set1_ps((float)(1 << shift))) : a;
    __m128i sat = _mm_castps_si128(_mm_cmpge_ps(g, _mm_set1_ps(2147483648.0f)));
    return _mm_castsi128_ps(_mm_xor_si128(sat, _mm_cvttps_epi32(g)));
}
RC_INLINE rc_vf rc_vf_itof(rc_vf a, int shift) {
    return _mm_div_ps(_mm_cvtepi32_ps(_mm_castps_si128(a)), _mm_set1_ps((float)(1 << shift)));
}

RC_INLINE uint32_t rc_vf_clip(uint32_t clip, rc_vf a, rc_vf w) {
    uint32_t gt = (uint32_t)_mm_movemask_ps(_mm_cmpgt_ps(a, w));
    uint32_t lt = (uint32_t)_mm_movemask_ps(
        _mm_cmplt_ps(a, _mm_xor_ps(w, rc_vf_splat_bits(0x80000000u))));
    uint32_t j = (gt & 1) | ((gt & 2) << 1) | ((gt & 4) << 2) |
                 ((lt & 1) << 1) | ((lt & 2) << 2) | ((lt & 4) << 3);
    return ((clip << 6) | j) & 0xFFFFFFu;
}

#endif

/* Exponent 255 to sign | FMAX, everything else unchanged. As a signed word a
 * negative float is below every positive one, so the first min only touches
 * positive patterns; as an unsigned word it is above, so the second only
 * touches negative ones. */
RC_INLINE rc_vf rc_vf_cap(rc_vf v) {
    return rc_vf_umin(rc_vf_smin(v, rc_vf_splat_bits(0x7F7FFFFFu)),
                      rc_vf_splat_bits(0xFF7FFFFFu));
}

RC_INLINE rc_vf rc_vf_max(rc_vf a, rc_vf b) {
    return rc_vf_key(rc_vf_smax(rc_vf_key(a), rc_vf_key(b)));
}
RC_INLINE rc_vf rc_vf_min(rc_vf a, rc_vf b) {
    return rc_vf_key(rc_vf_smin(rc_vf_key(a), rc_vf_key(b)));
}

/* MAC bits of the result v, before rc_vf_cap: the cap changes neither its
 * sign nor whether it is zero. want uses the status bit order (Z 1, S 2,
 * U 4, O 8); the other nibbles read 0. */
RC_INLINE uint32_t rc_vf_mac(rc_vf v, int mask, int want) {
#if defined(__aarch64__)
    const uint32x4_t lanes = rc_vf_weights((uint32_t)mask & 8, (uint32_t)mask & 4,
                                           (uint32_t)mask & 2, (uint32_t)mask & 1);
    const uint32x4_t mag = vshlq_n_u32(vreinterpretq_u32_f32(v), 1);
    uint32x4_t m = vdupq_n_u32(0);
    if (want & 1) m = vandq_u32(vceqzq_u32(mag), lanes);
    if (want & 2)
        m = vorrq_u32(m, vandq_u32(vcltzq_s32(vreinterpretq_s32_f32(v)), vshlq_n_u32(lanes, 4)));
    if (want & 8)
        m = vorrq_u32(m, vandq_u32(vcgeq_u32(mag, vdupq_n_u32(0xFF000000u)),
                                   vshlq_n_u32(lanes, 12)));
    return vaddvq_u32(m);
#else
    const __m128i exp = _mm_set1_epi32((int)0xFF000000u);
    const __m128i b = _mm_shuffle_epi32(_mm_castps_si128(v), 0x1B); /* x at movemask bit 3 */
    const __m128i mag = _mm_slli_epi32(b, 1);
    uint32_t z = 0, s = 0, o = 0;
    if (want & 1)
        z = (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(mag, _mm_setzero_si128())));
    if (want & 2) s = (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(b));
    if (want & 8)
        o = (uint32_t)_mm_movemask_ps(
            _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(mag, exp), exp)));
    return (z & (uint32_t)mask) | (s & (uint32_t)mask) << 4 | (o & (uint32_t)mask) << 12;
#endif
}

/* Status with its ZSUO bits taken from mac. The sticky copies (0x3C0) are
 * left alone: no program reads them, which the emitter checks. */
RC_INLINE uint32_t rc_vf_status(uint32_t st, uint32_t mac) {
    return (st & 0xFF0u) | ((mac & 0x000Fu) ? 1u : 0u) | ((mac & 0x00F0u) ? 2u : 0u) |
           ((mac & 0xF000u) ? 8u : 0u);
}

RC_INLINE uint32_t rc_vf_qflags(uint32_t st, uint32_t idbits) {
    return (st & ~0x030u) | idbits | (idbits << 6);
}
RC_INLINE float rc_vf_qsat(float a, float b) {
    return rc_bits2f(((rc_f2bits(a) ^ rc_f2bits(b)) & 0x80000000u) | RC_PS2_FMAX_BITS);
}
RC_INLINE float rc_vf_qcap(float q) {
    const float fmax = rc_bits2f(RC_PS2_FMAX_BITS);
    q = q > fmax ? fmax : q;
    return q < -fmax ? -fmax : q;
}
/* a and b are free of exponent 255. */
RC_INLINE float rc_vf_div(uint32_t* st, float a, float b) {
    if (b == 0.0f) {
        *st = rc_vf_qflags(*st, a == 0.0f ? 0x10u : 0x20u);
        return rc_vf_qsat(a, b);
    }
    *st = rc_vf_qflags(*st, 0);
    return rc_vf_qcap(a / b);
}
RC_INLINE float rc_vf_rsqrt(uint32_t* st, float a, float b) {
    if (b == 0.0f) {
        *st = rc_vf_qflags(*st, a == 0.0f ? 0x10u : 0x20u);
        return rc_vf_qsat(a, b);
    }
    *st = rc_vf_qflags(*st, b < 0.0f ? 0x10u : 0u);
    return rc_vf_qcap(a / sqrtf(fabsf(b)));
}

RC_INLINE rc_vf rc_vf_lq(const Vu1State* vu, uint32_t qw) {
    return rc_vf_load(vu->mem + rc_vu1_qwaddr(qw));
}
RC_INLINE void rc_vf_sq(Vu1State* vu, rc_vf v, int mask, uint32_t qw) {
    uint8_t* p = vu->mem + rc_vu1_qwaddr(qw);
    int i;
    if (mask == 0xF) {
        rc_vf_store(p, v);
        return;
    }
    for (i = 0; i < 4; i++) {
        float f = rc_vf_lane(v, i);
        if (mask & (8 >> i)) memcpy(p + 4 * i, &f, 4);
    }
}

#endif /* RECOMP_VU1_H */
