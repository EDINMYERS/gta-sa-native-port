// GPU (OpenGL 4.5) GS raster backend. Design: docs/gs_gpu_design.md.
#include "runtime/gs/gs_gpu_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_common.h"
#include "runtime/gs/ps2_gs_psmct16.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <future>
#include <initializer_list>
#include <memory>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <GL/gl.h>
#define PS2X_GS_GPU_AVAILABLE 1
#else
#define PS2X_GS_GPU_AVAILABLE 0
#endif

// Mipmaps in the GPU renderer: 1 on (default, PS2 hardware behaviour), 0 base level only. PS2X_GS_GPU_MIPMAP=0 starts
// with them off; game glue may switch them while the game runs (PC-style Display option, 12-16). Declared extern by
// the glue; kept out of the headers on purpose (like g_ps2xGameWidescreen).
std::atomic<int> g_ps2xGpuMipmap{[]() { const char *e = std::getenv("PS2X_GS_GPU_MIPMAP"); return (e && e[0] == '0') ? 0 : 1; }()};

#if PS2X_GS_GPU_AVAILABLE

namespace
{
#include "gs_gpu_shaders.inl"

    // ---------------------------------------------------------------- GL loader (private to this file)
    typedef char GLchar;
    typedef ptrdiff_t GLsizeiptr;
    typedef ptrdiff_t GLintptr;
    typedef void(APIENTRY *GLDEBUGPROC)(GLenum, GLenum, GLuint, GLenum, GLsizei, const GLchar *, const void *);

    constexpr GLenum kGL_FRAGMENT_SHADER = 0x8B30;
    constexpr GLenum kGL_VERTEX_SHADER = 0x8B31;
    constexpr GLenum kGL_COMPUTE_SHADER = 0x91B9;
    constexpr GLenum kGL_COMPILE_STATUS = 0x8B81;
    constexpr GLenum kGL_LINK_STATUS = 0x8B82;
    constexpr GLenum kGL_SHADER_STORAGE_BUFFER = 0x90D2;
    constexpr GLenum kGL_DYNAMIC_STORAGE_BIT = 0x0100;
    constexpr GLenum kGL_STREAM_DRAW = 0x88E0;
    constexpr GLenum kGL_FRAMEBUFFER = 0x8D40;
    constexpr GLenum kGL_COLOR_ATTACHMENT0 = 0x8CE0;
    constexpr GLenum kGL_DEPTH_ATTACHMENT = 0x8D00;
    constexpr GLenum kGL_FRAMEBUFFER_COMPLETE = 0x8CD5;
    constexpr GLenum kGL_RGBA8 = 0x8058;
    constexpr GLenum kGL_RGB5_A1 = 0x8057;
    constexpr GLenum kGL_DEPTH_COMPONENT32F = 0x8CAC;
    constexpr GLbitfield kGL_ALL_BARRIER_BITS = 0xFFFFFFFFu;
    constexpr GLbitfield kGL_SHADER_STORAGE_BARRIER_BIT = 0x00002000u;
    constexpr GLenum kGL_FUNC_ADD = 0x8006;
    constexpr GLenum kGL_FUNC_SUBTRACT = 0x800A;
    constexpr GLenum kGL_FUNC_REVERSE_SUBTRACT = 0x800B;
    constexpr GLenum kGL_SRC1_ALPHA = 0x8589;
    constexpr GLenum kGL_ONE_MINUS_SRC1_ALPHA = 0x88FB;
    constexpr GLenum kGL_LOWER_LEFT = 0x8CA1;
    constexpr GLenum kGL_ZERO_TO_ONE = 0x935F;
    constexpr GLenum kGL_DEPTH_CLAMP = 0x864F;
    constexpr GLenum kGL_DEBUG_OUTPUT = 0x92E0;
    constexpr GLenum kGL_DEBUG_OUTPUT_SYNCHRONOUS = 0x8242;

#define PS2X_GL_FUNCS(X)                                                                                      \
    X(GLuint, glCreateShader, (GLenum))                                                                       \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))                         \
    X(void, glCompileShader, (GLuint))                                                                        \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint *))                                                         \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))                                       \
    X(GLuint, glCreateProgram, (void))                                                                        \
    X(void, glAttachShader, (GLuint, GLuint))                                                                 \
    X(void, glLinkProgram, (GLuint))                                                                          \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint *))                                                        \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))                                      \
    X(void, glUseProgram, (GLuint))                                                                           \
    X(void, glDeleteShader, (GLuint))                                                                         \
    X(void, glDeleteProgram, (GLuint))                                                                        \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar *))                                                  \
    X(void, glUniform1ui, (GLint, GLuint))                                                                    \
    X(void, glUniform2ui, (GLint, GLuint, GLuint))                                                            \
    X(void, glUniform4ui, (GLint, GLuint, GLuint, GLuint, GLuint))                                            \
    X(void, glUniform2f, (GLint, GLfloat, GLfloat))                                                           \
    X(void, glCreateBuffers, (GLsizei, GLuint *))                                                             \
    X(void, glDeleteBuffers, (GLsizei, const GLuint *))                                                       \
    X(void, glNamedBufferStorage, (GLuint, GLsizeiptr, const void *, GLbitfield))                             \
    X(void, glNamedBufferData, (GLuint, GLsizeiptr, const void *, GLenum))                                    \
    X(void, glNamedBufferSubData, (GLuint, GLintptr, GLsizeiptr, const void *))                               \
    X(void, glGetNamedBufferSubData, (GLuint, GLintptr, GLsizeiptr, void *))                                  \
    X(void, glBindBufferBase, (GLenum, GLuint, GLuint))                                                       \
    X(void, glCreateVertexArrays, (GLsizei, GLuint *))                                                        \
    X(void, glDeleteVertexArrays, (GLsizei, const GLuint *))                                                  \
    X(void, glBindVertexArray, (GLuint))                                                                      \
    X(void, glVertexArrayVertexBuffer, (GLuint, GLuint, GLuint, GLintptr, GLsizei))                           \
    X(void, glVertexArrayAttribFormat, (GLuint, GLuint, GLint, GLenum, GLboolean, GLuint))                    \
    X(void, glVertexArrayAttribIFormat, (GLuint, GLuint, GLint, GLenum, GLuint))                              \
    X(void, glVertexArrayAttribBinding, (GLuint, GLuint, GLuint))                                             \
    X(void, glEnableVertexArrayAttrib, (GLuint, GLuint))                                                      \
    X(void, glCreateFramebuffers, (GLsizei, GLuint *))                                                        \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint *))                                                  \
    X(void, glNamedFramebufferTexture, (GLuint, GLenum, GLuint, GLint))                                       \
    X(void, glNamedFramebufferDrawBuffer, (GLuint, GLenum))                                                   \
    X(void, glNamedFramebufferReadBuffer, (GLuint, GLenum))                                                   \
    X(GLenum, glCheckNamedFramebufferStatus, (GLuint, GLenum))                                                \
    X(void, glBindFramebuffer, (GLenum, GLuint))                                                              \
    X(void, glCreateTextures, (GLenum, GLsizei, GLuint *))                                                    \
    X(void, glTextureStorage2D, (GLuint, GLsizei, GLenum, GLsizei, GLsizei))                                  \
    X(void, glTextureParameteri, (GLuint, GLenum, GLint))                                                     \
    X(void, glBindTextureUnit, (GLuint, GLuint))                                                              \
    X(void, glDispatchCompute, (GLuint, GLuint, GLuint))                                                      \
    X(void, glMemoryBarrier, (GLbitfield))                                                                    \
    X(void, glBlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum))                                            \
    X(void, glBlendEquationSeparate, (GLenum, GLenum))                                                        \
    X(void, glClipControl, (GLenum, GLenum))                                                                  \
    X(void, glDebugMessageCallback, (GLDEBUGPROC, const void *))                                              \
    X(void, glTextureBarrier, (void))

#define PS2X_GL_DECLARE(ret, name, args) \
    using PFN_##name = ret(APIENTRY *) args;    \
    PFN_##name p_##name = nullptr;
    PS2X_GL_FUNCS(PS2X_GL_DECLARE)
