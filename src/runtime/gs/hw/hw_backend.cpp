/* gs/hw/hw_backend.cpp: the GS on a hardware rasteriser, API independent.
 *
 * Three ideas carry it; docs/technical-notes.md has the survey they come from.
 *
 *   Ownership. Every 256-byte block of local memory belongs to the CPU copy,
 *   to one host upload still in linear form, or to one render target. A
 *   texture fetch asks the owner of its first block where the pixels are, and
 *   an upload is only swizzled into local memory if something reads it in
 *   another shape than it came in.
 *
 *   Content. A texture is named by the hash of its uploads and palette, so
 *   the game streaming the same texture through the same 1 MiB window every
 *   frame costs one hash and no GPU traffic.
 *
 *   Native coordinates. Vertices stay in GS pixels and the targets are larger
 *   than the GS's by a factor the shaders never see. Two targets may have
 *   different factors: the display buffer is half as tall as the drawing one.
 */
#include "hw_backend.h"

#include "../render/gif_decode.h"
#include "../render/gs_clut.h"
#include "../render/gs_crtc.h"
#include "../render/gs_regs.h"
#include "../render/gs_vram.h"

#include "../../runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>

using namespace gsr;

namespace gshw {
namespace {

#define WARN_ONCE(...)                                      \
    do {                                                    \
        static bool said = false;                           \
        if (!said) { said = true; rt_log_warn("gshw", __VA_ARGS__); } \
    } while (0)

constexpr uint32_t kBlocks = GS_VRAM_BLOCKS;
constexpr uint32_t kBlockMask = GS_VRAM_BLOCKS - 1;
constexpr float kZScale = 1.0f / 4294967296.0f;
constexpr size_t kTextureBudget = 192u << 20;

uint64_t hash_bytes(const void* data, size_t n, uint64_t seed) {
    constexpr uint64_t P = 0x9E3779B97F4A7C15ull;
    const uint8_t* p = (const uint8_t*)data;
    uint64_t l[4] = {seed ^ n, seed + P, seed - P, ~seed};
    for (; n >= 32; n -= 32, p += 32) {
        uint64_t w[4];
        std::memcpy(w, p, 32);
        for (int i = 0; i < 4; ++i) { l[i] = (l[i] ^ w[i]) * P; l[i] ^= l[i] >> 32; }
    }
    uint64_t tail[4] = {};
    std::memcpy(tail, p, n);
    uint64_t h = seed;
    for (int i = 0; i < 4; ++i) { h = (h ^ l[i] ^ (tail[i] * P)) * P; h ^= h >> 29; }
    return h;
}

/* The blocks a w by h buffer covers, relative to its base. */
struct BlockList {
    std::vector<uint16_t> rel;
    bool whole = false; /* no block is covered in part */
};

struct Upload {
    uint32_t bp = 0, bw = 0, psm = 0, w = 0, h = 0;
    std::vector<uint8_t> data;
    uint64_t hash = 0;
    const BlockList* blocks = nullptr;
    uint32_t owned = 0;
    bool canvas = false; /* a movie picture, laid down in 16x16 tiles */
};

struct Target {
    uint32_t fbp = 0, fbw = 0;
    uint32_t w = 0, h = 0;   /* native */
    uint32_t tw = 0, th = 0; /* texels */
    uint32_t tex = 0;
    bool depth = false;
    bool count = false;      /* holds a modulo 256 sum, see FS_COUNT */
    bool cleared = false;
    uint64_t writes = 0;
    uint32_t claimed_y0 = 0, claimed_y1 = 0; /* rows whose blocks are all its own */
    /* A local copy of a depth buffer: no pixels of its own, only what a read
     * needs to go back to the depth texture. */
    Target* z_source = nullptr;
    uint64_t z_writes = 0;
    bool z_shifted = false;
};

/* Owner codes: 0 local memory, 1.. an upload, kTargetBit | n a target. */
constexpr uint16_t kTargetBit = 0x8000;

struct Texture {
    uint32_t gpu = 0;
    uint8_t amin = 0, amax = 255;
    uint32_t last_frame = 0;
    size_t bytes = 0;
};

struct QueuedVertex {
    int32_t x, y; /* raw 12.4, XYOFFSET not applied */
    uint32_t z, rgba;
    float s, t, q;
    uint32_t uv;
    uint32_t batch = 0, index = 0; /* where this vertex was already emitted */
};

struct Batch {
    Draw d;
    Target* color = nullptr;
    Target* depth = nullptr;
    int32_t ofx = 0, ofy = 0;
    int sc[4] = {}; /* native x0, y0, x1, y1, exclusive */
    uint32_t rows = 0; /* what the scissor alone allows */
    float uv_u = 0, uv_v = 0, st_s = 0, st_t = 0;
    bool fst = false, tme = false, iip = false, sprite = false;
    bool snap = false;       /* sprite edges fall on native pixel edges */
    bool shift_nearest = false;
    bool single = false;     /* the target is read back: one primitive a draw */
    bool skip = false;
    uint32_t tfx = 0, tcc = 0;
    uint32_t atst = 1, aref = 0, afail = 0;
    uint8_t tamin = 0, tamax = 255;
};

class HwBackend final : public Backend {
public:
    HwBackend(std::unique_ptr<Gpu> gpu, const Config& c) : m_gpu(std::move(gpu)), m_cfg(c) {
        m_dynamic = c.scale;
        m_clut.set_memory(&m_mem);
        m_uploads.resize(1);
        m_stream = m_gpu->next_stream();
    }

    Stats take_stats() override { Stats s = m_stats; m_stats = Stats{}; return s; }
    Gpu& gpu() override { return *m_gpu; }

    /* ---- GsBackend ------------------------------------------------------- */

    void submit_gif(int path, const uint8_t* data, uint32_t qwords) override {
        if (path < 0 || path > 2 || !qwords) return;
        const auto t0 = now();
        m_traffic = true;
        m_stats.gif_bytes += qwords * 16ull;
        decode(m_gif[path], data, qwords);
        m_stats.cpu_ns += now() - t0;
    }
    void write_priv(uint32_t offset, uint64_t v) override { m_regs.write_priv(offset, v); }
    uint64_t read_priv(uint32_t offset) override { return m_regs.read_priv(offset); }
    void set_widescreen_aspect(double aspect) override { m_aspect = aspect; }

    bool vsync(unsigned field) override {
        const auto t0 = now();
        flush();
        update_scale();
        const uint64_t dispfb = m_regs.read_priv(GS_PRIV_DISPFB2) ^ m_regs.read_priv(GS_PRIV_DISPFB1);
        const bool shown = (m_traffic || dispfb != m_last_dispfb) && scanout(field);
        if (shown) {
            m_last_dispfb = dispfb;
            m_traffic = false;
            m_gpu->present();
            m_stream = m_gpu->next_stream();
            m_vn = m_in = m_batch_first = 0;
            ++m_serial;
            ++m_frame;
            evict();
        }
        m_dirty = true;
        const uint64_t t1 = now();
        m_stats.cpu_ns += t1 - t0;
        report(shown, t1);
        return shown;
    }

    /* ---- gif_decode sink ------------------------------------------------- */

    void reg(uint32_t a, uint64_t v) {
        switch (a) {
            case GS_REG_ST: std::memcpy(&m_s, &v, 4); { const uint32_t t = (uint32_t)(v >> 32); std::memcpy(&m_t, &t, 4); } return;
            case GS_REG_RGBAQ: m_rgba = (uint32_t)v; { const uint32_t q = (uint32_t)(v >> 32); std::memcpy(&m_q, &q, 4); } return;
            case GS_REG_UV:
                /* V is at bit 16 in the register and at bit 32 in the PACKED
                 * form, which gif_decode.h passes through unmoved. */
                m_uv = (uint32_t)(v & 0x3FFF) | (uint32_t)((v | v >> 16) & 0x3FFF0000);
                return;
            case GS_REG_XYZ2: vertex(v, (uint32_t)(v >> 32), true); return;
            case GS_REG_XYZ3: vertex(v, (uint32_t)(v >> 32), false); return;
            case GS_REG_XYZF2: vertex(v, (uint32_t)(v >> 32) & 0xFFFFFF, true); return;
            case GS_REG_XYZF3: vertex(v, (uint32_t)(v >> 32) & 0xFFFFFF, false); return;
            case GS_REG_PRIM:
                m_queued = 0;
                m_prim = (uint32_t)v & 7;
                break;
            case GS_REG_TEX0_1: case GS_REG_TEX0_2: v = plain_cpsm(v); load_clut(v); break;
            case GS_REG_TEX2_1: case GS_REG_TEX2_2:
                a -= GS_REG_TEX2_1 - GS_REG_TEX0_1;
                v = plain_cpsm(apply_tex2(m_regs.read(a), v));
                load_clut(v);
                break;
            case GS_REG_TRXDIR: m_regs.write(a, v); transfer((uint32_t)v & 3); return;
            case GS_REG_BITBLTBUF: case GS_REG_TRXPOS: case GS_REG_TRXREG:
            case GS_REG_TEXFLUSH: case GS_REG_SIGNAL: case GS_REG_FINISH: case GS_REG_LABEL:
                m_regs.write(a, v);
                return;
            default: break;
        }
        if (m_regs.read(a) == v) return;
        m_regs.write(a, v);
        m_dirty = true;
    }
    void note(const char* what) { WARN_ONCE("%s", what); }

