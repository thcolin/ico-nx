/* gs/hw/hw_replay.cpp: a capture through the hardware backend, headless.
 *
 *   icorecomp-gs-hw-replay <dump> [--native] [--size WxH] [--aspect A]
 *                          [--out picture.ppm] [--null] [--stats]
 *
 * Writes the last picture the capture shows and prints the counters. --null
 * runs the core without a GPU, which is how its own CPU time is measured.
 *
 * On the Switch it is a homebrew that plays sdmc:/switch/ico/gs/test.gs in a
 * loop on screen until + is held, and writes the same counters, GPU time
 * included, to log.txt beside it.
 */
#include "hw_backend.h"

#include "../render/gs_dump_parse.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef __SWITCH__
#include <switch.h>
#endif

using namespace gshw;

namespace {

#ifndef __SWITCH__
class NullGpu final : public Gpu {
    std::vector<Vertex> v = std::vector<Vertex>(1u << 18);
    std::vector<uint32_t> i = std::vector<uint32_t>(1u << 19);
    uint32_t next = 1;
    uint32_t create(uint32_t, uint32_t, uint32_t, Format, bool) override { return ++next; }
    void destroy(uint32_t) override {}
    void upload(uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*) override {}
    Stream next_stream() override { return {v.data(), i.data(), (uint32_t)v.size(), (uint32_t)i.size()}; }
    void copy(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void resize(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) override {}
    void clear_color(uint32_t, uint32_t) override {}
    void clear_depth(uint32_t, float) override {}
    void draw(const Draw&, uint32_t, uint32_t) override {}
    uint32_t output() override { return 1; }
    void present() override {}
};
#endif

struct Replay final : gsr::DumpSink {
    Backend* b = nullptr;
    bool stats = false;
    uint32_t frames = 0;
    Stats total{};
    uint64_t worst = 0, gpu_ns = 0, pictures = 0;

    void gif(int path, const uint8_t* d, uint32_t qw) override { b->submit_gif(path, d, qw); }
    void priv_snapshot(const uint64_t* lo, const uint64_t* hi) override {
        for (uint32_t i = 0; i < 0x100; ++i) { b->write_priv(i * 16, lo[i * 2]); b->write_priv(0x1000 + i * 16, hi[i * 2]); }
    }
    static void line(const char* what, const Stats& s, double n) {
        std::printf("%s: %.0f KiB GIF, %.0f vertices, %.0f indices, %.1f draws, %.1f target changes, %.1f transfers, "
                    "%.1f textures created (%.0f KiB), %.1f clears, %.2f ms CPU\n",
                    what, s.gif_bytes / 1024 / n, s.vertices / n, s.indices / n, s.draws / n, s.target_changes / n, s.transfers / n,
                    s.tex_created / n, s.tex_bytes / 1024 / n, s.clears / n, s.cpu_ns / 1e6 / n);
    }
    void vsync(unsigned field) override {
        b->vsync(field);
        const Stats s = b->take_stats();
        char name[32];
        std::snprintf(name, sizeof name, "field %u", frames);
        if (stats) line(name, s, 1);
        if (++frames <= 2) return; /* the first ones fill the texture cache */
        const uint64_t* from = (const uint64_t*)&s;
        uint64_t* to = (uint64_t*)&total;
        for (size_t i = 0; i < sizeof(Stats) / 8; ++i) to[i] += from[i];
        if (s.cpu_ns > worst) worst = s.cpu_ns;
        if (s.draws) { gpu_ns += b->gpu().gpu_ns(); ++pictures; }
    }
};

} // namespace

#ifdef __SWITCH__
int main() {
    if (!std::freopen("sdmc:/switch/ico/gs/log.txt", "w", stdout)) return 1;
    dup2(fileno(stdout), fileno(stderr));
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    {
        auto backend = make_backend(make_deko3d_gpu(nwindowGetDefault(), 1280, 720), Config{});
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtons(&pad) & HidNpadButton_Plus) break;
            Replay r;
            r.b = backend.get();
            char err[256];
            if (!gsr::dump_parse("sdmc:/switch/ico/gs/test.gs", r, err, sizeof err, nullptr)) { std::printf("%s\n", err); break; }
            if (r.frames < 3) break;
            Replay::line("mean", r.total, r.frames - 2);
            std::printf("worst field %.2f ms CPU, GPU %.2f ms per picture drawn\n", r.worst / 1e6, r.gpu_ns / 1e6 / (r.pictures ? r.pictures : 1));
            std::fflush(stdout);
        }
    }
    return 0;
}
#else
int main(int argc, char** argv) {
    const char* dump = nullptr; const char* out = nullptr;
    Config cfg;
    bool null = false;
    double aspect = 0;
    Replay r;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--native")) { cfg.native = true; cfg.out_w = 512; cfg.out_h = 256; }
        else if (!std::strcmp(argv[i], "--null")) null = true;
        else if (!std::strcmp(argv[i], "--stats")) r.stats = true;
        else if (!std::strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!std::strcmp(argv[i], "--aspect") && i + 1 < argc) aspect = std::atof(argv[++i]);
        else if (!std::strcmp(argv[i], "--scale") && i + 1 < argc) cfg.scale = (float)std::atof(argv[++i]);
        else if (!std::strcmp(argv[i], "--size") && i + 1 < argc) std::sscanf(argv[++i], "%ux%u", &cfg.out_w, &cfg.out_h);
        else dump = argv[i];
    }
    if (!dump) { std::fprintf(stderr, "icorecomp-gs-hw-replay <dump> [--native] [--size WxH] [--aspect A] [--out x.ppm] [--null] [--stats]\n"); return 2; }
    auto backend = make_backend(null ? std::make_unique<NullGpu>() : make_gl_gpu(cfg.out_w, cfg.out_h), cfg);
    backend->set_widescreen_aspect(aspect);
    r.b = backend.get();
    char err[256];
    const bool ok = gsr::dump_parse(dump, r, err, sizeof err, nullptr);
    if (!ok) std::fprintf(stderr, "%s\n", err);
    if (r.frames > 2) { Replay::line("mean", r.total, r.frames - 2); std::printf("worst field %.2f ms CPU\n", r.worst / 1e6); }
    std::vector<uint32_t> px;
    uint32_t w, h;
    if (out && backend->gpu().read_output(px, w, h)) {
        FILE* f = std::fopen(out, "wb");
        if (!f) { std::perror(out); return 1; }
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        for (uint32_t p : px) std::fwrite(&p, 1, 3, f);
        std::fclose(f);
    }
    return ok ? 0 : 1;
}
#endif
