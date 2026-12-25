/* recomp_vu0.h: VU0 macro-mode operations and COP1 arithmetic as the EE
 * translation calls them. The rc_vu_* and rc_f* functions of recomp_ops.h
 * stay the definition, and what ee-interp runs: every operation here gives
 * the same bits under FTZ+DAZ or FZ, with the register-value building blocks
 * of recomp_vu1.h.
 *
 * need says what the emitter could not rule out for this one operation. */
#ifndef RECOMP_VU0_H
#define RECOMP_VU0_H

#include "recomp_vu1.h"

#define RC_NEED_FS 1    /* fs may hold exponent 255 */
#define RC_NEED_FT 2    /* the third operand may */
#define RC_NEED_ACC 4   /* acc may */
#define RC_NEED_FLAGS 8 /* something reads mac or status afterwards */

RC_INLINE rc_vf rc_v0_get(const Vu0State* vu, int n) {
    if (n != 0) return rc_vf_load(&vu->vf[n]);
    rc_vf v = rc_vf_vf00();
    RC_VF_OPAQUE(v);
    return v;
}
RC_INLINE rc_vf rc_v0_in(const Vu0State* vu, int n, int cap) {
    rc_vf v = rc_v0_get(vu, n);
    return cap ? rc_vf_cap(v) : v;
}
RC_INLINE rc_vf rc_v0_rhs(const Vu0State* vu, int ft, int sel, int cap) {
    if (sel == RC_VU_SRC_Q) {
        rc_vf q = rc_vf_splat(vu->q);
        return cap ? rc_vf_cap(q) : q;
    }
    rc_vf v = rc_v0_in(vu, ft, cap);
    return sel == RC_VU_SRC_VEC ? v : rc_vf_bc(v, sel);
}
RC_INLINE void rc_v0_set(Vu0State* vu, int fd, int mask, rc_vf v) {
    if (fd == 0) return;
    rc_vf_store(&vu->vf[fd], mask == 0xF ? v : rc_vf_blend(rc_vf_load(&vu->vf[fd]), v, mask));
}

/* Store the result of an FMAC, v before the cap. acc_dst as in rc_vu_fmac. */
RC_INLINE void rc_v0_commit(Vu0State* vu, int acc_dst, int fd, int mask, rc_vf v, int need) {
    if (need & RC_NEED_FLAGS) rc_vu_flags_commit(vu, rc_vf_mac(v, mask, 0xF));
    v = rc_vf_cap(v);
    if (acc_dst)
        rc_vf_store(&vu->acc, mask == 0xF ? v : rc_vf_blend(rc_vf_load(&vu->acc), v, mask));
    else
        rc_v0_set(vu, fd, mask, v);
}

/* kind and acc_dst as in rc_vu_fmac. */
RC_INLINE void rc_v0_fmac(Vu0State* vu, int kind, int acc_dst, int fd, int fs, int ft, int sel,
                          int mask, int need) {
    rc_vf x = rc_v0_in(vu, fs, need & RC_NEED_FS);
    /* x * 1.0f is x, and the add flushes a denormal x itself. */
    int one = kind >= 3 && ft == 0 && sel == 3;
    rc_vf p = kind < 2 || one ? x : rc_vf_mul(x, rc_v0_rhs(vu, ft, sel, need & RC_NEED_FT));
    rc_vf v;
    if (kind == 0) {
        v = rc_vf_add(x, rc_v0_rhs(vu, ft, sel, need & RC_NEED_FT));
    } else if (kind == 1) {
        v = rc_vf_sub(x, rc_v0_rhs(vu, ft, sel, need & RC_NEED_FT));
    } else if (kind == 2) {
        v = p;
    } else {
        rc_vf acc = rc_vf_load(&vu->acc);
        if (need & RC_NEED_ACC) acc = rc_vf_cap(acc);
        v = kind == 3 ? rc_vf_add(acc, p) : rc_vf_sub(acc, p);
    }
    rc_v0_commit(vu, acc_dst, fd, mask, v, need);
}

RC_INLINE rc_vf rc_v0_yzx(rc_vf v) {
#if defined(__aarch64__)
    return vcopyq_laneq_f32(vextq_f32(v, v, 1), 2, v, 0);
#else
    return _mm_shuffle_ps(v, v, 0xC9);
#endif
}
RC_INLINE rc_vf rc_v0_zxy(rc_vf v) {
#if defined(__aarch64__)
    return vcopyq_laneq_f32(vextq_f32(v, v, 3), 0, v, 2);
#else
    return _mm_shuffle_ps(v, v, 0xD2);
#endif
}
RC_INLINE rc_vf rc_v0_outer(const Vu0State* vu, int fs, int ft, int need) {
    return rc_vf_mul(rc_v0_yzx(rc_v0_in(vu, fs, need & RC_NEED_FS)),
                     rc_v0_zxy(rc_v0_in(vu, ft, need & RC_NEED_FT)));
}
RC_INLINE void rc_v0_opmula(Vu0State* vu, int fs, int ft, int need) {
    rc_v0_commit(vu, 1, 0, 0xE, rc_v0_outer(vu, fs, ft, need), need);
}
RC_INLINE void rc_v0_opmsub(Vu0State* vu, int fd, int fs, int ft, int need) {
    rc_vf acc = rc_vf_load(&vu->acc);
    if (need & RC_NEED_ACC) acc = rc_vf_cap(acc);
    rc_v0_commit(vu, 0, fd, 0xE, rc_vf_sub(acc, rc_v0_outer(vu, fs, ft, need)), need);
}