    void image(const uint8_t* data, uint32_t qwords) {
        if (!m_receiving) {
            m_engine.host_to_local_data(data, qwords, m_mem);
            return;
        }
        Upload& u = m_uploads[m_receiving];
        if (u.canvas) { tile_data(u, data, qwords); return; }
        const size_t want = upload_bytes(u), have = u.data.size();
        const size_t n = std::min<size_t>(want - have, qwords * 16ull);
        u.data.insert(u.data.end(), data, data + n);
        if (u.data.size() == want) finish_upload();
    }

private:
    /* One line every 180 fields: what a console run is judged by. */
    void report(bool shown, uint64_t t) {
        if (shown) {
            const uint64_t g = m_gpu->gpu_ns();
            adapt(g);
            ++m_rep.pictures;
            m_rep.gpu += g;
            m_rep.gpu_worst = std::max(m_rep.gpu_worst, g);
        }
        if (++m_rep.fields < 180) return;
        const double n = m_rep.pictures ? m_rep.pictures : 1, s = (t - m_rep.since) / 1e9;
        if (m_rep.since) {
            rt_log_info("gshw", "%.1f fields/s, %.1f pictures/s; GPU %.2f ms a picture, worst %.2f; CPU %.2f ms a field; scale %.1f",
                m_rep.fields / s, m_rep.pictures / s, m_rep.gpu / 1e6 / n, m_rep.gpu_worst / 1e6,
                (m_stats.cpu_ns - m_rep.cpu) / 1e6 / m_rep.fields, m_dynamic);
        }
        m_rep = {};
        m_rep.since = t;
        m_rep.cpu = m_stats.cpu_ns;
    }
    struct Report { uint32_t fields = 0, pictures = 0; uint64_t gpu = 0, gpu_worst = 0, since = 0, cpu = 0; } m_rep;

    /* The cliff names a 24-bit palette; the unit reads it as a 32-bit one. */
    static uint64_t plain_cpsm(uint64_t tex0) {
        return (tex0 >> 51 & 15) == GS_PSMCT24 ? tex0 & ~(1ull << 51) : tex0;
    }
    static uint64_t now() {
        return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    /* ---- GIF ------------------------------------------------------------- */

    /* gif_decode, with a way round it for the tag nearly all of this game's
     * geometry comes in: PACKED loops of ST, RGBAQ, XYZ2. */
    void decode(GifDecodeState& st, const uint8_t* data, uint32_t qwords) {
        uint32_t i = 0, from = 0;
        if (st.in_tag) { gif_decode(st, data, qwords, *this); return; }
        while (i < qwords) {
            const uint64_t lo = detail::load64(data + i * 16ull), hi = detail::load64(data + i * 16ull + 8);
            const uint32_t loops = (uint32_t)lo & 0x7FFF, flg = (uint32_t)(lo >> 58) & 3, regs = (uint32_t)(lo >> 60) ? (uint32_t)(lo >> 60) : 16;
            const uint32_t len = 1 + (flg == 0 ? loops * regs : flg == 1 ? (loops * regs + 1) / 2 : loops);
            if (len > qwords - i) break; /* goes on in the next submission */
            if (flg == 0 && regs == 3 && (hi & 0xFFF) == 0x512 && loops > 5) {
                if (i > from) gif_decode(st, data + from * 16ull, i - from, *this);
                if (lo >> 46 & 1) reg(GS_REG_PRIM, lo >> 47 & 0x7FF);
                const uint8_t* body = data + (i + 1) * 16ull;
                const uint32_t done = run(body, loops);
                /* The tail also leaves the vertex registers and the queue as
                 * the plain decoder would. */
                GifDecodeState rest = st;
                rest.regs = hi; rest.nreg = 3; rest.flg = 0; rest.reg_index = 0; rest.image_qw = 0;
                rest.values_left = (loops - done) * 3;
                rest.in_tag = rest.values_left != 0;
                if (rest.in_tag) gif_decode(rest, body + done * 48ull, (loops - done) * 3, *this);
                st = rest;
                from = i + len;
            }
            i += len;
        }
        if (qwords > from) gif_decode(st, data + from * 16ull, qwords - from, *this);
    }

    /* Triangles and strips straight from the packet to the ring. Returns the
     * loops consumed, always leaving at least the last three to the caller. */
    uint32_t run(const uint8_t* p, uint32_t loops) {
        if (m_prim != 4 && m_prim != 3) return 0;
        const bool strip = m_prim == 4;
        const uint32_t n = strip ? loops - 3 : (loops - 1) / 3 * 3;
        if (m_queued || !n) return 0;
        if (m_vn + n + 4 > m_stream.vcap || m_in + n * 3 + 6 > m_stream.icap) return 0;
        if (m_dirty) resolve(0);
        const Batch& b = m_batch;
        if (b.skip || !b.iip || b.fst) return 0;
        const float ox = 0.5f - (float)b.ofx / 16, oy = 0.5f - (float)b.ofy / 16, st_s = b.st_s, st_t = b.st_t;
        Vertex* v = m_stream.v + m_vn;
        uint32_t* idx = m_stream.i + m_in;
        uint32_t amin = m_amin, amax = m_amax, vn = m_vn;
        for (uint32_t k = 0; k < n; ++k, p += 48, ++v, ++vn) {
            float stq[3];
            uint32_t c[4], pos[4];
            std::memcpy(stq, p, 12);
            std::memcpy(c, p + 16, 16);
            std::memcpy(pos, p + 32, 16);
            v->x = (float)(pos[0] & 0xFFFF) * (1.0f / 16) + ox;
            v->y = (float)(pos[1] & 0xFFFF) * (1.0f / 16) + oy;
            v->z = (float)pos[2] * kZScale;
            const uint32_t a = c[3] & 255;
            v->rgba = (c[0] & 255) | (c[1] & 255) << 8 | (c[2] & 255) << 16 | a << 24;
            v->s = stq[0] * st_s; v->t = stq[1] * st_t; v->q = stq[2];
            amin = a < amin ? a : amin;
            amax = a > amax ? a : amax;
            if (k >= 2 && !(pos[3] >> 15 & 1) && (strip || k % 3 == 2)) {
                idx[0] = vn - 2; idx[1] = vn - 1; idx[2] = vn;
                idx += 3;
            }
        }
        m_amin = amin; m_amax = amax;
        m_vn = vn;
        const uint32_t made = (uint32_t)(idx - (m_stream.i + m_in));
        m_in += made;
        m_stats.vertices += n;
        m_stats.indices += made;
        if (strip) {
            /* The last two vertices wait in the queue for the next one. */
            const uint8_t* q = p - 96;
            for (int k = 0; k < 2; ++k, q += 48) {
                QueuedVertex& t = m_q3[k];
                uint32_t c[4], pos[4];
                std::memcpy(&t.s, q, 4); std::memcpy(&t.t, q + 4, 4); std::memcpy(&t.q, q + 8, 4);
                std::memcpy(c, q + 16, 16);
                std::memcpy(pos, q + 32, 16);
                t.x = (int32_t)(pos[0] & 0xFFFF); t.y = (int32_t)(pos[1] & 0xFFFF);
                t.z = pos[2];
                t.rgba = (c[0] & 255) | (c[1] & 255) << 8 | (c[2] & 255) << 16 | c[3] << 24;
                t.uv = m_uv;
                t.batch = m_serial; t.index = vn - 2 + (uint32_t)k;
            }
            m_queued = 2;
        }
        return n;
    }

    /* ---- local memory ownership ------------------------------------------ */

    const BlockList& block_list(uint32_t psm, uint32_t bw, uint32_t w, uint32_t h) {
        const uint64_t key = psm | (uint64_t)bw << 8 | (uint64_t)w << 16 | (uint64_t)h << 32;
        auto [it, fresh] = m_block_lists.try_emplace(key);
        if (fresh) {
            const uint32_t fam = gs_psm_family(psm), kw = gs_block_width(fam), kh = gs_block_height(fam);
            const uint32_t per = GS_BLOCK_BYTES * 8 / gs_addr_bits(psm);
            for (uint32_t y = 0; y < h; y += kh)
                for (uint32_t x = 0; x < w; x += kw)
                    it->second.rel.push_back((uint16_t)(gs_pixel_addr(psm, 0, bw, x, y) / per));
            it->second.whole = w % kw == 0 && h % kh == 0;
        }
        return it->second;
    }

    void set_owner(uint32_t block, uint16_t who) {
        const uint16_t old = m_owner[block];
        if (old == who) return;
        m_owner[block] = who;
        if (old & kTargetBit) m_targets[old & ~kTargetBit].claimed_y1 = 0;
        else if (old && --m_uploads[old].owned == 0 && old != m_receiving) m_free_uploads.push_back(old);
        if (who && !(who & kTargetBit)) ++m_uploads[who].owned;
    }

    /* Swizzles one block of an upload into local memory. The upload keeps the
     * block: its linear form is still the same bytes. Textures do overlap in
     * this game, a mip level's tail and the next upload's head, so doing this
     * by block and not by upload is what keeps it cheap. */
    void refresh(uint32_t block) {
        const uint16_t o = m_owner[block];
        if (!o || (o & kTargetBit) || m_fresh[block]) return;
        m_fresh[block] = true;
        const Upload& u = m_uploads[o];
        const uint32_t fam = gs_psm_family(u.psm), kw = gs_block_width(fam), kh = gs_block_height(fam);
        const std::vector<uint16_t>& rel = u.blocks->rel;
        const uint32_t want = (block - u.bp) & kBlockMask, cols = u.w / kw, bits = gs_transfer_bits(u.psm);
        uint32_t i = 0;
        while (i < rel.size() && rel[i] != want) ++i;
        const uint32_t x0 = i % cols * kw, y0 = i / cols * kh;
        for (uint32_t y = y0; y < y0 + kh; ++y)
            for (uint32_t x = x0; x < x0 + kw; ++x) {
                const size_t bit = ((size_t)y * u.w + x) * bits;
                uint32_t v = 0;
                std::memcpy(&v, u.data.data() + bit / 8, (bits + 7) / 8);
                m_mem.write_pixel(u.psm, u.bp, u.bw, x, y, bits == 4 ? v >> (bit & 4) & 15 : v);
            }
    }

    /* Makes the CPU copy of these blocks current. False when a render target
     * holds some of them, which nothing reads back. */
    bool settle(uint32_t bp, const BlockList& l) {
        bool ok = true;
        for (uint16_t r : l.rel) {
            const uint32_t b = (bp + r) & kBlockMask;
            if (m_owner[b] & kTargetBit) ok = false;
            refresh(b);
        }
        return ok;
    }

    void claim(Target& t, uint32_t y0, uint32_t y1) {
        if (y0 >= t.claimed_y0 && y1 <= t.claimed_y1) return;
        const uint16_t id = (uint16_t)(kTargetBit | (&t - m_targets));
        const uint32_t first = (t.fbp + y0 / 32 * t.fbw) * 32, last = (t.fbp + (y1 + 31) / 32 * t.fbw) * 32;
        for (uint32_t b = first; b < last; ++b) set_owner(b & kBlockMask, id);
        t.claimed_y0 = y0;
        t.claimed_y1 = y1;
    }

    /* ---- transfers ------------------------------------------------------- */

    static size_t upload_bytes(const Upload& u) {
        return ((size_t)u.w * u.h * gs_transfer_bits(u.psm) + 7) / 8;
    }

    void transfer(uint32_t dir) {
        ++m_stats.transfers;
        m_dirty = true;
        if (m_receiving) { /* abandoned half way */
            WARN_ONCE("host to local transfer interrupted");
            if (!m_uploads[m_receiving].canvas) m_free_uploads.push_back(m_receiving);
            m_receiving = 0;
        }
        const Bitbltbuf b = decode_bitbltbuf(m_regs.read(GS_REG_BITBLTBUF));
        const Trxreg s = decode_trxreg(m_regs.read(GS_REG_TRXREG));
        const Trxpos p = decode_trxpos(m_regs.read(GS_REG_TRXPOS));
        if (dir == GS_XDIR_STOP || !s.rrw || !s.rrh) { m_engine.trxdir(GS_XDIR_STOP, m_regs, m_mem); return; }
        if (dir == GS_XDIR_LOCAL_TO_HOST) {
            WARN_ONCE("local to host transfer %ux%u psm %02x: nothing is read back", s.rrw, s.rrh, b.spsm);
            return;
        }
        if (dir == GS_XDIR_LOCAL_TO_LOCAL) { local_copy(b, s, p); return; }
        if (!gs_transfer_bits(b.dpsm)) { WARN_ONCE("host to local transfer, unknown psm %02x", b.dpsm); return; }

        const BlockList& l = block_list(b.dpsm, b.dbw, p.dsax + s.rrw, p.dsay + s.rrh);
        const bool index = b.dpsm == GS_PSMT8 || b.dpsm == GS_PSMT4;
        if (!p.dsax && !p.dsay && l.whole && (index || s.rrw * s.rrh > 1024)) {
            const uint16_t id = new_upload();
            Upload& u = m_uploads[id];
            u.bp = b.dbp; u.bw = b.dbw; u.psm = b.dpsm; u.w = s.rrw; u.h = s.rrh;
            u.data.clear();
            u.data.reserve(upload_bytes(u));
            u.blocks = &l;
            u.owned = 0;
            m_receiving = id;
            return;
        }
        if (b.dpsm == GS_PSMCT32 && b.dbw >= 10 && s.rrw == 16 && s.rrh == 16 && !(p.dsax & 15) && !(p.dsay & 15)
            && p.dsax + 16 <= b.dbw * 64 && p.dsay + 16 <= kCanvasRows) { start_tile(b.dbp, b.dbw, p.dsax, p.dsay); return; }
        /* Palettes and odd rectangles: straight into local memory. */
        for (uint16_t r : l.rel) {
            const uint32_t k = (b.dbp + r) & kBlockMask;
            const uint16_t o = m_owner[k];
            if (o & kTargetBit) {
                if (m_targets[o & ~kTargetBit].fbw >= 8 && s.rrw * s.rrh > 256) WARN_ONCE("host transfer %ux%u psm %02x into a live render target", s.rrw, s.rrh, b.dpsm);
            }
            refresh(k);
            set_owner(k, 0);
        }
        m_engine.trxdir(GS_XDIR_HOST_TO_LOCAL, m_regs, m_mem);
    }

    uint16_t new_upload() {
        uint16_t id;
        if (m_free_uploads.empty()) { id = (uint16_t)m_uploads.size(); m_uploads.emplace_back(); }
        else { id = m_free_uploads.back(); m_free_uploads.pop_back(); }
        m_uploads[id].canvas = false;
        return id;
    }

    /* A movie picture arrives as 1350 tiles of 16 by 16. They gather in one
     * upload as large as the biggest picture on the disc, 720x576. */
    static constexpr uint32_t kCanvasRows = 576;
    void start_tile(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
        const Upload& c = m_uploads[m_canvas];
        if (!m_canvas || !c.canvas || !c.owned || c.bp != bp || c.bw != bw) {
            m_canvas = new_upload();
            Upload& u = m_uploads[m_canvas];
            u.bp = bp; u.bw = bw; u.psm = GS_PSMCT32; u.w = bw * 64; u.h = kCanvasRows;
            u.blocks = &block_list(GS_PSMCT32, bw, u.w, u.h);
            u.owned = 0;
            u.canvas = true;
            u.data.assign(upload_bytes(u), 0);
        }
        m_tile_x = x; m_tile_y = y; m_tile_bytes = 0;
        m_receiving = m_canvas;
    }
    void tile_data(Upload& u, const uint8_t* data, uint32_t qwords) {
        for (; qwords && m_tile_bytes < 1024; --qwords, data += 16, m_tile_bytes += 16)
            std::memcpy(&u.data[((m_tile_y + m_tile_bytes / 64) * u.w + m_tile_x) * 4 + m_tile_bytes % 64], data, 16);
        if (m_tile_bytes < 1024) return;
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t i = (m_tile_y / 8 + k / 2) * (u.w / 8) + m_tile_x / 8 + k % 2;
            const uint32_t b = (u.bp + u.blocks->rel[i]) & kBlockMask;
            set_owner(b, m_receiving);
            m_fresh[b] = false;
        }
        m_receiving = 0;
        m_canvas_dirty = m_dirty = true;
    }

