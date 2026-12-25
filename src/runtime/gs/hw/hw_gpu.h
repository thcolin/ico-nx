/* gs/hw/hw_gpu.h: what the GS core asks of a graphics API.
 *
 * Shaped by deko3d: vertices and indices go straight into this frame's slice
 * of a persistently mapped ring, a draw carries its whole state, textures are
 * written once, and nothing reads the GPU back during play. The GL
 * implementation (hw_gpu_gl.cpp) checks pictures on a PC, the deko3d one
 * (hw_gpu_deko3d.cpp) is the console's.
 */
#ifndef ICORECOMP_HW_GPU_H
#define ICORECOMP_HW_GPU_H

#include <cstdint>
#include <memory>
#include <vector>

namespace gshw {

/* x, y: native target pixels, already shifted so a pixel centre is .5.
 * z: GS depth times 2^-32. s, t, q: divided per fragment, like the GS. */
struct Vertex {
    float x, y, z;
    uint32_t rgba;
    float s, t, q;
};

/* std140, in step with shaders/gs.glsl. */
struct Uniforms {
    float blend[4];  /* Cs factor = x + y * As, Cd factor = z + w * As */
    float tex[4];    /* LOD offset, TA0 or -1, colour modulate, highlight */
    float alpha[4];  /* passing interval lo, hi, inverted, PABE */
    float func[4];   /* output alpha = x * Af + y * At + z * At * Af / 128, w = 128 for FBA */
    float fx[4];     /* effect source mode, destination alpha test, depth to index, Z limit */
    float size[4];   /* native target w, h, native source w, h */
    float edge[4];   /* last coordinate a clamped texture may sample s, t, sixteenths of
                      * a native texel per unit of s, t, or 0 */
};

enum class Format : uint8_t { Rgba8, Depth };
enum class Shader : uint8_t { Flat, Count, Tex, TexTest, Effect };
constexpr int kShaders = 5;
/* Every mode is Cs * 1 + Cd * factor on colour, source alpha kept as is; Sub
 * is Cd - Cs. */
enum class Blend : uint8_t { Off, Add, Sub, Const, Dual };

/* Effect source modes, Uniforms::fx[0]. */
enum : int { kFxPlain = 0, kFxNone = 1, kFxAem24 = 2, kFxCount24 = 3, kFxDepthIndex = 4 };

/* Sampler index: wrap s, wrap t, mag, min (GS MMIN code 0..5). */
constexpr uint32_t sampler_index(bool clamp_s, bool clamp_t, bool mag_linear, uint32_t mmin) {
    return (clamp_s ? 1u : 0u) | (clamp_t ? 2u : 0u) | (mag_linear ? 4u : 0u) | (mmin << 3);
}
constexpr uint32_t kSamplers = 6u << 3;

struct Draw {
    uint32_t color = 0, depth = 0;
    uint32_t tex[3] = {};      /* source, palette, the colour target itself */
    uint32_t sampler = 0;
    int32_t scissor[4] = {};   /* x, y, w, h in target texels */
    Shader shader = Shader::Flat;
    Blend blend = Blend::Off;
    bool alpha_write = true;
    uint8_t ztst = 1;          /* GS code: 1 always, 2 gequal, 3 greater */
    bool zwrite = false;
    uint8_t pad[3] = {};       /* draws are compared as bytes */
    float blend_const = 0;
    Uniforms u{};
};

struct Stream {
    Vertex* v = nullptr;
    uint32_t* i = nullptr;
    uint32_t vcap = 0, icap = 0;
};

class Gpu {
public:
    virtual ~Gpu() = default;
    /* 0 is never a texture. */
    virtual uint32_t create(uint32_t w, uint32_t h, uint32_t levels, Format f, bool target) = 0;
    virtual void destroy(uint32_t id) = 0;
    virtual void upload(uint32_t id, uint32_t level, uint32_t w, uint32_t h, const uint32_t* rgba) = 0;

    /* Colour targets of the same width, first rows. */
    virtual void copy(uint32_t from, uint32_t to, uint32_t w, uint32_t h) = 0;

    /* The mapped memory draws index into; a new one starts empty. */
    virtual Stream next_stream() = 0;
    /* The whole picture of one colour target into another, filtered. */
    virtual void resize(uint32_t from, uint32_t to, uint32_t fw, uint32_t fh, uint32_t tw, uint32_t th) = 0;
    virtual void clear_color(uint32_t id, uint32_t rgba) = 0;
    virtual void clear_depth(uint32_t id, float z) = 0;
    virtual void draw(const Draw& d, uint32_t first_index, uint32_t count) = 0;

    /* The image the next present() shows, as a colour target. */
    virtual uint32_t output() = 0;
    virtual void present() = 0;

    /* GPU time of the last frame known to be finished, 0 if unmeasured. */
    virtual uint64_t gpu_ns() { return 0; }

    /* Checking only: rows top down. Not available on the console. */
    virtual bool read_output(std::vector<uint32_t>&, uint32_t&, uint32_t&) { return false; }
};

} // namespace gshw

#endif
