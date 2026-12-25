/* hw/ipu_kernels.h: the IPU's arithmetic on SSE2 and NEON, and the lookup
 * tables of its variable-length codes. Everything here gives the bits the
 * scalar definitions in ipu_selftest.cpp give; that test compares them.
 *
 * The IDCT stays in double precision and adds in the order of the plain
 * matrix product: its results land on exact halves often enough that any
 * other arithmetic would round some of them the other way. What it saves is
 * the zeros, which add nothing. Build with -ffp-contract=off. */
#ifndef ICORECOMP_HW_IPU_KERNELS_H
#define ICORECOMP_HW_IPU_KERNELS_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#ifdef _MSC_VER
#include <cstdlib>
#endif

#if defined(__aarch64__)
#include <arm_neon.h>
#else
#include <emmintrin.h>
#endif

inline uint64_t ipu_load_be64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
#if defined(_MSC_VER) && !defined(__clang__)
    return _byteswap_uint64(v);
#else
    return __builtin_bswap64(v);
#endif
}

/* ---- variable-length codes ----------------------------------------------- */

struct IpuVlc {
    uint16_t code;
    uint8_t len;
    int16_t val;
};

/* Index of the entry each kBits-bit window starts with, 0xFF for none. A code
 * that is a prefix of another stops the build, here and below. */
template <int kBits>
struct IpuVlcLookup {
    uint8_t idx[1 << kBits];
};
template <int kBits, size_t N>
constexpr IpuVlcLookup<kBits> ipu_vlc_lookup(const IpuVlc (&tab)[N]) {
    IpuVlcLookup<kBits> t{};
    for (int i = 0; i < (1 << kBits); ++i) t.idx[i] = 0xFF;
    for (size_t e = 0; e < N; ++e) {
        const int sh = kBits - tab[e].len;
        for (int i = 0; i < (1 << sh); ++i) {
            uint8_t& at = t.idx[(tab[e].code << sh) + i];
            if (at != 0xFF) throw "overlapping codes";
            at = (uint8_t)e;
        }
    }
    return t;
}

/* B-14/B-15 DCT coefficient codes. run 64 = end of block, 65 = escape. */
struct IpuDctVlc {
    uint16_t code;
    uint8_t len;
    uint8_t run;
    uint8_t level;
};

struct IpuDctEntry {
    uint8_t len, run, level; /* len 0: no such code */
};
/* Every code longer than 8 bits starts with five zeros, so a 16-bit window
 * below 2048 indexes `low` whole and any other is settled by its top byte. */
struct IpuDctLookup {
    IpuDctEntry high[256];
    IpuDctEntry low[2048];
    const IpuDctEntry& at(uint32_t window16) const {
        return window16 < 2048 ? low[window16] : high[window16 >> 8];
    }
};
template <size_t N>
constexpr IpuDctLookup ipu_dct_lookup(const IpuDctVlc (&tab)[N]) {
    IpuDctLookup t{};
    for (size_t e = 0; e < N; ++e) {
        const IpuDctEntry v{tab[e].len, tab[e].run, tab[e].level};
        const uint32_t first = (uint32_t)tab[e].code << (16 - tab[e].len);
        const uint32_t n = 1u << (16 - tab[e].len);
        for (uint32_t w = first; w < first + n; w += w < 2048 ? 1 : 256) {
            IpuDctEntry& at = w < 2048 ? t.low[w] : t.high[w >> 8];
            if (at.len || (w >= 2048 && v.len > 8)) throw "overlapping codes";
            at = v;
        }
    }
    return t;
}

/* ---- IDCT ---------------------------------------------------------------- */

struct IpuIdct {
    alignas(16) double m[8][8]; /* [u][x] = C(u)/2 * cos((2x+1)u pi / 16) */
    IpuIdct() {
        for (int u = 0; u < 8; ++u) {
            const double cu = u == 0 ? 1.0 / std::sqrt(2.0) : 1.0;
            for (int x = 0; x < 8; ++x)
                m[u][x] = 0.5 * cu * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
        }
    }
};