    void finish_upload() {
        const uint16_t id = m_receiving;
        Upload& u = m_uploads[id];
        u.hash = hash_bytes(u.data.data(), u.data.size(), u.psm | u.w << 8 | (uint64_t)u.h << 32);
        for (uint16_t r : u.blocks->rel) {
            const uint32_t b = (u.bp + r) & kBlockMask;
            set_owner(b, id);
            m_fresh[b] = false;
        }
        m_receiving = 0;
        m_dirty = true;
    }

    /* The two local copies this game makes prepare its depth fog: the whole
     * Z buffer into a colour buffer, then, seen as 4-bit columns, bits 16..23
     * of every word into bits 24..31, where an 8H texture reads them. */
    void local_copy(const Bitbltbuf& b, const Trxreg& s, const Trxpos& p) {
        flush();
        const uint16_t o = m_owner[b.sbp];
        Target* src = o & kTargetBit ? &m_targets[o & ~kTargetBit] : nullptr;
        if (src && src->depth && src->fbp * 32 == b.sbp && b.dpsm == GS_PSMCT32 && b.sbw == b.dbw && !(b.dbp & 31)
            && !p.ssax && !p.ssay && !p.dsax && !p.dsay) {
            Target& t = target_slot(b.dbp / 32, b.dbw, kZCopy);
            t.w = s.rrw; t.h = s.rrh;
            t.z_source = src;
            t.z_writes = src->writes;
            t.z_shifted = false;
            claim(t, 0, t.h);
            return;
        }
        if (src && src->z_source && b.spsm == GS_PSMT4 && b.dpsm == GS_PSMT4 && b.sbp == b.dbp && b.sbw == b.dbw
            && s.rrw == 8 && (p.ssax & 31) == 16 && p.dsax == p.ssax + 8 && p.ssay == p.dsay) {
            src->z_shifted = true;
            return;
        }
        WARN_ONCE("local copy %04x/%u/%02x to %04x/%u/%02x %ux%u done on the CPU copy only", b.sbp, b.sbw, b.spsm, b.dbp, b.dbw, b.dpsm, s.rrw, s.rrh);
        settle(b.sbp, block_list(b.spsm, b.sbw, p.ssax + s.rrw, p.ssay + s.rrh));
        const BlockList& d = block_list(b.dpsm, b.dbw, p.dsax + s.rrw, p.dsay + s.rrh);
        settle(b.dbp, d);
        for (uint16_t r : d.rel) set_owner((b.dbp + r) & kBlockMask, 0);
        m_engine.trxdir(GS_XDIR_LOCAL_TO_LOCAL, m_regs, m_mem);
    }

