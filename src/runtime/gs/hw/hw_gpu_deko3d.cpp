/* gs/hw/hw_gpu_deko3d.cpp: hw_gpu.h on deko3d, for the console.
 *
 * One command buffer per frame slot, submitted at present(). A slot owns what
 * its frame's commands point to: command memory, vertices, texture staging.
 * It is reused once its fence has passed, which is the only wait here, and
 * images freed during a frame go back to the pool at the same moment.
 */
#include "hw_backend.h"

#include "../../runtime.h"

#include <deko3d.hpp>

#include <cstddef>
#include <cstring>
#include <map>

#define SHADER(name) extern "C" const uint8_t hw_##name##_dksh[], hw_##name##_dksh_end[];
SHADER(vert) SHADER(flat) SHADER(count) SHADER(tex) SHADER(test) SHADER(effect)
#undef SHADER

namespace gshw {
namespace {

constexpr uint32_t kSlots = 3, kSwapImages = 3;
constexpr uint32_t kVertices = 1u << 17, kIndices = 1u << 18;
constexpr uint32_t kStreamBytes = kVertices * sizeof(Vertex) + kIndices * 4;
constexpr uint32_t kChunk = 4u << 20, kCmdChunk = 256u << 10, kImageBlock = 64u << 20;
constexpr uint32_t kMaxImages = 4096;

constexpr uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

struct DkshHeader { uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs; };

/* First fit over 64 MiB blocks, neighbours merged on free. */
class ImagePool {
public:
    struct Slice { DkMemBlock mem = nullptr; uint32_t block = 0, offset = 0, size = 0; };

    void init(dk::Device d) { m_dev = d; }
    Slice allocate(uint32_t size, uint32_t alignment) {
        size = align(size, 0x1000);
        for (uint32_t pass = 0; pass < 2; ++pass) {
            for (uint32_t b = 0; b < m_blocks.size(); ++b) {
                auto& holes = m_blocks[b].holes;
                for (auto it = holes.begin(); it != holes.end(); ++it) {
                    const uint32_t at = align(it->first, alignment), end = it->first + it->second;
                    if (at + size > end) continue;
                    const uint32_t start = it->first;
                    holes.erase(it);
                    if (at > start) holes[start] = at - start;
                    if (end > at + size) holes[at + size] = end - at - size;
                    return {m_blocks[b].mem, b, at, size};
                }
            }
            Block n;
            const uint32_t bytes = size > kImageBlock ? align(size, 0x1000) : kImageBlock;
            n.mem = dk::MemBlockMaker{m_dev, bytes}.setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image).create();
            if (!n.mem) break;
            n.holes[0] = bytes;
            m_blocks.push_back(std::move(n));
        }
        rt_fatal("gshw", nullptr, "out of image memory (%u bytes wanted, %zu blocks held)", size, m_blocks.size());
    }
    void destroy() { for (Block& b : m_blocks) b.mem.destroy(); }
    void release(const Slice& s) {
        auto& h = m_blocks[s.block].holes;
        auto it = h.emplace(s.offset, s.size).first;
        const auto next = std::next(it);
        if (next != h.end() && it->first + it->second == next->first) { it->second += next->second; h.erase(next); }
        if (it != h.begin()) {
            const auto prev = std::prev(it);
            if (prev->first + prev->second == it->first) { prev->second += it->second; h.erase(it); }
        }
    }

private:
    struct Block { dk::MemBlock mem; std::map<uint32_t, uint32_t> holes; };
    dk::Device m_dev;
    std::vector<Block> m_blocks;
};

/* Per-slot linear memory: chunks are kept from frame to frame. */
struct Arena {
    std::vector<dk::MemBlock> chunks;
    uint32_t chunk = 0, used = 0;

