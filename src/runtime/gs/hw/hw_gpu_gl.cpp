/* gs/hw/hw_gpu_gl.cpp: hw_gpu.h on OpenGL, headless through EGL.
 *
 * For checking pictures on a PC, so it is written to be right and short. It
 * needs GL 4.5 rather than 4.3 for two calls that make it behave like deko3d:
 * glClipControl (depth 0..1, rows top down) and glTextureBarrier (reading the
 * target being drawn).
 */
#define GL_GLEXT_PROTOTYPES
#include "hw_backend.h"

#include "../../runtime.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/glcorearb.h>

#include <cstddef>
#include <algorithm>

namespace gshw {
namespace {

const char kSource[] =
#include "gs.glsl.inc"
    ;

constexpr uint32_t kVertices = 1u << 18, kIndices = 1u << 19;

class GlGpu final : public Gpu {
public:
    GlGpu(uint32_t w, uint32_t h) : m_w(w), m_h(h) {
        auto get = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
        EGLDisplay dpy = get ? get(EGL_PLATFORM_SURFACELESS_MESA, nullptr, nullptr) : EGL_NO_DISPLAY;
        if (!eglInitialize(dpy, nullptr, nullptr)) rt_fatal("gshw", nullptr, "no surfaceless EGL display");
        eglBindAPI(EGL_OPENGL_API);
        const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE};
        EGLConfig cfg = nullptr;
        EGLint n = 0;
        eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n);
        const EGLint ctx_attr[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                                   EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
        EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
        if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) rt_fatal("gshw", nullptr, "no OpenGL 4.5 context");
        rt_log_info("gshw", "%s, %s", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));

        glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);
        static const char* kDefs[kShaders] = {"", "#define FS_COUNT\n", "#define FS_TEX\n", "#define FS_TEX\n#define FS_TEST\n", "#define FS_EFFECT\n"};
        const GLuint vs = compile(GL_VERTEX_SHADER, "#define STAGE_VERTEX\n");
        for (int i = 0; i < kShaders; ++i) {
            m_prog[i] = glCreateProgram();
            glAttachShader(m_prog[i], vs);
            glAttachShader(m_prog[i], compile(GL_FRAGMENT_SHADER, kDefs[i]));
            glLinkProgram(m_prog[i]);
            GLint ok = 0;
            glGetProgramiv(m_prog[i], GL_LINK_STATUS, &ok);
            if (!ok) { char log[2048]; glGetProgramInfoLog(m_prog[i], sizeof log, nullptr, log); rt_fatal("gshw", nullptr, "link: %s", log); }
        }
        GLuint vao;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &m_ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, m_ubo);
        for (uint32_t i = 0; i < kSamplers; ++i) {
            static const GLenum kMin[6] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR};
            glGenSamplers(1, &m_samplers[i]);
            glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_S, i & 1 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glSamplerParameteri(m_samplers[i], GL_TEXTURE_WRAP_T, i & 2 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glSamplerParameteri(m_samplers[i], GL_TEXTURE_MAG_FILTER, i & 4 ? GL_LINEAR : GL_NEAREST);
            glSamplerParameteri(m_samplers[i], GL_TEXTURE_MIN_FILTER, (GLint)kMin[i >> 3]);
        }
        glEnable(GL_SCISSOR_TEST);
        m_v.resize(kVertices);
        m_i.resize(kIndices);
        m_tex.resize(1);
        m_output = create(w, h, 1, Format::Rgba8, true);
        glGenBuffers(1, &m_vbo);
        glGenBuffers(1, &m_ibo);
        glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ibo);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, x));
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), (void*)offsetof(Vertex, rgba));
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, s));
        for (int i = 0; i < 3; ++i) glEnableVertexAttribArray((GLuint)i);
    }

    uint32_t create(uint32_t w, uint32_t h, uint32_t levels, Format f, bool target) override {
        Tex t;
        t.w = w; t.h = h; t.depth = f == Format::Depth;
        glCreateTextures(GL_TEXTURE_2D, 1, &t.id);
        glTextureStorage2D(t.id, (GLsizei)levels, t.depth ? GL_DEPTH_COMPONENT32F : GL_RGBA8, (GLsizei)w, (GLsizei)h);
        glTextureParameteri(t.id, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        if (target) {
            glCreateFramebuffers(1, &t.fbo);
            glNamedFramebufferTexture(t.fbo, t.depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, t.id, 0);
        }
        m_tex.push_back(t);
        return (uint32_t)m_tex.size() - 1;
    }
    void destroy(uint32_t id) override {
        Tex& t = m_tex[id];
        glDeleteTextures(1, &t.id);
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        t = Tex{};
    }
    void upload(uint32_t id, uint32_t level, uint32_t w, uint32_t h, const uint32_t* rgba) override {
        glTextureSubImage2D(m_tex[id].id, (GLint)level, 0, 0, (GLsizei)w, (GLsizei)h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }

    void copy(uint32_t from, uint32_t to, uint32_t w, uint32_t h) override {
        glCopyImageSubData(m_tex[from].id, GL_TEXTURE_2D, 0, 0, 0, 0, m_tex[to].id, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)w, (GLsizei)h, 1);
    }

    void resize(uint32_t from, uint32_t to, uint32_t fw, uint32_t fh, uint32_t tw, uint32_t th) override {
        glDisable(GL_SCISSOR_TEST);
        glBlitNamedFramebuffer(m_tex[from].fbo, m_tex[to].fbo, 0, 0, (GLint)fw, (GLint)fh, 0, 0, (GLint)tw, (GLint)th, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glEnable(GL_SCISSOR_TEST);
    }

    Stream next_stream() override { return {m_v.data(), m_i.data(), kVertices, kIndices}; }

    void clear_color(uint32_t id, uint32_t rgba) override {
        glColorMask(1, 1, 1, 1);
        const float c[4] = {(rgba & 255) / 255.0f, (rgba >> 8 & 255) / 255.0f, (rgba >> 16 & 255) / 255.0f, (rgba >> 24) / 255.0f};
        glDisable(GL_SCISSOR_TEST);
        glClearNamedFramebufferfv(m_tex[id].fbo, GL_COLOR, 0, c);
        glEnable(GL_SCISSOR_TEST);
    }
    void clear_depth(uint32_t id, float z) override {
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClearNamedFramebufferfv(m_tex[id].fbo, GL_DEPTH, 0, &z);
        glEnable(GL_SCISSOR_TEST);
    }

    void draw(const Draw& d, uint32_t first, uint32_t count) override {
        const Tex& c = m_tex[d.color];
        glNamedFramebufferTexture(c.fbo, GL_DEPTH_ATTACHMENT, d.depth ? m_tex[d.depth].id : 0, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, c.fbo);
        glViewport(0, 0, (GLsizei)c.w, (GLsizei)c.h);
        glScissor(d.scissor[0], d.scissor[1], d.scissor[2], d.scissor[3]);
        if (d.depth) {
            static const GLenum kFunc[4] = {GL_NEVER, GL_ALWAYS, GL_GEQUAL, GL_GREATER};
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(kFunc[d.ztst]);
            glDepthMask(d.zwrite);
        } else glDisable(GL_DEPTH_TEST);
        if (d.blend == Blend::Off) glDisable(GL_BLEND);
        else {
            glEnable(GL_BLEND);
            glBlendColor(d.blend_const, d.blend_const, d.blend_const, 1);
            glBlendEquationSeparate(d.blend == Blend::Sub ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD, GL_FUNC_ADD);
            glBlendFuncSeparate(GL_ONE, d.blend == Blend::Add || d.blend == Blend::Sub ? GL_ONE : d.blend == Blend::Const ? GL_CONSTANT_COLOR : GL_SRC1_COLOR, GL_ONE, GL_ZERO);
        }
        glColorMask(1, 1, 1, d.alpha_write);
        glUseProgram(m_prog[(int)d.shader]);
        for (GLuint i = 0; i < 3; ++i) glBindTextureUnit(i, d.tex[i] ? m_tex[d.tex[i]].id : 0);
        glBindSampler(0, m_samplers[d.sampler]);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(Uniforms), &d.u, GL_STREAM_DRAW);
        uint32_t lo = ~0u, hi = 0;
        for (uint32_t i = first; i < first + count; ++i) { lo = std::min(lo, m_i[i]); hi = std::max(hi, m_i[i]); }
        glBufferData(GL_ARRAY_BUFFER, (hi - lo + 1) * sizeof(Vertex), &m_v[lo], GL_STREAM_DRAW);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, count * 4, &m_i[first], GL_STREAM_DRAW);
        if (d.tex[2]) glTextureBarrier();
        glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_INT, nullptr, -(GLint)lo);
        if (const GLenum e = glGetError()) rt_log_warn("gshw", "GL error %04x on a draw", e);
    }

    uint32_t output() override { return m_output; }
    void present() override { glFlush(); }
    bool read_output(std::vector<uint32_t>& px, uint32_t& w, uint32_t& h) override {
        w = m_w; h = m_h;
        px.resize((size_t)w * h);
        glGetTextureImage(m_tex[m_output].id, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)(px.size() * 4), px.data());
        return true;
    }

private:
    struct Tex { GLuint id = 0, fbo = 0; uint32_t w = 0, h = 0; bool depth = false; };

    static GLuint compile(GLenum stage, const char* defs) {
        const char* parts[] = {"#version 450\n", defs, kSource};
        const GLuint s = glCreateShader(stage);
        glShaderSource(s, 3, parts, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[2048]; glGetShaderInfoLog(s, sizeof log, nullptr, log); rt_fatal("gshw", nullptr, "%s%s", defs, log); }
        return s;
    }

    uint32_t m_w, m_h, m_output = 0;
    GLuint m_prog[kShaders] = {}, m_ubo = 0, m_vbo = 0, m_ibo = 0, m_samplers[kSamplers] = {};
    std::vector<Tex> m_tex;
    std::vector<Vertex> m_v;
    std::vector<uint32_t> m_i;
};

} // namespace

std::unique_ptr<Gpu> make_gl_gpu(uint32_t out_w, uint32_t out_h) { return std::make_unique<GlGpu>(out_w, out_h); }

} // namespace gshw