    void load_clut(uint64_t tex0) {
        if (!m_clut.would_load(tex0)) { m_clut.tex0_written(tex0, m_regs.read(GS_REG_TEXCLUT)); return; }
        const uint32_t hi = (uint32_t)(tex0 >> 32);
        if (!gs_tex_index_bits(gs_tex0_psm((uint32_t)tex0))) { m_clut.tex0_written(tex0, 0); return; }
        if (gs_tex0_csm(hi) || gs_tex0_cpsm(hi) != GS_PSMCT32) WARN_ONCE("palette format csm %u cpsm %02x", gs_tex0_csm(hi), gs_tex0_cpsm(hi));
        for (uint32_t i = 0; i < 4; ++i) refresh((gs_tex0_cbp(hi) + i) & kBlockMask);
        m_clut.tex0_written(tex0, m_regs.read(GS_REG_TEXCLUT));
        m_dirty = true;
    }

    /* ---- targets --------------------------------------------------------- */

    enum Kind { kColor, kDepth, kZCopy };

    void update_scale() {
        const Display dp = decode_display(m_regs.read_priv(decode_pmode(m_regs.read_priv(GS_PRIV_PMODE)).en2 ? GS_PRIV_DISPLAY2 : GS_PRIV_DISPLAY1));
        const Smode2 sm = decode_smode2(m_regs.read_priv(GS_PRIV_SMODE2));
        const Dispfb fb = decode_dispfb(m_regs.read_priv(decode_pmode(m_regs.read_priv(GS_PRIV_PMODE)).en2 ? GS_PRIV_DISPFB2 : GS_PRIV_DISPFB1));
        const uint32_t w = (dp.dw + 1) / (dp.magh + 1), lines = (dp.dh + 1) / (dp.magv + 1);
        if (w < 64 || lines < 64) return;
        float sx = 1, sy = 1, dy = 1;
        /* Only the movies are interlaced, and a movie has no more detail to
         * give than its own 720 pixels. */
        if (!m_cfg.native && !sm.interlaced) {
            const double aspect = m_aspect > 0 ? m_aspect : 4.0 / 3.0;
            sx = (float)std::min<double>(m_cfg.out_w, std::round(m_cfg.out_h * aspect)) / w;
            /* The drawing buffer has the lines of an interlaced raster; the
             * display buffer has the lines the circuit reads. */
            sy = (float)m_cfg.out_h / (lines * 2);
            dy = (float)m_cfg.out_h / lines;
        }
        sx *= m_dynamic; sy *= m_dynamic; dy *= m_dynamic;
        if (sx == m_sx && sy == m_sy && dy == m_dy && fb.fbp == m_display_fbp) return;
        m_sx = sx; m_sy = sy; m_dy = dy; m_display_fbp = fb.fbp;
        for (Target& t : m_targets) {
            if (!t.tex) continue;
            const uint32_t tw = t.tw, th = t.th;
            set_size(t);
            if (t.tw == tw && t.th == th) continue;
            const uint32_t old = t.tex;
            t.tex = 0;
            if (!t.depth) {
                t.tex = m_gpu->create(t.tw, t.th, 1, Format::Rgba8, true);
                m_gpu->resize(old, t.tex, tw, th, t.tw, t.th);
            }
            m_gpu->destroy(old);
        }
    }

    /* Drops the drawing resolution while the GPU cannot keep a picture every
     * other field, and raises it again once the larger one would fit. A step
     * costs a resize of every target, so going up waits longer than down. */
    void adapt(uint64_t gpu_ns) {
        if (m_cfg.native || !gpu_ns) return;
        constexpr double kOver = 31.5e6, kFits = 28e6;
        const double g = (double)gpu_ns, up = std::min(1.0f, m_dynamic + kScaleStep);
        m_over = g > kOver ? m_over + 1 : 0;
        m_under = m_dynamic < 1 && g * (up * up) / (m_dynamic * m_dynamic) < kFits ? m_under + 1 : 0;
        if (m_over >= 4 && m_dynamic > m_cfg.min_scale) m_dynamic = std::max(m_cfg.min_scale, m_dynamic - kScaleStep);
        else if (m_under >= 90) m_dynamic = (float)up;
        else return;
        m_over = m_under = 0;
    }
    static constexpr float kScaleStep = 0.1f;
    float m_dynamic = 1;
    uint32_t m_over = 0, m_under = 0;

    /* Only the full-width buffers are worth drawing at the output's size: the
     * small ones are blurs whose reach is counted in their own texels. */
    void set_size(Target& t) const {
        const bool scaled = t.fbw >= 8;
        t.tw = (uint32_t)std::lround(t.w * (scaled ? m_sx : 1.0f));
        t.th = (uint32_t)std::lround(t.h * (scaled ? (t.fbp == m_display_fbp && !t.depth ? m_dy : m_sy) : 1.0f));
    }

    Target& target_slot(uint32_t fbp, uint32_t fbw, Kind kind) {
        for (uint32_t i = 0; i < m_target_count; ++i) {
            Target& t = m_targets[i];
            if (t.fbp == fbp && t.fbw == fbw && t.depth == (kind == kDepth) && (t.z_source != nullptr) == (kind == kZCopy)) return t;
        }
        if (m_target_count == kMaxTargets) rt_fatal("gshw", nullptr, "more than %u render targets", kMaxTargets);
        Target& t = m_targets[m_target_count++];
        t.fbp = fbp; t.fbw = fbw; t.depth = kind == kDepth;
        return t;
    }

    Target& target(uint32_t fbp, uint32_t fbw, uint32_t h, bool depth) {
        Target& t = target_slot(fbp, fbw, depth ? kDepth : kColor);
        h = std::min((h + 63) & ~63u, 1024u);
        if (t.tex && t.h >= h) return t;
        const uint32_t old = t.tex, old_rows = t.th;
        t.w = fbw * 64; t.h = h;
        set_size(t);
        t.tex = m_gpu->create(t.tw, t.th, 1, depth ? Format::Depth : Format::Rgba8, true);
        if (depth) m_gpu->clear_depth(t.tex, 0); else m_gpu->clear_color(t.tex, 0);
        if (old) {
            /* A later pass reaches lower than the first did. The depth is
             * cleared at the start of every picture and is not carried. */
            if (!depth) m_gpu->copy(old, t.tex, t.tw, old_rows);
            m_gpu->destroy(old);
        }
        t.writes++;
        t.count = false;
        return t;
    }

    /* ---- textures -------------------------------------------------------- */

    struct Level { uint32_t bp, bw, w, h; const Upload* up; };

    /* RGBA8 of one level; alpha range accumulated. */
    void decode_level(const Level& l, uint32_t psm, const uint32_t* pal, uint8_t& amin, uint8_t& amax) {
        m_pixels.resize((size_t)l.w * l.h);
        uint32_t* out = m_pixels.data();
        const size_t n = m_pixels.size();
        if (pal && l.up) {
            const uint8_t* s = l.up->data.data();
            if (psm == GS_PSMT8) for (size_t i = 0; i < n; ++i) out[i] = pal[s[i]];
            else for (size_t i = 0; i < n; ++i) out[i] = pal[s[i >> 1] >> ((i & 1) * 4) & 15];
        } else if (l.up && psm == GS_PSMCT32) {
            std::memcpy(out, l.up->data.data(), n * 4);
        } else {
            const uint32_t texa = gs_texa_pack((uint32_t)m_regs.read(GS_REG_TEXA), (uint32_t)(m_regs.read(GS_REG_TEXA) >> 32));
            for (uint32_t y = 0; y < l.h; ++y)
                for (uint32_t x = 0; x < l.w; ++x) {
                    const uint32_t raw = m_mem.read_pixel(psm, l.bp, l.bw, x, y);
                    *out++ = pal ? pal[raw] : gs_tex_direct_rgba(psm, raw, texa);
                }
            out = m_pixels.data();
        }
        for (size_t i = 0; i < n; ++i) {
            const uint8_t a = (uint8_t)(out[i] >> 24);
            amin = std::min(amin, a);
            amax = std::max(amax, a);
        }
    }

    const uint32_t* palette(uint32_t psm, uint32_t tex0_hi, uint64_t* hash) {
        const uint32_t bits = gs_tex_index_bits(psm);
        const uint32_t n = 1u << bits, cpsm = gs_tex0_cpsm(tex0_hi);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t e = gs_clut_entry(i, bits, gs_tex0_csm(tex0_hi), gs_tex0_csa(tex0_hi));
            m_pal[i] = cpsm == GS_PSMCT32 ? m_clut.words()[e & 255]
                                          : gs_expand16(m_clut.words()[e >> 1 & 255] >> (e & 1) * 16 & 0xFFFF);
        }
        *hash = hash_bytes(m_pal, n * 4, bits);
        return m_pal;
    }

    Texture& cached(uint64_t key) {
        Texture& t = m_textures[key];
        t.last_frame = m_frame;
        return t;
    }

