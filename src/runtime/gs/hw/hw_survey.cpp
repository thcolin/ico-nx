/* gs/hw/hw_survey.cpp: what a GS capture uses.
 *
 *   icorecomp-gs-survey <dump> [first last]   histograms over a frame range
 *   icorecomp-gs-survey <dump> --trace N      draw passes of frame N, in order
 */
#include "../render/gif_decode.h"
#include "../render/gs_dump_parse.h"
#include "../render/gs_regs.h"

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace gsr;

namespace {

std::string fmt(const char* f, ...) {
    char b[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

struct Count { uint64_t prims = 0, verts = 0; uint32_t first = ~0u, last = 0; };

struct Survey final : DumpSink {
    RegisterFile r;
    GifDecodeState st[3];
    uint32_t frame = 0, first = 0, last = ~0u;
    bool trace = false;
    std::map<std::string, std::map<std::string, Count>> h;
    uint32_t queued = 0;
    int32_t vx[3]{}, vy[3]{};
    uint32_t vz[3]{}, vc[3]{};
    std::map<uint32_t, uint32_t> colours;
    /* open pass */
    std::string key, desc;
    uint64_t pprims = 0;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t zlo = ~0u, zhi = 0;
    uint64_t image_bytes = 0, frames = 0;
    /* counters the standing state feeds, so a run of primitives formats once */
    std::vector<Count*> cached;
    bool dirty = true, caching = false;

    bool on() const { return frame >= first && frame <= last; }
    void add(const char* what, const std::string& k, uint64_t p = 1, uint64_t v = 0) {
        Count& c = h[what][k];
        c.prims += p; c.verts += v;
        c.first = std::min(c.first, frame); c.last = std::max(c.last, frame);
        if (caching) cached.push_back(&c);
    }

    void gif(int path, const uint8_t* d, uint32_t qw) override {
        if (on()) add("bytes per path", fmt("PATH%d", path + 1), qw * 16);
        gif_decode(st[path], d, qw, *this);
    }
    void vsync(unsigned) override {
        if (trace && on()) { flush(); std::printf("---- vsync, field %u\n", frame); }
        if (on()) {
            ++frames;
            add("CRTC", fmt("PMODE %04" PRIx64 " SMODE1.CMOD %u SMODE2 %" PRIx64 " DISPFB1 %" PRIx64 " DISPLAY1 %" PRIx64 " DISPFB2 %" PRIx64 " DISPLAY2 %" PRIx64,
                r.read_priv(0), decode_smode1(r.read_priv(0x10)).cmod, r.read_priv(0x20), r.read_priv(0x70), r.read_priv(0x80), r.read_priv(0x90), r.read_priv(0xA0)));
        }
        ++frame;
    }
    void priv_snapshot(const uint64_t* lo, const uint64_t* hi) override {
        for (int i = 0; i < 0x100; ++i) { r.priv_lo[i] = lo[i * 2]; r.priv_hi[i] = hi[i * 2]; }
    }
    void note(const char* w) { add("notes", w); }
    void image(const uint8_t*, uint32_t qw) { if (on()) image_bytes += qw * 16ull; }

    void flush() {
        if (pprims) std::printf("%6" PRIu64 " prims  [%d,%d %d,%d] z %x..%x  %s\n", pprims, x0 >> 4, y0 >> 4, x1 >> 4, y1 >> 4, zlo, zhi, desc.c_str());
        if (pprims) {
            int n = 0;
            for (auto& [c, k] : colours) if (++n <= 6) std::printf("            %08x x%u\n", c, k);
            colours.clear();
        }
        pprims = 0; x0 = y0 = 1 << 30; x1 = y1 = -(1 << 30); zlo = ~0u; zhi = 0;
    }

    void draw(uint32_t n) {
        if (!trace && !dirty) {
            for (Count* c : cached) { ++c->prims; c->last = frame; }
            return;
        }
        const uint64_t pr = r.read(GS_REG_PRIM);
        Prim p = decode_prim((r.read(GS_REG_PRMODECONT) & 1) ? pr : r.read(GS_REG_PRMODE));
        p.prim = (uint32_t)pr & 7;
        const uint32_t c = p.ctxt;
        const Frame f = decode_frame(r.read(GS_REG_FRAME_1 + c));
        const Zbuf z = decode_zbuf(r.read(GS_REG_ZBUF_1 + c));
        const uint64_t t0 = r.read(GS_REG_TEX0_1 + c), t1 = r.read(GS_REG_TEX1_1 + c), test = r.read(GS_REG_TEST_1 + c),
                       al = r.read(GS_REG_ALPHA_1 + c), cl = r.read(GS_REG_CLAMP_1 + c), texa = r.read(GS_REG_TEXA);
        const uint32_t tl = (uint32_t)t0, th = (uint32_t)(t0 >> 32);
        const Scissor sc = decode_scissor(r.read(GS_REG_SCISSOR_1 + c));
        const Xyoffset of = decode_xyoffset(r.read(GS_REG_XYOFFSET_1 + c));
        static const char* kN[] = {"point", "line", "line", "triangle", "triangle", "triangle", "sprite", "?"};
        const std::string sp = fmt("%s iip%u tme%u fge%u abe%u aa%u fst%u", kN[p.prim], p.iip, p.tme, p.fge, p.abe, p.aa1, p.fst);
        const std::string sf = fmt("fbp %03x fbw %u psm %02x fbmsk %08x", f.fbp, f.fbw, f.psm, f.fbmsk);
        const std::string sz = fmt("zbp %03x psm %02x zmsk %u", z.zbp, z.psm, z.zmsk);
        const std::string ste = fmt("ate%u atst%u aref%02x afail%u date%u datm%u zte%u ztst%u", (unsigned)(test & 1), (unsigned)(test >> 1 & 7), (unsigned)(test >> 4 & 255),
            (unsigned)(test >> 12 & 3), (unsigned)(test >> 14 & 1), (unsigned)(test >> 15 & 1), (unsigned)(test >> 16 & 1), (unsigned)(test >> 17 & 3));
        const std::string sa = p.abe ? fmt("A%u B%u C%u D%u fix %02x", (unsigned)(al & 3), (unsigned)(al >> 2 & 3), (unsigned)(al >> 4 & 3), (unsigned)(al >> 6 & 3), (unsigned)(al >> 4 & 3) == 2 ? (unsigned)(al >> 32 & 255) : 0) : "-";
        const std::string stx = p.tme ? fmt("tbp %04x tbw %u psm %02x %ux%u tcc%u tfx%u", gs_tex0_tbp0(tl), gs_tex0_tbw(tl), gs_tex0_psm(tl), 1u << gs_tex0_tw(tl), 1u << gs_tex0_th(tl, th), gs_tex0_tcc(th), gs_tex0_tfx(th)) : "-";
        const std::string smi = p.tme ? fmt("lcm%u mxl%u mmag%u mmin%u mtba%u l%u k%d", gs_tex1_lcm((uint32_t)t1), gs_tex1_mxl((uint32_t)t1), gs_tex1_mmag((uint32_t)t1), gs_tex1_mmin((uint32_t)t1), gs_tex1_mtba((uint32_t)t1), gs_tex1_l((uint32_t)t1), gs_tex1_k((uint32_t)(t1 >> 32))) : "-";
        const std::string scl = p.tme ? fmt("wms%u wmt%u", (unsigned)(cl & 3), (unsigned)(cl >> 2 & 3)) + ((cl & 3) > 1 || (cl >> 2 & 3) > 1 ? fmt(" u %u..%u v %u..%u", gs_clamp_minu((uint32_t)cl), gs_clamp_maxu((uint32_t)cl), gs_clamp_minv((uint32_t)cl, (uint32_t)(cl >> 32)), gs_clamp_maxv((uint32_t)(cl >> 32))) : "") : "-";
        if (trace) {
            const std::string k = sp + "|" + sf + "|" + sz + "|" + ste + "|" + sa + "|" + (p.tme && f.fbp != 0x1ff ? stx + "|" + smi + "|" + scl : "");
            if (k != key) {
                flush(); key = k;
                desc = k + fmt("|sc %u-%u %u-%u of %x,%x", sc.x0, sc.x1, sc.y0, sc.y1, of.ofx, of.ofy);
                if (p.fge) desc += fmt("|fogcol %06x", (unsigned)r.read(GS_REG_FOGCOL));
            }
            ++pprims;
            for (uint32_t i = 0; i < n; ++i) {
                x0 = std::min(x0, vx[i] - of.ofx); y0 = std::min(y0, vy[i] - of.ofy);
                x1 = std::max(x1, vx[i] - of.ofx); y1 = std::max(y1, vy[i] - of.ofy);
                zlo = std::min(zlo, vz[i]); zhi = std::max(zhi, vz[i]);
                if (!p.tme || p.prim == 6) ++colours[vc[i]];
            }
            return;
        }
        if (p.prim == 6) {
            const int w = std::abs(vx[1] - vx[0]) >> 4, hh = std::abs(vy[1] - vy[0]) >> 4;
            if (w * hh > 60000 || w >= 500) add("large sprites", fmt("%dx%d ", w, hh) + sf + " | " + stx + " | " + sa);
        }
        cached.clear(); caching = true; dirty = p.prim == 6;
        add("PRIM", sp); add("FRAME", sf); add("ZBUF", sz); add("TEST", ste);
        add("ALPHA", p.abe ? sa + (gs_tex0_tcc(th) && p.tme ? "" : " (vertex alpha)") : "no blending");
        add("SCISSOR", fmt("%u-%u %u-%u", sc.x0, sc.x1, sc.y0, sc.y1));
        add("XYOFFSET", fmt("%x,%x", of.ofx, of.ofy));
        add("misc", fmt("fba%u pabe%u colclamp%u dthe%u scanmsk%u prmodecont%u", (unsigned)r.read(GS_REG_FBA_1 + c) & 1, (unsigned)r.read(GS_REG_PABE) & 1, (unsigned)r.read(GS_REG_COLCLAMP) & 1, (unsigned)r.read(GS_REG_DTHE) & 1, (unsigned)r.read(GS_REG_SCANMSK) & 3, (unsigned)r.read(GS_REG_PRMODECONT) & 1));
        if (p.tme) {
            const uint32_t psm = gs_tex0_psm(tl);
            add("TEX0.PSM", fmt("psm %02x cpsm %02x csm%u", psm, gs_tex_index_bits(psm) ? gs_tex0_cpsm(th) : 0, gs_tex0_csm(th)));
            add("TFX", fmt("tfx%u tcc%u", gs_tex0_tfx(th), gs_tex0_tcc(th)));
            add("size", fmt("%ux%u", 1u << gs_tex0_tw(tl), 1u << gs_tex0_th(tl, th)));
            add("TEX1", smi); add("CLAMP", fmt("wms%u wmt%u", (unsigned)(cl & 3), (unsigned)(cl >> 2 & 3)));
            add("TEXA", fmt("%" PRIx64, texa));
            if (gs_tex0_tbp0(tl) < 0x2000 || !gs_tex_index_bits(psm)) add("direct texture", stx + " -> " + sf);
        }
        caching = false;
    }

    void reg(uint32_t a, uint64_t v) {
        if (a == GS_REG_TEX2_1 || a == GS_REG_TEX2_2) { r.reg[a - 0x10] = apply_tex2(r.reg[a - 0x10], v); dirty = true; if (on()) add("registers", "TEX2"); return; }
        if (a == GS_REG_PRIM || a == GS_REG_TEX0_1 || a == GS_REG_TEX0_2 || a == GS_REG_CLAMP_1 || a == GS_REG_CLAMP_2 || a > 0x11) {
            if (r.read(a) != v) dirty = true;
        }
        r.write(a, v);
        if (a == GS_REG_PRIM) queued = 0;
        if ((a == GS_REG_TEX0_1 || a == GS_REG_TEX0_2) && on() && !trace) add("CLD", fmt("%u", (unsigned)(v >> 61)));
        if (a == GS_REG_TRXDIR && on()) {
            const Bitbltbuf b = decode_bitbltbuf(r.read(GS_REG_BITBLTBUF));
            const Trxreg t = decode_trxreg(r.read(GS_REG_TRXREG));
            const Trxpos q = decode_trxpos(r.read(GS_REG_TRXPOS));
            if (trace) { flush(); std::printf("       TRX dir %u  %04x/%u/%02x -> %04x/%u/%02x  s %u,%u d %u,%u  %ux%u\n", (unsigned)v & 3, b.sbp, b.sbw, b.spsm, b.dbp, b.dbw, b.dpsm, q.ssax, q.ssay, q.dsax, q.dsay, t.rrw, t.rrh); }
            else {
                add("TRXDIR", (v & 3) == 0 ? fmt("0 dpsm %02x dbw %u %ux%u", b.dpsm, b.dbw, t.rrw, t.rrh) : fmt("%u spsm %02x dpsm %02x %ux%u", (unsigned)v & 3, b.spsm, b.dpsm, t.rrw, t.rrh), t.rrw * t.rrh);
            }
        }
        const bool kick = a == GS_REG_XYZ2 || a == GS_REG_XYZF2, nokick = a == GS_REG_XYZ3 || a == GS_REG_XYZF3;
        if (!kick && !nokick) {
            if (on() && !trace && a > 0x11 && a != 0x54) add("registers", fmt("%02x", a));
            return;
        }
        static const uint32_t kNeed[] = {1, 2, 2, 3, 3, 3, 2, 1};
        const uint32_t prim = (uint32_t)r.read(GS_REG_PRIM) & 7, need = kNeed[prim];
        if (queued == need) { /* strip/fan retention */
            if (prim == 5) { vx[1] = vx[2]; vy[1] = vy[2]; vz[1] = vz[2]; vc[1] = vc[2]; }
            else for (uint32_t i = 1; i < need; ++i) { vx[i - 1] = vx[i]; vy[i - 1] = vy[i]; vz[i - 1] = vz[i]; vc[i - 1] = vc[i]; }
            queued = need - 1;
        }
        vx[queued] = (int32_t)(v & 0xFFFF); vy[queued] = (int32_t)(v >> 16 & 0xFFFF);
        vz[queued] = (a == GS_REG_XYZF2 || a == GS_REG_XYZF3) ? (uint32_t)(v >> 32) & 0xFFFFFF : (uint32_t)(v >> 32);
        vc[queued] = (uint32_t)r.read(GS_REG_RGBAQ);
        ++queued;
        if (on()) add("vertices", a == GS_REG_XYZ2 ? "XYZ2" : a == GS_REG_XYZF2 ? "XYZF2" : a == GS_REG_XYZ3 ? "XYZ3" : "XYZF3");
        if (queued == need) {
            if (kick && on()) draw(need);
            if (prim == 0 || prim == 1 || prim == 3 || prim == 6) queued = 0;
        }
    }

    void report() {
        std::printf("fields %" PRIu64 ", image %.1f KiB/field\n", frames, double(image_bytes) / 1024 / double(frames ? frames : 1));
        for (auto& [w, m] : h) {
            std::vector<std::pair<std::string, Count>> v(m.begin(), m.end());
            std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second.prims > b.second.prims; });
            std::printf("\n== %s (%zu)\n", w.c_str(), v.size());
            size_t n = 0;
            for (auto& [k, c] : v) { std::printf("%12" PRIu64 "  %-60s  %u..%u\n", c.prims, k.c_str(), c.first, c.last); if (++n == 45) break; }
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "icorecomp-gs-survey <dump> [first last | --trace N]\n"); return 2; }
    Survey s;
    if (argc > 3 && !std::strcmp(argv[2], "--trace")) { s.trace = true; s.first = s.last = (uint32_t)std::atoi(argv[3]); s.flush(); }
    else if (argc > 3) { s.first = (uint32_t)std::atoi(argv[2]); s.last = (uint32_t)std::atoi(argv[3]); }
    char err[256];
    if (!dump_parse(argv[1], s, err, sizeof err, nullptr)) std::fprintf(stderr, "%s\n", err);
    if (!s.trace) s.report();
}