#if defined(__aarch64__)
typedef float64x2_t ipu_f64x2;
inline ipu_f64x2 ipu_f64_load(const double* p) { return vld1q_f64(p); }
inline void ipu_f64_store(double* p, ipu_f64x2 v) { vst1q_f64(p, v); }
inline ipu_f64x2 ipu_f64_zero() { return vdupq_n_f64(0.0); }
inline ipu_f64x2 ipu_f64_madd(ipu_f64x2 s, ipu_f64x2 a, double b) {
    return vaddq_f64(s, vmulq_n_f64(a, b));
}
/* Eight doubles to int16 lanes, halves away from zero like std::lround. */
inline int16x8_t ipu_round8(const ipu_f64x2 v[4]) {
    const int32x4_t lo = vcombine_s32(vmovn_s64(vcvtaq_s64_f64(v[0])), vmovn_s64(vcvtaq_s64_f64(v[1])));
    const int32x4_t hi = vcombine_s32(vmovn_s64(vcvtaq_s64_f64(v[2])), vmovn_s64(vcvtaq_s64_f64(v[3])));
    return vcombine_s16(vqmovn_s32(lo), vqmovn_s32(hi));
}
inline void ipu_store_row(int16_t* dst, int16x8_t v, int lo) {
    vst1q_s16(dst, vminq_s16(vmaxq_s16(v, vdupq_n_s16((int16_t)lo)), vdupq_n_s16(255)));
}
#else
typedef __m128d ipu_f64x2;
inline ipu_f64x2 ipu_f64_load(const double* p) { return _mm_load_pd(p); }
inline void ipu_f64_store(double* p, ipu_f64x2 v) { _mm_store_pd(p, v); }
inline ipu_f64x2 ipu_f64_zero() { return _mm_setzero_pd(); }
inline ipu_f64x2 ipu_f64_madd(ipu_f64x2 s, ipu_f64x2 a, double b) {
    return _mm_add_pd(s, _mm_mul_pd(a, _mm_set1_pd(b)));
}
/* Eight doubles to int16 lanes, halves away from zero like std::lround: the
 * largest double below 0.5, with the sign of the operand, then truncation. */
inline __m128i ipu_round8(const ipu_f64x2 v[4]) {
    const __m128d sign = _mm_set1_pd(-0.0), half = _mm_set1_pd(0.49999999999999994);
    __m128i r[4];
    for (int i = 0; i < 4; ++i)
        r[i] = _mm_cvttpd_epi32(_mm_add_pd(v[i], _mm_or_pd(half, _mm_and_pd(v[i], sign))));
    return _mm_packs_epi32(_mm_unpacklo_epi64(r[0], r[1]), _mm_unpacklo_epi64(r[2], r[3]));
}
inline void ipu_store_row(int16_t* dst, __m128i v, int lo) {
    v = _mm_min_epi16(_mm_max_epi16(v, _mm_set1_epi16((int16_t)lo)), _mm_set1_epi16(255));
    _mm_storeu_si128((__m128i*)dst, v);
}
#endif

/* One 8x8 block to rows of int16 `stride` elements apart, clamped to
 * [lo, 255]. Bit 8 * v + u of `written` says in[v * 8 + u] may be nonzero. */
inline void ipu_idct_store(const IpuIdct& t, const int16_t in[64], uint64_t written, int lo,
                           int16_t* dst, ptrdiff_t stride) {
    alignas(16) double tmp[8][8];
    int rows[8], n = 0;
    for (int v = 0; v < 8; ++v) {
        const uint32_t bits = (uint32_t)(written >> (8 * v)) & 0xFF;
        if (!bits) continue;
        ipu_f64x2 s0 = ipu_f64_zero(), s1 = s0, s2 = s0, s3 = s0;
        for (int u = 0; u < 8; ++u) {
            if (!((bits >> u) & 1)) continue;
            const double c = in[v * 8 + u];
            s0 = ipu_f64_madd(s0, ipu_f64_load(&t.m[u][0]), c);
            s1 = ipu_f64_madd(s1, ipu_f64_load(&t.m[u][2]), c);
            s2 = ipu_f64_madd(s2, ipu_f64_load(&t.m[u][4]), c);
            s3 = ipu_f64_madd(s3, ipu_f64_load(&t.m[u][6]), c);
        }
        ipu_f64_store(&tmp[v][0], s0);
        ipu_f64_store(&tmp[v][2], s1);
        ipu_f64_store(&tmp[v][4], s2);
        ipu_f64_store(&tmp[v][6], s3);
        rows[n++] = v;
    }
    for (int y = 0; y < 8; ++y) {
        ipu_f64x2 s[4] = {ipu_f64_zero(), ipu_f64_zero(), ipu_f64_zero(), ipu_f64_zero()};
        for (int k = 0; k < n; ++k) {
            const int v = rows[k];
            const double c = t.m[v][y];
            for (int i = 0; i < 4; ++i) s[i] = ipu_f64_madd(s[i], ipu_f64_load(&tmp[v][2 * i]), c);
        }
        ipu_store_row(dst + y * stride, ipu_round8(s), lo);
    }
}