    Texture* texture(uint64_t tex0, uint64_t tex1, uint64_t mip) {
        const uint32_t lo = (uint32_t)tex0, hi = (uint32_t)(tex0 >> 32);
        const uint32_t psm = gs_tex0_psm(lo), w = 1u << gs_tex0_tw(lo), h = 1u << gs_tex0_th(lo, hi);
        if (w > 1024 || h > 1024) { WARN_ONCE("texture %ux%u", w, h); return nullptr; }
        if (psm != GS_PSMT8 && psm != GS_PSMT4 && psm != GS_PSMCT32 && psm != GS_PSMCT24)
            WARN_ONCE("texture psm %02x read from the CPU copy, not seen in the survey", psm);
        if (gs_addr_bits(psm) == 32 && gs_psm_family(psm) == GS_FAM_BAD) return nullptr;
        uint32_t levels = gs_tex1_mmin((uint32_t)tex1) >= 2 ? gs_tex1_mxl((uint32_t)tex1) + 1 : 1;
        if (levels > 4) { WARN_ONCE("mip levels past 3"); levels = 4; }
        uint64_t key = psm | w << 8 | (uint64_t)h << 24 | (uint64_t)levels << 40;
        const uint32_t* pal = nullptr;
        if (gs_tex_index_bits(psm)) { uint64_t ph; pal = palette(psm, hi, &ph); key = hash_bytes(&ph, 8, key); }
        else if (psm != GS_PSMCT32) { const uint64_t a = m_regs.read(GS_REG_TEXA); key = hash_bytes(&a, 8, key); }
        Level lv[4];
        for (uint32_t i = 0; i < levels; ++i) {
            Level& l = lv[i];
            l.w = std::max(1u, w >> i); l.h = std::max(1u, h >> i);
            l.bp = i ? gs_miptbp_tbp((uint32_t)mip, (uint32_t)(mip >> 32), i - 1) : gs_tex0_tbp0(lo);
            l.bw = i ? gs_miptbp_tbw((uint32_t)mip, (uint32_t)(mip >> 32), i - 1) : gs_tex0_tbw(lo);
            const uint16_t o = m_owner[l.bp & kBlockMask];
            const Upload* u = o && !(o & kTargetBit) ? &m_uploads[o] : nullptr;
            uint64_t content;
            if (u && u->bp == l.bp && u->bw == l.bw && u->psm == psm && u->w == l.w && u->h == l.h
                && u->owned == u->blocks->rel.size() && psm != GS_PSMCT24) {
                l.up = u;
                content = u->hash;
            } else {
                l.up = nullptr;
                const BlockList& bl = block_list(psm, l.bw, l.w, l.h);
                if (!settle(l.bp, bl)) WARN_ONCE("texture %04x/%u/%02x %ux%u reads a render target in another shape", l.bp, l.bw, psm, l.w, l.h);
                content = i + 1;
                for (uint16_t r : bl.rel) content = hash_bytes(m_mem.words() + ((l.bp + r) & kBlockMask) * 64, 256, content);
            }
            key = hash_bytes(&content, 8, key);
        }
        Texture& t = cached(key);
        if (!t.gpu) {
            uint8_t amin = 255, amax = 0;
            t.gpu = m_gpu->create(w, h, levels, Format::Rgba8, false);
            for (uint32_t i = 0; i < levels; ++i) {
                decode_level(lv[i], psm, pal, amin, amax);
                m_gpu->upload(t.gpu, i, lv[i].w, lv[i].h, m_pixels.data());
                t.bytes += m_pixels.size() * 4;
            }
            t.amin = amin; t.amax = amax;
            m_texture_bytes += t.bytes;
            ++m_stats.tex_created;
            m_stats.tex_bytes += t.bytes;
        }
        return &t;
    }

    void evict() {
        if (m_texture_bytes < kTextureBudget) return;
        for (auto it = m_textures.begin(); it != m_textures.end();) {
            if (m_frame - it->second.last_frame < 120) { ++it; continue; }
            m_texture_bytes -= it->second.bytes;
            m_gpu->destroy(it->second.gpu);
            it = m_textures.erase(it);
        }
    }

    /* ---- draw state ------------------------------------------------------ */

    void bind_source(Batch& b, uint32_t ctx) {
        const uint64_t tex0 = m_regs.read(GS_REG_TEX0_1 + ctx), tex1 = m_regs.read(GS_REG_TEX1_1 + ctx);
        const uint64_t clamp = m_regs.read(GS_REG_CLAMP_1 + ctx);
        const uint32_t lo = (uint32_t)tex0, hi = (uint32_t)(tex0 >> 32), t1 = (uint32_t)tex1;
        const uint32_t psm = gs_tex0_psm(lo), bp = gs_tex0_tbp0(lo);
        const float w = (float)(1u << gs_tex0_tw(lo)), h = (float)(1u << gs_tex0_th(lo, hi));
        b.tfx = gs_tex0_tfx(hi);
        b.tcc = gs_tex0_tcc(hi);
        b.d.shader = Shader::Tex;
        Uniforms& u = b.d.u;
        u.tex[1] = -1;
        u.tex[2] = b.tfx == GS_TFX_DECAL ? 0.0f : 1.0f;
        u.tex[3] = b.tfx >= GS_TFX_HIGHLIGHT ? 1.0f : 0.0f;
        u.func[0] = !b.tcc || b.tfx == GS_TFX_HIGHLIGHT ? 1.0f : 0.0f;
        u.func[1] = b.tcc && b.tfx != GS_TFX_MODULATE ? 1.0f : 0.0f;
        u.func[2] = b.tcc && b.tfx == GS_TFX_MODULATE ? 1.0f : 0.0f;
        uint32_t wms = (uint32_t)clamp & 3, wmt = (uint32_t)clamp >> 2 & 3;
        if (wms > 1 || wmt > 1) WARN_ONCE("region clamp or repeat (wms %u wmt %u)", wms, wmt);
        const uint32_t mmin = std::min(gs_tex1_mmin(t1), 5u);
        b.d.sampler = sampler_index(wms != 0, wmt != 0, gs_tex1_mmag(t1) != 0, mmin);
        b.uv_u = 1.0f / (16.0f * w); b.uv_v = 1.0f / (16.0f * h);
        b.st_s = b.st_t = 1;

        const uint16_t o = m_owner[bp & kBlockMask];
        Target* src = o & kTargetBit ? &m_targets[o & ~kTargetBit] : nullptr;
        if (src && src->fbp * 32 == bp && src->fbw == gs_tex0_tbw(lo)
            && (psm == GS_PSMCT32 || psm == GS_PSMCT24 || (psm == GS_PSMT8H && src->z_source))) {
            /* A depth copy has no texels: the size that counts is the one of
             * the depth buffer it stands for. */
            const Target& real = src->z_source ? *src->z_source : *src;
            b.uv_u = 1.0f / (16.0f * real.w); b.uv_v = 1.0f / (16.0f * real.h);
            b.st_s = w / real.w; b.st_t = h / real.h;
            u.size[2] = (float)real.w; u.size[3] = (float)real.h;
            /* The texture may be only the top of the target. */
            if (real.tw == real.w && gs_tex1_mmag(t1)) { u.edge[2] = 16.0f * real.w; u.edge[3] = 16.0f * real.h; }
            if (wms && w < real.w) u.edge[0] = w / real.w - 0.5f / real.tw;
            if (wmt && h < real.h) u.edge[1] = h / real.h - 0.5f / real.th;
            b.tamin = 0; b.tamax = 255;
            u.tex[0] = -1e6f;
            if (src->z_source) {
                if (psm != GS_PSMT8H) WARN_ONCE("depth copy read as psm %02x", psm);
                if (src->z_writes != src->z_source->writes) WARN_ONCE("depth copy read after the depth buffer changed");
                uint64_t ph;
                const uint32_t* pal = palette(GS_PSMT8H, hi, &ph);
                Texture& p = cached(ph);
                if (!p.gpu) { p.gpu = m_gpu->create(256, 1, 1, Format::Rgba8, false); m_gpu->upload(p.gpu, 0, 256, 1, pal); }
                b.d.shader = Shader::Effect;
                u.fx[0] = kFxDepthIndex;
                u.fx[2] = src->z_shifted ? 65536.0f : 256.0f;
                b.d.tex[0] = src->z_source->tex;
                b.d.tex[1] = p.gpu;
                b.shift_nearest = true;
                return;
            }
            if (src == b.color) WARN_ONCE("target %03x sampled while drawn", src->fbp);
            b.d.tex[0] = src->tex;
            if (psm == GS_PSMCT24) {
                const uint64_t texa = m_regs.read(GS_REG_TEXA);
                u.tex[1] = (float)(texa & 255);
                if (texa >> 15 & 1) { b.d.shader = Shader::Effect; u.fx[0] = src->count ? kFxCount24 : kFxAem24; }
                else b.tamin = b.tamax = (uint8_t)texa;
            }
            if (src->count && u.fx[0] != kFxCount24) WARN_ONCE("modulo sum read as a colour");
            b.shift_nearest = !gs_tex1_mmag(t1);
            return;
        }
        if (o && o == m_canvas && m_uploads[o].canvas && m_uploads[o].bp == bp && m_uploads[o].bw == gs_tex0_tbw(lo) && psm == GS_PSMCT32) {
            const Upload& c = m_uploads[o];
            if (m_canvas_w != c.w) {
                if (m_canvas_tex) m_gpu->destroy(m_canvas_tex);
                m_canvas_tex = m_gpu->create(c.w, c.h, 1, Format::Rgba8, false);
                m_canvas_w = c.w;
                m_canvas_dirty = true;
            }
            if (m_canvas_dirty) { m_gpu->upload(m_canvas_tex, 0, c.w, c.h, (const uint32_t*)c.data.data()); m_canvas_dirty = false; }
            b.d.tex[0] = m_canvas_tex;
            b.tamin = 0; b.tamax = 255;
            b.uv_u = 1.0f / (16.0f * c.w); b.uv_v = 1.0f / (16.0f * c.h);
            b.st_s = w / c.w; b.st_t = h / c.h;
            u.tex[0] = -1e6f;
            return;
        }
        const Texture* t = texture(tex0, tex1, m_regs.read(GS_REG_MIPTBP1_1 + ctx));
        if (!t) { b.skip = true; return; }
        b.d.tex[0] = t->gpu;
        b.tamin = t->amin; b.tamax = t->amax;
        if (gs_tex1_mtba(t1) || gs_tex1_lcm(t1) || gs_tex1_l(t1)) WARN_ONCE("TEX1 mtba %u lcm %u l %u", gs_tex1_mtba(t1), gs_tex1_lcm(t1), gs_tex1_l(t1));
        /* More pixels per texel than the GS had: keep the texel density. */
        const float sharper = b.color->fbw >= 8 ? std::log2(std::max(1.0f, std::min(m_sx, m_sy))) : 0.0f;
        u.tex[0] = b.fst ? 0.0f : gs_tex1_k((uint32_t)(tex1 >> 32)) / 16.0f - sharper;
    }