#undef PS2X_GL_DECLARE

    bool loadGlFunctions()
    {
        bool ok = true;
#define PS2X_GL_LOAD(ret, name, args)                                                   \
    p_##name = reinterpret_cast<PFN_##name>(wglGetProcAddress(#name));                   \
    if (!p_##name)                                                                       \
    {                                                                                    \
        std::cerr << "[gs-gpu] missing GL function " #name << std::endl;                \
        ok = false;                                                                      \
    }
        PS2X_GL_FUNCS(PS2X_GL_LOAD)
#undef PS2X_GL_LOAD
        return ok;
    }

    void APIENTRY glDebugCallback(GLenum, GLenum type, GLuint, GLenum severity, GLsizei, const GLchar *message, const void *)
    {
        if (severity == 0x826B) // notification
            return;
        std::fprintf(stderr, "[gs-gpu] GL debug (type 0x%x severity 0x%x): %s\n", type, severity, message);
    }

    // ---------------------------------------------------------------- guest memory helpers (CPU side)
    constexpr uint32_t kPages = 512u;
    constexpr uint32_t kPageBytes = 8192u;
    constexpr uint32_t kRtHeight = 1024u;
    constexpr uint32_t kClutSlots = 1024u;
    using PageSet = std::bitset<kPages>;

    bool isTargetPsm(uint32_t psm)
    {
        switch (psm)
        {
        case GS_PSM_CT32: case GS_PSM_CT24: case GS_PSM_CT16: case GS_PSM_CT16S:
        case GS_PSM_Z32: case GS_PSM_Z24: case GS_PSM_Z16: case GS_PSM_Z16S:
            return true;
        default:
            return false;
        }
    }
    bool is16(uint32_t psm)
    {
        return psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S;
    }
    bool isPaletted(uint32_t psm)
    {
        return psm == GS_PSM_T8 || psm == GS_PSM_T4 || psm == GS_PSM_T8H || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH;
    }
    bool isFourBit(uint32_t psm) { return psm == GS_PSM_T4 || psm == GS_PSM_T4HL || psm == GS_PSM_T4HH; }

    void pageExtent(uint32_t psm, uint32_t &pw, uint32_t &ph)
    {
        switch (psm)
        {
        case GS_PSM_CT16: case GS_PSM_CT16S: case GS_PSM_Z16: case GS_PSM_Z16S:
            pw = 64u; ph = 64u; return;
        case GS_PSM_T8:
            pw = 128u; ph = 64u; return;
        case GS_PSM_T4:
            pw = 128u; ph = 128u; return;
        default:
            pw = 64u; ph = 32u; return;
        }
    }

    // Pages a rectangle of a buffer touches (conservative: a base that is not page aligned adds the next page).
    void addRectPages(PageSet &set, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
    {
        uint32_t pw, ph;
        pageExtent(psm, pw, ph);
        const uint32_t perRow = std::max<uint32_t>(1u, (std::max<uint32_t>(bw, 1u) * 64u) / pw);
        x1 = std::min<uint32_t>(x1, 2047u);
        y1 = std::min<uint32_t>(y1, 2047u);
        const uint32_t basePage = bp / 32u;
        const bool spill = (bp % 32u) != 0u;
        for (uint32_t py = y0 / ph; py <= y1 / ph; ++py)
            for (uint32_t px = x0 / pw; px <= x1 / pw; ++px)
            {
                const uint32_t page = basePage + py * perRow + px;
                set.set(page % kPages);
                if (spill)
                    set.set((page + 1u) % kPages);
            }
    }

    // Pixel index inside a page for base block 0, per swizzle layout (see layoutOf in the shaders).
    std::vector<uint32_t> buildSwizzleTables()
    {
        std::vector<uint32_t> t(45056u);
        auto fill = [&](uint32_t off, uint32_t pw, uint32_t ph, auto &&addr)
        {
            for (uint32_t y = 0; y < ph; ++y)
                for (uint32_t x = 0; x < pw; ++x)
                    t[off + y * pw + x] = addr(x, y);
        };
        fill(0u, 64u, 32u, [](uint32_t x, uint32_t y) { return GSPSMCT32::addrPSMCT32(0u, 1u, x, y) / 4u; });
        fill(2048u, 64u, 32u, [](uint32_t x, uint32_t y) { return (GSPSMCT32::addrPSMCT32(0u, 1u, x, y) ^ (24u << 8u)) / 4u; });
        fill(4096u, 64u, 64u, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMCT16(0u, 1u, x, y) / 2u; });
        fill(8192u, 64u, 64u, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMCT16S(0u, 1u, x, y) / 2u; });
        fill(12288u, 64u, 64u, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMZ16(0u, 1u, x, y) / 2u; });
        fill(16384u, 64u, 64u, [](uint32_t x, uint32_t y) { return GSPSMCT16::addrPSMZ16S(0u, 1u, x, y) / 2u; });
        fill(20480u, 128u, 64u, [](uint32_t x, uint32_t y) { return GSPSMT8::addrPSMT8(0u, 2u, x, y); });
        fill(28672u, 128u, 128u, [](uint32_t x, uint32_t y) { return GSPSMT4::addrPSMT4(0u, 2u, x, y); });
        return t;
    }

    float fabsQ(float q) { return (std::fabs(q) > 1.0e-8f) ? q : 1.0f; }

    struct GpuVertex
    {
        float x, y, depth;
        uint32_t rgba;
        float s, t, q;
        uint32_t misc; // fog | params index << 8
    };
    static_assert(sizeof(GpuVertex) == 32, "vertex layout");

    struct DrawParams
    {
        uint32_t p[24]; // p[16..23]: LOD / mipmap levels (see kDrawFsBody)
    };
    static_assert(sizeof(DrawParams) == 96, "params layout");

    // PS2X_GS_GPU_MIPMAP=1: GS LOD (TEX1 LCM/K/L, MMAG/MMIN) and mipmap levels 1-6 (MIPTBP1/2, MTBA) in the GPU
    // renderer, as GSCpuBackend does. Off: base level only, as before.
    bool gpuMipmapEnabled()
    {
        // On by default (PS2 hardware behaviour; 12-16 night run clean). PS2X_GS_GPU_MIPMAP=0 samples level 0 only.
        // g_ps2xGpuMipmap can change between batches (Display menu); each batch reads it once.
        return g_ps2xGpuMipmap.load(std::memory_order_relaxed) != 0;
    }

    struct GpuLod
    {
        bool on = false;          // sample through the LOD path
        uint32_t control = 0;     // p[16]
        float k = 0.0f;           // p[17]
        uint32_t levels = 1;      // levels 0..levels-1 can be sampled
        uint32_t tbp[7] = {};
        uint32_t tbw[7] = {};
    };

    // Mirrors decodeTex1 / mipmapsEnabled / mipLevelAddresses in gs_cpu_backend.cpp.
    GpuLod decodeGpuLod(const GSContext &c)
    {
        GpuLod r;
        if (!gpuMipmapEnabled())
            return r;
        const uint64_t tex1 = c.tex1;
        const bool lcm = (tex1 & 0x1u) != 0u;
        const uint32_t mxl = std::min<uint32_t>(static_cast<uint32_t>((tex1 >> 2) & 0x7u), 6u);
        const bool mmag = ((tex1 >> 5) & 0x1u) != 0u;
        const uint32_t mmin = static_cast<uint32_t>((tex1 >> 6) & 0x7u);
        const bool mtba = ((tex1 >> 9) & 0x1u) != 0u;
        const uint32_t l = static_cast<uint32_t>((tex1 >> 19) & 0x3u);
        const int k = static_cast<int>((tex1 >> 32) & 0xFFFu);
        const int k16 = (k & 0x800) != 0 ? k - 0x1000 : k;
        const bool minLinear = mmin == 1u || (mmin & 0x4u) != 0u;
        const bool mipmaps = mxl != 0u && mmin >= 2u && mmin <= 5u;
        r.on = mipmaps || mmag != minLinear;
        if (!r.on)
            return r;
        const GSTex0Reg &t = c.tex0;
        r.tbp[0] = t.tbp0;
        r.tbw[0] = t.tbw;
        if (mipmaps)
        {
            if (mtba)
            {
                uint32_t bp = t.tbp0;
                uint32_t bw = std::max<uint32_t>(t.tbw, 1u);
                uint32_t th = 1u << std::min<uint32_t>(t.th, 10u);
                const uint32_t bpp = std::max<uint32_t>(GSInternal::bitsPerPixel(static_cast<uint8_t>(t.psm)), 4u);
                for (uint32_t level = 1u; level <= 3u; ++level)
                {
                    bp += (bw * 64u * th * bpp / 8u) / 256u;
                    bw = std::max<uint32_t>(bw >> 1u, 1u);
                    th = std::max<uint32_t>(th >> 1u, 1u);
                    r.tbp[level] = bp & 0x3FFFu;
                    r.tbw[level] = bw;
                }
            }
            else
            {
                const uint64_t m = c.miptbp1;
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    r.tbp[1u + i] = static_cast<uint32_t>((m >> (20u * i)) & 0x3FFFu);
                    r.tbw[1u + i] = static_cast<uint32_t>((m >> (20u * i + 14u)) & 0x3Fu);
                }
            }
            const uint64_t m2 = c.miptbp2;
            for (uint32_t i = 0; i < 3u; ++i)
            {
                r.tbp[4u + i] = static_cast<uint32_t>((m2 >> (20u * i)) & 0x3FFFu);
                r.tbw[4u + i] = static_cast<uint32_t>((m2 >> (20u * i + 14u)) & 0x3Fu);
            }
            r.levels = mxl + 1u;
        }
        const uint32_t maxLevel = mipmaps ? mxl : 0u;
        const bool mipLinear = mipmaps && (mmin & 0x1u) != 0u;
        r.control = 1u | (lcm ? 2u : 0u) | (maxLevel << 2u) | (mipLinear ? 0x20u : 0u) | (mmag ? 0x40u : 0u) |
                    (minLinear ? 0x80u : 0u) | (l << 8u);
        r.k = static_cast<float>(k16) / 16.0f;
        return r;
    }

    enum class PrimClass : uint8_t
    {
        Triangle,
        Sprite,
        Line,
        Point,
    };

    // Everything a primitive's GPU state depends on; primitives with equal keys share draw calls.
    struct BatchKey
    {
        uint64_t clamp, tex1, alpha, test, fba;
        uint64_t miptbp1, miptbp2; // set only while the LOD path is on
        uint32_t fbp, fbw, fpsm, fbmsk;
        uint32_t zbp, zpsm, zmask;
        uint32_t sx0, sx1, sy0, sy1;
        uint32_t tbp0, tbw, tpsm, tw, th, tcc, tfx, cpsm, csm, csa;
        uint32_t tme, fge, abe, fst, prim;
        uint32_t texa, pabe, scanmsk, colclamp, fog;
        uint32_t clutSlot;
    };

    BatchKey makeKey(const GSDrawState &s, PrimClass prim, uint32_t clutSlot)
    {
        BatchKey k;
        std::memset(&k, 0, sizeof(k));
        const GSContext &c = s.context;
        k.fbp = c.frame.fbp;
        k.fbw = c.frame.fbw;
        k.fpsm = c.frame.psm;
        k.fbmsk = c.frame.fbmsk;
        k.zbp = c.zbuf.zbp;
        k.zpsm = c.zbuf.psm;
        k.zmask = c.zbuf.zmask;
        k.sx0 = c.scissor.x0;
        k.sx1 = c.scissor.x1;
        k.sy0 = c.scissor.y0;
        k.sy1 = c.scissor.y1;
        k.tme = s.prim.tme;
        if (s.prim.tme)
        {
            k.tbp0 = c.tex0.tbp0;
            k.tbw = c.tex0.tbw;
            k.tpsm = c.tex0.psm;
            k.tw = c.tex0.tw;
            k.th = c.tex0.th;
            k.tcc = c.tex0.tcc;
            k.tfx = c.tex0.tfx;
            k.clamp = c.clamp;
            k.tex1 = s.linearFilter ? 1u : 0u;
            if (decodeGpuLod(c).on)
            {
                // LOD, filters and level addresses all go into the draw parameters.
                k.tex1 = c.tex1 | (1ull << 63);
                k.miptbp1 = c.miptbp1;
                k.miptbp2 = c.miptbp2;
            }
            k.fst = s.prim.fst;
            k.texa = s.texa.ta0 | (s.texa.ta1 << 8u) | (s.texa.aem ? 0x10000u : 0u);
            if (isPaletted(c.tex0.psm))
            {
                k.cpsm = c.tex0.cpsm;
                k.csm = c.tex0.csm;
                k.csa = c.tex0.csa;
                k.clutSlot = clutSlot;
            }
        }
        k.alpha = s.prim.abe ? c.alpha : 0u;
        k.abe = s.prim.abe;
        k.test = c.test;
        k.fba = c.fba;
        k.fge = s.prim.fge;
        k.fog = s.prim.fge ? (s.fogR | (s.fogG << 8u) | (s.fogB << 16u)) : 0u;
        k.prim = static_cast<uint32_t>(prim);
        k.pabe = s.pabe;
        k.scanmsk = static_cast<uint32_t>(s.scanmsk & 3u);
        k.colclamp = static_cast<uint32_t>(s.colclamp & 1u);
        return k;
    }

    struct GlState
    {
        GLuint fbo = 0;
        uint32_t width = 0;
        int sx = 0, sy = 0, sw = 0, sh = 0;
        bool blend = false;
        GLenum eq = kGL_FUNC_ADD, src = GL_ONE, dst = GL_ZERO;
        bool depthTest = false;
        GLenum depthFunc = GL_ALWAYS;
        bool depthWrite = false;
        bool cr = true, cg = true, cb = true, ca = true;
        uint32_t pass = 0;
        GLenum mode = GL_TRIANGLES;
        GLuint readTex = 0; // exact pixel pipeline: the frame is read back through a texture barrier
    };

    struct Rect
    {
        int x0 = 1, y0 = 1, x1 = 0, y1 = 0; // inclusive; empty when x0 > x1
        bool empty() const { return x0 > x1 || y0 > y1; }
        bool intersects(const Rect &o) const
        {
            return !empty() && !o.empty() && x0 <= o.x1 && o.x0 <= x1 && y0 <= o.y1 && o.y0 <= y1;
        }
        void unite(const Rect &o)
        {
            if (o.empty())
                return;
            if (empty())
            {
                *this = o;
                return;
            }
            x0 = std::min(x0, o.x0);
            y0 = std::min(y0, o.y0);
            x1 = std::max(x1, o.x1);
            y1 = std::max(y1, o.y1);
        }
    };
}

struct GSGpuBackend::Impl
{
    // ---------------------------------------------------------------- render targets
    struct RenderTarget
    {
        uint32_t fbp = 0; // page
        uint32_t fbw = 1;
        uint32_t psm = 0;
        bool depth = false;
        uint32_t width = 64;
        uint32_t rows = 0;
        GLuint tex = 0;
        bool dirty = false;
        Rect dirtyRect; // drawn since the last write-back
        PageSet pages;
        uint32_t kind() const { return depth ? 2u : (is16(psm) ? 1u : 0u); }
    };

    struct Op
    {
        enum class Kind : uint8_t
        {
            Draw,
            Upload,
            RtFlush,
            RtLoad,
            ClutLoad,
        };
        Kind kind = Kind::Draw;
        GlState gl;
        uint32_t first = 0;
        uint32_t count = 0;
        bool barrier = false; // Draw: glTextureBarrier first
        RenderTarget *rt = nullptr;
        uint32_t y0 = 0, y1 = 0;
        uint32_t args[8]{};
        std::vector<std::pair<uint32_t, uint32_t>> runs; // Upload: (first page, page count)
        std::vector<uint8_t> data;
    };

    struct Command
    {
        enum class Kind : uint8_t
        {
            Submit,
            LoadClut,
            BeginTransfer,
            UploadImage,
            Capture,
            Call,
        };
        Kind kind = Kind::Submit;
        GSPrimitiveBatch batch{};
        GSTex0Reg tex0{};
        GSTexClutReg texclut{};
        GSTransferCommand transfer{};
        GSPresentationRequest display{};
        std::vector<uint8_t> data;
        std::function<void()> call;
    };

    // ---------------------------------------------------------------- threading
    std::thread thread;
    mutable std::mutex queueMutex;
    std::condition_variable queueReady;
    mutable std::condition_variable queueProgress;
    std::vector<Command> queue;
    uint64_t submitted = 0;
    uint64_t completed = 0;
    bool stop = false;
    static constexpr size_t kMaxQueued = 32768u;

    const GSRegisters *displayRegs = nullptr;
    uint64_t lastQueuedVSync = UINT64_MAX;
    std::mutex captureMutex;
    std::vector<uint8_t> capturedVram;
    GSPresentationRequest capturedDisplay{};
    bool hasCapture = false;

    std::atomic<uint64_t> statPrims{0}, statDraws{0}, statKicks{0}, statRtFlush{0}, statRtLoad{0}, statClut{0},
        statUp{0}, statDown{0}, statBlend{0};

    // ---------------------------------------------------------------- GL thread state
    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    HGLRC hglrc = nullptr;

    uint8_t *vram = nullptr;
    uint32_t vramSize = 0;
    std::unique_ptr<GSCpuBackend> cpu;

    GLuint progDraw = 0, progLoad = 0, progFlush = 0, progClut = 0;
    GLint uDrawScale = -1, uDrawPass = -1, uLoadRt = -1, uFlushRt = -1, uFlushSize = -1, uFlushOrigin = -1, uClutA = -1, uClutB = -1;
    GLuint bufVram = 0, bufSwz = 0, bufClut = 0, bufParams = 0, bufVerts = 0, vao = 0;
    size_t paramsCapacity = 0, vertsCapacity = 0;

    std::vector<std::unique_ptr<RenderTarget>> rts;
    std::vector<std::unique_ptr<RenderTarget>> graveyard;
    std::map<std::pair<GLuint, GLuint>, GLuint> fbos;

    PageSet cpuDirty; // local memory array newer than the GPU copy
    PageSet gpuDirty; // GPU copy newer than the local memory array

    std::vector<GpuVertex> verts;
    std::vector<DrawParams> params;
    std::vector<Op> ops;

    uint32_t clutSlot = 0;
    uint32_t clutSlotsThisKick = 0;
    uint32_t clutCbp[2]{0u, 0u};
    PageSet transferPages;

