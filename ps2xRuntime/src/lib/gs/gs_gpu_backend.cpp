// GPU (OpenGL 4.5) GS raster backend. Design: docs/gs_gpu_design.md.
#include "runtime/gs/gs_gpu_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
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
    X(void, glTextureBarrier, (void))                                                                         \
    X(void, glCopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)) \
    X(void, glGetTextureSubImage, (GLuint, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, GLsizei, void *))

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
    void addRectPages(PageSet &set, uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, bool wrapSpill = true)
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
                if (spill && (wrapSpill || page + 1u < kPages))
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

    // PS2X_GS_SCALE=1..6: internal resolution of the render targets in multiples of the GS's (1 = native, the default).
    // Guest memory stays at 1x: write-back takes one sample per GS pixel, loads replicate each pixel.
    uint32_t gsScaleFromEnv()
    {
        const char *e = std::getenv("PS2X_GS_SCALE");
        const int v = e ? std::atoi(e) : 1;
        return static_cast<uint32_t>(std::min(6, std::max(1, v)));
    }

    // Display register decoding (same rules as the CPU presenter in gs_cpu_backend.cpp).
    constexpr uint32_t kHostFrameWidth = 640u;
    constexpr uint32_t kHostFrameHeight = 512u;
    void displaySize(uint64_t display64, uint32_t &w, uint32_t &h)
    {
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        w = (dw + 1u) / (magh + 1u);
        h = dh + 1u;
        if (w < 64u || h < 64u)
        {
            w = 640u;
            h = 448u;
        }
        w = std::min(w, kHostFrameWidth);
        h = std::min(h, kHostFrameHeight);
    }
    bool displaySetup(uint64_t display64, uint64_t dispfb64)
    {
        const uint32_t fbw = static_cast<uint32_t>((dispfb64 >> 9) & 0x3Fu);
        const uint32_t dw = static_cast<uint32_t>((display64 >> 32) & 0x0FFFu);
        const uint32_t dh = static_cast<uint32_t>((display64 >> 44) & 0x07FFu);
        const uint32_t magh = static_cast<uint32_t>((display64 >> 23) & 0x0Fu);
        return fbw != 0u || dw != 0u || dh != 0u || magh != 0u;
    }

    // Upscaled presentation: one circuit's displayed rectangle read from its render target at the internal resolution.
    struct HiCapture
    {
        bool valid = false;
        uint32_t w = 0, h = 0; // 1x display size
        uint32_t psm = 0;
        int why = 0; // 1x reason: 1 circuit off, 2 no render target, 3 outside it
        // The displayed buffer is not a render target (the game copied its frame there): rgba holds the newest drawn
        // target of that size instead, used only if its 1x pixels match the displayed ones (checked in Present).
        bool substitute = false;
        uint32_t dispFbp = 0, dispFbw = 0, srcFbp = 0, srcFbw = 0, srcPsm = 0, dbx = 0, dby = 0;
        std::vector<uint8_t> rgba; // (w * scale) x (h * scale), alpha as the GS stores it
    };

    // Upscaled presentation: the same composition as the CPU presenter (PresentFromLocalMemory) from the circuits'
    // render-target pixels at the internal resolution. The result is packed (row = width pixels); anything the
    // render targets do not cover (uploaded images, line-doubled fields, a substituted source) stays at 1x.
    int presentHi(PresentationFrame &frame, const GSPresentationRequest &shown, const HiCapture *hi, uint32_t s)
    {
        if (frame.usedPreferred || frame.sourceFbp != frame.displayFbp)
            return 1;
        const uint64_t pmode = shown.pmode;
        const bool valid1 = (pmode & 1u) != 0u && displaySetup(shown.display1, shown.dispfb1);
        const bool valid2 = (pmode & 2u) != 0u && displaySetup(shown.display2, shown.dispfb2);
        std::vector<uint8_t> out;
        uint32_t W = 0, H = 0;
        if (valid1 && valid2)
        {
            if (!hi[0].valid || !hi[1].valid || frame.width != std::max(hi[0].w, hi[1].w) || frame.height != std::max(hi[0].h, hi[1].h))
                return 2;
            const bool mmod = ((pmode >> 5) & 1u) != 0u, amod = ((pmode >> 6) & 1u) != 0u, slbg = ((pmode >> 7) & 1u) != 0u;
            const uint32_t alp = static_cast<uint32_t>((pmode >> 8) & 0xFFu);
            W = frame.width * s;
            H = frame.height * s;
            out.resize(size_t(W) * H * 4u);
            for (size_t i = 0; i < size_t(W) * H; ++i)
            {
                out[i * 4u] = static_cast<uint8_t>(shown.bgcolor);
                out[i * 4u + 1u] = static_cast<uint8_t>(shown.bgcolor >> 8u);
                out[i * 4u + 2u] = static_cast<uint8_t>(shown.bgcolor >> 16u);
                out[i * 4u + 3u] = static_cast<uint8_t>(alp);
            }
            const uint32_t w2 = hi[1].w * s, h2 = hi[1].h * s, w1 = hi[0].w * s, h1 = hi[0].h * s;
            if (!slbg)
                for (uint32_t y = 0; y < h2; ++y)
                    std::memcpy(out.data() + size_t(y) * W * 4u, hi[1].rgba.data() + size_t(y) * w2 * 4u, size_t(w2) * 4u);
            auto blend = [](uint8_t src, uint8_t dst, uint32_t factor) -> uint8_t
            {
                const int v = static_cast<int>(dst) + ((static_cast<int>(src) - static_cast<int>(dst)) * static_cast<int>(factor)) / 255;
                return static_cast<uint8_t>(std::min(255, std::max(0, v)));
            };
            for (uint32_t y = 0; y < h1; ++y)
                for (uint32_t x = 0; x < w1; ++x)
                {
                    const uint8_t *src = hi[0].rgba.data() + (size_t(y) * w1 + x) * 4u;
                    uint8_t *dst = out.data() + (size_t(y) * W + x) * 4u;
                    const uint32_t factor = mmod ? alp : std::min<uint32_t>(255u, static_cast<uint32_t>(src[3]) * 2u);
                    dst[0] = blend(src[0], dst[0], factor);
                    dst[1] = blend(src[1], dst[1], factor);
                    dst[2] = blend(src[2], dst[2], factor);
                    dst[3] = amod ? dst[3] : src[3];
                }
        }
        else
        {
            const HiCapture &c = valid1 ? hi[0] : hi[1];
            if (!c.valid || frame.width != c.w || frame.height != c.h)
                return c.valid ? 4 : 3;
            W = c.w * s;
            H = c.h * s;
            out = c.rgba;
        }
        for (size_t i = 3; i < out.size(); i += 4u)
            out[i] = 255u;
        frame.pixels.swap(out);
        frame.width = W;
        frame.height = H;
        return 0;
    }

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
        uint32_t p[16];
    };
    static_assert(sizeof(DrawParams) == 64, "params layout");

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
        GLuint srcTex = 0;  // upscaled: a render target sampled directly as the texture (unit 2)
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
        uint64_t drawSerial = 0; // last colour draw (upscaled presentation picks the newest frame)
        GLuint tex = 0;
        GLuint copyTex = 0; // upscaled feedback draws sample a copy (created on first use)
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
            RtCopy, // upscaled feedback: snapshot of rt (args = 1x rect) into the scratch texture the draw samples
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

    // Upscaled presentation: the displayed buffers' render-target pixels at the internal resolution, per circuit.
    HiCapture capturedHi[2];
    uint64_t drawCounter = 0;
    std::vector<uint16_t> hiScratch16;

    const uint32_t scale = gsScaleFromEnv();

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
    GLint uDrawRes = -1, uLoadRes = -1, uFlushRes = -1;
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
    RenderTarget *batchDirect = nullptr; // upscaled: the render target sampled directly as the texture
    uint32_t rowsHint = kRtHeight; // upscaled: rows the current primitive reaches (sizes new targets)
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
        uDrawRes = p_glGetUniformLocation(progDraw, "uRes");
        uLoadRes = p_glGetUniformLocation(progLoad, "uRes");
        uFlushRes = p_glGetUniformLocation(progFlush, "uRes");
        p_glUseProgram(progDraw);
        p_glUniform1ui(uDrawRes, scale);
        p_glUseProgram(progLoad);
        p_glUniform1ui(uLoadRes, scale);
        p_glUseProgram(progFlush);
        p_glUniform1ui(uFlushRes, scale);
        p_glUseProgram(0);
        if (scale > 1u)
        {
            // Points and lines cover one GS pixel: scale x scale render-target pixels.
            glPointSize(static_cast<GLfloat>(scale));
            glLineWidth(static_cast<GLfloat>(scale));
            std::fprintf(stderr, "[gs-gpu] internal resolution x%u (PS2X_GS_SCALE)\n", scale);
        }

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
            deleteTextures(*rt);
        rts.clear();
        for (auto &rt : graveyard)
            deleteTextures(*rt);
        graveyard.clear();
    }

    static void deleteTextures(RenderTarget &rt)
    {
        glDeleteTextures(1, &rt.tex);
        if (rt.copyTex)
            glDeleteTextures(1, &rt.copyTex);
        rt.tex = rt.copyTex = 0;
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
            deleteTextures(*rt);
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
        p_glTextureStorage2D(rt->tex, 1, depth ? kGL_DEPTH_COMPONENT32F : (is16(cls) ? kGL_RGB5_A1 : kGL_RGBA8), rt->width * scale,
                             kRtHeight * scale);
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
        batchDirect = nullptr;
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
        // Upscaled: targets only as tall as the primitives reach (a full-memory scissor would make the target overlap,
        // and evict, the one the game is about to copy from; each eviction loses the internal resolution).
        const uint32_t rows = scale > 1u ? std::min(sy1 + 1u, std::max(rowsHint, 1u)) : sy1 + 1u;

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
            for (auto &rt : rts)
            {
                if ((rt->pages & tp).none())
                    continue;
                if (rt.get() == frame || rt.get() == depth)
                    batchFeedback = true;
                recordFlush(rt.get());
            }
            uploadCpuDirty();
            // Upscaled: a texture that is exactly a colour render target (same base, width and layout) is sampled from
            // the target at the internal resolution, so post effects reading the frame keep its detail.
            if (scale > 1u && !isPaletted(t.psm))
            {
                for (auto &rt : rts)
                {
                    if (rt->depth || rt->fbp * 32u != t.tbp0 || rt->fbw != t.tbw)
                        continue;
                    const bool same = rt->psm == GS_PSM_CT32 ? (t.psm == GS_PSM_CT32 || t.psm == GS_PSM_CT24) : rt->psm == t.psm;
                    if (same)
                    {
                        batchDirect = rt.get();
                        break;
                    }
                }
            }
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
            if (batchDirect)
            {
                flags |= 1u << 12u;
                p.p[9] = (batchDirect->rows * scale) | (is16(batchDirect->psm) ? 0x80000000u : 0u);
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
        if (batchDirect)
        {
            if (batchDirect == frame)
            {
                // Feedback: each primitive samples a copy of the frame taken just before it (see submit).
                if (!frame->copyTex)
                {
                    p_glCreateTextures(GL_TEXTURE_2D, 1, &frame->copyTex);
                    p_glTextureStorage2D(frame->copyTex, 1, is16(frame->psm) ? kGL_RGB5_A1 : kGL_RGBA8, frame->width * scale,
                                         kRtHeight * scale);
                    p_glTextureParameteri(frame->copyTex, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                    p_glTextureParameteri(frame->copyTex, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                }
                base.srcTex = frame->copyTex;
            }
            else
                base.srcTex = batchDirect->tex;
        }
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

    // Upscaled feedback draw: copy the texels the primitive can sample from the frame into its copy texture.
    void recordFeedbackCopy(const GSDrawState &s, PrimClass prim, uint32_t first, uint32_t count)
    {
        RenderTarget *rt = batchDirect;
        const int W = static_cast<int>(std::min<uint32_t>(s.textureWidth, rt->width));
        const int H = static_cast<int>(std::min<uint32_t>(s.textureHeight, rt->rows));
        if (W <= 0 || H <= 0)
            return;
        float minU = 1e30f, maxU = -1e30f, minV = 1e30f, maxV = -1e30f;
        bool bounded = true;
        for (uint32_t i = first; i < first + count; ++i)
        {
            const GpuVertex &v = verts[i];
            float u, t;
            if (prim == PrimClass::Sprite)
            {
                u = v.s;
                t = v.t;
            }
            else if (s.prim.fst)
            {
                u = v.s / 16.0f;
                t = v.t / 16.0f;
            }
            else
            {
                if (!(v.q > 0.0f))
                {
                    bounded = false;
                    break;
                }
                u = v.s / v.q * static_cast<float>(s.textureWidth);
                t = v.t / v.q * static_cast<float>(s.textureHeight);
            }
            minU = std::min(minU, u);
            maxU = std::max(maxU, u);
            minV = std::min(minV, t);
            maxV = std::max(maxV, t);
        }
        int x0 = 0, y0 = 0, x1 = W, y1 = H;
        if (bounded)
        {
            // Two texels of margin for bilinear filtering; anything that may wrap copies the whole axis.
            const int u0 = static_cast<int>(std::floor(minU)) - 2, u1 = static_cast<int>(std::ceil(maxU)) + 2;
            const int v0 = static_cast<int>(std::floor(minV)) - 2, v1 = static_cast<int>(std::ceil(maxV)) + 2;
            const uint64_t clamp = s.context.clamp;
            if ((clamp & 3u) != 3u && minU >= 0.0f && maxU <= static_cast<float>(W))
            {
                x0 = std::max(0, u0);
                x1 = std::min(W, u1);
            }
            if (((clamp >> 2) & 3u) != 3u && minV >= 0.0f && maxV <= static_cast<float>(H))
            {
                y0 = std::max(0, v0);
                y1 = std::min(H, v1);
            }
        }
        if (x1 <= x0 || y1 <= y0)
            return;
        Op op;
        op.kind = Op::Kind::RtCopy;
        op.rt = rt;
        op.args[0] = static_cast<uint32_t>(x0);
        op.args[1] = static_cast<uint32_t>(y0);
        op.args[2] = static_cast<uint32_t>(x1);
        op.args[3] = static_cast<uint32_t>(y1);
        ops.push_back(std::move(op));
    }

    void submit(const GSPrimitiveBatch &batch)
    {
        if (!vram || batch.vertexCount == 0u)
            return;
        statPrims.fetch_add(1, std::memory_order_relaxed);
        const GSDrawState &s = batch.state;
        const PrimClass prim = primClass(s.prim.type);
        const BatchKey key = makeKey(s, prim, clutSlot);
        bool grow = false;
        if (scale > 1u)
        {
            // Rows this primitive reaches (pixel centres above its lowest vertex).
            float maxY = 0.0f;
            const float ofy = static_cast<float>(s.context.xyoffset.ofy >> 4);
            const uint32_t n = std::min<uint32_t>(batch.vertexCount, prim == PrimClass::Triangle ? 3u : (prim == PrimClass::Point ? 1u : 2u));
            for (uint32_t i = 0; i < n; ++i)
                maxY = std::max(maxY, batch.vertices[i].y - ofy + (prim == PrimClass::Line || prim == PrimClass::Point ? 0.5f : 0.0f));
            rowsHint = static_cast<uint32_t>(std::min(static_cast<float>(kRtHeight), std::max(1.0f, std::ceil(maxY))));
            grow = batchValid && !batchSkip && ((batchFrame && rowsHint > batchFrame->rows) || (batchDepth && rowsHint > batchDepth->rows));
        }
        if (!batchValid || grow || std::memcmp(&key, &batchKey, sizeof(key)) != 0)
            setupBatch(s, prim, key);
        if (batchSkip)
            return;
        const bool directFeedback = batchDirect && batchDirect == batchFrame;
        if (directFeedback)
            batchOpCount = 0; // a copy of the frame before each primitive, recorded below
        else if (batchFeedback && batchFrame && batchOpCount != 0)
        {
            // The texture is the frame being drawn: each primitive samples what the previous ones wrote.
            recordFlush(batchFrame);
            if (batchDepth)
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
                    pushVertex(src.x - ofx, src.y - ofy, src.z, rgba, static_cast<float>(src.u), static_cast<float>(src.v), 1.0f, src.fog);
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
            const float fx0 = float(x0), fx1 = float(x1), fy0 = float(y0), fy1 = float(y1);
            pushVertex(fx0, fy0, z, rgba, u0, v0, 1.0f, fog);
            pushVertex(fx1, fy0, z, rgba, u1, v0, 1.0f, fog);
            pushVertex(fx0, fy1, z, rgba, u0, v1, 1.0f, fog);
            pushVertex(fx1, fy0, z, rgba, u1, v0, 1.0f, fog);
            pushVertex(fx1, fy1, z, rgba, u1, v1, 1.0f, fog);
            pushVertex(fx0, fy1, z, rgba, u0, v1, 1.0f, fog);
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
                    pushVertex(px, py, src.z, rgba, static_cast<float>(src.u), static_cast<float>(src.v), 1.0f, src.fog);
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

        if (directFeedback)
            recordFeedbackCopy(s, prim, first, count);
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
            batchFrame->drawSerial = ++drawCounter;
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
            addRectPages(dst, b.dpsm, b.dbp, b.dbw, pos.dsax, pos.dsay, pos.dsax + w - 1u, pos.dsay + h - 1u, scale <= 1u);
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
        if (scale > 1u)
        {
            kick(); // every recorded draw is in the targets before they are read
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            const bool crt[2] ={(display.pmode & 1u) != 0u, (display.pmode & 2u) != 0u};
            // Interlaced frame mode (line-doubled fields, the movie player and the intro credits) stays at 1x.
            const bool lineDouble = (display.smode2 & 1u) != 0u && (display.smode2 & 2u) != 0u;
            captureHi(capturedHi[0], crt[0] && !lineDouble, display.dispfb1, display.display1);
            captureHi(capturedHi[1], crt[1] && !lineDouble, display.dispfb2, display.display2);
        }
    }

    // Reads the displayed rectangle of one circuit from its render target at the internal resolution.
    void captureHi(HiCapture &out, bool enabled, uint64_t dispfb, uint64_t display)
    {
        out.valid = false;
        out.why = 1;
        if (!enabled || !displaySetup(display, dispfb))
            return;
        const uint32_t fbp = static_cast<uint32_t>(dispfb & 0x1FFu);
        const uint32_t fbw = static_cast<uint32_t>((dispfb >> 9) & 0x3Fu);
        const uint32_t psm = static_cast<uint32_t>((dispfb >> 15) & 0x1Fu);
        const uint32_t dbx = static_cast<uint32_t>((dispfb >> 32) & 0x7FFu);
        const uint32_t dby = static_cast<uint32_t>((dispfb >> 43) & 0x7FFu);
        uint32_t w = 0, h = 0;
        displaySize(display, w, h);
        const uint32_t cls = psm == GS_PSM_CT24 ? GS_PSM_CT32 : psm;
        RenderTarget *found = nullptr;
        for (auto &rt : rts)
            if (!rt->depth && rt->fbp == fbp && rt->fbw == fbw && rt->psm == cls)
                found = rt.get();
        out.substitute = false;
        if (!found)
        {
            // GTA SA draws into a 32-bit target and copies the finished frame into a 16-bit display buffer: take the
            // most recently drawn colour target that covers the displayed rectangle; Present checks it is the same image.
            for (auto &rt : rts)
                if (!rt->depth && rt->drawSerial != 0u && dbx + w <= rt->width && dby + h <= rt->rows &&
                    (!found || rt->drawSerial > found->drawSerial))
                    found = rt.get();
            if (found)
            {
                out.substitute = true;
                out.dispFbp = fbp;
                out.dispFbw = fbw;
                out.srcFbp = found->fbp;
                out.srcFbw = found->fbw;
                out.srcPsm = found->psm;
                out.dbx = dbx;
                out.dby = dby;
            }
        }
        if (!found || dbx + w > found->width || dby + h > found->rows)
        {
            out.why = found ? 3 : 2;
            static const bool log = std::getenv("PS2X_GS_SCALE_LOG") != nullptr;
            static uint32_t logged = 0;
            ++logged;
            if (log && (logged < 8u || (logged % 97u) == 0u))
            {
                std::fprintf(stderr, "[gs-gpu] display fbp=%u fbw=%u psm=%u %ux%u+%u+%u not upscaled (%s); targets:", fbp, fbw, psm, w, h,
                             dbx, dby, found ? "outside" : "none");
                for (auto &rt : rts)
                    std::fprintf(stderr, " [fbp=%u fbw=%u psm=%u rows=%u%s]", rt->fbp, rt->fbw, rt->psm, rt->rows, rt->depth ? " z" : "");
                std::fprintf(stderr, "\n");
            }
            return;
        }
        out.why = 0;
        const uint32_t W = w * scale, H = h * scale;
        out.rgba.resize(size_t(W) * H * 4u);
        if (is16(found->psm))
        {
            hiScratch16.resize(size_t(W) * H);
            p_glGetTextureSubImage(found->tex, 0, static_cast<GLint>(dbx * scale), static_cast<GLint>(dby * scale), 0,
                                   static_cast<GLsizei>(W), static_cast<GLsizei>(H), 1, GL_RGBA, 0x8366 /* UNSIGNED_SHORT_1_5_5_5_REV */,
                                   static_cast<GLsizei>(hiScratch16.size() * 2u), hiScratch16.data());
            for (size_t i = 0; i < hiScratch16.size(); ++i)
            {
                const uint32_t c = hiScratch16[i];
                const uint32_t r = c & 31u, g = (c >> 5u) & 31u, b = (c >> 10u) & 31u;
                out.rgba[i * 4u] = static_cast<uint8_t>((r << 3u) | (r >> 2u));
                out.rgba[i * 4u + 1u] = static_cast<uint8_t>((g << 3u) | (g >> 2u));
                out.rgba[i * 4u + 2u] = static_cast<uint8_t>((b << 3u) | (b >> 2u));
                out.rgba[i * 4u + 3u] = (c & 0x8000u) ? 0x80u : 0u;
            }
        }
        else
        {
            p_glGetTextureSubImage(found->tex, 0, static_cast<GLint>(dbx * scale), static_cast<GLint>(dby * scale), 0,
                                   static_cast<GLsizei>(W), static_cast<GLsizei>(H), 1, GL_RGBA, GL_UNSIGNED_BYTE,
                                   static_cast<GLsizei>(out.rgba.size()), out.rgba.data());
            if (psm == GS_PSM_CT24 && !out.substitute)
                for (size_t i = 3; i < out.rgba.size(); i += 4u)
                    out.rgba[i] = 0xFFu;
        }
        out.w = w;
        out.h = h;
        out.psm = psm;
        out.valid = true;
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
            glViewport(0, 0, static_cast<GLsizei>(s.width * scale), static_cast<GLsizei>(kRtHeight * scale));
            p_glUniform2f(uDrawScale, 2.0f / static_cast<float>(s.width), 2.0f / static_cast<float>(kRtHeight));
            cur.width = s.width;
        }
        if (!stateKnown || cur.sx != s.sx || cur.sy != s.sy || cur.sw != s.sw || cur.sh != s.sh)
        {
            const int k = static_cast<int>(scale);
            glScissor(s.sx * k, s.sy * k, s.sw * k, s.sh * k);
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
        if (scale > 1u && (!stateKnown || cur.srcTex != s.srcTex))
        {
            p_glBindTextureUnit(2, s.srcTex);
            cur.srcTex = s.srcTex;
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
                glViewport(0, 0, static_cast<GLsizei>(rt->width * scale), static_cast<GLsizei>(kRtHeight * scale));
                glEnable(GL_SCISSOR_TEST);
                glScissor(0, static_cast<GLint>(op.y0 * scale), static_cast<GLsizei>(rt->width * scale),
                          static_cast<GLsizei>((op.y1 - op.y0) * scale));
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
                p_glMemoryBarrier(kGL_ALL_BARRIER_BITS);
                break;
            case Op::Kind::RtCopy:
            {
                RenderTarget *rt = op.rt;
                const GLint x = static_cast<GLint>(op.args[0] * scale), y = static_cast<GLint>(op.args[1] * scale);
                p_glCopyImageSubData(rt->tex, GL_TEXTURE_2D, 0, x, y, 0, rt->copyTex, GL_TEXTURE_2D, 0, x, y, 0,
                                     static_cast<GLsizei>((op.args[2] - op.args[0]) * scale),
                                     static_cast<GLsizei>((op.args[3] - op.args[1]) * scale), 1);
                break;
            }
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
    thread_local std::vector<uint8_t> snapshot;
    thread_local HiCapture hi[2];
    hi[0].valid = hi[1].valid = false;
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
            if (m_impl->scale > 1u)
                for (int i = 0; i < 2; ++i)
                {
                    if (m_impl->capturedHi[i].valid)
                        hi[i] = m_impl->capturedHi[i];
                    else
                    {
                        hi[i].valid = false;
                        hi[i].why = m_impl->capturedHi[i].why;
                    }
                }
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
    PresentationFrame frame = presenter.Present(shown);
    if (captured && m_impl->scale > 1u && frame)
    {
        // A substituted render target stands for the displayed buffer only if the displayed 1x pixels are its pixels
        // (at the display format's precision) on a sample grid.
        const bool mmod = ((shown.pmode >> 5) & 1u) != 0u;
        const bool dual = (shown.pmode & 3u) == 3u;
        for (int i = 0; i < 2; ++i)
        {
            HiCapture &c = hi[i];
            if (!c.valid || !c.substitute)
                continue;
            const uint32_t dpsm = c.psm;
            const bool d16 = dpsm == GS_PSM_CT16 || dpsm == GS_PSM_CT16S;
            const bool s16 = c.srcPsm == GS_PSM_CT16 || c.srcPsm == GS_PSM_CT16S;
            uint32_t samples = 0, same = 0;
            if (!(dual && !mmod) && !s16)
                for (uint32_t y = 0; y < c.h; y += 7u)
                    for (uint32_t x = 3u; x < c.w; x += 9u)
                    {
                        const uint32_t d = presenter.ReadVram(dpsm, c.dispFbp * 32u, c.dispFbw, c.dbx + x, c.dby + y);
                        const uint32_t v = presenter.ReadVram(c.srcPsm, c.srcFbp * 32u, c.srcFbw, c.dbx + x, c.dby + y);
                        bool eq;
                        if (d16)
                            eq = (d & 0x7FFFu) == (((v >> 3u) & 31u) | (((v >> 11u) & 31u) << 5u) | (((v >> 19u) & 31u) << 10u));
                        else
                            eq = (d & 0xFFFFFFu) == (v & 0xFFFFFFu);
                        ++samples;
                        same += eq ? 1u : 0u;
                    }
            if (samples == 0u || same * 100u < samples * 97u)
            {
                c.valid = false;
                c.why = 5;
            }
        }
        // PS2X_GS_SCALE_LOG=1: every 10 s, how many presented frames were upscaled (0) or stayed 1x and why
        // (1 substituted source, 2/3 circuit not in a render target, 4 size mismatch).
        const int why = presentHi(frame, shown, hi, m_impl->scale);
        static const bool log = std::getenv("PS2X_GS_SCALE_LOG") != nullptr;
        if (log)
        {
            static uint32_t counts[5]{};
            static auto last = std::chrono::steady_clock::now();
            ++counts[std::min(why, 4)];
            static uint32_t pairs[64]{};
            if (why == 2)
                ++pairs[(hi[0].valid ? 7 : std::min(hi[0].why, 6)) * 8 + (hi[1].valid ? 7 : std::min(hi[1].why, 6))];
            const auto now = std::chrono::steady_clock::now();
            if (now - last > std::chrono::seconds(10))
            {
                std::fprintf(stderr, "[gs-gpu] upscaled=%u at1x(src=%u nort=%u/%u size=%u) last=%ux%u why=%d/%d\n", counts[0], counts[1],
                             counts[2], counts[3], counts[4], frame.width, frame.height, hi[0].why, hi[1].why);
                for (int k = 0; k < 64; ++k)
                    if (pairs[k])
                        std::fprintf(stderr, "[gs-gpu]   dual 1x: crt1 %d crt2 %d (7 = ok) x%u\n", k / 8, k % 8, pairs[k]);
                std::memset(pairs, 0, sizeof(pairs));
                std::memset(counts, 0, sizeof(counts));
                last = now;
            }
        }
    }
    return frame;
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