    void blend_state(Batch& b, uint64_t alpha) {
        const uint32_t A = alpha & 3, B = alpha >> 2 & 3, C = alpha >> 4 & 3, D = alpha >> 6 & 3;
        const float fix = (float)(alpha >> 32 & 255) / 128.0f;
        if (C == 1) WARN_ONCE("blend by destination alpha (ALPHA %02x)", (unsigned)alpha & 255);
        const float cs = (A == 0) - (float)(B == 0), cd = (A == 1) - (float)(B == 1);
        float* k = b.d.u.blend;
        k[0] = D == 0; k[2] = D == 1;
        if (C == 0) { k[1] = cs; k[3] = cd; }
        else { k[0] += cs * fix; k[2] += cd * fix; k[1] = k[3] = 0; }
        const bool pabe = m_regs.read(GS_REG_PABE) & 1;
        b.d.u.alpha[3] = pabe ? 1.0f : 0.0f;
        if (k[1] < 0 || k[0] < 0) {
            /* Cd - Cs * factor is the one form with a minus the ROP has. */
            if (k[0] > 0 || k[1] > 0 || k[2] != 1 || k[3] != 0 || pabe) WARN_ONCE("blend subtracts the source (ALPHA %02x)", (unsigned)alpha & 255);
            k[0] = -k[0]; k[1] = -k[1];
            b.d.blend = Blend::Sub;
        } else if (k[3] != 0 || pabe) b.d.blend = Blend::Dual;
        else if (k[2] == 1) b.d.blend = Blend::Add;
        else if (k[2] < 0 && b.sprite) {
            b.d.blend = Blend::Off;
            b.d.shader = Shader::Effect;
            b.d.tex[2] = b.color->tex;
            b.single = true;
        } else {
            if (k[2] < 0) WARN_ONCE("blend factor past one on triangles, clamped (ALPHA %02x FIX %02x)", (unsigned)alpha & 255, (unsigned)(alpha >> 32 & 255));
            b.d.blend = Blend::Const;
            b.d.blend_const = std::clamp(k[2], 0.0f, 1.0f);
        }
    }

    /* Rebuilds the batch from the registers. `rows` is how far down a sprite
     * reaches, 0 when only the scissor bounds the drawing. */
    void resolve(uint32_t rows) {
        m_dirty = false;
        const uint64_t prim_reg = m_regs.read(GS_REG_PRIM);
        const bool ac = m_regs.read(GS_REG_PRMODECONT) & 1;
        const Prim p = decode_prim(ac ? prim_reg : m_regs.read(GS_REG_PRMODE));
        const uint32_t c = p.ctxt;
        Batch b;
        b.sprite = m_prim == 6 || m_prim == 0;
        b.tme = p.tme; b.fst = p.fst; b.iip = p.iip;
        const Frame f = decode_frame(m_regs.read(GS_REG_FRAME_1 + c));
        const Zbuf z = decode_zbuf(m_regs.read(GS_REG_ZBUF_1 + c));
        const Scissor sc = decode_scissor(m_regs.read(GS_REG_SCISSOR_1 + c));
        const Xyoffset of = decode_xyoffset(m_regs.read(GS_REG_XYOFFSET_1 + c));
        const uint64_t test = m_regs.read(GS_REG_TEST_1 + c);
        b.ofx = of.ofx; b.ofy = of.ofy;
        b.rows = sc.y1 + 1;

        if (f.psm != GS_PSMCT32) WARN_ONCE("FRAME psm %02x drawn as 32-bit", f.psm);
        if (f.fbmsk) WARN_ONCE("FBMSK %08x ignored", f.fbmsk);
        if (z.psm != GS_PSMZ32) WARN_ONCE("ZBUF psm %02x drawn as 32-bit", z.psm);
        if (p.fge) WARN_ONCE("fog primitive drawn without fog");
        if (p.aa1 && m_prim != 6) WARN_ONCE("AA1 ignored on primitive %u", m_prim);
        if (m_regs.read(GS_REG_DTHE) & 1) WARN_ONCE("dithering ignored");
        if (m_regs.read(GS_REG_SCANMSK) & 2) WARN_ONCE("SCANMSK ignored");

        const uint32_t ztst = test >> 16 & 1 ? (uint32_t)(test >> 17 & 3) : 1;
        b.d.ztst = (uint8_t)ztst;
        b.d.zwrite = !z.zmsk;
        const uint32_t height = rows ? std::min(rows, sc.y1 + 1) : sc.y1 + 1;
        if (!f.fbw || !height || ztst == 0) { b.skip = true; adopt(b); return; }
        b.color = &target(f.fbp, f.fbw, height, false);
        b.d.color = b.color->tex;
        if (ztst != 1 || b.d.zwrite) {
            b.depth = &target(z.zbp, f.fbw, b.color->h, true);
            b.d.depth = b.depth->tex;
            if (b.depth->tw != b.color->tw) WARN_ONCE("depth test in the display buffer");
        }
        b.sc[0] = (int)sc.x0; b.sc[1] = (int)sc.y0;
        b.sc[2] = (int)std::min(sc.x1 + 1, b.color->w); b.sc[3] = (int)std::min(sc.y1 + 1, b.color->h);
        const float fx = (float)b.color->tw / b.color->w, fy = (float)b.color->th / b.color->h;
        b.d.scissor[0] = (int)std::lround(b.sc[0] * fx); b.d.scissor[1] = (int)std::lround(b.sc[1] * fy);
        b.d.scissor[2] = (int)std::lround(b.sc[2] * fx) - b.d.scissor[0];
        b.d.scissor[3] = (int)std::lround(b.sc[3] * fy) - b.d.scissor[1];
        if (b.d.scissor[2] <= 0 || b.d.scissor[3] <= 0) { b.skip = true; adopt(b); return; }
        Uniforms& u = b.d.u;
        u.size[0] = (float)b.color->w; u.size[1] = (float)b.color->h;
        u.blend[0] = 1;
        u.alpha[1] = 255;
        u.fx[3] = 1e9f;
        u.edge[0] = u.edge[1] = 1e9f;
        if (m_regs.read(GS_REG_FBA_1 + c) & 1) u.func[3] = 128;

        if (p.tme) { bind_source(b, c); if (b.skip) { adopt(b); return; } }
        else u.fx[0] = kFxNone;
        if (p.abe) blend_state(b, m_regs.read(GS_REG_ALPHA_1 + c));
        b.snap = b.sprite && (!p.tme || p.fst);

        if (u.fx[0] == kFxDepthIndex) {
            /* Sampling the depth buffer and testing against it: the shader
             * does the test, on the value it reads anyway. */
            if (ztst != 2 || b.d.zwrite) WARN_ONCE("depth fog with ztst %u", ztst);
            b.depth = nullptr; b.d.depth = 0; b.d.ztst = 1; b.d.zwrite = false;
            b.single = true;
        }
        if (!(m_regs.read(GS_REG_COLCLAMP) & 1)) {
            const bool counts = !p.tme && p.abe && b.d.blend == Blend::Add && u.blend[0] == 1 && (b.color->count || b.color->cleared);
            if (counts) { b.d.shader = Shader::Count; b.color->count = true; }
            else WARN_ONCE("COLCLAMP 0 outside a sum on a cleared target");
        } else if (b.color->count && p.abe) WARN_ONCE("modulo sum blended with a colour");

        if (test & 1) { b.atst = test >> 1 & 7; b.aref = test >> 4 & 255; b.afail = test >> 12 & 3; }
        if (test >> 14 & 1) {
            b.d.shader = Shader::Effect;
            u.fx[1] = test >> 15 & 1 ? 2.0f : 1.0f;
            b.d.tex[2] = b.color->tex;
            b.single = true;
        }
        adopt(b);
    }

    void take_blocks(const Batch& b) {
        if (b.skip) return;
        if (b.d.zwrite) claim(*b.depth, (uint32_t)b.sc[1], (uint32_t)b.sc[3]);
        claim(*b.color, (uint32_t)b.sc[1], (uint32_t)b.sc[3]);
    }