    // Current batch
    bool batchValid = false;
    bool batchSkip = false;
    bool batchFeedback = false;
    bool batchFeedbackDepth = false; // the texture overlaps the depth target being drawn
    bool batchFeedbackFrame = false; // the texture overlaps the colour target being drawn
    std::atomic<uint64_t> statFeedbackFlush{0}, statFeedbackSkip{0};
    bool batchExact = false;   // exact pixel pipeline: overlapping primitives need a texture barrier between them
    Rect batchExactRect;       // drawn by the exact batch since its last barrier
    BatchKey batchKey{};
    size_t batchOpFirst = 0;
    uint32_t batchOpCount = 0;
    uint32_t batchParams = 0;
    RenderTarget *batchFrame = nullptr;
    RenderTarget *batchDepth = nullptr;
    double batchZScale = 0.0;
    double batchZMax = 0.0;
    GlState batchStates[2];
    uint32_t batchStateCount = 0;

    // GL state cache (valid during a kick)
    GlState cur;
    GLuint curProgram = 0;
    bool stateKnown = false;

    // ================================================================ lifetime
    bool createContext()
    {
        WNDCLASSA wc{};
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.lpszClassName = "PS2XGsGpuWindow";
        RegisterClassA(&wc);
        hwnd = CreateWindowExA(0, wc.lpszClassName, "ps2x-gs-gpu", WS_OVERLAPPEDWINDOW, 0, 0, 16, 16, nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd)
            return false;
        hdc = GetDC(hwnd);
        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.iLayerType = PFD_MAIN_PLANE;
        const int pf = ChoosePixelFormat(hdc, &pfd);
        if (pf == 0 || !SetPixelFormat(hdc, pf, &pfd))
            return false;
        HGLRC legacy = wglCreateContext(hdc);
        if (!legacy || !wglMakeCurrent(hdc, legacy))
            return false;
        using PFNCreateAttribs = HGLRC(WINAPI *)(HDC, HGLRC, const int *);
        auto createAttribs = reinterpret_cast<PFNCreateAttribs>(wglGetProcAddress("wglCreateContextAttribsARB"));
        if (!createAttribs)
        {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(legacy);
            return false;
        }
        const bool debug = std::getenv("PS2X_GS_GPU_DEBUG") != nullptr;
        const int attribs[] = {0x2091, 4, 0x2092, 5, 0x9126, 1, 0x2094, debug ? 1 : 0, 0};
        hglrc = createAttribs(hdc, nullptr, attribs);
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(legacy);
        if (!hglrc || !wglMakeCurrent(hdc, hglrc))
            return false;
        if (!loadGlFunctions())
            return false;
        if (debug)
        {
            glEnable(kGL_DEBUG_OUTPUT);
            glEnable(kGL_DEBUG_OUTPUT_SYNCHRONOUS);
            p_glDebugMessageCallback(glDebugCallback, nullptr);
        }
        std::fprintf(stderr, "[gs-gpu] OpenGL %s on %s\n", reinterpret_cast<const char *>(glGetString(GL_VERSION)),
                     reinterpret_cast<const char *>(glGetString(GL_RENDERER)));
        return true;
    }

    void destroyContext()
    {
        if (hglrc)
        {
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(hglrc);
            hglrc = nullptr;
        }
        if (hwnd)
        {
            if (hdc)
                ReleaseDC(hwnd, hdc);
            DestroyWindow(hwnd);
            hwnd = nullptr;
            hdc = nullptr;
        }
    }

    static GLuint compile(GLenum type, const std::string &src)
    {
        GLuint s = p_glCreateShader(type);
        const GLchar *text = src.c_str();
        p_glShaderSource(s, 1, &text, nullptr);
        p_glCompileShader(s);
        GLint ok = 0;
        p_glGetShaderiv(s, kGL_COMPILE_STATUS, &ok);
        if (!ok)
        {
            char log[8192];
            p_glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            std::fprintf(stderr, "[gs-gpu] shader compile failed:\n%s\n", log);
            p_glDeleteShader(s);
            return 0;
        }
        return s;
    }

    static GLuint link(std::initializer_list<GLuint> shaders)
    {
        GLuint p = p_glCreateProgram();
        for (GLuint s : shaders)
        {
            if (!s)
                return 0;
            p_glAttachShader(p, s);
        }
        p_glLinkProgram(p);
        for (GLuint s : shaders)
            p_glDeleteShader(s);
        GLint ok = 0;
        p_glGetProgramiv(p, kGL_LINK_STATUS, &ok);
        if (!ok)
        {
            char log[8192];
            p_glGetProgramInfoLog(p, sizeof(log), nullptr, log);
            std::fprintf(stderr, "[gs-gpu] program link failed:\n%s\n", log);
            p_glDeleteProgram(p);
            return 0;
        }
        return p;
    }