    struct Piece { dk::MemBlock mem; uint32_t offset; };
    Piece take(dk::Device d, uint32_t size, uint32_t a, uint32_t chunk_bytes) {
        used = align(used, a);
        while (chunk < chunks.size() && used + size > chunks[chunk].getSize()) { ++chunk; used = 0; }
        if (chunk == chunks.size()) {
            const uint32_t bytes = align(size > chunk_bytes ? size : chunk_bytes, DK_MEMBLOCK_ALIGNMENT);
            chunks.push_back(dk::MemBlockMaker{d, bytes}.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached).create());
            if (!chunks.back()) rt_fatal("gshw", nullptr, "out of memory for a %u byte frame chunk", bytes);
        }
        const Piece p{chunks[chunk], used};
        used += size;
        return p;
    }
    void reset() { chunk = used = 0; }
};

class DekoGpu final : public Gpu {
public:
    DekoGpu(void* window, uint32_t w, uint32_t h) : m_w(w), m_h(h) {
        m_dev = dk::DeviceMaker{}.setCbDebug([](void*, const char* context, DkResult result, const char* message) {
            if (result == DkResult_Success) rt_log_warn("gshw", "deko3d %s: %s", context, message);
            else rt_fatal("gshw", nullptr, "deko3d %s: result %d %s", context, (int)result, message ? message : "");
        }).create();
        m_queue = dk::QueueMaker{m_dev}.setFlags(DkQueueFlags_Graphics).create();
        m_pool.init(m_dev);
        load_shaders();

        /* Descriptors, the uniform block and the timestamps live in one block
         * the CPU writes directly. */
        const uint32_t images = kMaxImages * sizeof(DkImageDescriptor), samplers = kSamplers * sizeof(DkSamplerDescriptor);
        m_ubo_off = align(images + samplers, DK_UNIFORM_BUF_ALIGNMENT);
        m_time_off = m_ubo_off + 0x100;
        m_static = dk::MemBlockMaker{m_dev, align(m_time_off + kSlots * 32, DK_MEMBLOCK_ALIGNMENT)}
            .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit).create();
        m_sampler_off = images;
        for (uint32_t i = 0; i < kSamplers; ++i) {
            const uint32_t mmin = i >> 3;
            dk::Sampler s;
            s.setFilter(mmin == 1 || mmin >= 4 ? DkFilter_Linear : DkFilter_Nearest, i & 4 ? DkFilter_Linear : DkFilter_Nearest,
                        mmin < 2 ? DkMipFilter_None : mmin & 1 ? DkMipFilter_Linear : DkMipFilter_Nearest);
            s.setWrapMode(i & 1 ? DkWrapMode_ClampToEdge : DkWrapMode_Repeat, i & 2 ? DkWrapMode_ClampToEdge : DkWrapMode_Repeat);
            dk::SamplerDescriptor desc;
            desc.initialize(s);
            std::memcpy(static_cpu(m_sampler_off + i * sizeof(DkSamplerDescriptor)), &desc, sizeof desc);
        }