    void adopt(const Batch& b) {
        /* Same state after all: registers were rewritten with other values
         * that lead to the same draw, which two uploads of one texture do. */
        if (m_batch.color == b.color && !b.skip && !m_batch.skip && m_batch.sprite == b.sprite && m_batch.iip == b.iip
            && m_batch.fst == b.fst && m_batch.ofx == b.ofx && m_batch.ofy == b.ofy && m_batch.atst == b.atst
            && m_batch.aref == b.aref && m_batch.afail == b.afail && m_batch.tme == b.tme && !b.single
            && std::memcmp(&m_batch.d, &b.d, sizeof(Draw)) == 0) { take_blocks(b); return; }
        flush();
        if (b.color && m_last_color != b.color) { ++m_stats.target_changes; m_last_color = b.color; }
        m_batch = b;
        m_dirty = false;
        ++m_serial;
        /* Now and not when the batch is drawn: an upload that lands meanwhile
         * is newer than the drawing. */
        take_blocks(b);
    }

    /* The alpha test as an interval of source alpha. */
    static bool test_interval(uint32_t atst, uint32_t ref, float* a) {
        float lo = 0, hi = 255;
        bool inv = false;
        switch (atst) {
            case 0: lo = 1; hi = 0; break;
            case 2: hi = (float)ref - 1; break;
            case 3: hi = (float)ref; break;
            case 4: lo = hi = (float)ref; break;
            case 5: lo = (float)ref; break;
            case 6: lo = (float)ref + 1; break;
            case 7: lo = hi = (float)ref; inv = true; break;
            default: break;
        }
        a[0] = lo; a[1] = hi; a[2] = inv ? 1.0f : 0.0f;
        return inv;
    }

    void flush() {
        const uint32_t count = m_in - m_batch_first;
        if (!count) { m_amin = 255; m_amax = 0; return; }
        Batch& b = m_batch;
        Draw& d = b.d;
        bool pass = true, fail = false;
        if (b.atst != 1) {
            /* What source alphas can this batch produce? Most textures sit on
             * one side of the test, and then there is no test to run. */
            uint32_t lo = m_amin, hi = m_amax;
            if (b.tme && b.tcc) {
                const uint32_t tl = b.tamin, th = b.tamax;
                if (b.tfx == GS_TFX_MODULATE) { lo = lo * tl >> 7; hi = hi * th >> 7; }
                else if (b.tfx == GS_TFX_HIGHLIGHT) { lo += tl; hi += th; }
                else { lo = tl; hi = th; }
            }
            lo = std::min(lo, 255u); hi = std::min(hi, 255u);
            const bool inv = test_interval(b.atst, b.aref, d.u.alpha);
            const bool all = !inv && lo >= d.u.alpha[0] && hi <= d.u.alpha[1];
            const bool none = !inv && (hi < d.u.alpha[0] || lo > d.u.alpha[1]);
            if (b.afail == 2) WARN_ONCE("AFAIL 2 (depth only) drops the failing pixels");
            const bool keeps_colour = b.afail & 1;
            pass = !none;
            fail = !all && keeps_colour;
            if (b.afail == 1 && !d.zwrite) { pass = true; fail = false; }
            else if (!all && !none && d.shader != Shader::Effect) {
                if (d.shader == Shader::Tex) d.shader = Shader::TexTest;
                else d.shader = Shader::Effect;
            }
            if (all || none || (pass && !fail && b.afail == 1)) { d.u.alpha[0] = 0; d.u.alpha[1] = 255; d.u.alpha[2] = 0; }
        }
        if (pass) emit(d, count);
        if (fail) {
            Draw f = d;
            f.zwrite = false;
            f.alpha_write = b.afail != 3;
            if (pass) f.u.alpha[2] = d.u.alpha[2] > 0 ? 0.0f : 1.0f;
            emit(f, count);
        }
        b.color->writes++;
        b.color->cleared = false;
        if (d.zwrite) b.depth->writes++;
        m_batch_first = m_in;
        m_amin = 255; m_amax = 0;
        ++m_serial;
        /* The state above was edited for this batch only. */
        m_dirty = true;
        m_batch.color = nullptr;
    }

    void emit(const Draw& d, uint32_t count) {
        m_gpu->draw(d, m_batch_first, count);
        ++m_stats.draws;
    }

    /* ---- vertices -------------------------------------------------------- */

    void vertex(uint64_t xy, uint32_t z, bool kick) {
        static const uint8_t kNeed[8] = {1, 2, 2, 3, 3, 3, 2, 1};
        const uint32_t need = kNeed[m_prim];
        if (m_queued == need) {
            if (m_prim == 5) m_q3[1] = m_q3[2];
            else { m_q3[0] = m_q3[1]; if (need == 3) m_q3[1] = m_q3[2]; }
            --m_queued;
        }
        QueuedVertex& q = m_q3[m_queued++];
        q.x = (int32_t)(xy & 0xFFFF); q.y = (int32_t)(xy >> 16 & 0xFFFF);
        q.z = z; q.rgba = m_rgba;
        q.s = m_s; q.t = m_t; q.q = m_q; q.uv = m_uv;
        q.batch = 0;
        if (m_queued != need) return;
        if (kick) primitive();
        if (m_prim == 0 || m_prim == 1 || m_prim == 3 || m_prim == 6) m_queued = 0;
    }

    void primitive() {
        if (m_prim == 1 || m_prim == 2 || m_prim == 7) { WARN_ONCE("line primitives are not drawn"); return; }
        if (m_vn + 4 > m_stream.vcap || m_in + 6 > m_stream.icap) {
            flush();
            m_stream = m_gpu->next_stream();
            m_vn = m_in = m_batch_first = 0;
            ++m_serial;
        }
        if (m_prim == 6 || m_prim == 0) { sprite(); return; }
        if (m_dirty) resolve(0);
        if (m_batch.skip) return;
        const bool flat = !m_batch.iip;
        for (int k = 0; k < 3; ++k) {
            QueuedVertex& q = m_q3[k];
            if (q.batch != m_serial || (flat && q.rgba != m_q3[2].rgba)) {
                Vertex& v = m_stream.v[m_vn];
                v.x = (float)(q.x - m_batch.ofx) * (1.0f / 16) + 0.5f;
                v.y = (float)(q.y - m_batch.ofy) * (1.0f / 16) + 0.5f;
                v.z = (float)q.z * kZScale;
                v.rgba = flat ? m_q3[2].rgba : q.rgba;
                if (m_batch.fst) {
                    v.s = (float)(q.uv & 0xFFFF) * m_batch.uv_u; v.t = (float)(q.uv >> 16) * m_batch.uv_v; v.q = 1;
                } else { v.s = q.s * m_batch.st_s; v.t = q.t * m_batch.st_t; v.q = q.q; }
                const uint32_t a = v.rgba >> 24;
                if (a < m_amin) m_amin = a;
                if (a > m_amax) m_amax = a;
                q.batch = flat && q.rgba != m_q3[2].rgba ? 0 : m_serial;
                q.index = m_vn++;
                ++m_stats.vertices;
            }
            m_stream.i[m_in + k] = q.index;
        }
        m_in += 3;
        m_stats.indices += 3;
    }

    void sprite() {
        QueuedVertex a = m_q3[0], b = m_prim == 6 ? m_q3[1] : m_q3[0];
        if (m_prim == 0) { /* a point is the pixel it falls in */
            a.x = (a.x + 8) & ~15; a.y = (a.y + 8) & ~15;
            b.x = a.x + 16; b.y = a.y + 16;
        }
        /* The target may have to be taller than the last sprite needed. */
        const uint32_t ctx = (uint32_t)m_regs.read(GS_REG_PRIM) >> 9 & 1;
        const Xyoffset of = decode_xyoffset(m_regs.read(GS_REG_XYOFFSET_1 + ctx));
        const int bottom = (std::max(a.y, b.y) - of.ofy + 15) >> 4;
        if (bottom <= 0) return;
        if (m_dirty || (m_batch.color && (uint32_t)bottom > m_batch.color->h && m_batch.rows > m_batch.color->h)) resolve((uint32_t)bottom);
        Batch& s = m_batch;
        if (s.skip) return;

        float x[2] = {(float)(a.x - s.ofx) / 16, (float)(b.x - s.ofx) / 16};
        float y[2] = {(float)(a.y - s.ofy) / 16, (float)(b.y - s.ofy) / 16};
        if (x[0] == x[1] || y[0] == y[1]) return;
        float u[2], v[2];
        const float q = s.fst ? 1.0f : b.q;
        if (s.fst) {
            u[0] = (float)(a.uv & 0xFFFF) * s.uv_u; v[0] = (float)(a.uv >> 16) * s.uv_v;
            u[1] = (float)(b.uv & 0xFFFF) * s.uv_u; v[1] = (float)(b.uv >> 16) * s.uv_v;
        } else {
            u[0] = a.s * s.st_s; v[0] = a.t * s.st_t; u[1] = b.s * s.st_s; v[1] = b.t * s.st_t;
        }
        if (s.snap) {
            /* The GS covers whole pixels ceil(x0) to ceil(x1). Move the edges
             * there and the coordinates with them, so a larger target gets
             * the same rectangle and the same texels per pixel. */
            const float du = (u[1] - u[0]) / (x[1] - x[0]), dv = (v[1] - v[0]) / (y[1] - y[0]);
            const float x0 = x[0], y0 = y[0];
            float u0 = u[0], v0 = v[0];
            if (s.shift_nearest) {
                /* Read texel centres, whichever part of the texel the game
                 * aimed at: a larger target would show the difference. */
                const float tu = 16 * s.uv_u, tv = 16 * s.uv_v;
                const float pu = (u0 + (std::ceil(x0) - x0) * du) / tu, pv = (v0 + (std::ceil(y0) - y0) * dv) / tv;
                u0 += (std::floor(pu) + 0.5f - pu) * tu;
                v0 += (std::floor(pv) + 0.5f - pv) * tv;
            }
            for (int k = 0; k < 2; ++k) {
                x[k] = std::ceil(x[k]); y[k] = std::ceil(y[k]);
                u[k] = u0 + (x[k] - 0.5f - x0) * du; v[k] = v0 + (y[k] - 0.5f - y0) * dv;
            }
        } else for (int k = 0; k < 2; ++k) { x[k] += 0.5f; y[k] += 0.5f; }

        if (full_clear(x, y, b)) return;
        const uint32_t base = m_vn;
        for (int k = 0; k < 4; ++k)
            m_stream.v[m_vn++] = Vertex{x[k & 1], y[k >> 1], (float)b.z * kZScale, b.rgba, u[k & 1], v[k >> 1], q};
        static const uint8_t kQuad[6] = {0, 1, 2, 2, 1, 3};
        for (uint8_t k : kQuad) m_stream.i[m_in++] = base + k;
        const uint32_t alpha = b.rgba >> 24;
        m_amin = std::min(m_amin, alpha); m_amax = std::max(m_amax, alpha);
        m_stats.vertices += 4; m_stats.indices += 6;
        if (s.single) {
            s.d.u.fx[3] = (float)b.z * kZScale;
            flush();
        }
    }