    bool initGl()
    {
        const std::string common = kGlslCommon;
        progDraw = link({compile(kGL_VERTEX_SHADER, kDrawVs), compile(kGL_FRAGMENT_SHADER, common + kDrawFsBody)});
        progLoad = link({compile(kGL_VERTEX_SHADER, kFullscreenVs), compile(kGL_FRAGMENT_SHADER, common + kLoadFsBody)});
        progFlush = link({compile(kGL_COMPUTE_SHADER, common + kFlushCsBody)});
        progClut = link({compile(kGL_COMPUTE_SHADER, common + kClutCsBody)});
        if (!progDraw || !progLoad || !progFlush || !progClut)
            return false;
        uDrawScale = p_glGetUniformLocation(progDraw, "uScale");
        uDrawPass = p_glGetUniformLocation(progDraw, "uPass");
        uLoadRt = p_glGetUniformLocation(progLoad, "uRt");
        uFlushRt = p_glGetUniformLocation(progFlush, "uRt");
        uFlushSize = p_glGetUniformLocation(progFlush, "uSize");
        uFlushOrigin = p_glGetUniformLocation(progFlush, "uOrigin");
        uClutA = p_glGetUniformLocation(progClut, "uA");
        uClutB = p_glGetUniformLocation(progClut, "uB");

        p_glCreateBuffers(1, &bufVram);
        p_glNamedBufferStorage(bufVram, 4u * 1024u * 1024u, nullptr, kGL_DYNAMIC_STORAGE_BIT);
        const std::vector<uint32_t> swz = buildSwizzleTables();
        p_glCreateBuffers(1, &bufSwz);
        p_glNamedBufferStorage(bufSwz, static_cast<GLsizeiptr>(swz.size() * 4u), swz.data(), 0);
        p_glCreateBuffers(1, &bufClut);
        std::vector<uint32_t> zeros(kClutSlots * 512u, 0u);
        p_glNamedBufferStorage(bufClut, static_cast<GLsizeiptr>(zeros.size() * 4u), zeros.data(), kGL_DYNAMIC_STORAGE_BIT);
        p_glCreateBuffers(1, &bufParams);
        p_glCreateBuffers(1, &bufVerts);
        p_glCreateVertexArrays(1, &vao);
        p_glVertexArrayAttribFormat(vao, 0, 2, GL_FLOAT, GL_FALSE, 0);
        p_glVertexArrayAttribFormat(vao, 1, 1, GL_FLOAT, GL_FALSE, 8);
        p_glVertexArrayAttribIFormat(vao, 2, 4, GL_UNSIGNED_BYTE, 12);
        p_glVertexArrayAttribFormat(vao, 3, 3, GL_FLOAT, GL_FALSE, 16);
        p_glVertexArrayAttribIFormat(vao, 4, 1, GL_UNSIGNED_INT, 28);
        for (GLuint i = 0; i < 5; ++i)
        {
            p_glVertexArrayAttribBinding(vao, i, 0);
            p_glEnableVertexArrayAttrib(vao, i);
        }
        p_glBindVertexArray(vao);
        p_glBindBufferBase(kGL_SHADER_STORAGE_BUFFER, 0, bufVram);
        p_glBindBufferBase(kGL_SHADER_STORAGE_BUFFER, 1, bufSwz);
        p_glBindBufferBase(kGL_SHADER_STORAGE_BUFFER, 2, bufClut);
        p_glClipControl(kGL_LOWER_LEFT, kGL_ZERO_TO_ONE);
        glEnable(kGL_DEPTH_CLAMP);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DITHER);
        glEnable(GL_SCISSOR_TEST);
        cpuDirty.set();
        return true;
    }

    void threadMain(std::shared_ptr<std::promise<bool>> ready)
    {
        bool ok = createContext() && initGl();
        if (!ok)
        {
            destroyContext();
            ready->set_value(false);
            return;
        }
        cpu = std::make_unique<GSCpuBackend>();
        cpu->SetRasterThreads(1u);
        ready->set_value(true);
        for (;;)
        {
            std::vector<Command> work;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                // Briefly wait for more work before submitting what is recorded, so draws keep batching.
                if (queue.empty() && !stop)
                    queueReady.wait_for(lock, std::chrono::microseconds(1500), [this]() { return stop || !queue.empty(); });
                if (queue.empty())
                {
                    lock.unlock();
                    // Nothing queued: let the GPU start on what is recorded, and keep the hidden window responsive.
                    kick();
                    MSG msg;
                    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE))
                        DispatchMessageA(&msg);
                    lock.lock();
                }
                queueReady.wait_for(lock, std::chrono::milliseconds(50), [this]() { return stop || !queue.empty(); });
                if (queue.empty())
                {
                    if (stop)
                        break;
                    continue;
                }
                work.swap(queue);
            }
            queueProgress.notify_all();
            for (Command &command : work)
            {
                try
                {
                    execute(command);
                }
                catch (const std::exception &error)
                {
                    std::cerr << "[gs-gpu] command " << static_cast<int>(command.kind) << " failed: " << error.what() << std::endl;
                }
                {
                    std::lock_guard<std::mutex> lock(queueMutex);
                    ++completed;
                }
            }
            queueProgress.notify_all();
        }
        kick();
        releaseAll();
        destroyContext();
    }

    void releaseAll()
    {
        for (auto &[key, fbo] : fbos)
            p_glDeleteFramebuffers(1, &fbo);
        fbos.clear();
        for (auto &rt : rts)
            glDeleteTextures(1, &rt->tex);
        rts.clear();
        for (auto &rt : graveyard)
            glDeleteTextures(1, &rt->tex);
        graveyard.clear();
    }

    // ================================================================ queue (any thread)
    void enqueue(Command &&command)
    {
        {
            std::unique_lock<std::mutex> lock(queueMutex);
            if (queue.size() >= kMaxQueued)
                queueProgress.wait(lock, [this]() { return queue.size() < kMaxQueued; });
            if (displayRegs)
            {
                const uint64_t tick = displayRegs->vsyncTick.load(std::memory_order_acquire);
                if (tick != lastQueuedVSync)
                {
                    lastQueuedVSync = tick;
                    Command capture{};
                    capture.kind = Command::Kind::Capture;
                    capture.display.pmode = displayRegs->pmode;
                    capture.display.smode2 = displayRegs->smode2;
                    capture.display.dispfb1 = displayRegs->dispfb1;
                    capture.display.display1 = displayRegs->display1;
                    capture.display.dispfb2 = displayRegs->dispfb2;
                    capture.display.display2 = displayRegs->display2;
                    capture.display.bgcolor = displayRegs->bgcolor;
                    capture.display.vsyncTick = tick;
                    queue.push_back(std::move(capture));
                    ++submitted;
                }
            }
            queue.push_back(std::move(command));
            ++submitted;
        }
        queueReady.notify_one();
    }

    void waitQueue() const
    {
        std::unique_lock<std::mutex> lock(queueMutex);
        const uint64_t target = submitted;
        queueProgress.wait(lock, [this, target]() { return completed >= target; });
    }

    void runSync(std::function<void()> fn)
    {
        Command command;
        command.kind = Command::Kind::Call;
        command.call = std::move(fn);
        enqueue(std::move(command));
        waitQueue();
    }

    // ================================================================ command execution (GL thread)
    void execute(Command &command)
    {
        switch (command.kind)
        {
        case Command::Kind::Submit:
            submit(command.batch);
            break;
        case Command::Kind::LoadClut:
            loadClut(command.tex0, command.texclut);
            break;
        case Command::Kind::BeginTransfer:
            beginTransfer(command.transfer);
            break;
        case Command::Kind::UploadImage:
            if (cpu && vram)
            {
                cpu->UploadImage(command.data.data(), static_cast<uint32_t>(command.data.size()));
                cpuDirty |= transferPages;
                batchValid = false;
            }
            break;
        case Command::Kind::Capture:
            capture(command.display);
            break;
        case Command::Kind::Call:
            if (command.call)
                command.call();
            break;
        }
    }

    void initialize(uint8_t *memory, uint32_t size)
    {
        kick();
        dropAllTargets();
        vram = memory;
        vramSize = size;
        if (cpu)
            cpu->Initialize(memory, size);
        cpuDirty.set();
        gpuDirty.reset();
        clutCbp[0] = clutCbp[1] = 0u;
    }

    void dropAllTargets()
    {
        for (auto &rt : rts)
            graveyard.push_back(std::move(rt));
        rts.clear();
        batchValid = false;
        if (ops.empty())
            freeGraveyard();
    }

    void freeGraveyard()
    {
        for (auto &rt : graveyard)
        {
            for (auto it = fbos.begin(); it != fbos.end();)
            {
                if (it->first.first == rt->tex || it->first.second == rt->tex)
                {
                    p_glDeleteFramebuffers(1, &it->second);
                    it = fbos.erase(it);
                }
                else
                    ++it;
            }
            glDeleteTextures(1, &rt->tex);
        }
        graveyard.clear();
    }

    // ---------------------------------------------------------------- memory coherence
    void uploadCpuDirty()
    {
        if (!vram || cpuDirty.none())
            return;
        Op op;
        op.kind = Op::Kind::Upload;
        for (uint32_t p = 0; p < kPages;)
        {
            if (!cpuDirty.test(p))
            {
                ++p;
                continue;
            }
            uint32_t q = p;
            while (q < kPages && cpuDirty.test(q))
                ++q;
            op.runs.emplace_back(p, q - p);
            const size_t at = op.data.size();
            op.data.resize(at + size_t(q - p) * kPageBytes);
            std::memcpy(op.data.data() + at, vram + size_t(p) * kPageBytes, size_t(q - p) * kPageBytes);
            statUp.fetch_add(q - p, std::memory_order_relaxed);
            p = q;
        }
        cpuDirty.reset();
        ops.push_back(std::move(op));
    }

    void recordFlush(RenderTarget *rt)
    {
        if (!rt->dirty)
            return;
        Rect r = rt->dirtyRect;
        r.x0 = std::max(r.x0, 0);
        r.y0 = std::max(r.y0, 0);
        r.x1 = std::min(r.x1, static_cast<int>(rt->width) - 1);
        r.y1 = std::min(r.y1, static_cast<int>(rt->rows) - 1);
        rt->dirty = false;
        rt->dirtyRect = Rect{};
        if (r.empty())
            return;
        Op op;
        op.kind = Op::Kind::RtFlush;
        op.rt = rt;
        op.args[0] = static_cast<uint32_t>(r.x0);
        op.args[1] = static_cast<uint32_t>(r.y0);
        op.args[2] = static_cast<uint32_t>(r.x1 + 1);
        op.args[3] = static_cast<uint32_t>(r.y1 + 1);
        ops.push_back(std::move(op));
        addRectPages(gpuDirty, rt->psm, rt->fbp * 32u, rt->fbw, static_cast<uint32_t>(r.x0), static_cast<uint32_t>(r.y0),
                     static_cast<uint32_t>(r.x1), static_cast<uint32_t>(r.y1));
        statRtFlush.fetch_add(1, std::memory_order_relaxed);
    }

    // PS2X_GS_GPU_FEEDBACK_SKIP=1. A feedback batch (its texture is the frame being drawn) writes the frame back to local
    // memory before every primitive, so each one samples what the previous ones drew. That write-back is only needed
    // when this primitive can read a texel drawn since the last one: when its texels are, conservatively, outside the
    // frame's dirty rectangle, the write-back would not change anything it reads, and it can join the previous draw.
    // Anything not provably safe (another base, width or layout, the depth target, wrapping, q <= 0) keeps the write-back.
    bool feedbackReadsOnlyClean(const GSDrawState &s, PrimClass prim, const GSPrimitiveBatch &batch)
    {
        static const bool enabled = []() { const char *e = std::getenv("PS2X_GS_GPU_FEEDBACK_SKIP"); return e && e[0] == '1'; }();
        if (!enabled || batchFeedbackDepth || !s.prim.tme || !batchFrame || batchFrame->depth)
            return false;
        const RenderTarget &rt = *batchFrame;
        if (!rt.dirty || rt.dirtyRect.empty())
        {
            statFeedbackSkip.fetch_add(1, std::memory_order_relaxed);
            return true; // nothing drawn since the last write-back: it would record nothing
        }
        if (decodeGpuLod(s.context).levels > 1u)
            return false; // reads mipmap levels too: the level-0 texel box does not cover them
        const GSTex0Reg &t = s.context.tex0;
        if (t.tbp0 != rt.fbp * 32u || std::max<uint32_t>(t.tbw, 1u) != rt.fbw)
            return false;
        const bool sameLayout = rt.psm == GS_PSM_CT32 ? (t.psm == GS_PSM_CT32 || t.psm == GS_PSM_CT24) : t.psm == rt.psm;
        if (!sameLayout)
            return false;

        const uint32_t n = prim == PrimClass::Triangle ? 3u : (prim == PrimClass::Point ? 1u : 2u);
        if (batch.vertexCount < n)
            return false;
        const float texW = static_cast<float>(s.textureWidth), texH = static_cast<float>(s.textureHeight);
        float minU = 1e30f, maxU = -1e30f, minV = 1e30f, maxV = -1e30f;
        for (uint32_t i = 0; i < n; ++i)
        {
            const GSVertex &v = batch.vertices[i];
            float u, w;
            if (s.prim.fst)
            {
                u = static_cast<float>(v.u) / 16.0f;
                w = static_cast<float>(v.v) / 16.0f;
            }
            else
            {
                // Perspective-correct interpolation stays inside the vertices' bounds while every q is positive.
                if (!(v.q > 0.0f) || !std::isfinite(v.s / v.q) || !std::isfinite(v.t / v.q))
                    return false;
                u = v.s / v.q * texW;
                w = v.t / v.q * texH;
            }
            minU = std::min(minU, u);
            maxU = std::max(maxU, u);
            minV = std::min(minV, w);
            maxV = std::max(maxV, w);
        }
        // Texel range per axis: two texels of margin (bilinear, rounding); a wrapping mode, or REGION_CLAMP, reads the whole axis.
        auto axis = [](float lo, float hi, uint32_t mode, float size, int &a, int &b)
        {
            const int last = static_cast<int>(size) - 1;
            const bool inside = lo >= 0.0f && hi <= size;
            if (mode == 1u || (mode == 0u && inside)) // CLAMP, or REPEAT that never wraps
            {
                a = std::max(0, static_cast<int>(std::floor(lo)) - 2);
                b = std::min(last, static_cast<int>(std::ceil(hi)) + 2);
                if (a > b) // entirely clamped to one edge
                    a = b = (hi < 0.0f) ? 0 : last;
            }
            else
            {
                a = 0;
                b = last;
            }
        };
        Rect read;
        axis(minU, maxU, static_cast<uint32_t>(s.context.clamp & 3u), texW, read.x0, read.x1);
        axis(minV, maxV, static_cast<uint32_t>((s.context.clamp >> 2) & 3u), texH, read.y0, read.y1);
        if (read.intersects(rt.dirtyRect))
            return false;
        statFeedbackSkip.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // Makes the local memory array current for `pages`.
    void syncToCpu(const PageSet &pages)
    {
        for (auto &rt : rts)
            if (rt->dirty && (rt->pages & pages).any())
                recordFlush(rt.get());
        const PageSet down = gpuDirty & pages & ~cpuDirty;
        if (down.none())
            return;
        kick();
        for (uint32_t p = 0; p < kPages;)
        {
            if (!down.test(p))
            {
                ++p;
                continue;
            }
            uint32_t q = p;
            while (q < kPages && down.test(q))
                ++q;
            if (vram)
                p_glGetNamedBufferSubData(bufVram, GLintptr(p) * kPageBytes, GLsizeiptr(q - p) * kPageBytes, vram + size_t(p) * kPageBytes);
            statDown.fetch_add(q - p, std::memory_order_relaxed);
            p = q;
        }
        gpuDirty &= ~pages;
    }

    void syncAllToCpu()
    {
        PageSet all;
        all.set();
        syncToCpu(all);
    }

    // Before the CPU backend writes `pages`: bring them up to date and retire the targets that cache them.
    void prepareCpuWrite(const PageSet &pages)
    {
        syncToCpu(pages);
        // The write may change a texture the current batch samples: the next primitive sets up again (and uploads).
        batchValid = false;
        bool dropped = false;
        for (auto it = rts.begin(); it != rts.end();)
        {
            if (((*it)->pages & pages).any())
            {
                graveyard.push_back(std::move(*it));
                it = rts.erase(it);
                dropped = true;
            }
            else
                ++it;
        }
        if (dropped)
        {
            batchValid = false;
            if (ops.empty())
                freeGraveyard();
        }
    }

    // ---------------------------------------------------------------- render targets
    PageSet rtPages(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t rows) const
    {
        PageSet set;
        if (rows != 0u)
            addRectPages(set, psm, fbp * 32u, fbw, 0u, 0u, fbw * 64u - 1u, rows - 1u);
        return set;
    }

    // Flushes and retires every target other than `keep` that shares a page with `pages`.
    void evictOverlapping(const PageSet &pages, RenderTarget *keep, RenderTarget *keep2)
    {
        for (auto it = rts.begin(); it != rts.end();)
        {
            RenderTarget *rt = it->get();
            if (rt != keep && rt != keep2 && (rt->pages & pages).any())
            {
                recordFlush(rt);
                if (rt == batchFrame || rt == batchDepth)
                    batchValid = false;
                graveyard.push_back(std::move(*it));
                it = rts.erase(it);
            }
            else
                ++it;
        }
    }

    void recordLoad(RenderTarget *rt, uint32_t y0, uint32_t y1)
    {
        Op op;
        op.kind = Op::Kind::RtLoad;
        op.rt = rt;
        op.y0 = y0;
        op.y1 = y1;
        ops.push_back(std::move(op));
        statRtLoad.fetch_add(1, std::memory_order_relaxed);
    }

    RenderTarget *getTarget(uint32_t fbp, uint32_t fbw, uint32_t psm, bool depth, uint32_t rowsNeeded, RenderTarget *keep)
    {
        fbw = std::max<uint32_t>(fbw, 1u);
        rowsNeeded = std::min(rowsNeeded, kRtHeight);
        // 24- and 32-bit variants of one layout share a target (CT24 draws just leave alpha alone).
        auto layoutClass = [](uint32_t p) -> uint32_t
        {
            if (p == GS_PSM_CT24)
                return GS_PSM_CT32;
            if (p == GS_PSM_Z24)
                return GS_PSM_Z32;
            return p;
        };
        const uint32_t cls = depth ? psm : layoutClass(psm);
        for (auto &rt : rts)
        {
            if (rt->fbp == fbp && rt->fbw == fbw && rt->depth == depth && rt->psm == cls)
            {
                if (rt->rows < rowsNeeded)
                {
                    const PageSet newPages = rtPages(fbp, fbw, cls, rowsNeeded);
                    evictOverlapping(newPages, rt.get(), keep);
                    uploadCpuDirty();
                    recordLoad(rt.get(), rt->rows, rowsNeeded);
                    rt->rows = rowsNeeded;
                    rt->pages = newPages;
                }
                return rt.get();
            }
        }
        auto rt = std::make_unique<RenderTarget>();
        rt->fbp = fbp;
        rt->fbw = fbw;
        rt->psm = cls;
        rt->depth = depth;
        rt->width = fbw * 64u;
        rt->rows = rowsNeeded;
        rt->pages = rtPages(fbp, fbw, cls, rowsNeeded);
        p_glCreateTextures(GL_TEXTURE_2D, 1, &rt->tex);
        p_glTextureStorage2D(rt->tex, 1, depth ? kGL_DEPTH_COMPONENT32F : (is16(cls) ? kGL_RGB5_A1 : kGL_RGBA8), rt->width, kRtHeight);
        p_glTextureParameteri(rt->tex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        p_glTextureParameteri(rt->tex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        evictOverlapping(rt->pages, nullptr, keep);
        uploadCpuDirty();
        recordLoad(rt.get(), 0u, rowsNeeded);
        rts.push_back(std::move(rt));
        return rts.back().get();
    }

    GLuint framebuffer(GLuint color, GLuint depth)
    {
        auto key = std::make_pair(color, depth);
        auto it = fbos.find(key);
        if (it != fbos.end())
            return it->second;
        GLuint fbo = 0;
        p_glCreateFramebuffers(1, &fbo);
        if (color)
            p_glNamedFramebufferTexture(fbo, kGL_COLOR_ATTACHMENT0, color, 0);
        else
        {
            p_glNamedFramebufferDrawBuffer(fbo, GL_NONE);
            p_glNamedFramebufferReadBuffer(fbo, GL_NONE);
        }
        if (depth)
            p_glNamedFramebufferTexture(fbo, kGL_DEPTH_ATTACHMENT, depth, 0);
        const GLenum status = p_glCheckNamedFramebufferStatus(fbo, kGL_FRAMEBUFFER);
        if (status != kGL_FRAMEBUFFER_COMPLETE)
            std::fprintf(stderr, "[gs-gpu] incomplete framebuffer 0x%x (color %u depth %u)\n", status, color, depth);
        fbos.emplace(key, fbo);
        return fbo;
    }

    // ---------------------------------------------------------------- blending
    // GS: ((A - B) * C >> 7) + D, A/B/D in {Cs, Cd, 0}, C in {As, Ad, FIX}. Fixed-function GL with the factor in the
    // second (dual-source) output, or computed in the shader when only Cs is involved.
    // Returns the shader blend mode (0 fixed function, 1 Cs+Cs*F, 2 Cs-Cs*F, 3 output F as colour).
    bool blendFloorBias = false; // set by mapBlend: premultiplied source with the rounding bias (ctl bit 7)
    uint32_t mapBlend(uint64_t alphaReg, uint32_t fpsm, GlState &gl, uint32_t &factorSel, uint32_t &fix)
    {
        blendFloorBias = false;
        uint32_t a = alphaReg & 3u, b = (alphaReg >> 2) & 3u, c = (alphaReg >> 4) & 3u, d = (alphaReg >> 6) & 3u;
        fix = static_cast<uint32_t>((alphaReg >> 32) & 0xFFu);
        if (a == 3u) a = 2u;
        if (b == 3u) b = 2u;
        if (d == 3u) d = 2u;
        GLenum F = kGL_SRC1_ALPHA, invF = kGL_ONE_MINUS_SRC1_ALPHA;
        factorSel = (c == 0u) ? 0u : 1u;
        if (c == 1u)
        {
            if (fpsm == GS_PSM_CT24 || fpsm == GS_PSM_Z24)
            {
                factorSel = 1u;
                fix = 0x80u;
            }
            else
            {
                F = GL_DST_ALPHA;
                invF = GL_ONE_MINUS_DST_ALPHA;
                if (!is16(fpsm))
                    statBlend.fetch_add(1, std::memory_order_relaxed); // Ad/255 instead of Ad/128
            }
        }
        gl.blend = true;
        gl.eq = kGL_FUNC_ADD;
        auto set = [&](GLenum eq, GLenum s, GLenum dd)
        {
            gl.eq = eq;
            gl.src = s;
            gl.dst = dd;
        };
        constexpr uint32_t Cs = 0u, Cd = 1u, Z = 2u;
        if (a == b)
        {
            if (d == Cs) gl.blend = false;
            else if (d == Cd) set(kGL_FUNC_ADD, GL_ZERO, GL_ONE);
            else set(kGL_FUNC_ADD, GL_ZERO, GL_ZERO);
            return 0u;
        }
        if (a == Cs && b == Cd)
        {
            if (d == Cd && F == kGL_SRC1_ALPHA && !is16(fpsm))
            {
                // Cd + ((Cs - Cd) * F >> 7): the shader outputs Cs * F biased down by just under half a step, so the
                // blender's round-to-nearest gives the GS's floor.
                set(kGL_FUNC_ADD, GL_ONE, invF);
                blendFloorBias = true;
            }
            else if (d == Cd) set(kGL_FUNC_ADD, F, invF);
            else if (d == Z) set(kGL_FUNC_SUBTRACT, F, F);
            else { set(kGL_FUNC_ADD, F, invF); statBlend.fetch_add(1, std::memory_order_relaxed); }
            return 0u;
        }
        if (a == Cs && b == Z)
        {
            if (d == Cd) set(kGL_FUNC_ADD, F, GL_ONE);
            else if (d == Z) set(kGL_FUNC_ADD, F, GL_ZERO);
            else { gl.blend = false; return 1u; }
            return 0u;
        }
        if (a == Cd && b == Cs)
        {
            if (d == Cs) set(kGL_FUNC_ADD, invF, F);
            else if (d == Z) set(kGL_FUNC_REVERSE_SUBTRACT, F, F);
            else { set(kGL_FUNC_REVERSE_SUBTRACT, F, GL_ONE); statBlend.fetch_add(1, std::memory_order_relaxed); }
            return 0u;
        }
        if (a == Cd && b == Z)
        {
            if (d == Cs) set(kGL_FUNC_ADD, GL_ONE, F);
            else if (d == Z) set(kGL_FUNC_ADD, GL_ZERO, F);
            else
            {
                // Cd * (1 + F): the shader outputs F, blended as F * Cd + Cd.
                if (F == GL_DST_ALPHA)
                    statBlend.fetch_add(1, std::memory_order_relaxed);
                set(kGL_FUNC_ADD, GL_DST_COLOR, GL_ONE);
                return 3u;
            }
            return 0u;
        }
        if (a == Z && b == Cs)
        {
            if (d == Cs) { gl.blend = false; return 2u; }
            if (d == Cd) set(kGL_FUNC_REVERSE_SUBTRACT, F, GL_ONE);
            else set(kGL_FUNC_ADD, GL_ZERO, GL_ZERO);
            return 0u;
        }
        // a == Z && b == Cd
        if (d == Cs) set(kGL_FUNC_SUBTRACT, GL_ONE, F);
        else if (d == Cd) set(kGL_FUNC_ADD, GL_ZERO, invF);
        else set(kGL_FUNC_ADD, GL_ZERO, GL_ZERO);
        return 0u;
    }

    // ---------------------------------------------------------------- batches
    static PrimClass primClass(GSPrimType type)
    {
        switch (type)
        {
        case GS_PRIM_SPRITE: return PrimClass::Sprite;
        case GS_PRIM_LINE: case GS_PRIM_LINESTRIP: return PrimClass::Line;
        case GS_PRIM_POINT: return PrimClass::Point;
        default: return PrimClass::Triangle;
        }
    }

    void setupBatch(const GSDrawState &s, PrimClass prim, const BatchKey &key)
    {
        batchKey = key;
        batchValid = true;
        batchSkip = true;
        batchFeedback = false;
        batchFeedbackDepth = false;
        batchFeedbackFrame = false;
        batchExact = false;
        batchFrame = nullptr;
        batchDepth = nullptr;
        batchStateCount = 0;
        const GSContext &c = s.context;
        const uint64_t test = c.test;
        const uint32_t ztst = static_cast<uint32_t>((test >> 17) & 3u);
        const uint32_t fpsm = c.frame.psm;
        static const bool trace = std::getenv("PS2X_GS_GPU_TRACE") != nullptr;
        if (trace)
            std::fprintf(stderr,
                         "[gs-gpu] batch prim=%u fbp=%u fbw=%u fpsm=%02x fbmsk=%08x zbp=%u zpsm=%02x zmsk=%u test=%05llx "
                         "abe=%u alpha=%llx tme=%u tbp=%u tbw=%u tpsm=%02x %ux%u tfx=%u tcc=%u cpsm=%02x lin=%u fst=%u scis=%u,%u-%u,%u fba=%u fge=%u\n",
                         static_cast<unsigned>(prim), c.frame.fbp, c.frame.fbw, fpsm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.psm,
                         c.zbuf.zmask ? 1u : 0u, static_cast<unsigned long long>(test), s.prim.abe ? 1u : 0u,
                         static_cast<unsigned long long>(c.alpha), s.prim.tme ? 1u : 0u, c.tex0.tbp0, c.tex0.tbw, c.tex0.psm,
                         s.textureWidth, s.textureHeight, c.tex0.tfx, c.tex0.tcc, c.tex0.cpsm, s.linearFilter ? 1u : 0u,
                         s.prim.fst ? 1u : 0u, c.scissor.x0, c.scissor.y0, c.scissor.x1, c.scissor.y1,
                         static_cast<unsigned>(c.fba & 1u), s.prim.fge ? 1u : 0u);
        if (ztst == 0u || !isTargetPsm(fpsm) || c.frame.fbw == 0u)
            return;

        // Colour channels the GS may write (FBMSK by byte; CT24 never writes alpha).
        const uint32_t m = c.frame.fbmsk;
        bool cr = (m & 0xFFu) != 0xFFu, cg = (m & 0xFF00u) != 0xFF00u, cb = (m & 0xFF0000u) != 0xFF0000u,
             ca = (m & 0xFF000000u) != 0xFF000000u;
        if (fpsm == GS_PSM_CT24 || fpsm == GS_PSM_Z24)
            ca = false;
        const bool anyColor = cr || cg || cb || ca;
        const bool depthWrite = !c.zbuf.zmask;
        const bool needDepth = ztst >= 2u || depthWrite;
        if (!anyColor && !needDepth)
            return;

        const uint32_t sx0 = std::min<uint32_t>(c.scissor.x0, 2047u), sy0 = std::min<uint32_t>(c.scissor.y0, kRtHeight - 1u);
        const uint32_t fbw = std::max<uint32_t>(c.frame.fbw, 1u);
        const uint32_t width = fbw * 64u;
        if (sx0 >= width || c.scissor.x1 < c.scissor.x0 || c.scissor.y1 < c.scissor.y0)
            return;
        const uint32_t sx1 = std::min<uint32_t>(c.scissor.x1, width - 1u);
        const uint32_t sy1 = std::min<uint32_t>(c.scissor.y1, kRtHeight - 1u);
        const uint32_t rows = sy1 + 1u;

        uploadCpuDirty();
        RenderTarget *frame = anyColor ? getTarget(c.frame.fbp, fbw, fpsm, false, rows, nullptr) : nullptr;
        RenderTarget *depth = nullptr;
        if (needDepth)
        {
            const PageSet zp = rtPages(c.zbuf.zbp, fbw, c.zbuf.psm, rows);
            if (frame && (zp & frame->pages).any())
            {
                // Frame and Z share memory: draw without the depth buffer.
                statBlend.fetch_add(1, std::memory_order_relaxed);
            }
            else
                depth = getTarget(c.zbuf.zbp, fbw, c.zbuf.psm, true, rows, frame);
        }
        if (!frame && !depth)
            return;

        // Texture reads see everything drawn so far.
        if (s.prim.tme)
        {
            const GSTex0Reg &t = c.tex0;
            PageSet tp;
            addRectPages(tp, t.psm, t.tbp0, std::max<uint32_t>(t.tbw, 1u), 0u, 0u, s.textureWidth - 1u, s.textureHeight - 1u);
            const GpuLod lod = decodeGpuLod(c);
            for (uint32_t level = 1u; level < lod.levels; ++level)
                addRectPages(tp, t.psm, lod.tbp[level], std::max<uint32_t>(lod.tbw[level], 1u), 0u, 0u,
                             std::max<uint32_t>(s.textureWidth >> level, 1u) - 1u, std::max<uint32_t>(s.textureHeight >> level, 1u) - 1u);
            for (auto &rt : rts)
            {
                if ((rt->pages & tp).none())
                    continue;
                if (rt.get() == frame || rt.get() == depth)
                    batchFeedback = true;
                if (rt.get() == depth)
                    batchFeedbackDepth = true;
                if (rt.get() == frame)
                    batchFeedbackFrame = true;
                recordFlush(rt.get());
            }
            uploadCpuDirty();
        }

        // Per-draw parameters.
        DrawParams p{};
        const GSTex0Reg &t = c.tex0;
        uint32_t flags = 0;
        if (s.prim.tme)
        {
            const uint64_t clamp = c.clamp;
            flags |= static_cast<uint32_t>(clamp & 3u) | (static_cast<uint32_t>((clamp >> 2) & 3u) << 2u);
            flags |= (s.linearFilter ? 1u : 0u) << 4u;
            flags |= (t.tcc ? 1u : 0u) << 5u;
            flags |= (t.tfx & 3u) << 6u;
            flags |= 1u << 8u;
            const uint32_t mode = prim == PrimClass::Sprite ? (s.prim.fst ? 2u : 3u) : (s.prim.fst ? 1u : 0u);
            flags |= mode << 9u;
            p.p[0] = t.tbp0;
            p.p[1] = t.tbw;
            p.p[2] = t.psm;
            p.p[3] = s.textureWidth | (static_cast<uint32_t>(s.textureHeight) << 16u);
            p.p[5] = static_cast<uint32_t>((clamp >> 4) & 0x3FFu) | (static_cast<uint32_t>((clamp >> 14) & 0x3FFu) << 16u);
            p.p[6] = static_cast<uint32_t>((clamp >> 24) & 0x3FFu) | (static_cast<uint32_t>((clamp >> 34) & 0x3FFu) << 16u);
            p.p[8] = s.texa.ta0 | (s.texa.ta1 << 8u) | (s.texa.aem ? 0x10000u : 0u);
            p.p[9] = (clutSlot & 0xFFFFu) | ((t.cpsm & 0x3Fu) << 16u) | ((t.csm & 1u) << 22u) | ((t.csa & 0x1Fu) << 23u);
            const GpuLod lod = decodeGpuLod(c);
            if (lod.on)
            {
                p.p[16] = lod.control;
                std::memcpy(&p.p[17], &lod.k, sizeof(float));
                for (uint32_t level = 1u; level <= 6u; ++level)
                    p.p[17u + level] = (lod.tbp[level] & 0x3FFFu) | ((lod.tbw[level] & 0x3Fu) << 14u);
            }
        }
        if (s.prim.fge)
        {
            flags |= 1u << 11u;
            p.p[10] = s.fogR | (s.fogG << 8u) | (s.fogB << 16u);
        }
        p.p[4] = flags;
        p.p[7] = static_cast<uint32_t>(test & 0xFFFFu);

        GlState base;
        base.fbo = framebuffer(frame ? frame->tex : 0u, depth ? depth->tex : 0u);
        base.width = width;
        base.sx = static_cast<int>(sx0);
        base.sy = static_cast<int>(sy0);
        base.sw = static_cast<int>(sx1 - sx0 + 1u);
        base.sh = static_cast<int>(sy1 - sy0 + 1u);
        base.depthTest = depth != nullptr;
        base.depthFunc = ztst == 1u ? GL_ALWAYS : (ztst == 2u ? GL_GEQUAL : GL_GREATER);
        base.depthWrite = depth != nullptr && depthWrite;
        base.cr = cr && frame;
        base.cg = cg && frame;
        base.cb = cb && frame;
        base.ca = ca && frame;
        base.mode = prim == PrimClass::Line ? GL_LINES : (prim == PrimClass::Point ? GL_POINTS : GL_TRIANGLES);
        uint32_t ctl = fpsm & 0x3Fu;
        if ((c.fba & 1u) != 0u && fpsm != GS_PSM_CT24)
            ctl |= 1u << 8u;
        const uint32_t scan = static_cast<uint32_t>(s.scanmsk & 3u);
        ctl |= (scan == 2u ? 1u : scan == 3u ? 2u : 0u) << 9u;
        if (is16(fpsm))
            ctl |= 1u << 25u;
        bool approx = false;
        if (s.prim.abe)
        {
            uint32_t factorSel = 0, fix = 0;
            const uint64_t before = statBlend.load(std::memory_order_relaxed);
            const uint32_t sb = mapBlend(c.alpha, fpsm, base, factorSel, fix);
            approx = statBlend.load(std::memory_order_relaxed) != before;
            ctl |= (factorSel << 12u) | (sb << 14u) | (fix << 16u) | (1u << 24u);
            if (blendFloorBias)
                ctl |= 1u << 7u;
        }
        // The exact pixel pipeline (shader blending on the frame read back through a texture barrier) where fixed-function
        // blending cannot match the GS: approximated blends, wrapping COLCLAMP, PABE, dithering, DATE, FBMSK bits within a
        // byte, 16-bit frames. PS2X_GS_GPU_EXACT=1 uses it for every blended draw too (bit-exact blend rounding), =0 never.
        static const int exactMode = []() {
            const char *e = std::getenv("PS2X_GS_GPU_EXACT");
            return e ? std::atoi(e) : 2;
        }();
        const bool date = ((test >> 14) & 1u) != 0u;
        const bool dither = (s.dthe & 1u) != 0u && is16(fpsm);
        bool partialMask = false;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            const uint32_t byte = (m >> (i * 8u)) & 0xFFu;
            partialMask |= byte != 0u && byte != 0xFFu;
        }
        const bool wrap = (s.colclamp & 1u) == 0u;
        bool exact = false;
        if (frame && exactMode != 0)
        {
            exact = dither || date || partialMask ||
                    (s.prim.abe && (approx || wrap || s.pabe || is16(fpsm) || exactMode == 1));
        }
        batchExact = exact;
        batchExactRect = Rect{};
        if (exact)
        {
            base.blend = false;
            base.readTex = frame->tex;
            ctl |= 1u << 26u;
            if (dither)
                ctl |= 1u << 27u;
            if (wrap)
                ctl |= 1u << 28u;
            if (date)
                ctl |= (1u << 29u) | (static_cast<uint32_t>((test >> 15) & 1u) << 30u);
            if (s.pabe)
                ctl |= 1u << 31u;
            p.p[12] = static_cast<uint32_t>(s.dimx);
            p.p[13] = static_cast<uint32_t>(s.dimx >> 32);
            p.p[14] = (fpsm == GS_PSM_CT24 || fpsm == GS_PSM_Z24) ? (m | 0xFF000000u) : m;
            p.p[15] = static_cast<uint32_t>(c.alpha & 0xFFu);
            if (approx)
                statBlend.fetch_sub(1, std::memory_order_relaxed);
        }
        p.p[11] = ctl;
        batchParams = static_cast<uint32_t>(params.size());
        params.push_back(p);
        batchZScale = (c.zbuf.psm == GS_PSM_Z32) ? 1.0 / 4294967296.0 : (is16(c.zbuf.psm) ? 1.0 / 65536.0 : 1.0 / 16777216.0);
        batchZMax = (c.zbuf.psm == GS_PSM_Z32) ? 4294967295.0 : (is16(c.zbuf.psm) ? 65535.0 : 16777215.0);

        // Alpha test failures with AFAIL != KEEP still write some of the pixel: a second pass with the test inverted.
        const bool ate = (test & 1u) != 0u;
        const uint32_t atst = static_cast<uint32_t>((test >> 1) & 7u);
        const uint32_t afail = static_cast<uint32_t>((test >> 12) & 3u);
        const bool canFail = ate && atst != 1u;
        if (!canFail || atst != 0u)
            batchStates[batchStateCount++] = base;
        if (canFail && afail != 0u)
        {
            GlState inv = base;
            inv.pass = 1u;
            if (afail == 1u)
                inv.depthWrite = false;
            else if (afail == 2u)
                inv.cr = inv.cg = inv.cb = inv.ca = false;
            else
            {
                inv.depthWrite = false;
                if (fpsm == GS_PSM_CT32)
                    inv.ca = false;
            }
            if (inv.cr || inv.cg || inv.cb || inv.ca || inv.depthWrite)
                batchStates[batchStateCount++] = inv;
        }
        if (batchStateCount == 0)
            return;
        batchFrame = frame;
        batchDepth = depth;
        batchSkip = false;
        batchOpCount = 0;
    }

    void pushVertex(float x, float y, double z, uint32_t rgba, float s, float t, float q, uint32_t fog)
    {
        GpuVertex v;
        v.x = x;
        v.y = y;
        v.depth = static_cast<float>(std::min(z, batchZMax) * batchZScale);
        v.rgba = rgba;
        v.s = s;
        v.t = t;
        v.q = q;
        v.misc = (fog & 0xFFu) | (batchParams << 8u);
        verts.push_back(v);
    }

    static uint32_t rgbaOf(const GSVertex &v)
    {
        return static_cast<uint32_t>(v.r) | (static_cast<uint32_t>(v.g) << 8u) | (static_cast<uint32_t>(v.b) << 16u) |
               (static_cast<uint32_t>(v.a) << 24u);
    }

    void submit(const GSPrimitiveBatch &batch)
    {
        if (!vram || batch.vertexCount == 0u)
            return;
        statPrims.fetch_add(1, std::memory_order_relaxed);
        const GSDrawState &s = batch.state;
        const PrimClass prim = primClass(s.prim.type);
        const BatchKey key = makeKey(s, prim, clutSlot);
        if (!batchValid || std::memcmp(&key, &batchKey, sizeof(key)) != 0)
            setupBatch(s, prim, key);
        if (batchSkip)
            return;
        if (batchFeedback && batchFrame && batchOpCount != 0 && !feedbackReadsOnlyClean(s, prim, batch))
        {
            statFeedbackFlush.fetch_add(1, std::memory_order_relaxed);
            // The texture is the frame being drawn: each primitive samples what the previous ones wrote.
            // Only the targets the texture overlaps need their writes in VRAM before the next primitive samples it;
            // a write-back of the other target changes nothing this draw can see (each pass costs a compute
            // dispatch plus a full barrier). PS2X_GS_GPU_FEEDBACK_MIN=0 writes back both, as before.
            static const bool s_min = []() { const char *e = std::getenv("PS2X_GS_GPU_FEEDBACK_MIN"); return !(e && e[0] == '0'); }();
            if (!s_min || batchFeedbackFrame)
                recordFlush(batchFrame);
            if (batchDepth && (!s_min || batchFeedbackDepth))
                recordFlush(batchDepth);
            batchValid = true;
            batchOpCount = 0;
        }
        if (verts.size() > (4u << 20))
        {
            kick();
            setupBatch(s, prim, key);
            if (batchSkip)
                return;
        }

        const uint32_t first = static_cast<uint32_t>(verts.size());
        const GSContext &c = s.context;
        const float ofx = static_cast<float>(c.xyoffset.ofx >> 4);
        const float ofy = static_cast<float>(c.xyoffset.ofy >> 4);
        const GSVertex *v = batch.vertices.data();
        switch (prim)
        {
        case PrimClass::Triangle:
        {
            if (batch.vertexCount < 3u)
                return;
            for (int i = 0; i < 3; ++i)
            {
                const GSVertex &src = v[i];
                const uint32_t rgba = s.prim.iip ? rgbaOf(src) : rgbaOf(v[2]);
                if (s.prim.fst)
                    pushVertex(src.x - ofx, src.y - ofy, src.z, rgba, static_cast<float>(src.u), static_cast<float>(src.v), src.q, src.fog); // q: LOD only
                else
                    pushVertex(src.x - ofx, src.y - ofy, src.z, rgba, src.s, src.t, src.q, src.fog);
            }
            break;
        }
        case PrimClass::Sprite:
        {
            if (batch.vertexCount < 2u)
                return;
            const int iofx = c.xyoffset.ofx >> 4, iofy = c.xyoffset.ofy >> 4;
            int x0 = static_cast<int>(v[0].x) - iofx, y0 = static_cast<int>(v[0].y) - iofy;
            int x1 = static_cast<int>(v[1].x) - iofx, y1 = static_cast<int>(v[1].y) - iofy;
            if (x0 > x1)
                std::swap(x0, x1);
            if (y0 > y1)
                std::swap(y0, y1);
            x1 = x0 + std::max(1, x1 - x0);
            y1 = y0 + std::max(1, y1 - y0);
            float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
            if (s.prim.tme)
            {
                if (s.prim.fst)
                {
                    u0 = static_cast<float>(v[0].u >> 4);
                    v0 = static_cast<float>(v[0].v >> 4);
                    u1 = static_cast<float>(v[1].u >> 4);
                    v1 = static_cast<float>(v[1].v >> 4);
                }
                else
                {
                    const float q0 = fabsQ(v[0].q), q1 = fabsQ(v[1].q);
                    u0 = (v[0].s / q0) * static_cast<float>(s.textureWidth);
                    v0 = (v[0].t / q0) * static_cast<float>(s.textureHeight);
                    u1 = (v[1].s / q1) * static_cast<float>(s.textureWidth);
                    v1 = (v[1].t / q1) * static_cast<float>(s.textureHeight);
                }
            }
            const uint32_t rgba = rgbaOf(v[1]);
            const double z = v[1].z;
            const uint32_t fog = v[1].fog;
            const float spriteQ = v[1].q; // LOD only (the sprite modes read texel coordinates, not Q)
            const float fx0 = float(x0), fx1 = float(x1), fy0 = float(y0), fy1 = float(y1);
            pushVertex(fx0, fy0, z, rgba, u0, v0, spriteQ, fog);
            pushVertex(fx1, fy0, z, rgba, u1, v0, spriteQ, fog);
            pushVertex(fx0, fy1, z, rgba, u0, v1, spriteQ, fog);
            pushVertex(fx1, fy0, z, rgba, u1, v0, spriteQ, fog);
            pushVertex(fx1, fy1, z, rgba, u1, v1, spriteQ, fog);
            pushVertex(fx0, fy1, z, rgba, u0, v1, spriteQ, fog);
            break;
        }
        case PrimClass::Line:
        {
            if (batch.vertexCount < 2u)
                return;
            for (int i = 0; i < 2; ++i)
            {
                const GSVertex &src = v[i];
                const uint32_t rgba = s.prim.iip ? rgbaOf(src) : rgbaOf(v[1]);
                const float px = float(static_cast<int>(src.x) - (c.xyoffset.ofx >> 4)) + 0.5f;
                const float py = float(static_cast<int>(src.y) - (c.xyoffset.ofy >> 4)) + 0.5f;
                if (s.prim.fst)
                    pushVertex(px, py, src.z, rgba, static_cast<float>(src.u), static_cast<float>(src.v), src.q, src.fog); // q: LOD only
                else
                    pushVertex(px, py, src.z, rgba, src.s, src.t, src.q, src.fog);
            }
            break;
        }
        case PrimClass::Point:
        {
            const GSVertex &src = v[0];
            const float px = float(static_cast<int>(src.x) - (c.xyoffset.ofx >> 4)) + 0.5f;
            const float py = float(static_cast<int>(src.y) - (c.xyoffset.ofy >> 4)) + 0.5f;
            if (s.prim.fst)
                pushVertex(px, py, src.z, rgbaOf(src), static_cast<float>(src.u), static_cast<float>(src.v), 1.0f, src.fog);
            else
                pushVertex(px, py, src.z, rgbaOf(src), src.s, src.t, src.q, src.fog);
            break;
        }
        }
        (void)ofx;
        (void)ofy;
        const uint32_t count = static_cast<uint32_t>(verts.size()) - first;
        if (count == 0u)
            return;

        // Pixels the primitive may touch: its bounds within the scissor.
        Rect box;
        {
            float minX = verts[first].x, maxX = minX, minY = verts[first].y, maxY = minY;
            for (uint32_t i = first + 1u; i < first + count; ++i)
            {
                minX = std::min(minX, verts[i].x);
                maxX = std::max(maxX, verts[i].x);
                minY = std::min(minY, verts[i].y);
                maxY = std::max(maxY, verts[i].y);
            }
            const GlState &g = batchStates[0];
            box.x0 = std::max(static_cast<int>(std::floor(minX)) - 1, g.sx);
            box.y0 = std::max(static_cast<int>(std::floor(minY)) - 1, g.sy);
            box.x1 = std::min(static_cast<int>(std::ceil(maxX)) + 1, g.sx + g.sw - 1);
            box.y1 = std::min(static_cast<int>(std::ceil(maxY)) + 1, g.sy + g.sh - 1);
        }
        if (box.empty())
        {
            verts.resize(first);
            return;
        }
        bool barrier = false;
        if (batchExact)
        {
            // A pixel read back through the texture barrier must not have been written since it: a primitive overlapping
            // those drawn since the last barrier starts a new draw behind a new barrier.
            if (batchExactRect.empty() || batchExactRect.intersects(box))
            {
                barrier = true;
                batchOpCount = 0;
                batchExactRect = box;
            }
            else
                batchExactRect.unite(box);
        }

        if (batchOpCount != 0 && batchOpFirst + batchOpCount == ops.size())
        {
            for (uint32_t i = 0; i < batchOpCount; ++i)
                ops[batchOpFirst + i].count += count;
        }
        else
        {
            batchOpFirst = ops.size();
            batchOpCount = batchStateCount;
            for (uint32_t i = 0; i < batchStateCount; ++i)
            {
                Op op;
                op.kind = Op::Kind::Draw;
                op.gl = batchStates[i];
                op.first = first;
                op.count = count;
                op.barrier = barrier && i == 0u;
                ops.push_back(std::move(op));
            }
        }
        if (batchFrame && (batchStates[0].cr || batchStates[0].cg || batchStates[0].cb || batchStates[0].ca ||
                           (batchStateCount > 1 && (batchStates[1].cr || batchStates[1].cg || batchStates[1].cb || batchStates[1].ca))))
        {
            batchFrame->dirty = true;
            batchFrame->dirtyRect.unite(box);
        }
        if (batchDepth && (batchStates[0].depthWrite || (batchStateCount > 1 && batchStates[1].depthWrite)))
        {
            batchDepth->dirty = true;
            batchDepth->dirtyRect.unite(box);
        }
    }

    // ---------------------------------------------------------------- CLUT
    void loadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
    {
        if (!vram || !isPaletted(tex0.psm))
            return;
        switch (tex0.cld)
        {
        case 1u: break;
        case 2u: clutCbp[0] = tex0.cbp; break;
        case 3u: clutCbp[1] = tex0.cbp; break;
        case 4u:
            if (clutCbp[0] == tex0.cbp)
                return;
            clutCbp[0] = tex0.cbp;
            break;
        case 5u:
            if (clutCbp[1] == tex0.cbp)
                return;
            clutCbp[1] = tex0.cbp;
            break;
        default:
            return;
        }
        const bool sixteen = tex0.cpsm == GS_PSM_CT16 || tex0.cpsm == GS_PSM_CT16S;
        const bool thirtyTwo = tex0.cpsm == GS_PSM_CT32 || tex0.cpsm == GS_PSM_CT24;
        if (!sixteen && !thirtyTwo)
            return;
        PageSet src;
        if (tex0.csm == 0u)
            addRectPages(src, tex0.cpsm, tex0.cbp, 1u, 0u, 0u, 15u, 15u);
        else
            addRectPages(src, tex0.cpsm, tex0.cbp, std::max<uint32_t>(texclut.cbw, 1u), texclut.cou * 16u, texclut.cov,
                         texclut.cou * 16u + 255u, texclut.cov);
        for (auto &rt : rts)
            if (rt->dirty && (rt->pages & src).any())
                recordFlush(rt.get());
        uploadCpuDirty();
        if (clutSlotsThisKick + 2u >= kClutSlots)
            kick();
        const uint32_t prev = clutSlot;
        clutSlot = (clutSlot + 1u) % kClutSlots;
        ++clutSlotsThisKick;
        Op op;
        op.kind = Op::Kind::ClutLoad;
        op.args[0] = clutSlot;
        op.args[1] = prev;
        op.args[2] = tex0.cbp;
        op.args[3] = tex0.cpsm;
        op.args[4] = tex0.csm;
        op.args[5] = tex0.csa;
        op.args[6] = tex0.psm;
        op.args[7] = (texclut.cbw & 0xFFu) | ((texclut.cou & 0xFFu) << 8u) | (static_cast<uint32_t>(texclut.cov) << 16u);
        ops.push_back(std::move(op));
        statClut.fetch_add(1, std::memory_order_relaxed);
    }

    // ---------------------------------------------------------------- transfers
    void beginTransfer(const GSTransferCommand &command)
    {
        if (!cpu || !vram)
            return;
        const GSBitBltBuf &b = command.bitbltbuf;
        const GSTrxPos &pos = command.trxpos;
        const uint32_t w = std::max<uint32_t>(command.trxreg.rrw, 1u), h = std::max<uint32_t>(command.trxreg.rrh, 1u);
        PageSet dst, srcPages;
        transferPages.reset();
        switch (command.direction)
        {
        case 0u:
            addRectPages(dst, b.dpsm, b.dbp, b.dbw, pos.dsax, pos.dsay, pos.dsax + w - 1u, pos.dsay + h - 1u);
            prepareCpuWrite(dst);
            cpu->BeginTransfer(command);
            transferPages = dst;
            cpuDirty |= dst;
            break;
        case 1u:
            addRectPages(srcPages, b.spsm, b.sbp, b.sbw, pos.ssax, pos.ssay, pos.ssax + w - 1u, pos.ssay + h - 1u);
            syncToCpu(srcPages);
            cpu->BeginTransfer(command);
            break;
        case 2u:
            addRectPages(srcPages, b.spsm, b.sbp, b.sbw, pos.ssax, pos.ssay, pos.ssax + w - 1u, pos.ssay + h - 1u);
            addRectPages(dst, b.dpsm, b.dbp, b.dbw, pos.dsax, pos.dsay, pos.dsax + w - 1u, pos.dsay + h - 1u);
            syncToCpu(srcPages);
            prepareCpuWrite(dst);
            cpu->BeginTransfer(command);
            cpuDirty |= dst;
            break;
        default:
            cpu->BeginTransfer(command);
            break;
        }
    }

    // ---------------------------------------------------------------- presentation
    void syncColorTargets()
    {
        PageSet pages = gpuDirty;
        for (auto &rt : rts)
            if (!rt->depth)
                pages |= rt->pages;
        syncToCpu(pages);
    }

    void capture(const GSPresentationRequest &display)
    {
        if (!vram)
            return;
        syncColorTargets();
        std::lock_guard<std::mutex> lock(captureMutex);
        capturedVram.assign(vram, vram + vramSize);
        capturedDisplay = display;
        hasCapture = true;
    }

    // ---------------------------------------------------------------- execution of recorded work
    void applyState(const GlState &s)
    {
        if (!stateKnown || cur.fbo != s.fbo)
        {
            p_glBindFramebuffer(kGL_FRAMEBUFFER, s.fbo);
            cur.fbo = s.fbo;
        }
        if (!stateKnown || cur.width != s.width)
        {
            glViewport(0, 0, static_cast<GLsizei>(s.width), static_cast<GLsizei>(kRtHeight));
            p_glUniform2f(uDrawScale, 2.0f / static_cast<float>(s.width), 2.0f / static_cast<float>(kRtHeight));
            cur.width = s.width;
        }
        if (!stateKnown || cur.sx != s.sx || cur.sy != s.sy || cur.sw != s.sw || cur.sh != s.sh)
        {
            glScissor(s.sx, s.sy, s.sw, s.sh);
            cur.sx = s.sx;
            cur.sy = s.sy;
            cur.sw = s.sw;
            cur.sh = s.sh;
        }
        if (!stateKnown || cur.blend != s.blend)
        {
            if (s.blend)
                glEnable(GL_BLEND);
            else
                glDisable(GL_BLEND);
            cur.blend = s.blend;
        }
        if (s.blend && (!stateKnown || cur.eq != s.eq || cur.src != s.src || cur.dst != s.dst))
        {
            p_glBlendEquationSeparate(s.eq, kGL_FUNC_ADD);
            p_glBlendFuncSeparate(s.src, s.dst, GL_ONE, GL_ZERO);
            cur.eq = s.eq;
            cur.src = s.src;
            cur.dst = s.dst;
        }
        if (!stateKnown || cur.depthTest != s.depthTest)
        {
            if (s.depthTest)
                glEnable(GL_DEPTH_TEST);
            else
                glDisable(GL_DEPTH_TEST);
            cur.depthTest = s.depthTest;
        }
        if (!stateKnown || cur.depthFunc != s.depthFunc)
        {
            glDepthFunc(s.depthFunc);
            cur.depthFunc = s.depthFunc;
        }
        if (!stateKnown || cur.depthWrite != s.depthWrite)
        {
            glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
            cur.depthWrite = s.depthWrite;
        }
        if (!stateKnown || cur.cr != s.cr || cur.cg != s.cg || cur.cb != s.cb || cur.ca != s.ca)
        {
            glColorMask(s.cr, s.cg, s.cb, s.ca);
            cur.cr = s.cr;
            cur.cg = s.cg;
            cur.cb = s.cb;
            cur.ca = s.ca;
        }
        if (!stateKnown || cur.readTex != s.readTex)
        {
            p_glBindTextureUnit(1, s.readTex);
            cur.readTex = s.readTex;
        }
        if (!stateKnown || cur.pass != s.pass)
        {
            p_glUniform1ui(uDrawPass, s.pass);
            cur.pass = s.pass;
        }
        stateKnown = true;
    }

    void useProgram(GLuint program)
    {
        if (curProgram != program)
        {
            p_glUseProgram(program);
            curProgram = program;
            if (program == progDraw)
                stateKnown = false;
        }
    }

    void kick()
    {
        if (ops.empty())
        {
            verts.clear();
            params.clear();
            freeGraveyard();
            return;
        }
        statKicks.fetch_add(1, std::memory_order_relaxed);
        if (!verts.empty())
        {
            const size_t bytes = verts.size() * sizeof(GpuVertex);
            p_glNamedBufferData(bufVerts, static_cast<GLsizeiptr>(std::max(bytes, vertsCapacity)), nullptr, kGL_STREAM_DRAW);
            vertsCapacity = std::max(bytes, vertsCapacity);
            p_glNamedBufferSubData(bufVerts, 0, static_cast<GLsizeiptr>(bytes), verts.data());
            p_glVertexArrayVertexBuffer(vao, 0, bufVerts, 0, sizeof(GpuVertex));
        }
        if (!params.empty())
        {
            const size_t bytes = params.size() * sizeof(DrawParams);
            p_glNamedBufferData(bufParams, static_cast<GLsizeiptr>(std::max(bytes, paramsCapacity)), nullptr, kGL_STREAM_DRAW);
            paramsCapacity = std::max(bytes, paramsCapacity);
            p_glNamedBufferSubData(bufParams, 0, static_cast<GLsizeiptr>(bytes), params.data());
            p_glBindBufferBase(kGL_SHADER_STORAGE_BUFFER, 3, bufParams);
        }
        curProgram = 0;
        stateKnown = false;
        for (Op &op : ops)
        {
            switch (op.kind)
            {
            case Op::Kind::Draw:
                if (op.count == 0)
                    break;
                useProgram(progDraw);
                applyState(op.gl);
                if (op.barrier)
                    p_glTextureBarrier();
                glDrawArrays(op.gl.mode, static_cast<GLint>(op.first), static_cast<GLsizei>(op.count));
                statDraws.fetch_add(1, std::memory_order_relaxed);
                break;
            case Op::Kind::Upload:
            {
                size_t at = 0;
                for (const auto &[page, count] : op.runs)
                {
                    p_glNamedBufferSubData(bufVram, GLintptr(page) * kPageBytes, GLsizeiptr(count) * kPageBytes, op.data.data() + at);
                    at += size_t(count) * kPageBytes;
                }
                break;
            }
            case Op::Kind::RtFlush:
            {
                RenderTarget *rt = op.rt;
                useProgram(progFlush);
                p_glBindTextureUnit(0, rt->tex);
                p_glUniform4ui(uFlushRt, rt->psm, rt->fbp * 32u, rt->fbw, rt->kind());
                p_glUniform2ui(uFlushOrigin, op.args[0], op.args[1]);
                p_glUniform2ui(uFlushSize, op.args[2], op.args[3]);
                p_glDispatchCompute((op.args[2] - op.args[0] + 7u) / 8u, (op.args[3] - op.args[1] + 7u) / 8u, 1u);
                p_glMemoryBarrier(kGL_ALL_BARRIER_BITS);
                break;
            }
            case Op::Kind::RtLoad:
            {
                RenderTarget *rt = op.rt;
                if (op.y1 <= op.y0)
                    break;
                useProgram(progLoad);
                const GLuint fbo = rt->depth ? framebuffer(0u, rt->tex) : framebuffer(rt->tex, 0u);
                p_glBindFramebuffer(kGL_FRAMEBUFFER, fbo);
                glViewport(0, 0, static_cast<GLsizei>(rt->width), static_cast<GLsizei>(kRtHeight));
                glEnable(GL_SCISSOR_TEST);
                glScissor(0, static_cast<GLint>(op.y0), static_cast<GLsizei>(rt->width), static_cast<GLsizei>(op.y1 - op.y0));
                glDisable(GL_BLEND);
                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                if (rt->depth)
                {
                    glEnable(GL_DEPTH_TEST);
                    glDepthFunc(GL_ALWAYS);
                    glDepthMask(GL_TRUE);
                }
                else
                    glDisable(GL_DEPTH_TEST);
                p_glUniform4ui(uLoadRt, rt->psm, rt->fbp * 32u, rt->fbw, rt->kind());
                glDrawArrays(GL_TRIANGLES, 0, 3);
                p_glMemoryBarrier(kGL_ALL_BARRIER_BITS);
                stateKnown = false;
                break;
            }
            case Op::Kind::ClutLoad:
                useProgram(progClut);
                p_glUniform4ui(uClutA, op.args[0], op.args[1], op.args[2], op.args[3]);
                p_glUniform4ui(uClutB, op.args[4], op.args[5], op.args[6], op.args[7]);
                p_glDispatchCompute(1u, 1u, 1u);
                {
                    // The CLUT buffer is only ever read by shaders through storage-buffer access (draws, later CLUT
                    // loads), never by the CPU, so the storage barrier is the one the spec requires. The full barrier
                    // also flushed every other cache ~20k times a second. PS2X_GS_GPU_CLUT_FULL_BARRIER=1: old one.
                    static const bool s_full = []() { const char *e = std::getenv("PS2X_GS_GPU_CLUT_FULL_BARRIER"); return e && e[0] == '1'; }();
                    p_glMemoryBarrier(s_full ? kGL_ALL_BARRIER_BITS : kGL_SHADER_STORAGE_BARRIER_BIT);
                }
                break;
            }
        }
        glEnable(GL_SCISSOR_TEST);
        ops.clear();
        verts.clear();
        params.clear();
        clutSlotsThisKick = 0;
        batchValid = false;
        freeGraveyard();
        glFlush();
    }
};

GSGpuBackend::GSGpuBackend() : m_impl(std::make_unique<Impl>()) {}

std::unique_ptr<GSGpuBackend> GSGpuBackend::Create()
{
    std::unique_ptr<GSGpuBackend> backend(new GSGpuBackend());
    Impl *impl = backend->m_impl.get();
    auto ready = std::make_shared<std::promise<bool>>();
    std::future<bool> result = ready->get_future();
    impl->thread = std::thread([impl, ready]() { impl->threadMain(ready); });
    if (!result.get())
    {
        impl->thread.join();
        std::cerr << "[gs-gpu] OpenGL 4.5 backend unavailable" << std::endl;
        return nullptr;
    }
    return backend;
}

GSGpuBackend::~GSGpuBackend()
{
    if (m_impl && m_impl->thread.joinable())
    {
        {
            std::lock_guard<std::mutex> lock(m_impl->queueMutex);
            m_impl->stop = true;
        }
        m_impl->queueReady.notify_all();
        m_impl->thread.join();
    }
}

void GSGpuBackend::SetDisplayRegisters(const GSRegisters *regs)
{
    std::lock_guard<std::mutex> lock(m_impl->queueMutex);
    m_impl->displayRegs = regs;
}

void GSGpuBackend::WaitIdle()
{
    m_impl->runSync([impl = m_impl.get()]() {
        impl->kick();
        glFinish();
    });
}

void GSGpuBackend::Initialize(uint8_t *vram, uint32_t vramSize)
{
    m_impl->runSync([impl = m_impl.get(), vram, vramSize]() { impl->initialize(vram, vramSize); });
}

void GSGpuBackend::Reset()
{
    m_impl->runSync([impl = m_impl.get()]() {
        impl->syncAllToCpu();
        impl->kick();
        impl->dropAllTargets();
        impl->clutCbp[0] = impl->clutCbp[1] = 0u;
        if (impl->cpu)
            impl->cpu->Reset();
    });
}

void GSGpuBackend::Submit(const GSPrimitiveBatch &batch)
{
    Impl::Command command;
    command.kind = Impl::Command::Kind::Submit;
    command.batch = batch;
    m_impl->enqueue(std::move(command));
}

void GSGpuBackend::LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut)
{
    Impl::Command command;
    command.kind = Impl::Command::Kind::LoadClut;
    command.tex0 = tex0;
    command.texclut = texclut;
    m_impl->enqueue(std::move(command));
}