/* A block with only its DC coefficient is dc / 8 everywhere. */
inline void ipu_dc_store(int dc, int lo, int16_t* dst, ptrdiff_t stride) {
    int v = dc >= 0 ? (dc + 4) >> 3 : -((4 - dc) >> 3);
    v = v < lo ? lo : (v > 255 ? 255 : v);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) dst[y * stride + x] = (int16_t)v;
}

/* ---- CSC ----------------------------------------------------------------- */

/* CSC input layout (RAW8), 384 bytes. */
struct IpuMacroBlock8 {
    uint8_t y[16][16];
    uint8_t cb[8][8];
    uint8_t cr[8][8];
};

/* Documented integer BT.601 conversion of the IPU (EE User's Manual):
 * Y coefficient 0x95, R/Cr 0xCC, G/Cr -0x68, G/Cb -0x32, B/Cb 0x102,
 * biases 16 (Y) and 128 (C), >>6 then rounded >>1. Alpha is 0x80 before
 * thresholding: a pixel whose three components are below th0 becomes zero,
 * below th1 gets alpha 0x40. 0x102 * cb leaves 16 bits, so B/Cb is computed
 * as 4 * cb + (cb >> 5), which is the same number. */
inline void ipu_csc_mb(const IpuMacroBlock8& mb, uint16_t th0, uint16_t th1, uint8_t* out) {
#if defined(__aarch64__)
    const int16x8_t t0 = vdupq_n_s16((int16_t)th0), t1 = vdupq_n_s16((int16_t)th1);
    for (int yy = 0; yy < 16; ++yy) {
        const uint8x16_t ylev = vqsubq_u8(vld1q_u8(mb.y[yy]), vdupq_n_u8(16));
        const int16x8_t lum[2] = {
            vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vget_low_u8(ylev), vdup_n_u8(0x95)), 6)),
            vreinterpretq_s16_u16(vshrq_n_u16(vmull_u8(vget_high_u8(ylev), vdup_n_u8(0x95)), 6))};
        const int16x8_t cr = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(mb.cr[yy >> 1]), vdup_n_u8(128)));
        const int16x8_t cb = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(mb.cb[yy >> 1]), vdup_n_u8(128)));
        const int16x8_t rc = vshrq_n_s16(vmulq_n_s16(cr, 0xCC), 6);
        const int16x8_t gc = vaddq_s16(vshrq_n_s16(vmulq_n_s16(cr, -0x68), 6),
                                       vshrq_n_s16(vmulq_n_s16(cb, -0x32), 6));
        const int16x8_t bc = vaddq_s16(vshlq_n_s16(cb, 2), vshrq_n_s16(cb, 5));
        const int16x8x2_t r2 = vzipq_s16(rc, rc), g2 = vzipq_s16(gc, gc), b2 = vzipq_s16(bc, bc);
        for (int h = 0; h < 2; ++h) {
            uint8x8x4_t px;
            px.val[0] = vqrshrun_n_s16(vaddq_s16(lum[h], r2.val[h]), 1);
            px.val[1] = vqrshrun_n_s16(vaddq_s16(lum[h], g2.val[h]), 1);
            px.val[2] = vqrshrun_n_s16(vaddq_s16(lum[h], b2.val[h]), 1);
            px.val[3] = vdup_n_u8(0x80);
            if (th0 | th1) {
                const int16x8_t top = vreinterpretq_s16_u16(
                    vmovl_u8(vmax_u8(vmax_u8(px.val[0], px.val[1]), px.val[2])));
                const uint8x8_t zero = vmovn_u16(vcltq_s16(top, t0));
                const uint8x8_t low = vmovn_u16(vcltq_s16(top, t1));
                px.val[3] = vbsl_u8(low, vdup_n_u8(0x40), px.val[3]);
                for (int i = 0; i < 4; ++i) px.val[i] = vbic_u8(px.val[i], zero);
            }
            vst4_u8(out + yy * 64 + h * 32, px);
        }
    }