    bool full_clear(const float* x, const float* y, const QueuedVertex& b) {
        const Batch& s = m_batch;
        if (s.tme || s.d.blend != Blend::Off || s.atst != 1 || s.d.ztst != 1 || s.single || s.d.shader != Shader::Flat) return false;
        const float w = (float)s.color->w, h = (float)s.color->h;
        /* At 60 Hz the game draws 448 lines and one blur reads 512. Clearing
         * the 64 it never shows costs nothing and is still a clear. */
        const float rows = h == 512 ? 448 : h;
        if (s.sc[0] || s.sc[1] || s.sc[2] != (int)w || (float)s.sc[3] < rows) return false;
        if (std::min(x[0], x[1]) > 0 || std::min(y[0], y[1]) > 0 || std::max(x[0], x[1]) < w || std::max(y[0], y[1]) < rows) return false;
        m_batch_first = m_in; /* whatever this batch had drawn is covered */
        Target* c = s.color; Target* z = s.d.zwrite ? s.depth : nullptr;
        m_gpu->clear_color(c->tex, b.rgba);
        c->count = false; c->cleared = (b.rgba & 0xFFFFFF) == 0; c->writes++;
        if (z) { m_gpu->clear_depth(z->tex, (float)b.z * kZScale); z->writes++; }
        ++m_stats.clears;
        return true;
    }

    /* ---- display --------------------------------------------------------- */

    bool scanout(unsigned field) {
        const ScanoutPlan plan = crtc_plan(m_regs, GSR_RASTER_CRT, GSR_DEINTERLACE_BOB, field);
        if (!plan.have_picture) return false;
        const ScanoutPush& p = plan.push;
        if (p.c1_enable && p.c2_enable) WARN_ONCE("two display circuits: only the second is shown");
        const uint32_t base = p.c2_enable ? p.c2_base_block : p.c1_base_block, bw = p.c2_enable ? p.c2_fbw : p.c1_fbw;
        const uint32_t w = std::min(p.c2_enable ? p.c2_w : p.c1_w, p.frame_w), psm = p.c2_enable ? p.c2_psm : p.c1_psm;
        uint32_t h = std::min(p.c2_enable ? p.c2_h : p.c1_h, p.interlaced ? p.frame_h / 2 : p.frame_h);
        float left = (float)(p.c2_enable ? p.c2_dbx : p.c1_dbx), top = (float)(p.c2_enable ? p.c2_dby : p.c1_dby);
        if (p.interlaced && !p.ffmd) h *= 2;
        /* The two fields' lines are half a line apart. Which way round is
         * measured: this one holds still, the other trembles. */
        else if (p.interlaced) top += field & 1 ? 0.25f : -0.25f;
        if (!w || !h) return false;

        Draw d;
        d.shader = Shader::Tex;
        const uint16_t o = m_owner[base & kBlockMask];
        float sw, sh;
        if (o & kTargetBit) {
            const Target& t = m_targets[o & ~kTargetBit];
            const uint32_t rows = base / 32 - t.fbp;
            if (base / 32 < t.fbp || t.fbw != bw || rows % bw || t.depth || t.z_source) { WARN_ONCE("display circuit inside another target"); return false; }
            top += (float)(rows / bw * 32);
            d.tex[0] = t.tex; sw = (float)t.w; sh = (float)t.h;
        } else {
            uint32_t tw = 6, th = 6;
            while ((1u << tw) < w && tw < 10) ++tw;
            while ((1u << th) < h && th < 10) ++th;
            const uint64_t tex0 = base | (uint64_t)bw << 14 | (uint64_t)psm << 20 | (uint64_t)tw << 26 | (uint64_t)th << 30;
            const Texture* t = texture(tex0, 0, 0);
            if (!t) return false;
            d.tex[0] = t->gpu; sw = (float)(1u << tw); sh = (float)(1u << th);
        }
        if (m_vn + 4 > m_stream.vcap || m_in + 6 > m_stream.icap) { m_stream = m_gpu->next_stream(); m_vn = m_in = 0; }
        d.color = m_gpu->output();
        d.sampler = sampler_index(true, true, true, GS_FILT_LINEAR);
        float ow = (float)m_cfg.out_w, oh = (float)m_cfg.out_h, x0 = 0, x1 = ow;
        if (!m_cfg.native) {
            const float shown = std::min(ow, std::round(oh * (float)(m_aspect > 0 && !p.interlaced ? m_aspect : plan.display_aspect)));
            x0 = std::floor((ow - shown) / 2); x1 = x0 + shown;
        } else { x1 = (float)w; }
        const float y1 = m_cfg.native ? (float)h : oh;
        m_gpu->clear_color(d.color, 0xFF000000);
        d.scissor[2] = (int)ow; d.scissor[3] = (int)oh;
        d.u.blend[0] = 1; d.u.alpha[1] = 255;
        d.u.tex[0] = -1e6f; d.u.tex[1] = 255;
        d.u.func[1] = 1; /* decal, opaque */
        d.u.size[0] = ow; d.u.size[1] = oh;
        d.u.edge[0] = d.u.edge[1] = 1e9f;
        const uint32_t base_v = m_vn, first = m_in;
        for (int k = 0; k < 4; ++k)
            m_stream.v[m_vn++] = Vertex{k & 1 ? x1 : x0, k >> 1 ? y1 : 0, 0, 0x80808080, (left + (k & 1 ? w : 0)) / sw, (top + (k >> 1 ? h : 0)) / sh, 1};
        static const uint8_t kQuad[6] = {0, 1, 2, 2, 1, 3};
        for (uint8_t k : kQuad) m_stream.i[m_in++] = base_v + k;
        m_batch_first = m_in;
        m_gpu->draw(d, first, 6);
        return true;
    }

    static constexpr uint32_t kMaxTargets = 64;

    std::unique_ptr<Gpu> m_gpu;
    Config m_cfg;
    Stats m_stats;
    RegisterFile m_regs;
    GifDecodeState m_gif[3];
    LocalMemory m_mem;
    ClutCache m_clut;
    TransferEngine m_engine;

    uint16_t m_owner[kBlocks] = {};
    bool m_fresh[kBlocks] = {}; /* an upload's block is in local memory too */
    std::unordered_map<uint64_t, BlockList> m_block_lists;
    std::deque<Upload> m_uploads; /* 0 unused */
    std::vector<uint16_t> m_free_uploads;
    uint16_t m_receiving = 0;
    uint16_t m_canvas = 0;
    uint32_t m_tile_x = 0, m_tile_y = 0, m_tile_bytes = 0;
    bool m_canvas_dirty = false;
    uint32_t m_canvas_tex = 0, m_canvas_w = 0;

    Target m_targets[kMaxTargets];
    uint32_t m_target_count = 0;
    float m_sx = 1, m_sy = 1, m_dy = 1;
    uint32_t m_display_fbp = ~0u;

    std::unordered_map<uint64_t, Texture> m_textures;
    size_t m_texture_bytes = 0;
    std::vector<uint32_t> m_pixels;
    uint32_t m_pal[256];

    /* vertex state */
    uint32_t m_prim = 7, m_rgba = 0, m_uv = 0;
    float m_s = 0, m_t = 0, m_q = 1;
    QueuedVertex m_q3[3];
    uint32_t m_queued = 0;

    Batch m_batch;
    const Target* m_last_color = nullptr;
    bool m_dirty = true;
    uint32_t m_serial = 1;
    Stream m_stream;
    uint32_t m_vn = 0, m_in = 0, m_batch_first = 0;
    uint32_t m_amin = 255, m_amax = 0;

    double m_aspect = 0;
    uint64_t m_last_dispfb = ~0ull;
    bool m_traffic = false;
    uint32_t m_frame = 0;
};

} // namespace

std::unique_ptr<Backend> make_backend(std::unique_ptr<Gpu> gpu, const Config& config) {
    return std::make_unique<HwBackend>(std::move(gpu), config);
}

} // namespace gshw