void GSGpuBackend::BeginTransfer(const GSTransferCommand &transfer)
{
    Impl::Command command;
    command.kind = Impl::Command::Kind::BeginTransfer;
    command.transfer = transfer;
    m_impl->enqueue(std::move(command));
    // Local -> host data is read by the guest right after; the frontend syncs before consuming it.
}

void GSGpuBackend::UploadImage(const uint8_t *data, uint32_t sizeBytes)
{
    if (!data || sizeBytes == 0u)
        return;
    Impl::Command command;
    command.kind = Impl::Command::Kind::UploadImage;
    command.data.assign(data, data + sizeBytes);
    m_impl->enqueue(std::move(command));
}

void GSGpuBackend::Flush()
{
}

void GSGpuBackend::TextureFlush()
{
    // Textures are always sampled from current local memory; nothing is cached across TEXFLUSH.
}

void GSGpuBackend::Sync(GSSyncReason reason)
{
    if (reason == GSSyncReason::Presentation && m_impl->displayRegs)
        return;
    if (reason == GSSyncReason::DebugReadback || reason == GSSyncReason::Reset)
    {
        m_impl->runSync([impl = m_impl.get()]() { impl->syncAllToCpu(); });
        return;
    }
    if (reason == GSSyncReason::Finish)
    {
        m_impl->runSync([impl = m_impl.get()]() { impl->kick(); });
        return;
    }
    m_impl->waitQueue();
}