RC_INLINE void rc_v0_max(Vu0State* vu, int fd, int fs, int ft, int sel, int mask) {
    rc_v0_set(vu, fd, mask, rc_vf_max(rc_v0_get(vu, fs), rc_v0_rhs(vu, ft, sel, 0)));
}
RC_INLINE void rc_v0_mini(Vu0State* vu, int fd, int fs, int ft, int sel, int mask) {
    rc_v0_set(vu, fd, mask, rc_vf_min(rc_v0_get(vu, fs), rc_v0_rhs(vu, ft, sel, 0)));
}
RC_INLINE void rc_v0_ftoi(Vu0State* vu, int shift, int ft, int fs, int mask, int need) {
    rc_v0_set(vu, ft, mask, rc_vf_ftoi(rc_v0_in(vu, fs, need & RC_NEED_FS), shift));
}
RC_INLINE void rc_v0_itof(Vu0State* vu, int shift, int ft, int fs, int mask) {
    rc_v0_set(vu, ft, mask, rc_vf_itof(rc_v0_get(vu, fs), shift));
}
RC_INLINE void rc_v0_move(Vu0State* vu, int ft, int fs, int mask) {
    rc_v0_set(vu, ft, mask, rc_v0_get(vu, fs));
}
RC_INLINE void rc_v0_mr32(Vu0State* vu, int ft, int fs, int mask) {
    rc_v0_set(vu, ft, mask, rc_vf_rotate(rc_v0_get(vu, fs)));
}

RC_INLINE void rc_v0_div(Vu0State* vu, int fs, int fsf, int ft, int ftf, int need) {
    vu->q = rc_vf_div(&vu->status, rc_vf_lane(rc_v0_in(vu, fs, need & RC_NEED_FS), fsf),
                      rc_vf_lane(rc_v0_in(vu, ft, need & RC_NEED_FT), ftf));
}
RC_INLINE void rc_v0_sqrt(Vu0State* vu, int ft, int ftf, int need) {
    float b = rc_vf_lane(rc_v0_in(vu, ft, need & RC_NEED_FT), ftf);
    vu->status = rc_vf_qflags(vu->status, b < 0.0f ? 0x10u : 0u);
    vu->q = sqrtf(fabsf(b));
}
RC_INLINE void rc_v0_rsqrt(Vu0State* vu, int fs, int fsf, int ft, int ftf, int need) {
    vu->q = rc_vf_rsqrt(&vu->status, rc_vf_lane(rc_v0_in(vu, fs, need & RC_NEED_FS), fsf),
                        rc_vf_lane(rc_v0_in(vu, ft, need & RC_NEED_FT), ftf));
}
RC_INLINE void rc_v0_clipw(Vu0State* vu, int fs, int ft, int need) {
    vu->clip = rc_vf_clip(vu->clip, rc_v0_in(vu, fs, need & RC_NEED_FS),
                          rc_vf_abs(rc_vf_bc(rc_v0_in(vu, ft, need & RC_NEED_FT), 3)));
}

RC_INLINE void rc_v0_lqc2(Vu0State* vu, int ft, uint32_t addr) {
    uint8_t* p = rc_page(addr);
    if (p) {
        if (ft != 0) rc_vf_store(&vu->vf[ft], rc_vf_load(p + (addr & 0xFFF0)));
    } else {
        rc_u128 v = rt_mmio_read128(addr); /* read even for vf00 */
        if (ft != 0) vu->vf[ft] = v;
    }
}
RC_INLINE void rc_v0_sqc2(const Vu0State* vu, int fs, uint32_t addr) {
    uint8_t* p = rc_page(addr);
    if (p) rc_vf_store(p + (addr & 0xFFF0), rc_v0_get(vu, fs));
    else rt_mmio_write128(addr, rc_vu_vf(vu, fs));
}

/* ---- COP1 -------------------------------------------------------------- */

RC_INLINE float rc_fadd_n(float a, float b, int need) {
    return rc_fclamp((need & RC_NEED_FS ? rc_fin(a) : a) + (need & RC_NEED_FT ? rc_fin(b) : b));
}
RC_INLINE float rc_fsub_n(float a, float b, int need) {
    return rc_fclamp((need & RC_NEED_FS ? rc_fin(a) : a) - (need & RC_NEED_FT ? rc_fin(b) : b));
}
RC_INLINE float rc_fmul_n(float a, float b, int need) {
    return rc_fclamp((need & RC_NEED_FS ? rc_fin(a) : a) * (need & RC_NEED_FT ? rc_fin(b) : b));
}

#endif /* RECOMP_VU0_H */