        /* Entry 0 is "no texture", entries 1.. the swapchain. */
        m_images.resize(1);
        dk::ImageLayout layout;
        dk::ImageLayoutMaker{m_dev}.setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_HwCompression)
            .setFormat(DkImageFormat_RGBA8_Unorm).setDimensions(w, h).initialize(layout);
        DkImage const* swap[kSwapImages];
        for (uint32_t i = 0; i < kSwapImages; ++i) {
            m_images.push_back(new_image(layout, w, h, false));
            swap[i] = &m_images.back()->image;
        }
        m_swapchain = dk::SwapchainMaker{m_dev, window, swap, kSwapImages}.create();
        for (Slot& s : m_slots)
            s.cmd = dk::CmdBufMaker{m_dev}.setUserData(this).setCbAddMem([](void* self, DkCmdBuf cmd, size_t min) {
                ((DekoGpu*)self)->feed(dk::CmdBuf{cmd}, (uint32_t)min);
            }).create();
    }

    ~DekoGpu() override {
        /* hbloader outlives the NRO and reuses its heap for the next one, so
         * no page may stay mapped by the GPU. */
        m_queue.waitIdle();
        m_swapchain.destroy();
        for (Slot& s : m_slots) {
            s.cmd.destroy();
            for (dk::MemBlock m : s.data.chunks) m.destroy();
            for (dk::MemBlock m : s.commands.chunks) m.destroy();
        }
        m_queue.destroy();
        m_pool.destroy();
        m_code.destroy();
        m_static.destroy();
        m_dev.destroy();
    }

    uint32_t create(uint32_t w, uint32_t h, uint32_t levels, Format f, bool target) override {
        dk::ImageLayout layout;
        dk::ImageLayoutMaker{m_dev}.setFlags(target ? DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression : 0)
            .setFormat(f == Format::Depth ? DkImageFormat_ZF32 : DkImageFormat_RGBA8_Unorm)
            .setDimensions(w, h).setMipLevels(levels).initialize(layout);
        auto image = new_image(layout, w, h, f == Format::Depth);
        uint32_t id;
        if (!m_free_ids.empty()) { id = m_free_ids.back(); m_free_ids.pop_back(); m_images[id] = std::move(image); }
        else {
            id = (uint32_t)m_images.size();
            if (id == kMaxImages) rt_fatal("gshw", nullptr, "more than %u images", kMaxImages);
            m_images.push_back(std::move(image));
        }
        dk::ImageDescriptor desc;
        desc.initialize(dk::ImageView{m_images[id]->image});
        std::memcpy(static_cpu(id * sizeof(DkImageDescriptor)), &desc, sizeof desc);
        m_new_descriptors = true;
        return id;
    }
    void destroy(uint32_t id) override {
        if (id == m_color || id == m_depth) m_color = m_depth = 0;
        slot().dead.push_back(id);
    }
    void upload(uint32_t id, uint32_t level, uint32_t w, uint32_t h, const uint32_t* rgba) override {
        const Arena::Piece p = slot().data.take(m_dev, w * h * 4, 256, kChunk);
        std::memcpy((uint8_t*)dkMemBlockGetCpuAddr(p.mem) + p.offset, rgba, (size_t)w * h * 4);
        /* A picture that is written again may still be read by the draws
         * before this point; a fresh one cannot. */
        if (m_images[id]->filled >> level & 1) cmd().barrier(DkBarrier_Full, 0);
        m_images[id]->filled |= 1u << level;
        dk::ImageView view{m_images[id]->image};
        view.setMipLevels((uint8_t)level, 1);
        cmd().copyBufferToImage({dkMemBlockGetGpuAddr(p.mem) + p.offset, 0, 0}, view, {0, 0, 0, w, h, 1});
        m_copied = true;
    }

    void copy(uint32_t from, uint32_t to, uint32_t w, uint32_t h) override {
        const DkImageRect r{0, 0, 0, w, h, 1};
        cmd().barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
        cmd().copyImage(dk::ImageView{m_images[from]->image}, r, dk::ImageView{m_images[to]->image}, r);
        m_copied = true;
    }

    void resize(uint32_t from, uint32_t to, uint32_t fw, uint32_t fh, uint32_t tw, uint32_t th) override {
        cmd().barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
        cmd().blitImage(dk::ImageView{m_images[from]->image}, {0, 0, 0, fw, fh, 1},
                        dk::ImageView{m_images[to]->image}, {0, 0, 0, tw, th, 1}, DkBlitFlag_FilterLinear);
        m_copied = true;
    }

    Stream next_stream() override {
        if (!m_open) open_slot();
        const Arena::Piece p = slot().data.take(m_dev, kStreamBytes, 256, kStreamBytes);
        const DkGpuAddr gpu = dkMemBlockGetGpuAddr(p.mem) + p.offset;
        cmd().bindVtxBuffer(0, gpu, kVertices * sizeof(Vertex));
        cmd().bindIdxBuffer(DkIdxFormat_Uint32, gpu + kVertices * sizeof(Vertex));
        uint8_t* cpu = (uint8_t*)dkMemBlockGetCpuAddr(p.mem) + p.offset;
        return {(Vertex*)cpu, (uint32_t*)(cpu + kVertices * sizeof(Vertex)), kVertices, kIndices};
    }

    void clear_color(uint32_t id, uint32_t rgba) override {
        bind_targets(id, 0);
        full_scissor(id);
        cmd().bindColorWriteState(dk::ColorWriteState{});
        cmd().clearColor(0, DkColorMask_RGBA, (rgba & 255) / 255.0f, (rgba >> 8 & 255) / 255.0f, (rgba >> 16 & 255) / 255.0f, (rgba >> 24) / 255.0f);
        m_images[id]->written = true;
    }
    void clear_depth(uint32_t id, float z) override {
        bind_targets(0, id);
        full_scissor(id);
        cmd().clearDepthStencil(true, z, 0, 0);
        m_images[id]->written = true;
    }

    void draw(const Draw& d, uint32_t first, uint32_t count) override {
        dk::CmdBuf c = cmd();
        settle(d);
        bind_targets(d.color, d.depth);
        c.setScissors(0, DkScissor{(uint32_t)d.scissor[0], (uint32_t)d.scissor[1], (uint32_t)d.scissor[2], (uint32_t)d.scissor[3]});
        if ((int)d.shader != m_shader) {
            m_shader = (int)d.shader;
            c.bindShaders(DkStageFlag_GraphicsMask, {&m_vs, &m_fs[m_shader]});
        }
        dk::DepthStencilState ds;
        static const DkCompareOp kFunc[4] = {DkCompareOp_Never, DkCompareOp_Always, DkCompareOp_Gequal, DkCompareOp_Greater};
        ds.setDepthTestEnable(d.depth != 0).setDepthWriteEnable(d.depth && d.zwrite).setDepthCompareOp(kFunc[d.ztst]);
        c.bindDepthStencilState(ds);
        dk::ColorWriteState cw;
        c.bindColorWriteState(cw.setMask(0, d.alpha_write ? DkColorMask_RGBA : DkColorMask_RGB));
        dk::ColorState cs;
        c.bindColorState(cs.setBlendEnable(0, d.blend != Blend::Off));
        if (d.blend != Blend::Off) {
            dk::BlendState bs;
            bs.setOps(d.blend == Blend::Sub ? DkBlendOp_RevSub : DkBlendOp_Add, DkBlendOp_Add);
            /* The library gives the destination alpha the factor of the
             * destination colour (gpu_3d_state.cpp, dkCmdBufBindBlendStates).
             * Every factor here is therefore one whose own alpha is 0: the
             * constant's, or the shader's second output. */
            bs.setFactors(DkBlendFactor_One, d.blend == Blend::Dual ? DkBlendFactor_Src1Color : DkBlendFactor_ConstColor,
                          DkBlendFactor_One, DkBlendFactor_Zero);
            c.bindBlendStates(0, bs);
            const float k = d.blend == Blend::Const ? d.blend_const : 1.0f;
            c.setBlendConst(k, k, k, 0);
        }
        for (uint32_t i = 0; i < 3; ++i)
            if (d.tex[i]) c.bindTextures(DkStage_Fragment, i, dkMakeTextureHandle(d.tex[i], i ? 0 : d.sampler));
        c.pushConstants(m_static.getGpuAddr() + m_ubo_off, 0x100, 0, sizeof(Uniforms), &d.u);
        c.drawIndexed(DkPrimitive_Triangles, count, 1, first, 0, 0);
        m_images[d.color]->written = true;
        if (d.depth && d.zwrite) m_images[d.depth]->written = true;
    }

    uint32_t output() override {
        if (m_acquired < 0) m_acquired = m_queue.acquireImage(m_swapchain);
        return 1 + (uint32_t)m_acquired;
    }

    void present() override {
        Slot& s = slot();
        cmd().reportCounter(DkCounter_Timestamp, time_addr(1));
        cmd().signalFence(s.fence);
        s.pending = true;
        m_queue.submitCommands(cmd().finishList());
        m_queue.presentImage(m_swapchain, m_acquired);
        m_acquired = -1;
        m_open = false;
        m_slot = (m_slot + 1) % kSlots;
    }

    uint64_t gpu_ns() override { return m_gpu_ns; }