#else
    const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi16(1), bias = _mm_set1_epi16(128);
    const __m128i t0 = _mm_set1_epi16((int16_t)th0), t1 = _mm_set1_epi16((int16_t)th1);
    for (int yy = 0; yy < 16; ++yy) {
        const __m128i ylev = _mm_subs_epu8(_mm_loadu_si128((const __m128i*)mb.y[yy]), _mm_set1_epi8(16));
        const __m128i ky = _mm_set1_epi16(0x95);
        const __m128i lum[2] = {_mm_srli_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(ylev, zero), ky), 6),
                                _mm_srli_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(ylev, zero), ky), 6)};
        const __m128i cr = _mm_sub_epi16(
            _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)mb.cr[yy >> 1]), zero), bias);
        const __m128i cb = _mm_sub_epi16(
            _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)mb.cb[yy >> 1]), zero), bias);
        const __m128i rc = _mm_srai_epi16(_mm_mullo_epi16(cr, _mm_set1_epi16(0xCC)), 6);
        const __m128i gc = _mm_add_epi16(_mm_srai_epi16(_mm_mullo_epi16(cr, _mm_set1_epi16(-0x68)), 6),
                                         _mm_srai_epi16(_mm_mullo_epi16(cb, _mm_set1_epi16(-0x32)), 6));
        const __m128i bc = _mm_add_epi16(_mm_slli_epi16(cb, 2), _mm_srai_epi16(cb, 5));
        for (int h = 0; h < 2; ++h) {
            const __m128i base = _mm_add_epi16(lum[h], one);
            const __m128i r = h ? _mm_unpackhi_epi16(rc, rc) : _mm_unpacklo_epi16(rc, rc);
            const __m128i g = h ? _mm_unpackhi_epi16(gc, gc) : _mm_unpacklo_epi16(gc, gc);
            const __m128i b = h ? _mm_unpackhi_epi16(bc, bc) : _mm_unpacklo_epi16(bc, bc);
            __m128i r8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(base, r), 1), zero);
            __m128i g8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(base, g), 1), zero);
            __m128i b8 = _mm_packus_epi16(_mm_srai_epi16(_mm_add_epi16(base, b), 1), zero);
            __m128i a8 = _mm_set1_epi8((char)0x80);
            if (th0 | th1) {
                const __m128i top = _mm_unpacklo_epi8(_mm_max_epu8(_mm_max_epu8(r8, g8), b8), zero);
                const __m128i black = _mm_packs_epi16(_mm_cmplt_epi16(top, t0), zero);
                const __m128i low = _mm_packs_epi16(_mm_cmplt_epi16(top, t1), zero);
                a8 = _mm_xor_si128(a8, _mm_and_si128(low, _mm_set1_epi8((char)0xC0)));
                r8 = _mm_andnot_si128(black, r8);
                g8 = _mm_andnot_si128(black, g8);
                b8 = _mm_andnot_si128(black, b8);
                a8 = _mm_andnot_si128(black, a8);
            }
            const __m128i rg = _mm_unpacklo_epi8(r8, g8), ba = _mm_unpacklo_epi8(b8, a8);
            __m128i* p = (__m128i*)(out + yy * 64 + h * 32);
            _mm_storeu_si128(p, _mm_unpacklo_epi16(rg, ba));
            _mm_storeu_si128(p + 1, _mm_unpackhi_epi16(rg, ba));
        }
    }
#endif
}

#endif