PresentationFrame GSGpuBackend::Present(const GSPresentationRequest &request)
{
    // PS2X_GS_GPU_STATS=1: every 5 s, per-second rates of the backend's work (what saturates the GS stage in a scene).
    static const bool s_stats = std::getenv("PS2X_GS_GPU_STATS") != nullptr;
    if (s_stats)
    {
        static Stats s_last{};
        static uint64_t s_lastFbFlush = 0, s_lastFbSkip = 0;
        static auto s_lastTime = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        const double secs = std::chrono::duration<double>(now - s_lastTime).count();
        if (secs >= 5.0)
        {
            const Stats cur = GetStats();
            auto rate = [secs](uint64_t a, uint64_t b) { return static_cast<double>(a - b) / secs; };
            std::fprintf(stderr,
                         "[gs-gpu] per s: prims=%.0f draws=%.0f kicks=%.0f rt_flush=%.0f rt_load=%.0f clut=%.0f pages_up=%.0f "
                         "pages_down=%.0f unsupported_blend=%.0f feedback_flush=%.0f feedback_skip=%.0f\n",
                         rate(cur.primitives, s_last.primitives), rate(cur.drawCalls, s_last.drawCalls), rate(cur.kicks, s_last.kicks),
                         rate(cur.rtFlushes, s_last.rtFlushes), rate(cur.rtLoads, s_last.rtLoads), rate(cur.clutLoads, s_last.clutLoads),
                         rate(cur.pagesUploaded, s_last.pagesUploaded), rate(cur.pagesDownloaded, s_last.pagesDownloaded),
                         rate(cur.unsupportedBlends, s_last.unsupportedBlends),
                         rate(m_impl->statFeedbackFlush.load(), s_lastFbFlush), rate(m_impl->statFeedbackSkip.load(), s_lastFbSkip));
            s_lastFbFlush = m_impl->statFeedbackFlush.load();
            s_lastFbSkip = m_impl->statFeedbackSkip.load();
            s_last = cur;
            s_lastTime = now;
        }
    }
    thread_local std::vector<uint8_t> snapshot;
    GSPresentationRequest shown = request;
    bool captured = false;
    {
        std::lock_guard<std::mutex> lock(m_impl->captureMutex);
        if (m_impl->displayRegs && m_impl->hasCapture)
        {
            snapshot = m_impl->capturedVram;
            shown.pmode = m_impl->capturedDisplay.pmode;
            shown.smode2 = m_impl->capturedDisplay.smode2;
            shown.dispfb1 = m_impl->capturedDisplay.dispfb1;
            shown.display1 = m_impl->capturedDisplay.display1;
            shown.dispfb2 = m_impl->capturedDisplay.dispfb2;
            shown.display2 = m_impl->capturedDisplay.display2;
            shown.bgcolor = m_impl->capturedDisplay.bgcolor;
            shown.vsyncTick = m_impl->capturedDisplay.vsyncTick;
            captured = true;
        }
    }
    if (!captured)
    {
        std::vector<uint8_t> &out = snapshot; // the caller's thread_local, not the GL thread's
        m_impl->runSync([impl = m_impl.get(), &out]() {
            impl->syncColorTargets();
            if (impl->vram)
                out.assign(impl->vram, impl->vram + impl->vramSize);
            else
                out.clear();
        });
    }
    if (snapshot.empty())
        return {};
    thread_local GSCpuBackend presenter;
    presenter.Initialize(snapshot.data(), static_cast<uint32_t>(snapshot.size()));
    return presenter.Present(shown);
}