private:
    struct Image {
        dk::Image image;
        ImagePool::Slice mem;
        uint32_t w = 0, h = 0;
        bool depth = false;
        uint32_t filled = 0;  /* levels uploaded once */
        bool written = false; /* rendered to since the last image barrier */
    };
    struct Slot {
        dk::CmdBuf cmd;
        dk::Fence fence;
        Arena data, commands;
        std::vector<uint32_t> dead;
        bool pending = false;
    };

    Slot& slot() { return m_slots[m_slot]; }
    dk::CmdBuf cmd() { return m_slots[m_slot].cmd; }
    uint8_t* static_cpu(uint32_t off) { return (uint8_t*)m_static.getCpuAddr() + off; }
    DkGpuAddr time_addr(uint32_t i) { return m_static.getGpuAddr() + m_time_off + m_slot * 32 + i * 16; }

    std::unique_ptr<Image> new_image(const dk::ImageLayout& layout, uint32_t w, uint32_t h, bool depth) {
        auto i = std::make_unique<Image>();
        i->mem = m_pool.allocate((uint32_t)layout.getSize(), layout.getAlignment());
        i->image.initialize(layout, i->mem.mem, i->mem.offset);
        i->w = w; i->h = h; i->depth = depth;
        return i;
    }

    void feed(dk::CmdBuf c, uint32_t min) {
        const uint32_t size = align(min > kCmdChunk ? min : kCmdChunk, DK_MEMBLOCK_ALIGNMENT);
        const Arena::Piece p = slot().commands.take(m_dev, size, DK_CMDMEM_ALIGNMENT, kCmdChunk);
        c.addMemory(p.mem, p.offset, size);
    }

    void open_slot() {
        Slot& s = slot();
        if (s.pending) {
            s.fence.wait();
            s.pending = false;
            uint64_t t[4];
            std::memcpy(t, static_cpu(m_time_off + m_slot * 32), sizeof t); /* value, timestamp; twice */
            const uint64_t ns = dkTimestampToNs(t[3] - t[1]);
            if (t[3] > t[1] && ns < 1000000000) m_gpu_ns = ns;
        }
        for (uint32_t id : s.dead) {
            m_pool.release(m_images[id]->mem);
            m_images[id].reset();
            m_free_ids.push_back(id);
        }
        s.dead.clear();
        s.data.reset();
        s.commands.reset();
        s.cmd.clear();
        m_open = true;
        m_color = m_depth = 0;
        m_shader = -1;

        dk::CmdBuf c = s.cmd;
        c.reportCounter(DkCounter_Timestamp, time_addr(0));
        c.barrier(DkBarrier_None, DkInvalidateFlags_Descriptors);
        c.bindImageDescriptorSet(m_static.getGpuAddr(), kMaxImages);
        c.bindSamplerDescriptorSet(m_static.getGpuAddr() + m_sampler_off, kSamplers);
        c.bindUniformBuffer(DkStage_Vertex, 0, m_static.getGpuAddr() + m_ubo_off, 0x100);
        c.bindUniformBuffer(DkStage_Fragment, 0, m_static.getGpuAddr() + m_ubo_off, 0x100);
        dk::RasterizerState rs;
        c.bindRasterizerState(rs.setCullMode(DkFace_None));
        c.bindMultisampleState(dk::MultisampleState{});
        c.bindColorWriteState(dk::ColorWriteState{});
        static const DkVtxAttribState kAttribs[3] = {
            {0, 0, offsetof(Vertex, x), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(Vertex, rgba), DkVtxAttribSize_4x8, DkVtxAttribType_Unorm, 0},
            {0, 0, offsetof(Vertex, s), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
        };
        dkCmdBufBindVtxAttribState(c, kAttribs, 3);
        c.bindVtxBufferState(DkVtxBufferState{sizeof(Vertex), 0});
    }

    /* What has to finish, and which caches have to forget, before this draw
     * may read its textures. */
    void settle(const Draw& d) {
        uint32_t invalidate = 0;
        DkBarrier mode = DkBarrier_None;
        if (m_new_descriptors) { invalidate |= DkInvalidateFlags_Descriptors; m_new_descriptors = false; }
        for (uint32_t t : d.tex)
            if (t && m_images[t]->written) { mode = DkBarrier_Fragments; invalidate |= DkInvalidateFlags_Image; m_images[t]->written = false; }
        if (m_copied) { mode = DkBarrier_Full; invalidate |= DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache; m_copied = false; }
        if (mode != DkBarrier_None || invalidate) cmd().barrier(mode, invalidate);
    }

    void bind_targets(uint32_t color, uint32_t depth) {
        if (color == m_color && depth == m_depth) return;
        m_color = color; m_depth = depth;
        const Image& size = *m_images[color ? color : depth];
        if (color) {
            dk::ImageView cv{m_images[color]->image};
            if (depth) { dk::ImageView dv{m_images[depth]->image}; cmd().bindRenderTargets(&cv, &dv); }
            else cmd().bindRenderTargets(&cv);
        } else {
            dk::ImageView dv{m_images[depth]->image};
            cmd().bindRenderTargets({}, &dv);
        }
        cmd().setViewports(0, DkViewport{0, 0, (float)size.w, (float)size.h, 0, 1});
    }
    void full_scissor(uint32_t id) { cmd().setScissors(0, DkScissor{0, 0, m_images[id]->w, m_images[id]->h}); }

    void load_shaders() {
        const uint8_t* const files[1 + kShaders][2] = {
            {hw_vert_dksh, hw_vert_dksh_end}, {hw_flat_dksh, hw_flat_dksh_end}, {hw_count_dksh, hw_count_dksh_end},
            {hw_tex_dksh, hw_tex_dksh_end}, {hw_test_dksh, hw_test_dksh_end}, {hw_effect_dksh, hw_effect_dksh_end}};
        uint32_t total = DK_SHADER_CODE_UNUSABLE_SIZE;
        for (auto& f : files) total += align((uint32_t)(f[1] - f[0]), DK_SHADER_CODE_ALIGNMENT);
        m_code = dk::MemBlockMaker{m_dev, align(total, DK_MEMBLOCK_ALIGNMENT)}
            .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code).create();
        uint32_t at = 0;
        for (int i = 0; i <= kShaders; ++i) {
            DkshHeader h;
            std::memcpy(&h, files[i][0], sizeof h);
            std::memcpy((uint8_t*)m_code.getCpuAddr() + at, files[i][0] + h.control_sz, h.code_sz);
            dk::Shader& s = i ? m_fs[i - 1] : m_vs;
            dk::ShaderMaker{m_code, at}.setControl(files[i][0]).setProgramId(0).initialize(s);
            if (!s.isValid()) rt_fatal("gshw", nullptr, "shader %d rejected by deko3d", i);
            at += align(h.code_sz, DK_SHADER_CODE_ALIGNMENT);
        }
    }

    uint32_t m_w, m_h;
    dk::Device m_dev;
    dk::Queue m_queue;
    dk::Swapchain m_swapchain;
    dk::MemBlock m_code, m_static;
    uint32_t m_sampler_off = 0, m_ubo_off = 0, m_time_off = 0;
    dk::Shader m_vs, m_fs[kShaders];
    ImagePool m_pool;
    std::vector<std::unique_ptr<Image>> m_images;
    std::vector<uint32_t> m_free_ids;
    Slot m_slots[kSlots];
    uint32_t m_slot = 0;
    bool m_open = false, m_new_descriptors = false, m_copied = false;
    int m_acquired = -1, m_shader = -1;
    uint32_t m_color = 0, m_depth = 0;
    uint64_t m_gpu_ns = 0;
};

} // namespace

std::unique_ptr<Gpu> make_deko3d_gpu(void* native_window, uint32_t out_w, uint32_t out_h) {
    return std::make_unique<DekoGpu>(native_window, out_w, out_h);
}

} // namespace gshw
