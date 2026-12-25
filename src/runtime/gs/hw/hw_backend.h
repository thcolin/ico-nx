/* gs/hw/hw_backend.h: the GsBackend that draws with the GPU's rasteriser. */
#ifndef ICORECOMP_HW_BACKEND_H
#define ICORECOMP_HW_BACKEND_H

#include "hw_gpu.h"

#include "../gs_backend.h"

#include <memory>

namespace gshw {

struct Config {
    uint32_t out_w = 1280, out_h = 720;
    /* Targets at the GS's own size and the display circuit copied 1:1, to
     * compare with a reference renderer. */
    bool native = false;
    /* The lowest share of the output size the GPU load may bring the drawing
     * to, and the one it starts from. */
    float min_scale = 0.6f, scale = 1.0f;
};

struct Stats {
    uint64_t gif_bytes = 0, vertices = 0, indices = 0, draws = 0, target_changes = 0;
    uint64_t transfers = 0, tex_created = 0, tex_bytes = 0, clears = 0;
    uint64_t cpu_ns = 0; /* inside submit_gif and vsync, GPU calls included */
};

class Backend : public GsBackend {
public:
    virtual Stats take_stats() = 0;
    virtual Gpu& gpu() = 0;
};

std::unique_ptr<Backend> make_backend(std::unique_ptr<Gpu> gpu, const Config& config);

std::unique_ptr<Gpu> make_gl_gpu(uint32_t out_w, uint32_t out_h);
/* `native_window` is libnx's NWindow*. */
std::unique_ptr<Gpu> make_deko3d_gpu(void* native_window, uint32_t out_w, uint32_t out_h);

} // namespace gshw

#endif