bool GSGpuBackend::ClearFramebuffer(const GSContext &context, uint32_t rgba)
{
    bool result = false;
    m_impl->runSync([impl = m_impl.get(), &context, rgba, &result]() {
        if (!impl->cpu || !impl->vram || context.frame.fbw == 0u)
            return;
        PageSet pages;
        addRectPages(pages, context.frame.psm, context.frame.fbp * 32u, context.frame.fbw, context.scissor.x0, context.scissor.y0,
                     std::max(context.scissor.x0, context.scissor.x1), std::max(context.scissor.y0, context.scissor.y1));
        impl->prepareCpuWrite(pages);
        result = impl->cpu->ClearFramebuffer(context, rgba);
        impl->cpuDirty |= pages;
    });
    return result;
}

uint32_t GSGpuBackend::ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes)
{
    uint32_t n = 0;
    m_impl->runSync([impl = m_impl.get(), dst, maxBytes, &n]() {
        if (impl->cpu)
            n = impl->cpu->ConsumeLocalToHostBytes(dst, maxBytes);
    });
    return n;
}

uint32_t GSGpuBackend::ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const
{
    uint32_t value = 0;
    m_impl->runSync([impl = m_impl.get(), psm, base, bw, x, y, &value]() {
        impl->syncAllToCpu();
        if (impl->cpu)
            value = impl->cpu->ReadVram(psm, base, bw, x, y);
    });
    return value;
}

void GSGpuBackend::WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value)
{
    m_impl->runSync([impl = m_impl.get(), psm, base, bw, x, y, value]() {
        if (!impl->cpu)
            return;
        PageSet pages;
        addRectPages(pages, psm, base, bw, x, y, x, y);
        impl->prepareCpuWrite(pages);
        impl->cpu->WriteVram(psm, base, bw, x, y, value);
        impl->cpuDirty |= pages;
    });
}

void GSGpuBackend::SnapshotVram(std::vector<uint8_t> &out) const
{
    m_impl->runSync([impl = m_impl.get(), &out]() {
        impl->syncAllToCpu();
        if (impl->vram)
            out.assign(impl->vram, impl->vram + impl->vramSize);
        else
            out.clear();
    });
}

GSTransferSnapshot GSGpuBackend::GetTransferSnapshot() const
{
    GSTransferSnapshot snap{};
    m_impl->runSync([impl = m_impl.get(), &snap]() {
        if (impl->cpu)
            snap = impl->cpu->GetTransferSnapshot();
    });
    return snap;
}

GSGpuBackend::Stats GSGpuBackend::GetStats() const
{
    Stats s;
    s.primitives = m_impl->statPrims.load();
    s.drawCalls = m_impl->statDraws.load();
    s.kicks = m_impl->statKicks.load();
    s.rtFlushes = m_impl->statRtFlush.load();
    s.rtLoads = m_impl->statRtLoad.load();
    s.clutLoads = m_impl->statClut.load();
    s.pagesUploaded = m_impl->statUp.load();
    s.pagesDownloaded = m_impl->statDown.load();
    s.unsupportedBlends = m_impl->statBlend.load();
    return s;
}

#else // !PS2X_GS_GPU_AVAILABLE

struct GSGpuBackend::Impl
{
};

GSGpuBackend::GSGpuBackend() : m_impl(std::make_unique<Impl>()) {}
GSGpuBackend::~GSGpuBackend() = default;
std::unique_ptr<GSGpuBackend> GSGpuBackend::Create()
{
    std::fprintf(stderr, "[gs-gpu] the GPU GS backend is only built for Windows (WGL) so far\n");
    return nullptr;
}
void GSGpuBackend::SetDisplayRegisters(const GSRegisters *) {}
void GSGpuBackend::WaitIdle() {}
void GSGpuBackend::Initialize(uint8_t *, uint32_t) {}
void GSGpuBackend::Reset() {}
void GSGpuBackend::Submit(const GSPrimitiveBatch &) {}
void GSGpuBackend::LoadClut(const GSTex0Reg &, const GSTexClutReg &) {}
void GSGpuBackend::BeginTransfer(const GSTransferCommand &) {}
void GSGpuBackend::UploadImage(const uint8_t *, uint32_t) {}
void GSGpuBackend::Flush() {}
void GSGpuBackend::TextureFlush() {}
void GSGpuBackend::Sync(GSSyncReason) {}
PresentationFrame GSGpuBackend::Present(const GSPresentationRequest &) { return {}; }
bool GSGpuBackend::ClearFramebuffer(const GSContext &, uint32_t) { return false; }
uint32_t GSGpuBackend::ConsumeLocalToHostBytes(uint8_t *, uint32_t) { return 0u; }
uint32_t GSGpuBackend::ReadVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) const { return 0u; }
void GSGpuBackend::WriteVram(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
void GSGpuBackend::SnapshotVram(std::vector<uint8_t> &out) const { out.clear(); }
GSTransferSnapshot GSGpuBackend::GetTransferSnapshot() const { return {}; }
GSGpuBackend::Stats GSGpuBackend::GetStats() const { return {}; }

#endif
