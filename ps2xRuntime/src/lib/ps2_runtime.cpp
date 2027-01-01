#include "ps2_runtime.h"
#include "ps2_cores.h"
#include "ps2_log.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "game_overrides.h"
#include "ps2_runtime_macros.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_gpu_backend.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_mc_root.h"
#include "runtime/ps2_process.h"
#include "ThreadNaming.h"
#include "Kernel/Stubs/Audio.h"
#include "Kernel/Stubs/GS.h"
#include "Kernel/Stubs/MPEG.h"
#include "ps2_host_backend.h"
#include "runtime/input_manager.h"
#include "runtime/host_overlay.h"
#include "ps2_iop_host.h"
#include "ps2_audio_stream.h"
#include "runtime/ee_frame_pace.h"
#include "vu/ps2_vu0_native.h"
#include "vu/ps2_vu1_capture.h"
#include "ps2x/iop/iop_subsystem.h"
#include "ps2_vif1_async.h"
#include "ps2_present_upscale.h"
#include "ps2_guest_layout.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <fstream>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <chrono>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unordered_map>
#include <sstream>

// Game glue reports the game's own widescreen option: 1 on, 0 off, -1 no signal. The window then shows 16:9 or 4:3
// (unless PS2X_ASPECT forces one). Declared extern by the glue; kept out of the headers on purpose.
std::atomic<int> g_ps2xGameWidescreen{-1};
std::atomic<int> g_ps2xLetterboxRows{0}; // bar height in a 448-row frame while the game letterboxes (0 = none)
// Wanted borderless fullscreen (1) or window (0). F11 flips it, PS2X_FULLSCREEN=1 starts in it, game glue may set it
// (PC-style Display option, 12-16); the render loop follows it.
std::atomic<int> g_ps2xFullscreen{[]() { const char *e = std::getenv("PS2X_FULLSCREEN"); return (e && e[0] == '1') ? 1 : 0; }()};
// FXAA on the presented frame (1) or not (0, default: the PS2 look). PS2X_AA=1 starts with it on; game glue may set
// it (PC-style Display option, 12-16).
std::atomic<int> g_ps2xAntiAlias{[]() { const char *e = std::getenv("PS2X_AA"); return (e && e[0] == '1') ? 1 : 0; }()};
// How the picture is enlarged to the window: 0 = bilinear (default), 1 = FSR 1 (ps2_present_upscale.h). PS2X_UPSCALE sets
// the start value; game glue may set it (PC-style Display option, 12-23).
std::atomic<int> g_ps2xUpscale{[]() { const char *e = std::getenv("PS2X_UPSCALE"); return (e && e[0] == '1') ? 1 : 0; }()};
// Wanted size of the window's picture area outside fullscreen, width << 16 | height; 0 (default) = leave the window alone.
// Game glue sets it (PC-style Resolution option). The render loop follows a change once, so the player can still drag it.
std::atomic<uint32_t> g_ps2xWindowSize{0};

namespace
{
    // FXAA (the well-known "FXAA lite" form of Timothy Lottes' algorithm, written for raylib's GLSL 330 inputs).
    // It runs in the same draw that scales the game frame to the window, sampling the frame texture at its own
    // texel size, so it costs one pass over the window and nothing on the emulation threads.
    const char *const kFxaaFs = R"glsl(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec4 colDiffuse;
uniform vec2 texelSize;
out vec4 finalColor;
void main()
{
    const vec3 lumaW = vec3(0.299, 0.587, 0.114);
    vec3 rgbNW = texture(texture0, fragTexCoord + vec2(-1.0, -1.0) * texelSize).rgb;
    vec3 rgbNE = texture(texture0, fragTexCoord + vec2(1.0, -1.0) * texelSize).rgb;
    vec3 rgbSW = texture(texture0, fragTexCoord + vec2(-1.0, 1.0) * texelSize).rgb;
    vec3 rgbSE = texture(texture0, fragTexCoord + vec2(1.0, 1.0) * texelSize).rgb;
    vec4 texM = texture(texture0, fragTexCoord);
    float lumaNW = dot(rgbNW, lumaW);
    float lumaNE = dot(rgbNE, lumaW);
    float lumaSW = dot(rgbSW, lumaW);
    float lumaSE = dot(rgbSE, lumaW);
    float lumaM = dot(texM.rgb, lumaW);
    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    vec2 dir = vec2(-((lumaNW + lumaNE) - (lumaSW + lumaSE)), (lumaNW + lumaSW) - (lumaNE + lumaSE));
    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * (0.25 / 8.0), 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * texelSize;
    vec3 rgbA = 0.5 * (texture(texture0, fragTexCoord + dir * (1.0 / 3.0 - 0.5)).rgb +
                       texture(texture0, fragTexCoord + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 rgbB = rgbA * 0.5 + 0.25 * (texture(texture0, fragTexCoord - dir * 0.5).rgb +
                                     texture(texture0, fragTexCoord + dir * 0.5).rgb);
    float lumaB = dot(rgbB, lumaW);
    vec3 rgb = (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
    finalColor = vec4(rgb, texM.a) * colDiffuse * fragColor;
}
)glsl";

    // 12-12: scale the PS2 frame to the window with bilinear filtering, like PCSX2's default (raylib's default is
    // nearest, which shows every PS2 pixel as a square block at 1080p..4K). PS2X_PRESENT_FILTER=nearest keeps the old look.
    void setFrameFilter(const Texture2D &tex)
    {
        static const bool s_nearest = []() { const char *e = std::getenv("PS2X_PRESENT_FILTER"); return e && std::strcmp(e, "nearest") == 0; }();
        SetTextureFilter(tex, s_nearest ? TEXTURE_FILTER_POINT : TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(tex, TEXTURE_WRAP_CLAMP); // else the edge rows and columns mix with those of the opposite edge
    }

    void fitFrameTexture(Texture2D &tex, int width, int height)
    {
        if (tex.width == width && tex.height == height)
            return;
        const Image blank = GenImageColor(width, height, BLANK);
        UnloadTexture(tex);
        tex = LoadTextureFromImage(blank);
        UnloadImage(blank);
        setFrameFilter(tex);
    }

    // FSR sharpening in stops below the strongest: PS2X_FSR_SHARPNESS, 0 (sharpest) .. 2, default 0.2 (AMD's own default).
    float fsrSharpness()
    {
        static const float s_value = []() {
            const char *e = std::getenv("PS2X_FSR_SHARPNESS");
            const float stops = (e && *e) ? std::clamp(static_cast<float>(std::atof(e)), 0.0f, 2.0f) : 0.2f;
            return std::exp2(-stops);
        }();
        return s_value;
    }
}

// Conditional recompiler patches ([patches].conditional in the TOML): generated code runs the patched version of
// an instruction while its bit is set here (block-scope extern in the generated code; no header on purpose).
// PS2X_COND_PATCH_MASK=<hex or decimal> sets it at start; game glue may change it before the game reads the code.
uint32_t g_ps2xCondPatchMask = []() -> uint32_t
{
    const char *e = std::getenv("PS2X_COND_PATCH_MASK");
    return (e && *e) ? static_cast<uint32_t>(std::strtoul(e, nullptr, 0)) : 0u;
}();

namespace ps2_stubs
{
    void resetSifState();
}

// EE-thread profiler, defined in Kernel/EeScheduler.cpp (same declaration block there).
namespace ps2x_eeprof
{
    constexpr uint32_t kGuest = 0u;    // scheduler-level guest calls (includes everything nested below)
    constexpr uint32_t kIoWrite = 1u;  // stores to I/O, GS privileged and VU memory (DMA kicks run here)
    constexpr uint32_t kIoRead = 2u;   // loads from the same ranges (register polling)
    constexpr uint32_t kSpr = 3u;      // scratchpad loads and stores (sampled 1 in 16, scaled)
    constexpr uint32_t kVu1 = 4u;      // VU1 MSCAL/MSCNT, inside kIoWrite (includes XGKICK into GS)
    constexpr uint32_t kVu0 = 5u;      // VU0 micro mode (VCALLMS)
    constexpr uint32_t kGif = 6u;      // GIF arbiter packets into the GS frontend, inside kIoWrite
    constexpr uint32_t kIop = 7u;      // IOP catch-up run on the EE thread
    constexpr uint32_t kIdle = 8u;     // no runnable thread, waiting for the next deadline or event
    constexpr uint32_t kPace = 9u;     // cycle deadline reached, waiting for its host deadline
    constexpr uint32_t kDmaKick = 10u; // stores to a DMAC channel CHCR (the synchronous transfer), inside kIoWrite
    constexpr uint32_t kBucketCount = 11u;
    bool enabled() noexcept;
    uint64_t nowNs() noexcept;
    void addNs(uint32_t bucket, uint64_t ns, uint64_t count) noexcept;
    uint64_t threadCycles() noexcept;
    uint64_t tsc() noexcept;
    void addIoCpu(uint64_t tscTicks, uint64_t threadCycleTicks) noexcept;
    void countLookup() noexcept;
}

namespace
{
    // Cycle budget of one MSCAL/MSCNT. The caller runs a microprogram to its E-bit synchronously and never
    // resumes one that ran out, so the budget is only a guard against a hung program: it must be well above the
    // longest legitimate run. GTA SA's particle microprogram (rnext loop over ITOP batches) needs ~13k cycles
    // per batch and ran past the old 65536 (5 cut-offs/s, geometry lost). 4M cycles ~ 27 ms of VU1 time on
    // the PS2; PS2X_VU1_BUDGET overrides.
    const uint32_t g_vu1Budget = []()
    {
        const char *value = std::getenv("PS2X_VU1_BUDGET");
        const unsigned long v = value ? std::strtoul(value, nullptr, 0) : 0ul;
        return v >= 1024ul ? static_cast<uint32_t>(v) : (1u << 22);
    }();

    // Read here rather than through ps2x_eeprof::enabled(): static initialisation order across
    // translation units is unspecified.
    const bool g_eeProfile = []()
    {
        const char *value = std::getenv("PS2X_EE_PROFILE");
        return value != nullptr && value[0] != '\0' && value[0] != '0';
    }();

    // PS2X_DISPATCH_PROFILE and the EE profile count every lookup, so all calls then go through lookupFunction.
    const bool g_countLookups = g_eeProfile || std::getenv("PS2X_DISPATCH_PROFILE") != nullptr;

    // Times one memory-mapped access for [perf:ee]: io_w/io_r for registers and VU memory, kick
    // (with EE-thread CPU share, so blocking on the GS thread shows as cpu < 100%) for DMAC CHCR
    // stores, spr (1 in 16 timed) for the scratchpad. Generated code reaches the scratchpad without a call here, except
    // for 32-bit stores, so spr counts only those (and what the runtime's own code asks for).
    class EeMemProfileScope
    {
    public:
        EeMemProfileScope(uint32_t vaddr, bool write) noexcept
        {
            if (!g_eeProfile)
                return;
            const uint32_t physical = Ps2PhysicalAddress(vaddr);
            if (physical - PS2_SCRATCHPAD_BASE < PS2_SCRATCHPAD_SIZE)
            {
                static uint32_t s_sample = 0u;
                m_bucket = ps2x_eeprof::kSpr;
                m_weight = 16u;
                m_timed = ((++s_sample & 15u) == 0u);
                if (!m_timed)
                {
                    ps2x_eeprof::addNs(ps2x_eeprof::kSpr, 0u, 1u);
                    return;
                }
            }
            else
            {
                m_bucket = write ? ps2x_eeprof::kIoWrite : ps2x_eeprof::kIoRead;
                m_timed = true;
                // Channel CHCRs: 0x10008000, 9000, A000, B000, B400, C000, C400, D000, D400.
                m_kick = write && physical >= 0x10008000u && physical < 0x1000E000u && (physical & 0x3FFu) == 0u;
            }
            m_start = ps2x_eeprof::nowNs();
            if (m_kick)
            {
                m_tsc = ps2x_eeprof::tsc();
                m_cycles = ps2x_eeprof::threadCycles();
            }
        }

        ~EeMemProfileScope()
        {
            if (!m_timed)
                return;
            const uint64_t elapsed = ps2x_eeprof::nowNs() - m_start;
            ps2x_eeprof::addNs(m_bucket, elapsed * m_weight, 1u);
            if (m_kick)
            {
                ps2x_eeprof::addNs(ps2x_eeprof::kDmaKick, elapsed, 1u);
                ps2x_eeprof::addIoCpu(ps2x_eeprof::tsc() - m_tsc, ps2x_eeprof::threadCycles() - m_cycles);
            }
        }

        EeMemProfileScope(const EeMemProfileScope &) = delete;
        EeMemProfileScope &operator=(const EeMemProfileScope &) = delete;

    private:
        uint32_t m_bucket = 0u;
        uint32_t m_weight = 1u;
        bool m_timed = false;
        bool m_kick = false;
        uint64_t m_start = 0u;
        uint64_t m_tsc = 0u;
        uint64_t m_cycles = 0u;
    };

    // Plain bucket timer for the VU and GIF hooks.
    class EeProfileScope
    {
    public:
        explicit EeProfileScope(uint32_t bucket) noexcept
            : m_bucket(bucket), m_start(g_eeProfile ? ps2x_eeprof::nowNs() : 0u)
        {
        }
        ~EeProfileScope()
        {
            if (g_eeProfile)
                ps2x_eeprof::addNs(m_bucket, ps2x_eeprof::nowNs() - m_start, 1u);
        }
        EeProfileScope(const EeProfileScope &) = delete;
        EeProfileScope &operator=(const EeProfileScope &) = delete;

    private:
        uint32_t m_bucket;
        uint64_t m_start;
    };
}

#define ELF_MAGIC 0x464C457F // "\x7FELF" in little endian
#define ET_EXEC 2            // Executable file
#define EM_MIPS 8            // MIPS architecture
#define PT_LOAD 1            // Loadable segment

static constexpr int FB_WIDTH = 640;
static constexpr int FB_HEIGHT = 512;
static constexpr int DEFAULT_DISPLAY_HEIGHT = 448;
static constexpr uint32_t DEFAULT_FB_SIZE = FB_WIDTH * FB_HEIGHT * 4;
static constexpr uint32_t DEFAULT_FB_ADDR = (PS2_RAM_SIZE - DEFAULT_FB_SIZE - 0x10000u);
#if defined(PLATFORM_VITA)
static constexpr int HOST_WINDOW_WIDTH = 960;
static constexpr int HOST_WINDOW_HEIGHT = 544;
#else
static constexpr int HOST_WINDOW_WIDTH = FB_WIDTH;
static constexpr int HOST_WINDOW_HEIGHT = DEFAULT_DISPLAY_HEIGHT;
#endif
struct ElfHeader
{
    uint32_t magic;
    uint8_t elf_class;
    uint8_t endianness;
    uint8_t version;
    uint8_t os_abi;
    uint8_t abi_version;
    uint8_t padding[7];
    uint16_t type;
    uint16_t machine;
    uint32_t version2;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
};

struct ProgramHeader
{
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
};

namespace
{
    constexpr uint32_t kGuestHeapDefaultBase = 0x00100000u;
    constexpr uint32_t kGuestHeapDefaultAlignment = 16u;
    constexpr uint32_t kGuestHeapSafetyPad = 0x1000u;
    // 0x01FFC000 (main stack in the top 16 KB, runtime pools/stacks in 0x10000-0x100000), or 0x01F00000
    // with PS2X_LEGACY_HIGH_STACKS=1. See ps2_guest_layout.h.
    inline uint32_t kGuestHeapHardLimit() { return ps2_guest_layout::guestHeapHardLimit(); }

    constexpr uint32_t COP0_CAUSE_EXCCODE_MASK = 0x0000007Cu;
    constexpr uint32_t COP0_CAUSE_BD = 0x80000000u;
    constexpr uint32_t COP0_STATUS_EXL = 0x00000002u;
    constexpr uint32_t COP0_STATUS_BEV = 0x00400000u;
    constexpr uint32_t EXCEPTION_VECTOR_GENERAL = 0x80000080u;
    constexpr uint32_t EXCEPTION_VECTOR_TLB_REFILL = 0x80000000u;
    constexpr uint32_t EXCEPTION_VECTOR_BOOT = 0xBFC00200u;

    struct DispatchHistory
    {
        std::array<uint32_t, 64> pcs{};
        uint32_t next = 0u;
        bool wrapped = false;
    };

    DispatchHistory g_dispatchHistory; // guest code runs on the EE thread only

    bool computeFileCrc32(const std::string &path, uint32_t &crcOut)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            return false;
        }

        static const std::array<uint32_t, 256> table = []
        {
            std::array<uint32_t, 256> values{};
            for (uint32_t i = 0; i < values.size(); ++i)
            {
                uint32_t value = i;
                for (uint32_t bit = 0; bit < 8; ++bit)
                {
                    value = (value & 1u) ? (0xEDB88320u ^ (value >> 1u)) : (value >> 1u);
                }
                values[i] = value;
            }
            return values;
        }();

        uint32_t crc = 0xFFFFFFFFu;
        std::array<uint8_t, 16 * 1024> buffer{};
        while (file.good())
        {
            file.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = file.gcount();
            for (std::streamsize i = 0; i < count; ++i)
            {
                crc = table[(crc ^ buffer[static_cast<size_t>(i)]) & 0xFFu] ^ (crc >> 8u);
            }
        }
        if (file.bad())
        {
            return false;
        }
        crcOut = ~crc;
        return true;
    }

    // PS2X_UNWIND_STATS=1: why guest code goes back to the scheduler (kind of jump, or a return to another pc than the caller's),
    // the most frequent places first. EE thread only.
    const bool g_unwindStats = std::getenv("PS2X_UNWIND_STATS") != nullptr;
    void noteUnwind(char why, uint32_t sourcePc, uint32_t targetPc)
    {
        static std::unordered_map<uint64_t, uint64_t> s_counts;
        static uint64_t s_total = 0u;
        ++s_counts[(static_cast<uint64_t>(static_cast<uint8_t>(why)) << 32u) | sourcePc];
        if ((++s_total % 500000u) != 0u)
            return;
        std::vector<std::pair<uint64_t, uint64_t>> top(s_counts.begin(), s_counts.end());
        std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        std::fprintf(stderr, "[unwind:why] total=%llu places=%zu last target 0x%x top:", static_cast<unsigned long long>(s_total), top.size(), targetPc);
        for (size_t i = 0; i < std::min<size_t>(top.size(), 24u); ++i)
            std::fprintf(stderr, " %c%x=%llu", static_cast<char>(top[i].first >> 32u), static_cast<uint32_t>(top[i].first),
                         static_cast<unsigned long long>(top[i].second));
        std::fputc('\n', stderr);
    }

    // The functions called last, eight to a cache line. The table has a slot for every instruction of the game, so there each function
    // has a line of its own and most calls (four million a second) waited for it. Written on the EE thread only, like the table.
    struct CallSlot
    {
        uint32_t pc = 0u;   // 0: empty, no function lies there
        int32_t offset = 0; // from callAnchor
    };
    void callAnchor() {}
    CallSlot &callSlot(uint32_t pc)
    {
        alignas(64) static CallSlot s_slots[4096];
        return s_slots[((pc >> 2u) ^ (pc >> 14u)) & 4095u];
    }

    void pushDispatchPc(uint32_t pc)
    {
        DispatchHistory &h = g_dispatchHistory;
        h.pcs[h.next] = pc;
        h.next = (h.next + 1u) % static_cast<uint32_t>(h.pcs.size());
        if (h.next == 0u)
        {
            h.wrapped = true;
        }
    }

    std::string formatDispatchHistory()
    {
        const DispatchHistory &h = g_dispatchHistory;
        const uint32_t count = h.wrapped ? static_cast<uint32_t>(h.pcs.size()) : h.next;
        if (count == 0u)
        {
            return "(empty)";
        }

        std::ostringstream oss;
        bool first = true;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t idx = (h.next + h.pcs.size() - count + i) % static_cast<uint32_t>(h.pcs.size());
            if (!first)
            {
                oss << " -> ";
            }
            first = false;
            oss << "0x" << std::hex << h.pcs[idx];
        }
        return oss.str();
    }

    uint32_t selectExceptionVector(const R5900Context *ctx, bool tlbRefill)
    {
        if (ctx->cop0_status & COP0_STATUS_BEV)
        {
            return EXCEPTION_VECTOR_BOOT;
        }
        return tlbRefill ? EXCEPTION_VECTOR_TLB_REFILL : EXCEPTION_VECTOR_GENERAL;
    }

    void seedVu0IdleSuccess(R5900Context *ctx)
    {
        if (!ctx)
        {
            return;
        }

        ctx->vu0_clip_flags = 0;
        ctx->vu0_clip_flags2 = 0;
        ctx->vu0_mac_flags = 0;
        ctx->vu0_status = 0;
        ctx->vu0_q = 1.0f;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));
        ctx->vu0_vpu_stat = 0;
        ctx->vu0_vpu_stat2 = 0;
    }

    void copyVu0ContextToState(const R5900Context *ctx, VU1State &state)
    {
        std::memset(&state, 0, sizeof(state));

        for (uint32_t i = 0; i < 32u; ++i)
        {
            _mm_storeu_ps(state.vf[i], ctx->vu0_vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            state.vi[i] = static_cast<int16_t>(ctx->vi[i]);
        }

        _mm_storeu_ps(state.acc, ctx->vu0_acc);
        state.q = ctx->vu0_q;
        state.p = ctx->vu0_p;
        state.i = ctx->vu0_i;
        alignas(16) uint32_t rWords[4]{};
        _mm_storeu_si128(reinterpret_cast<__m128i *>(rWords), _mm_castps_si128(ctx->vu0_r));
        state.r = 0x3F800000u | (rWords[0] & 0x007FFFFFu);
        state.pc = ctx->vu0_pc;
        state.mac = ctx->vu0_mac_flags;
        state.clip = ctx->vu0_clip_flags;
        state.status = ctx->vu0_status;
        state.itop = ctx->vu0_itop;
        state.dBitEnabled = (ctx->vu0_fbrst & (1u << 2)) != 0u;
        state.tBitEnabled = (ctx->vu0_fbrst & (1u << 3)) != 0u;

        state.vf[0][0] = 0.0f;
        state.vf[0][1] = 0.0f;
        state.vf[0][2] = 0.0f;
        state.vf[0][3] = 1.0f;
        state.vi[0] = 0;
    }

    void copyVu0StateToContext(const VU1State &state, R5900Context *ctx)
    {
        for (uint32_t i = 0; i < 32u; ++i)
        {
            ctx->vu0_vf[i] = _mm_loadu_ps(state.vf[i]);
        }
        for (uint32_t i = 0; i < 16u; ++i)
        {
            ctx->vi[i] = static_cast<uint16_t>(state.vi[i]);
        }

        ctx->vu0_acc = _mm_loadu_ps(state.acc);
        ctx->vu0_q = state.q;
        ctx->vu0_p = state.p;
        ctx->vu0_i = state.i;
        ctx->vu0_r = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int32_t>(state.r)));
        ctx->vu0_mac_flags = state.mac;
        ctx->vu0_clip_flags = state.clip;
        ctx->vu0_clip_flags2 = state.clip;
        ctx->vu0_status = static_cast<uint16_t>(state.status);
        ctx->vu0_itop = state.itop;
        ctx->vu0_pc = state.pc;
        ctx->vu0_tpc = state.pc;
        ctx->vu0_vpu_stat = (ctx->vu0_vpu_stat & 0xFF00u) | (state.stoppedByD ? (1u << 1) : 0u) | (state.stoppedByT ? (1u << 2) : 0u);
        ctx->vu0_vpu_stat2 = 0;

        ctx->vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
        ctx->vi[0] = 0;
    }

    void raiseCop0Exception(R5900Context *ctx, uint32_t exceptionCode, bool tlbRefill = false)
    {
        if (ctx->in_delay_slot)
        {
            ctx->cop0_epc = ctx->branch_pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~COP0_CAUSE_EXCCODE_MASK) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK) |
                              COP0_CAUSE_BD;
        }
        else
        {
            ctx->cop0_epc = ctx->pc;
            ctx->cop0_cause = (ctx->cop0_cause & ~(COP0_CAUSE_EXCCODE_MASK | COP0_CAUSE_BD)) |
                              ((exceptionCode << 2) & COP0_CAUSE_EXCCODE_MASK);
        }

        ctx->cop0_status |= COP0_STATUS_EXL;
        ctx->pc = selectExceptionVector(ctx, tlbRefill);
        ctx->in_delay_slot = false;
    }

    std::filesystem::path normalizeAbsolutePath(const std::filesystem::path &path)
    {
        if (path.empty())
        {
            return {};
        }

#if defined(PLATFORM_VITA)
        const std::string generic = path.generic_string();
        const std::size_t colon = generic.find(':');
        if (colon != std::string::npos && colon != 0u)
        {
            const std::size_t slash = generic.find_first_of("/\\");
            if (slash == std::string::npos || colon < slash)
            {
                return path.lexically_normal();
            }
        }
#endif

        std::error_code ec;
        const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        return absolute.lexically_normal();
    }

    PS2Runtime::IoPaths &runtimeIoPaths()
    {
        static PS2Runtime::IoPaths paths = []()
        {
            PS2Runtime::IoPaths defaults;
            std::error_code ec;
            const std::filesystem::path cwd = std::filesystem::current_path(ec);
            defaults.elfDirectory = ec ? std::filesystem::path(".") : cwd.lexically_normal();
            defaults.hostRoot = defaults.elfDirectory;
            defaults.cdRoot = defaults.elfDirectory;
            defaults.mcRoot = ps2_mc_root::resolve(defaults.elfDirectory / "mc0").path;
            return defaults;
        }();

        return paths;
    }

    std::string readGuestPrintableString(const uint8_t *rdram, uint32_t addr, size_t maxLen)
    {
        std::string out;
        if (!rdram || maxLen == 0)
        {
            return out;
        }

        out.reserve(std::min<size_t>(maxLen, 64));
        for (size_t i = 0; i < maxLen; ++i)
        {
            const char ch = static_cast<char>(rdram[(addr + static_cast<uint32_t>(i)) & PS2_RAM_MASK]);
            if (ch == '\0')
            {
                break;
            }
            if (ch >= 0x20 && ch < 0x7F)
            {
                out.push_back(ch);
            }
            else
            {
                out.push_back('.');
            }
        }
        return out;
    }
}

extern std::atomic<uint32_t> g_ps2xShownPictures; // gs_gpu_backend.cpp

static void UploadFrame(Texture2D &tex, PS2Runtime *rt, uint32_t &outWidth, uint32_t &outHeight)
{
    static uint64_t s_lastPresentationTick = std::numeric_limits<uint64_t>::max();
    static bool s_hasLatchedInitialFrame = false;
    static uint32_t s_lastDisplayFbp = std::numeric_limits<uint32_t>::max();
    static uint32_t s_lastSourceFbp = std::numeric_limits<uint32_t>::max();
    static bool s_lastPreferred = false;
    static uint32_t s_lastWidth = 0u;
    static uint32_t s_lastHeight = 0u;
    static bool s_hasUploadedFrame = false;
    static std::vector<uint8_t> s_scratch;
    static std::vector<uint8_t> s_uploadBuffer(DEFAULT_FB_SIZE, 0u);

    const uint64_t currentTick = rt->eeScheduler().currentVSyncTick();
    // A game that makes more than 60 pictures a second finishes some between two VBlanks: the tick alone showed 60 of them at most.
    static uint32_t s_lastPicture = 0u, s_newPictures = 0u;
    const uint32_t picture = g_ps2xShownPictures.load(std::memory_order_acquire);
    s_newPictures += picture != s_lastPicture ? 1u : 0u;
    // PS2X_PERF_LOG=1 prints guest vblanks/s against host frames/s every 5 s, so a
    // scripted run's log shows where the game drops below full speed. The same line counts
    // all-black frames latched for display (a black flash a player reports is one of these)
    // and the host audio ring's underruns and latency drops (audible as skips or crackle).
    static const bool s_perfLog = std::getenv("PS2X_PERF_LOG") != nullptr;
    static uint32_t s_blackFrames = 0u;
    static uint64_t s_lastBlackTick = 0u;
    static uint32_t s_lastBlackDisplayFbp = 0u;
    static uint32_t s_lastBlackSourceFbp = 0u;
    {
        if (s_perfLog)
        {
            static auto s_lastReport = std::chrono::steady_clock::now();
            static uint64_t s_lastTick = currentTick;
            static uint32_t s_hostFrames = 0u;
            static uint64_t s_lastUnderruns = 0u;
            static uint64_t s_lastAudioDrops = 0u;
            static uint64_t s_lastPushed = 0u;
            ++s_hostFrames;
            const auto now = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(now - s_lastReport).count();
            if (elapsed >= 5.0)
            {
                const uint64_t underruns = spu2AudioUnderruns();
                const uint64_t audioDrops = spu2AudioLatencyDroppedFrames();
                const uint64_t pushed = spu2AudioPushedFrames();
                double trailMs = 0.0, trailMaxMs = 0.0;
                ps2vif1async::takePictureTrail(trailMs, trailMaxMs);
                std::fprintf(stderr,
                             "[perf] vsync=%llu guest_vps=%.1f host_fps=%.1f new_pictures=%.1f black_frames=%u last_black(tick=%llu dispfbp=0x%x srcfbp=0x%x) audio_rate=%.0f audio_underruns=+%llu audio_dropped_frames=+%llu picture_behind_ms=%.0f max=%.0f\n",
                             static_cast<unsigned long long>(currentTick),
                             static_cast<double>(currentTick - s_lastTick) / elapsed,
                             static_cast<double>(s_hostFrames) / elapsed,
                             static_cast<double>(s_newPictures) / elapsed,
                             s_blackFrames,
                             static_cast<unsigned long long>(s_lastBlackTick),
                             s_lastBlackDisplayFbp,
                             s_lastBlackSourceFbp,
                             static_cast<double>(pushed - s_lastPushed) / elapsed,
                             static_cast<unsigned long long>(underruns - s_lastUnderruns),
                             static_cast<unsigned long long>(audioDrops - s_lastAudioDrops),
                             trailMs, trailMaxMs);
                s_lastReport = now;
                s_lastTick = currentTick;
                s_hostFrames = 0u;
                s_newPictures = 0u;
                s_blackFrames = 0u;
                s_lastUnderruns = underruns;
                s_lastAudioDrops = audioDrops;
                s_lastPushed = pushed;
            }
        }
    }
    const bool needsLatch = !s_hasLatchedInitialFrame || currentTick != s_lastPresentationTick || picture != s_lastPicture;
    s_lastPicture = picture;
    if (needsLatch)
    {
        rt->gs().latchHostPresentationFrame();
        s_lastPresentationTick = currentTick;
        s_hasLatchedInitialFrame = true;
    }
    else if (s_hasUploadedFrame)
    {
        outWidth = (s_lastWidth != 0u) ? s_lastWidth : FB_WIDTH;
        outHeight = (s_lastHeight != 0u) ? s_lastHeight : DEFAULT_DISPLAY_HEIGHT;
        return;
    }

    s_scratch.clear();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t displayFbp = 0u;
    uint32_t sourceFbp = 0u;
    bool usedPreferredDisplaySource = false;
    if (!rt->gs().copyLatchedHostPresentationFrame(s_scratch,
                                                   width,
                                                   height,
                                                   &displayFbp,
                                                   &sourceFbp,
                                                   &usedPreferredDisplaySource))
    {
        Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, MAGENTA);
        fitFrameTexture(tex, FB_WIDTH, FB_HEIGHT);
        UpdateTexture(tex, blank.data);
        UnloadImage(blank);
        outWidth = FB_WIDTH;
        outHeight = DEFAULT_DISPLAY_HEIGHT;
        s_lastWidth = outWidth;
        s_lastHeight = outHeight;
        s_hasUploadedFrame = true;
        return;
    }

    if (s_perfLog && needsLatch && !s_scratch.empty() && width != 0u && height != 0u)
    {
        bool allBlack = true;
        const size_t rowBytes = static_cast<size_t>(width) * 4u;
        for (uint32_t y = 0; y < height && allBlack; ++y)
        {
            const uint8_t *row = s_scratch.data() + static_cast<size_t>(y) * rowBytes;
            if (static_cast<size_t>(y) * rowBytes + rowBytes > s_scratch.size())
                break;
            for (uint32_t x = 0; x < width; ++x)
            {
                if (row[x * 4u] != 0u || row[x * 4u + 1u] != 0u || row[x * 4u + 2u] != 0u)
                {
                    allBlack = false;
                    break;
                }
            }
        }
        if (allBlack)
        {
            ++s_blackFrames;
            s_lastBlackTick = currentTick;
            s_lastBlackDisplayFbp = displayFbp;
            s_lastBlackSourceFbp = sourceFbp;
        }
    }

    PS2_IF_AGRESSIVE_LOGS({
        static uint32_t s_uploadDebugCount = 0u;
        if (s_uploadDebugCount < 128u ||
            displayFbp != s_lastDisplayFbp ||
            sourceFbp != s_lastSourceFbp ||
            usedPreferredDisplaySource != s_lastPreferred ||
            width != s_lastWidth ||
            height != s_lastHeight)
        {
            std::cout << "[frame:upload] idx=" << s_uploadDebugCount
                      << " tick=" << currentTick
                      << " displayFbp=" << displayFbp
                      << " sourceFbp=" << sourceFbp
                      << " size=" << width << "x" << height
                      << " preferred=" << static_cast<uint32_t>(usedPreferredDisplaySource ? 1u : 0u)
                      << std::endl;
        }
        ++s_uploadDebugCount;
    });
    s_lastDisplayFbp = displayFbp;
    s_lastSourceFbp = sourceFbp;
    s_lastPreferred = usedPreferredDisplaySource;
    s_lastWidth = width;
    s_lastHeight = height;

    // A frame larger than the PS2's (the GPU renderer's resolution setting) gets a texture of its own size; back to the
    // usual one when frames are PS2-sized again (movies, resolution 1x).
    const bool large = (width > FB_WIDTH || height > FB_HEIGHT) && s_scratch.size() >= static_cast<size_t>(width) * height * 4u;
    const int texWidth = large ? static_cast<int>(width) : FB_WIDTH, texHeight = large ? static_cast<int>(height) : FB_HEIGHT;
    fitFrameTexture(tex, texWidth, texHeight);
    if (large)
    {
        UpdateTexture(tex, s_scratch.data());
        outWidth = width;
        outHeight = height;
        s_hasUploadedFrame = true;
        return;
    }

    std::fill(s_uploadBuffer.begin(), s_uploadBuffer.end(), 0u);
    if (!s_scratch.empty() && width != 0u && height != 0u)
    {
        const uint32_t copyWidth = std::min<uint32_t>(width, FB_WIDTH);
        const uint32_t copyHeight = std::min<uint32_t>(height, FB_HEIGHT);
        const size_t srcRowBytes = static_cast<size_t>(width) * 4u;
        const size_t dstRowBytes = static_cast<size_t>(FB_WIDTH) * 4u;
        const size_t copyRowBytes = static_cast<size_t>(copyWidth) * 4u;
        for (uint32_t y = 0; y < copyHeight; ++y)
        {
            const size_t srcOffset = static_cast<size_t>(y) * srcRowBytes;
            const size_t dstOffset = static_cast<size_t>(y) * dstRowBytes;
            if (srcOffset + copyRowBytes > s_scratch.size() ||
                dstOffset + copyRowBytes > s_uploadBuffer.size())
            {
                break;
            }
            std::memcpy(s_uploadBuffer.data() + dstOffset, s_scratch.data() + srcOffset, copyRowBytes);
            if (copyWidth < FB_WIDTH) // the last column once more: an enlarged picture mixes the texel beside it into its edge
                std::memcpy(s_uploadBuffer.data() + dstOffset + copyRowBytes, s_uploadBuffer.data() + dstOffset + copyRowBytes - 4u, 4u);
        }
        if (copyHeight < FB_HEIGHT) // and the last row
            std::memcpy(s_uploadBuffer.data() + static_cast<size_t>(copyHeight) * dstRowBytes,
                        s_uploadBuffer.data() + static_cast<size_t>(copyHeight - 1u) * dstRowBytes, dstRowBytes);
    }

    UpdateTexture(tex, s_uploadBuffer.data());
    outWidth = width;
    outHeight = height;
    s_hasUploadedFrame = true;
}

PS2Runtime::PS2Runtime()
{
    m_iopHost = std::make_unique<PS2IopHostAdapter>(*this);
    m_iopSubsystem = std::make_unique<ps2x::iop::IopSubsystem>(*m_iopHost);

    m_eeScheduler = std::make_unique<EeScheduler>(*this);

    // Assign rather than memset: R5900Context's constructor zeroes itself and
    // then applies the COP0 reset values, which a memset here would discard.
    m_cpuContext = R5900Context{};

    // R0 is always zero in MIPS
    m_cpuContext.r[0] = _mm_set1_epi32(0);
    m_cpuContext.vu0_vf[0] = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
    m_cpuContext.vu0_q = 1.0f;
    m_cpuContext.vu0_r = _mm_castsi128_ps(_mm_set1_epi32(0x3F800000));

    // Stack pointer (SP) and global pointer (GP) will be set by the loaded ELF

    m_loadedModules.clear();
    m_guestHeapBlocks.clear();
    m_guestHeapBase = kGuestHeapDefaultBase;
    m_guestHeapEnd = kGuestHeapDefaultBase;
    m_guestHeapLimit = std::min(kGuestHeapHardLimit(), PS2_RAM_SIZE);
    m_guestHeapSuggestedBase = kGuestHeapDefaultBase;
    m_guestHeapConfigured = false;
    m_asyncCallbackStackFloor = ps2_guest_layout::asyncStackFloor();
    m_asyncCallbackStackTop = ps2_guest_layout::asyncStackTop();
}

void PS2Runtime::setDebugUiCallbacks(DebugUiCallback initCallback,
                                     DebugUiCallback drawCallback,
                                     DebugUiCallback shutdownCallback,
                                     void *userData)
{
    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }

    m_debugUiInitCallback = initCallback;
    m_debugUiDrawCallback = drawCallback;
    m_debugUiShutdownCallback = shutdownCallback;
    m_debugUiUserData = userData;
}

PS2Runtime::~PS2Runtime()
{
    try
    {
        requestStop();
        // Queued VIF1/VU1 work (PS2X_VU1_ASYNC) calls into m_vu1 and m_gs: finish it while they exist.
        ps2vif1async::shutdown(&m_memory);
        m_iopSubsystem.reset();
        m_iopHost.reset();
#if defined(PLATFORM_VITA)
        m_audioBackend.stopAll();
        m_audioBackend.setAudioReady(false);
#else
        if (IsAudioDeviceReady())
        {
            CloseAudioDevice();
            m_audioBackend.setAudioReady(false);
        }
#endif
        if (m_debugUiInitialized && m_debugUiShutdownCallback)
        {
            m_debugUiShutdownCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = false;
        }

        if (IsWindowReady())
        {
            CloseWindow();
        }

        m_loadedModules.clear();
    }
    catch (const std::exception &e)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "[~PS2Runtime] cleanup exception: unknown" << std::endl;
    }
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModule(std::string_view path, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModule(path, arguments, argumentSize);
}

ps2x::iop::ModuleLoadResult PS2Runtime::loadIopModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->loadModuleBuffer(guestAddress, arguments, argumentSize);
}

bool PS2Runtime::stopIopModule(int32_t moduleId, int32_t *result)
{
    auto scope = m_iopHost->enterCall(nullptr, m_memory.getRDRAM());
    return m_iopSubsystem->stopModule(moduleId, result);
}

ps2x::iop::RpcAbi PS2Runtime::selectIopRpcAbi(const ps2x::iop::RpcAbiRequest &request) const
{
    return m_iopSubsystem->selectRpcAbi(request);
}

int32_t PS2Runtime::findIopModuleByAddress(uint32_t iopAddress) const noexcept
{
    return m_iopSubsystem->findModuleByAddress(iopAddress);
}

bool PS2Runtime::canBindIopRpc(uint32_t sid) const noexcept
{
    return m_iopSubsystem->canBindRpc(sid);
}

ps2x::iop::RpcResult PS2Runtime::handleIopRpc(uint8_t *rdram, R5900Context *ctx, ps2x::iop::RpcRequest request)
{
    auto scope = m_iopHost->enterCall(ctx, rdram);
    request.callToken = scope.token();
    return m_iopSubsystem->handleRpc(request);
}

void PS2Runtime::notifyIopSifTransfer(uint8_t *rdram, const ps2x::iop::SifTransfer &transfer)
{
    auto scope = m_iopHost->enterCall(nullptr, rdram);
    m_iopSubsystem->onSifTransfer(transfer);
}

void PS2Runtime::advanceIopEeCycles(uint64_t eeCycles) noexcept
{
    m_iopSubsystem->runEeCycles(eeCycles);
}

void PS2Runtime::resetIop()
{
    m_iopSubsystem->reset();
}

ps2x::iop::DebugSnapshot PS2Runtime::iopDebugSnapshot() const
{
    return m_iopSubsystem->debugSnapshot();
}

uint32_t PS2Runtime::allocateIopMemory(uint32_t size, uint32_t alignment)
{
    return m_iopSubsystem ? m_iopSubsystem->allocateMemory(size, alignment) : 0u;
}

bool PS2Runtime::freeIopMemory(uint32_t address)
{
    return m_iopSubsystem && m_iopSubsystem->freeMemory(address);
}

bool PS2Runtime::readIopMemory(uint32_t address, void *destination, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->readMemory(address, destination, size);
}

bool PS2Runtime::writeIopMemory(uint32_t address, const void *source, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->writeMemory(address, source, size);
}

bool PS2Runtime::zeroIopMemory(uint32_t address, size_t size)
{
    return m_iopSubsystem && m_iopSubsystem->zeroMemory(address, size);
}

bool PS2Runtime::isIopMemoryRange(uint32_t address, size_t size) const
{
    return m_iopSubsystem && m_iopSubsystem->isMemoryRange(address, size);
}

bool PS2Runtime::syncCoreSubsystems()
{
    uint8_t *const rdram = m_memory.getRDRAM();
    uint8_t *const gsVram = m_memory.getGSVRAM();
    if (!rdram || !gsVram)
    {
        return false;
    }

    if (m_boundRdram == rdram && m_boundGSVram == gsVram)
    {
        return true;
    }

    m_gs.init(gsVram, static_cast<uint32_t>(PS2_GS_VRAM_SIZE), &m_memory.gs());
    m_gifArbiter.setProcessPacketFn([this](const uint8_t *data, uint32_t size)
                                    {
                                        EeProfileScope eeProfile(ps2x_eeprof::kGif);
                                        m_gs.processGIFPacket(data, size);
                                    });
    m_memory.setGifArbiter(&m_gifArbiter);
    // PS2X_VU1_ASYNC: the kick-time FBRST is read here on the EE thread; the VIF1 worker gets it with the job.
    ps2vif1async::setFbrstProvider(&m_memory, [this]() -> uint32_t
                                   {
                                       R5900Context *cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
                                       return (cpuContext ? cpuContext : &m_cpuContext)->vu0_fbrst; });
    // VU1 runs on the EE thread, or on the VIF1 worker (PS2X_VU1_ASYNC). The worker never touches scheduler
    // state: it uses the FBRST captured at kick time, and only runs kicks with FBRST.DE1/TE1 clear, so there
    // are no D/T stop bits to report into VPU_STAT.
    auto runVu1 = [this](bool resume, uint32_t startPC, uint32_t top, uint32_t itop)
    {
        R5900Context *cpuContext = nullptr;
        uint32_t fbrst = 0u;
        if (ps2vif1async::onWorker())
        {
            fbrst = ps2vif1async::currentJobFbrst();
        }
        else
        {
            cpuContext = m_eeScheduler ? m_eeScheduler->currentContext() : nullptr;
            if (!cpuContext)
            {
                cpuContext = &m_cpuContext;
            }
            fbrst = cpuContext->vu0_fbrst;
        }
        m_vu1.state().dBitEnabled = (fbrst & (1u << 10)) != 0u;
        m_vu1.state().tBitEnabled = (fbrst & (1u << 11)) != 0u;
        {
            EeProfileScope eeProfile(ps2x_eeprof::kVu1);
            if (resume)
                m_vu1.resume(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                             m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                             m_gs, &m_memory, top, itop, g_vu1Budget);
            else
                m_vu1.execute(m_memory.getVU1Code(), PS2_VU1_CODE_SIZE,
                              m_memory.getVU1Data(), PS2_VU1_DATA_SIZE,
                              m_gs, &m_memory, startPC, top, itop, g_vu1Budget);
        }
        if (cpuContext)
        {
            cpuContext->vu0_vpu_stat =
                (cpuContext->vu0_vpu_stat & ~0x0600u) |
                (m_vu1.state().stoppedByD ? 0x0200u : 0u) |
                (m_vu1.state().stoppedByT ? 0x0400u : 0u);
        }
    };
    m_memory.setVu1MscalCallback([runVu1](uint32_t startPC, uint32_t top, uint32_t itop)
                                 { runVu1(false, startPC, top, itop); });
    m_memory.setVu1MscntCallback([runVu1](uint32_t top, uint32_t itop)
                                 { runVu1(true, 0u, top, itop); });
    resetIop();
    m_vu0.reset();
    m_vu1.reset();

    m_boundRdram = rdram;
    m_boundGSVram = gsVram;
    return true;
}

bool PS2Runtime::initialize(const char *title)
{
    try
    {
        if (!m_memory.initialize())
        {
            std::cerr << "Failed to initialize PS2 memory" << std::endl;
            return false;
        }

        if (!syncCoreSubsystems())
        {
            std::cerr << "Failed to bind runtime core subsystems" << std::endl;
            return false;
        }
#if defined(PLATFORM_VITA)
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title); // raylib vita does not support audio
#else
        // An unattended test (see PS2X_PAD_SCRIPT_ONLY in ps2_pad.cpp) must not take the keyboard from another program.
        const char *scriptOnly = std::getenv("PS2X_PAD_SCRIPT_ONLY");
        SetConfigFlags(FLAG_WINDOW_RESIZABLE | (scriptOnly && scriptOnly[0] == '1' ? FLAG_WINDOW_UNFOCUSED : 0));
        InitWindow(HOST_WINDOW_WIDTH, HOST_WINDOW_HEIGHT, title);
        InitAudioDevice();
        m_audioBackend.setAudioReady(IsAudioDeviceReady());
#endif
        // raylib's default exit key is KEY_ESCAPE, which makes WindowShouldClose()
        // return true when the player presses Esc (games use Esc / Start mappings).
        // Disable the exit key; the window close button still sets WindowShouldClose().
        SetExitKey(KEY_NULL);
        SetTargetFPS(60);
        if (m_debugUiInitCallback)
        {
            m_debugUiInitCallback(*this, m_debugUiUserData);
            m_debugUiInitialized = true;
        }

        return true;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Failed to initialize PS2 runtime: " << e.what() << std::endl;
    }
    catch (...)
    {
        std::cerr << "Failed to initialize PS2 runtime: unknown exception" << std::endl;
    }

    return false;
}

bool PS2Runtime::loadELF(const std::string &elfPath)
{
    configureIoPathsFromElf(elfPath);

    std::ifstream file(elfPath, std::ios::binary);
    if (!file)
    {
        std::cerr << "Failed to open ELF file: " << elfPath << std::endl;
        return false;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff fileSize = file.tellg();
    if (fileSize < static_cast<std::streamoff>(sizeof(ElfHeader)))
    {
        std::cerr << "ELF file is too small: " << elfPath << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);

    ElfHeader header{};
    if (!file.read(reinterpret_cast<char *>(&header), sizeof(header)))
    {
        std::cerr << "Failed to read ELF header from: " << elfPath << std::endl;
        return false;
    }

    if (header.magic != ELF_MAGIC)
    {
        std::cerr << "Invalid ELF magic number" << std::endl;
        return false;
    }

    if (header.elf_class != 1u || header.endianness != 1u)
    {
        std::cerr << "Unsupported ELF format (expected 32-bit little-endian)." << std::endl;
        return false;
    }

    if (header.machine != EM_MIPS || header.type != ET_EXEC)
    {
        std::cerr << "Not a MIPS executable ELF file" << std::endl;
        return false;
    }

    if (header.phnum != 0u && header.phentsize < sizeof(ProgramHeader))
    {
        std::cerr << "Unsupported ELF program-header entry size: " << header.phentsize << std::endl;
        return false;
    }

    const uint64_t programHeaderTableEnd =
        static_cast<uint64_t>(header.phoff) +
        static_cast<uint64_t>(header.phnum) * static_cast<uint64_t>(header.phentsize);
    if (programHeaderTableEnd > static_cast<uint64_t>(fileSize))
    {
        std::cerr << "ELF program-header table is out of range." << std::endl;
        return false;
    }

    m_cpuContext.pc = header.entry;
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);

    uint32_t maxLoadedRdramEnd = kGuestHeapDefaultBase;
    uint32_t moduleBase = std::numeric_limits<uint32_t>::max();
    uint32_t moduleEnd = 0u;
    bool loadedAnySegment = false;

    for (uint16_t i = 0; i < header.phnum; i++)
    {
        const uint64_t phOffset =
            static_cast<uint64_t>(header.phoff) +
            static_cast<uint64_t>(i) * static_cast<uint64_t>(header.phentsize);
        if (phOffset + sizeof(ProgramHeader) > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF program header " << i << " is out of range." << std::endl;
            return false;
        }

        ProgramHeader ph{};
        file.seekg(static_cast<std::streamoff>(phOffset), std::ios::beg);
        if (!file.read(reinterpret_cast<char *>(&ph), sizeof(ph)))
        {
            std::cerr << "Failed to read ELF program header " << i << std::endl;
            return false;
        }

        if (ph.type != PT_LOAD || ph.memsz == 0u)
        {
            continue;
        }

        if (ph.filesz > ph.memsz)
        {
            std::cerr << "ELF segment " << i << " has filesz > memsz." << std::endl;
            return false;
        }

        const uint64_t segmentFileEnd = static_cast<uint64_t>(ph.offset) + static_cast<uint64_t>(ph.filesz);
        if (segmentFileEnd > static_cast<uint64_t>(fileSize))
        {
            std::cerr << "ELF segment " << i << " exceeds file bounds." << std::endl;
            return false;
        }

        const bool scratch =
            ph.vaddr >= PS2_SCRATCHPAD_BASE &&
            ph.vaddr < (PS2_SCRATCHPAD_BASE + PS2_SCRATCHPAD_SIZE);

        uint32_t physAddr = 0u;
        try
        {
            physAddr = m_memory.translateAddress(ph.vaddr);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Failed to translate ELF segment " << i
                      << " virtual address 0x" << std::hex << ph.vaddr
                      << std::dec << ": " << e.what() << std::endl;
            return false;
        }
        const uint64_t regionSize = scratch ? static_cast<uint64_t>(PS2_SCRATCHPAD_SIZE)
                                            : static_cast<uint64_t>(PS2_RAM_SIZE);
        const uint64_t segmentMemEnd = static_cast<uint64_t>(physAddr) + static_cast<uint64_t>(ph.memsz);
        if (segmentMemEnd > regionSize)
        {
            std::cerr << "ELF segment " << i << " exceeds "
                      << (scratch ? "scratchpad" : "RDRAM")
                      << " bounds (vaddr=0x" << std::hex << ph.vaddr
                      << " memsz=0x" << ph.memsz << std::dec << ")." << std::endl;
            return false;
        }

        uint8_t *destBase = scratch ? m_memory.getScratchpad() : m_memory.getRDRAM();
        if (!destBase)
        {
            std::cerr << "ELF segment " << i << " has no destination memory backing." << std::endl;
            return false;
        }

        uint8_t *dest = destBase + physAddr;
        if (ph.filesz > 0u)
        {
            file.seekg(static_cast<std::streamoff>(ph.offset), std::ios::beg);
            if (!file.read(reinterpret_cast<char *>(dest), ph.filesz))
            {
                std::cerr << "Failed to read ELF segment " << i << " payload." << std::endl;
                return false;
            }
        }

        if (ph.memsz > ph.filesz)
        {
            std::memset(dest + ph.filesz, 0, ph.memsz - ph.filesz);
        }

        RUNTIME_LOG("Loading segment: 0x" << std::hex << ph.vaddr
                                          << " - 0x" << (static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz))
                                          << " (filesz: 0x" << ph.filesz
                                          << ", memsz: 0x" << ph.memsz << ")"
                                          << std::dec << std::endl);

        if (!scratch)
        {
            maxLoadedRdramEnd = std::max(maxLoadedRdramEnd, static_cast<uint32_t>(segmentMemEnd));
            if (!ps2_guest_layout::legacyHigh() && ph.memsz != 0u &&
                physAddr < ps2_guest_layout::kLowAreaEnd && segmentMemEnd > ps2_guest_layout::kLowAreaBase)
            {
                std::cerr << "[runtime] ELF segment " << i << " (0x" << std::hex << physAddr << "-0x" << segmentMemEnd
                          << ") overlaps the runtime low area 0x" << ps2_guest_layout::kLowAreaBase << "-0x"
                          << ps2_guest_layout::kLowAreaEnd << std::dec
                          << "; falling back to the legacy high layout (pools/callback stacks at 0x01F00000)" << std::endl;
                ps2_guest_layout::forceLegacyHigh();
            }
        }

        if (ph.flags & 0x1u) // PF_X
        {
            const uint64_t execEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.filesz);
            if (execEnd <= std::numeric_limits<uint32_t>::max())
            {
                m_memory.registerCodeRegion(ph.vaddr, static_cast<uint32_t>(execEnd));
            }
        }

        loadedAnySegment = true;
        moduleBase = std::min(moduleBase, ph.vaddr);
        const uint64_t segmentVirtualEnd = static_cast<uint64_t>(ph.vaddr) + static_cast<uint64_t>(ph.memsz);
        const uint32_t clampedVirtualEnd =
            (segmentVirtualEnd > std::numeric_limits<uint32_t>::max())
                ? std::numeric_limits<uint32_t>::max()
                : static_cast<uint32_t>(segmentVirtualEnd);
        moduleEnd = std::max(moduleEnd, clampedVirtualEnd);
    }

    if (!loadedAnySegment)
    {
        std::cerr << "ELF contains no loadable PT_LOAD segments." << std::endl;
        return false;
    }

    if (maxLoadedRdramEnd > PS2_RAM_SIZE)
    {
        maxLoadedRdramEnd = PS2_RAM_SIZE;
    }

    const uint32_t paddedEnd = (maxLoadedRdramEnd > (PS2_RAM_SIZE - kGuestHeapSafetyPad))
                                   ? PS2_RAM_SIZE
                                   : (maxLoadedRdramEnd + kGuestHeapSafetyPad);
    const uint32_t suggestedHeapBase = alignGuestHeapValue(paddedEnd, kGuestHeapDefaultAlignment);
    {
        std::lock_guard<std::mutex> lock(m_guestHeapMutex);
        if (!m_guestHeapConfigured)
        {
            const uint32_t hardLimit = std::min(kGuestHeapHardLimit(), PS2_RAM_SIZE);
            m_guestHeapSuggestedBase = std::min(suggestedHeapBase, hardLimit);
            m_guestHeapBase = m_guestHeapSuggestedBase;
            m_guestHeapEnd = m_guestHeapSuggestedBase;
            m_guestHeapLimit = hardLimit;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
        if (ps2_guest_layout::legacyHigh())
        {
            // Floor above the fixed RPC/TLS/boot pools (0x01F00000-0x01F31000). It used to be 0x01F00000,
            // so the 50th callback stack silently overwrote the pools.
            m_asyncCallbackStackFloor = std::min(std::max(ps2_guest_layout::kHighStackFloor, suggestedHeapBase), PS2_RAM_SIZE);
            m_asyncCallbackStackTop = PS2_RAM_SIZE;
        }
        else
        {
            m_asyncCallbackStackFloor = ps2_guest_layout::kLowStackFloor;
            m_asyncCallbackStackTop = ps2_guest_layout::kLowStackTop;
        }
        std::cerr << "[runtime] guest layout: " << (ps2_guest_layout::legacyHigh() ? "legacy-high" : "low")
                  << " pools=0x" << std::hex << ps2_guest_layout::poolsBase()
                  << " callback stacks=0x" << m_asyncCallbackStackFloor << "-0x" << m_asyncCallbackStackTop
                  << " heap limit=0x" << std::min(kGuestHeapHardLimit(), PS2_RAM_SIZE) << std::dec << std::endl;
    }

    LoadedModule module;
    module.name = elfPath.substr(elfPath.find_last_of("/\\") + 1);
    module.baseAddress = (moduleBase == std::numeric_limits<uint32_t>::max()) ? 0x00100000u : moduleBase;
    module.size = (moduleEnd > module.baseAddress) ? static_cast<size_t>(moduleEnd - module.baseAddress) : 0u;
    module.active = true;

    m_loadedModules.push_back(module);

    uint32_t elfCrc32 = 0u;
    const bool elfCrc32Valid = computeFileCrc32(elfPath, elfCrc32);
    if (!elfCrc32Valid)
    {
        std::cerr << "[ps2xIOP] failed to compute ELF CRC32 for '" << elfPath << "'" << std::endl;
    }
    ps2x::iop::GameIdentity identity;
    identity.elfName = module.name;
    identity.entryPoint = m_cpuContext.pc;
    identity.crc32 = elfCrc32;
    std::string romError;
    if (!m_romDevice.configure(identity, &romError))
    {
        std::cerr << "[ROM0] failed to configure profile: " << romError << std::endl;
        return false;
    }

    m_iopSubsystem->reset();

    ps2_game_overrides::applyMatching(*this,
                                      elfPath,
                                      m_cpuContext.pc,
                                      elfCrc32,
                                      elfCrc32Valid);

    RUNTIME_LOG("ELF file loaded successfully. Entry point: 0x" << std::hex << m_cpuContext.pc << std::dec);
    return true;
}

const PS2Runtime::IoPaths &PS2Runtime::getIoPaths()
{
    return runtimeIoPaths();
}

void PS2Runtime::setIoPaths(const IoPaths &paths)
{
    IoPaths normalized = paths;
    normalized.elfPath = normalizeAbsolutePath(normalized.elfPath);
    normalized.elfDirectory = normalizeAbsolutePath(normalized.elfDirectory);
    normalized.hostRoot = normalizeAbsolutePath(normalized.hostRoot);
    normalized.cdRoot = normalizeAbsolutePath(normalized.cdRoot);
    normalized.mcRoot = normalizeAbsolutePath(normalized.mcRoot);
    normalized.cdImage = normalizeAbsolutePath(normalized.cdImage);

    if (normalized.elfDirectory.empty() && !normalized.elfPath.empty())
    {
        normalized.elfDirectory = normalized.elfPath.parent_path();
    }

    if (normalized.hostRoot.empty())
    {
        normalized.hostRoot = normalized.elfDirectory;
    }
    if (normalized.cdRoot.empty())
    {
        normalized.cdRoot = normalized.elfDirectory;
    }
    if (normalized.mcRoot.empty())
    {
        normalized.mcRoot = ps2_mc_root::resolve(normalized.elfDirectory / "mc0").path;
    }

    runtimeIoPaths() = normalized;
}

void PS2Runtime::configureIoPathsFromElf(const std::string &elfPath)
{
    IoPaths paths = runtimeIoPaths();
    paths.elfPath = normalizeAbsolutePath(std::filesystem::path(elfPath));
    if (!paths.elfPath.empty())
    {
        paths.elfDirectory = paths.elfPath.parent_path();
    }

    if (!paths.elfDirectory.empty())
    {
        paths.hostRoot = paths.elfDirectory;
        paths.cdRoot = paths.elfDirectory;
        // PS2X_MC0_DIR > <Documents>\GTA San Andreas User Files\PS2 > <ELF dir>\mc0 (see runtime/ps2_mc_root.h).
        const ps2_mc_root::Resolution mc = ps2_mc_root::resolve(paths.elfDirectory / "mc0");
        paths.mcRoot = mc.path;
        std::cerr << "[mc] mc0 = " << ps2_mc_root::displayString(mc.path)
                  << " (" << ps2_mc_root::sourceName(mc.source) << ")" << std::endl;
    }

    setIoPaths(paths);
}

namespace
{
    bool generatedFunctionTableSlot(uint32_t address, uint32_t &slot)
    {
        if ((address & 3u) != 0u || g_ps2RecompiledFunctionTableSlotCount == 0u)
        {
            return false;
        }

        if (address < g_ps2RecompiledFunctionTableBase || address >= g_ps2RecompiledFunctionTableEnd)
        {
            return false;
        }

        const uint32_t offset = address - g_ps2RecompiledFunctionTableBase;
        slot = offset >> 2;
        return slot < g_ps2RecompiledFunctionTableSlotCount;
    }
}

bool PS2Runtime::replaceFunction(uint32_t address, RecompiledFunction func)
{
    uint32_t slot = 0u;
    if (!generatedFunctionTableSlot(address, slot))
    {
        std::cerr << "[function-table] cannot replace guest PC 0x" << std::hex << address
                  << ": outside generated dense table [0x" << g_ps2RecompiledFunctionTableBase
                  << ", 0x" << g_ps2RecompiledFunctionTableEnd << ")"
                  << std::dec << std::endl;
        return false;
    }

    g_ps2RecompiledFunctionTable[slot] = func;
    callSlot(address) = {};
    return true;
}

bool PS2Runtime::registerFunction(uint32_t address, RecompiledFunction func)
{
    return replaceFunction(address, func);
}

bool PS2Runtime::hasFunction(uint32_t address) const
{
    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot) && g_ps2RecompiledFunctionTable[slot] != nullptr)
    {
        return true;
    }
    return lookupOverlayFunction(address) != nullptr;
}

namespace
{
    struct OverlayWindowState
    {
        bool configured = false;
        uint32_t start = 0u;
        uint32_t end = 0u;
        uint32_t magic = 0u;
        uint32_t idOffset = 0u;
        std::unordered_map<uint32_t, std::vector<PS2Runtime::OverlayFunctionEntry>> tables;
    };

    OverlayWindowState &overlayWindowState()
    {
        static OverlayWindowState state;
        return state;
    }
}

void PS2Runtime::configureOverlayWindow(uint32_t start, uint32_t end, uint32_t magic, uint32_t idOffset)
{
    OverlayWindowState &state = overlayWindowState();
    state.configured = true;
    state.start = start;
    state.end = end;
    state.magic = magic;
    state.idOffset = idOffset;
}

void PS2Runtime::registerOverlayTable(uint32_t overlayId, const OverlayFunctionEntry *entries, size_t count)
{
    std::vector<OverlayFunctionEntry> table(entries, entries + count);
    std::sort(table.begin(), table.end(),
              [](const OverlayFunctionEntry &a, const OverlayFunctionEntry &b) { return a.pc < b.pc; });
    overlayWindowState().tables[overlayId] = std::move(table);
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupOverlayFunction(uint32_t address) const
{
    const OverlayWindowState &state = overlayWindowState();
    if (!state.configured || address < state.start || address >= state.end)
    {
        return nullptr;
    }

    const uint8_t *rdram = const_cast<PS2Memory &>(m_memory).getRDRAM();
    if (rdram == nullptr)
    {
        return nullptr;
    }

    uint32_t magic = 0u;
    uint32_t overlayId = 0u;
    std::memcpy(&magic, rdram + (state.start & 0x01FFFFFFu), sizeof(magic));
    std::memcpy(&overlayId, rdram + ((state.start + state.idOffset) & 0x01FFFFFFu), sizeof(overlayId));

    // Diagnostic only: report misses inside the configured overlay window.
    // Rate-limited to the first 32 misses process-wide. This function is const
    // and reached from hasFunction(), so the counter is a static atomic.
    const auto logMiss = [&](const char *reason) {
        static std::atomic<uint32_t> s_overlayMissLogs{0u};
        const uint32_t n = s_overlayMissLogs.fetch_add(1u, std::memory_order_relaxed);
        if (n >= 32u)
        {
            return;
        }
        const auto missIt = state.tables.find(overlayId);
        const bool hasTable = missIt != state.tables.end();
        std::cerr << "[overlay-window] miss pc=0x" << std::hex << address
                  << " magic=0x" << magic
                  << " expected=0x" << state.magic
                  << std::dec << " id=" << overlayId
                  << " table=" << (hasTable ? "yes" : "no")
                  << " entries=" << (hasTable ? missIt->second.size() : 0u)
                  << " reason=" << reason
                  << (n == 31u ? " (further misses suppressed)" : "")
                  << std::endl;
    };

    if (magic != state.magic)
    {
        logMiss("magic-mismatch");
        return nullptr;
    }

    const auto tableIt = state.tables.find(overlayId);
    if (tableIt == state.tables.end())
    {
        logMiss("no-table");
        return nullptr;
    }

    const auto &table = tableIt->second;
    const auto it = std::lower_bound(table.begin(), table.end(), address,
                                     [](const OverlayFunctionEntry &e, uint32_t pc) { return e.pc < pc; });
    if (it != table.end() && it->pc == address)
    {
        return it->fn;
    }
    logMiss("no-entry");
    return nullptr;
}

const char *describeGuestBranchKind(PS2Runtime::GuestBranchKind kind)
{
    switch (kind)
    {
    case PS2Runtime::GuestBranchKind::DirectJump:
        return "DirectJump";
    case PS2Runtime::GuestBranchKind::DirectCall:
        return "DirectCall";
    case PS2Runtime::GuestBranchKind::IndirectJump:
        return "IndirectJump";
    case PS2Runtime::GuestBranchKind::IndirectCall:
        return "IndirectCall";
    case PS2Runtime::GuestBranchKind::Return:
        return "Return";
    default:
        return "Unknown";
    }
}

PS2Runtime::RecompiledFunction PS2Runtime::lookupFunction(uint32_t address)
{
    pushDispatchPc(address);
    if (g_eeProfile)
        ps2x_eeprof::countLookup();
    {
        // PS2X_DISPATCH_PROFILE=1: every 5 s of host time, print the most-dispatched guest pcs.
        static const bool s_profile = std::getenv("PS2X_DISPATCH_PROFILE") != nullptr;
        if (s_profile)
        {
            static std::unordered_map<uint32_t, uint64_t> s_counts;
            static auto s_last = std::chrono::steady_clock::now();
            static uint64_t s_total = 0;
            ++s_counts[address];
            ++s_total;
            if ((s_total & 0xFFFu) == 0u)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - s_last >= std::chrono::seconds(5))
                {
                    s_last = now;
                    std::vector<std::pair<uint32_t, uint64_t>> top(s_counts.begin(), s_counts.end());
                    std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
                    std::cerr << "[dispatch-profile] total=" << s_total << " distinct=" << top.size() << " top:";
                    for (size_t i = 0; i < top.size() && i < 25u; ++i)
                        std::cerr << " 0x" << std::hex << top[i].first << std::dec << "=" << top[i].second;
                    std::cerr << std::endl;
                    s_counts.clear();
                    s_total = 0;
                }
            }
        }
    }

    uint32_t slot = 0u;
    if (generatedFunctionTableSlot(address, slot))
    {
        RecompiledFunction fn = g_ps2RecompiledFunctionTable[slot];
        if (fn != nullptr)
        {
            return fn;
        }
    }

    if (RecompiledFunction overlayFn = lookupOverlayFunction(address))
    {
        return overlayFn;
    }

    std::cerr << "Error: No exact recompiled function for guest PC 0x" << std::hex << address
              << " tableBase=0x" << g_ps2RecompiledFunctionTableBase
              << " tableEnd=0x" << g_ps2RecompiledFunctionTableEnd
              << " codeRegion=" << (m_memory.isCodeAddress(address) ? "yes" : "no")
              << " trace=" << formatDispatchHistory()
              << std::dec << std::endl;

    static RecompiledFunction missingFunction = [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t badPc = ctx->pc;
        runtime->reportMissingFunction(rdram,
                                       ctx,
                                       badPc,
                                       0u,
                                       PS2Runtime::GuestBranchKind::IndirectJump,
                                       "dispatch");
    };

    return missingFunction;
}

void PS2Runtime::setMissingFunctionPolicy(MissingFunctionPolicy policy)
{
    m_missingFunctionPolicy.store(static_cast<uint32_t>(policy), std::memory_order_release);
}

PS2Runtime::MissingFunctionPolicy PS2Runtime::missingFunctionPolicy() const
{
    return static_cast<MissingFunctionPolicy>(m_missingFunctionPolicy.load(std::memory_order_acquire));
}

void PS2Runtime::resetMissingFunctionReportOnce()
{
    m_missingFunctionReports.store(0u, std::memory_order_release);
}

void PS2Runtime::reportMissingFunction(uint8_t *rdram,
                                       R5900Context *ctx,
                                       uint32_t targetPc,
                                       uint32_t sourcePc,
                                       GuestBranchKind kind,
                                       const char *debugName)
{
    const MissingFunctionPolicy policy = missingFunctionPolicy();
    // One line per distinct failure is what a play log needs; a game that keeps hitting missing
    // targets after the first would otherwise hide every later one, so report the first few.
    constexpr uint32_t kMaxMissingFunctionReports = 16u;
    const uint32_t reportIndex = m_missingFunctionReports.fetch_add(1u, std::memory_order_acq_rel);
    const bool firstReport = reportIndex < kMaxMissingFunctionReports;
    const bool breakOnce = reportIndex == 0u;

    const uint32_t pc = ctx->pc;
    const uint32_t ra = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[31], 0));
    const uint32_t sp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[29], 0));
    const uint32_t gp = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[28], 0));
    const uint32_t a0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[4], 0));
    const uint32_t a1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[5], 0));
    const uint32_t a2 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[6], 0));
    const uint32_t a3 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[7], 0));
    const uint32_t s0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[16], 0));
    const uint32_t s1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[17], 0));
    const uint32_t v0 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[2], 0));
    const uint32_t v1 = static_cast<uint32_t>(_mm_extract_epi32(ctx->r[3], 0));

    auto readGuestU32At = [rdram](uint32_t addr, uint32_t &out) -> bool
    {
        // TODO this !rdram exist only because of test fix those test later
        if (!rdram || addr > PS2_RAM_SIZE - sizeof(uint32_t))
        {
            out = 0u;
            return false;
        }

        std::memcpy(&out, rdram + addr, sizeof(uint32_t));
        return true;
    };

    auto readGuestU32Offset = [&readGuestU32At](uint32_t base, uint32_t offset, uint32_t &out) -> bool
    {
        if (base > PS2_RAM_SIZE - sizeof(uint32_t) || offset > PS2_RAM_SIZE - sizeof(uint32_t) - base)
        {
            out = 0u;
            return false;
        }

        return readGuestU32At(base + offset, out);
    };

    uint32_t a0Word0 = 0u;
    uint32_t a0Word4 = 0u;
    uint32_t a0Word8 = 0u;
    uint32_t a0WordC = 0u;
    const bool a0Readable =
        readGuestU32Offset(a0, 0x00u, a0Word0) &&
        readGuestU32Offset(a0, 0x04u, a0Word4) &&
        readGuestU32Offset(a0, 0x08u, a0Word8) &&
        readGuestU32Offset(a0, 0x0cu, a0WordC);

    uint32_t s0Word0 = 0u;
    uint32_t s0Word4 = 0u;
    uint32_t s0Word8 = 0u;
    uint32_t s0WordC = 0u;
    const bool s0Readable =
        readGuestU32Offset(s0, 0x00u, s0Word0) &&
        readGuestU32Offset(s0, 0x04u, s0Word4) &&
        readGuestU32Offset(s0, 0x08u, s0Word8) &&
        readGuestU32Offset(s0, 0x0cu, s0WordC);

    uint32_t recordWord0 = 0u;
    uint32_t recordWord4 = 0u;
    uint32_t recordWord8 = 0u;
    uint32_t recordWordC = 0u;
    const bool recordReadable =
        s0Readable && s0Word4 != 0u &&
        readGuestU32Offset(s0Word4, 0x00u, recordWord0) &&
        readGuestU32Offset(s0Word4, 0x04u, recordWord4) &&
        readGuestU32Offset(s0Word4, 0x08u, recordWord8) &&
        readGuestU32Offset(s0Word4, 0x0cu, recordWordC);

    uint32_t vtableSlot0 = 0u;
    uint32_t vtableSlot4 = 0u;
    uint32_t vtableSlot8 = 0u;
    uint32_t vtableSlotC = 0u;
    const bool vtableReadable =
        a0Readable && a0Word0 != 0u &&
        readGuestU32Offset(a0Word0, 0x00u, vtableSlot0) &&
        readGuestU32Offset(a0Word0, 0x04u, vtableSlot4) &&
        readGuestU32Offset(a0Word0, 0x08u, vtableSlot8) &&
        readGuestU32Offset(a0Word0, 0x0cu, vtableSlotC);

    if (firstReport)
    {
        std::ostringstream oss;
        oss << "[guest-branch:missing-target] kind=" << describeGuestBranchKind(kind)
            << " op=" << (debugName ? debugName : "<unknown>")
            << " source=0x" << std::hex << sourcePc
            << " target=0x" << targetPc
            << " pc=0x" << pc
            << " ra=0x" << ra
            << " sp=0x" << sp
            << " gp=0x" << gp
            << " a0=0x" << a0
            << " a1=0x" << a1
            << " a2=0x" << a2
            << " a3=0x" << a3
            << " s0=0x" << s0
            << " s1=0x" << s1
            << " v0=0x" << v0
            << " v1=0x" << v1
            << " a0Readable=" << (a0Readable ? "yes" : "no")
            << " a0[0]=0x" << a0Word0
            << " a0[4]=0x" << a0Word4
            << " a0[8]=0x" << a0Word8
            << " a0[c]=0x" << a0WordC
            << " s0Readable=" << (s0Readable ? "yes" : "no")
            << " s0[0]=0x" << s0Word0
            << " s0[4]=0x" << s0Word4
            << " s0[8]=0x" << s0Word8
            << " s0[c]=0x" << s0WordC
            << " recordReadable=" << (recordReadable ? "yes" : "no")
            << " record[0]=0x" << recordWord0
            << " record[4]=0x" << recordWord4
            << " record[8]=0x" << recordWord8
            << " record[c]=0x" << recordWordC
            << " vtableReadable=" << (vtableReadable ? "yes" : "no")
            << " vtbl[0]=0x" << vtableSlot0
            << " vtbl[4]=0x" << vtableSlot4
            << " vtbl[8]=0x" << vtableSlot8
            << " vtbl[c]=0x" << vtableSlotC
            << " codeRegion=" << (m_memory.isCodeAddress(targetPc) ? "yes" : "no")
            << " policy=" << static_cast<uint32_t>(policy)
            << " trace=" << formatDispatchHistory()
            << std::dec;

        static std::mutex s_missingFunctionLogMutex;
        {
            std::lock_guard<std::mutex> lock(s_missingFunctionLogMutex);
            std::cerr << oss.str() << std::endl;
        }
    }

    if (breakOnce && policy == MissingFunctionPolicy::BreakOnce)
    {
#if defined(_MSC_VER)
        __debugbreak();
#endif // TODO others breakpoints
    }

    if (ctx)
    {
        ctx->pc = targetPc;
    }

    if (policy == MissingFunctionPolicy::Stop)
    {
        requestStop();
    }
}

// Set whenever generated code stops and unwinds its host call chain back to the EE scheduler (safe
// point, cross-function jump, return to an unexpected pc); cleared by the scheduler right before it
// enters guest code again. dispatchGuestBranch() uses it so that an unwind whose resume pc happens to
// equal the callee's entry pc (a recursive call interrupted at its own nested call) is not mistaken for
// a normal return. Without this, the caller resumed on the callee's stack frame (GTA SA CLOTHES octree:
// root 0x88F520 continued at 0x88F538 with the child's $sp and returned through a garbage $ra).
namespace ps2x_unwind
{
    bool g_guestUnwinding = false; // EE thread only, like the guest code itself
    void clear() noexcept { g_guestUnwinding = false; }
    void request() noexcept { g_guestUnwinding = true; }
    bool active() noexcept { return g_guestUnwinding; }
}

#if !defined(PS2X_GUEST_CALL_SHORT) // ps2_runtime.h without the short call: generated code comes here directly
#define dispatchGuestBranchLong dispatchGuestBranch
#else
// The usual call: a function of the main program that returns behind the call. Everything else goes the long way below, which
// does the same in the same order.
bool PS2Runtime::dispatchGuestCall(uint8_t *rdram, R5900Context *ctx, uint64_t targetAndReturnPc)
{
    const uint32_t targetPc = static_cast<uint32_t>(targetAndReturnPc);
    const uint32_t returnPc = static_cast<uint32_t>(targetAndReturnPc >> 32);
    // A target below the table or between two instructions gives a slot far beyond its end.
    CallSlot &known = callSlot(targetPc);
    RecompiledFunction targetFn = nullptr;
    if (known.pc == targetPc) [[likely]]
        targetFn = reinterpret_cast<RecompiledFunction>(reinterpret_cast<uintptr_t>(&callAnchor) + known.offset);
    else
    {
        const uint32_t tableSlot = std::rotr(targetPc - g_ps2RecompiledFunctionTableBase, 2);
        targetFn = tableSlot < g_ps2RecompiledFunctionTableSlotCount ? g_ps2RecompiledFunctionTable[tableSlot] : nullptr;
        const intptr_t offset = static_cast<intptr_t>(reinterpret_cast<uintptr_t>(targetFn) - reinterpret_cast<uintptr_t>(&callAnchor));
        if (targetFn != nullptr && offset == static_cast<int32_t>(offset))
            known = {targetPc, static_cast<int32_t>(offset)};
    }
    if (targetFn == nullptr || g_countLookups || !m_eeScheduler) [[unlikely]]
    {
        uint32_t instruction = 0u; // JAL or JALR, for the report of a missing function
        if (rdram != nullptr && returnPc - 8u <= PS2_RAM_SIZE - 4u)
            std::memcpy(&instruction, rdram + (returnPc - 8u), sizeof(instruction));
        const bool direct = (instruction >> 26) == 3u;
        return dispatchGuestBranchLong(rdram, ctx, targetPc, returnPc - 8u, returnPc,
                                       direct ? GuestBranchKind::DirectCall : GuestBranchKind::IndirectCall, direct ? "JAL" : "JALR");
    }

    ctx->pc = targetPc;
    if (m_eeScheduler->checkpointDue(EeScheduler::kGuestDispatchCycles)) [[unlikely]]
    {
        ps2x_unwind::g_guestUnwinding = true;
        if (g_unwindStats)
            noteUnwind('c', returnPc - 8u, targetPc);
        return false;
    }
    pushDispatchPc(targetPc);
    targetFn(rdram, ctx, this);

    if (ctx->pc == returnPc && !ps2x_unwind::g_guestUnwinding && !isStopRequested()) [[likely]]
        return true;
    if (isStopRequested() || ctx->pc == 0u || ps2x_unwind::g_guestUnwinding)
        return false;
    if (ctx->pc == targetPc) // a host stub that never sets pc
    {
        ctx->pc = returnPc;
        return true;
    }
    if (g_unwindStats)
        noteUnwind('r', returnPc - 8u, ctx->pc);
    ps2x_unwind::g_guestUnwinding = true;
    return false;
}
#endif

bool PS2Runtime::dispatchGuestBranchLong(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t targetPc,
                                         uint32_t sourcePc,
                                         uint32_t fallthroughPc,
                                         GuestBranchKind kind,
                                         const char *debugName)
{
    ctx->pc = targetPc;
    const bool isCall = (kind == GuestBranchKind::DirectCall || kind == GuestBranchKind::IndirectCall);

    // Every inter-function transfer is also a deterministic EE safe point.
    // Backward edges inside generated functions use eeCheckpointDue(), while
    // this charge bounds straight-line call chains that have no local loop.
    if (m_eeScheduler && m_eeScheduler->checkpointDue(EeScheduler::kGuestDispatchCycles))
    {
        ps2x_unwind::g_guestUnwinding = true;
        if (g_unwindStats)
            noteUnwind('c', sourcePc, targetPc);
        return false;
    }

    // The usual case, a function of the main program, needs one table read; hasFunction and lookupFunction below read it again.
    uint32_t tableSlot = 0u;
    RecompiledFunction targetFn = generatedFunctionTableSlot(targetPc, tableSlot) ? g_ps2RecompiledFunctionTable[tableSlot] : nullptr;

    if (!isCall)
    {
        if (targetFn == nullptr && !hasFunction(targetPc))
        {
            reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);
        }

        ctx->pc = targetPc;
        ps2x_unwind::g_guestUnwinding = true;
        if (g_unwindStats)
            noteUnwind('j', sourcePc, targetPc);
        return false;
    }

    if (targetFn == nullptr && !hasFunction(targetPc))
    {
        reportMissingFunction(rdram, ctx, targetPc, sourcePc, kind, debugName);

        const MissingFunctionPolicy policy = missingFunctionPolicy();

        if (policy == MissingFunctionPolicy::SkipCallDebug && isCall)
        {
            ctx->pc = fallthroughPc;
            return true;
        }

        if (policy == MissingFunctionPolicy::ContinueToTarget)
        {
            ctx->pc = targetPc;
            // if you need the app to keep open to open debug pannel change this to false
            return false;
        }

        return false;
    }

    if (targetFn == nullptr || g_countLookups)
        targetFn = lookupFunction(targetPc);
    else
        pushDispatchPc(targetPc);
    const uint32_t entryPc = ctx->pc;
    targetFn(rdram, ctx, this);

    if (isStopRequested() || ctx->pc == 0u)
    {
        return false;
    }

    // The callee unwound toward the scheduler: keep unwinding, whatever pc it left.
    if (ps2x_unwind::g_guestUnwinding)
    {
        // getenv once: it locks and scans the environment, and this path runs ~100k times a second.
        static const bool s_unwindStats = std::getenv("PS2X_UNWIND_STATS") != nullptr;
        static uint64_t s_unwinds = 0, s_sameEntry = 0;
        ++s_unwinds;
        if (ctx->pc == entryPc)
            ++s_sameEntry;
        if (s_unwindStats && (s_unwinds % 200000u) == 0u)
            std::cerr << "[unwind] total=" << s_unwinds << " pc==entry=" << s_sameEntry << " last pc=0x" << std::hex << ctx->pc
                      << " entry=0x" << entryPc << " from=0x" << sourcePc << std::dec << std::endl;
        return false;
    }

    // Host stubs that never set pc return with it unchanged.
    if (ctx->pc == entryPc)
    {
        ctx->pc = fallthroughPc;
    }

    if (ctx->pc != fallthroughPc)
    {
        ps2x_unwind::g_guestUnwinding = true;
        if (g_unwindStats)
            noteUnwind('r', sourcePc, ctx->pc);
        return false;
    }
    return true;
}

void PS2Runtime::SignalException(R5900Context *ctx, PS2Exception exception)
{
    if (exception == EXCEPTION_INTEGER_OVERFLOW)
    {
        HandleIntegerOverflow(ctx);
        return;
    }

    raiseCop0Exception(ctx, static_cast<uint32_t>(exception),
                       exception == EXCEPTION_TLB_REFILL);
}

void PS2Runtime::executeVU0Microprogram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    (void)rdram;

    uint8_t *const vu0Code = m_memory.getVU0Code();
    uint8_t *const vu0Data = m_memory.getVU0Data();
    const uint32_t startPC = address & ~0x7u;

    if (!vu0Code || !vu0Data || startPC + 8u > PS2_VU0_CODE_SIZE)
    {
        seedVu0IdleSuccess(ctx);
        return;
    }

    EeProfileScope eeProfile(ps2x_eeprof::kVu0);
    const uint32_t nativeMode = ps2vu::vu0NativeMode();
    const bool captured = ps2vu::capture::enabled() && ps2vu::capture::ofVu0();
    if (nativeMode == 1u && !captured && ps2vu::runVu0InPlace(*ctx, vu0Code, PS2_VU0_CODE_SIZE, startPC, m_memory.getVU0CodeGeneration()))
    {
        static const int s_ahead = []() { const char *e = std::getenv("PS2X_VU0_AHEAD"); return e && e[0] >= '0' && e[0] <= '2' ? e[0] - '0' : 1; }();
        if (startPC == 0x3A0u && s_ahead == 1)
            ps2vu::runVu0Ahead(*ctx, rdram, *this, true);
        else if (startPC == 0x3A0u && s_ahead == 2)
            ps2vu::compareVu0Ahead(*ctx, rdram, *this);
        return;
    }
    static VU1State s_native; // one guest thread runs at a time
    bool native = false;
    if (nativeMode != 0u && !captured)
    {
        copyVu0ContextToState(ctx, s_native);
        native = ps2vu::runVu0Native(s_native, vu0Code, PS2_VU0_CODE_SIZE, startPC, nullptr, m_memory.getVU0CodeGeneration());
        if (native && nativeMode == 1u)
        {
            copyVu0StateToContext(s_native, ctx);
            return;
        }
    }
    static R5900Context s_inPlace;
    bool inPlace = false;
    if (nativeMode == 2u)
    {
        s_inPlace = *ctx;
        inPlace = ps2vu::runVu0InPlace(s_inPlace, vu0Code, PS2_VU0_CODE_SIZE, startPC, m_memory.getVU0CodeGeneration());
    }
    m_vu0.reset();
    copyVu0ContextToState(ctx, m_vu0.state());
    m_vu0.execute(vu0Code, PS2_VU0_CODE_SIZE,
                  vu0Data, PS2_VU0_DATA_SIZE,
                  m_gs, &m_memory,
                  startPC, 0u, ctx->vu0_itop, 4096);
    if (native)
        ps2vu::compareVu0Runs(m_vu0.state(), s_native, startPC);
    copyVu0StateToContext(m_vu0.state(), ctx);
    if (nativeMode == 2u)
        ps2vu::compareVu0InPlace(*ctx, s_inPlace, inPlace);
}

void PS2Runtime::vu0StartMicroProgram(uint8_t *rdram, R5900Context *ctx, uint32_t address)
{
    // VCALLMS and VCALLMSR both route here.
    executeVU0Microprogram(rdram, ctx, address);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx)
{
    handleSyscall(rdram, ctx, 0);
}

void PS2Runtime::handleSyscall(uint8_t *rdram, R5900Context *ctx, uint32_t encodedSyscallId)
{
    if (ctx->in_delay_slot)
    {
        throw std::runtime_error("Attempted to execute a syscall inside a branch delay slot! "
                                 "This breaks the atomic basic block model and is structurally unsupported by the emulator.");
    }

    const uint32_t syscallId = (encodedSyscallId != 0u)
                                   ? encodedSyscallId
                                   : getRegU32(ctx, 3); // $v1 / $3 is the EE kernel syscall number

    if (ps2_syscalls::dispatchNumericSyscall(syscallId, rdram, ctx, this))
    {
        return;
    }

    // God help you
    ps2_syscalls::TODO(rdram, ctx, this, encodedSyscallId);
}

void PS2Runtime::handleBreak(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_BREAKPOINT);
}

void PS2Runtime::drainCompletedDmacHandlers(uint8_t *rdram)
{
    for (uint32_t cause : m_memory.consumeCompletedDmacCauses())
    {
        ps2_syscalls::dispatchDmacHandlersForCause(rdram, this, cause);
    }
}

void PS2Runtime::handleTrap(uint8_t *rdram, R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_TRAP);
}

void PS2Runtime::handleTLBR(uint8_t *rdram, R5900Context *ctx)
{
    uint32_t vpn = 0;
    uint32_t pfn = 0;
    uint32_t mask = 0;
    bool valid = false;

    const uint32_t index = ctx->cop0_index & 0x3Fu;
    if (!m_memory.tlbRead(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Preserve low ASID bits in EntryHi.
    ctx->cop0_entryhi = (ctx->cop0_entryhi & 0x00000FFFu) | (vpn & 0xFFFFF000u);
    ctx->cop0_entrylo0 = (ctx->cop0_entrylo0 & ~0x03FFFFC2u) |
                         ((pfn & 0x000FFFFFu) << 6) |
                         (valid ? 0x2u : 0u);
    ctx->cop0_pagemask = mask & 0x01FFE000u;
}

void PS2Runtime::handleTLBWI(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t index = ctx->cop0_index & 0x3Fu;
    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(index, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
    }
}

void PS2Runtime::handleTLBWR(uint8_t *rdram, R5900Context *ctx)
{
    const uint32_t entryCount = static_cast<uint32_t>(m_memory.tlbEntryCount());
    if (entryCount == 0)
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    const uint32_t wired = std::min(ctx->cop0_wired, entryCount - 1);
    uint32_t random = ctx->cop0_random % entryCount;
    if (random < wired)
    {
        random = wired;
    }

    const uint32_t vpn = ctx->cop0_entryhi & 0xFFFFF000u;
    const uint32_t pfn = (ctx->cop0_entrylo0 >> 6) & 0x000FFFFFu;
    const uint32_t mask = ctx->cop0_pagemask & 0x01FFE000u;
    const bool valid = (ctx->cop0_entrylo0 & 0x2u) != 0u;

    if (!m_memory.tlbWrite(random, vpn, pfn, mask, valid))
    {
        raiseCop0Exception(ctx, EXCEPTION_RESERVED_INSTRUCTION);
        return;
    }

    // Keep COP0 bookkeeping in sync with the selected slot.
    ctx->cop0_index = (ctx->cop0_index & ~0x3Fu) | (random & 0x3Fu);
    ctx->cop0_random = (random <= wired) ? (entryCount - 1) : (random - 1);
}

void PS2Runtime::handleTLBP(uint8_t *rdram, R5900Context *ctx)
{
    const int32_t index = m_memory.tlbProbe(ctx->cop0_entryhi & 0xFFFFF000u);
    if (index >= 0)
    {
        ctx->cop0_index = (ctx->cop0_index & ~0x8000003Fu) |
                          (static_cast<uint32_t>(index) & 0x3Fu);
    }
    else
    {
        // MIPS sets probe failure bit (P) in Index[31].
        ctx->cop0_index |= 0x80000000u;
    }
}

void PS2Runtime::clearLLBit(R5900Context *ctx)
{
    // LL/SC reservation is tracked separately from COP0 Status.
    ctx->llbit = 0;
    ctx->lladdr = 0;
}

uint32_t PS2Runtime::alignGuestHeapValue(uint32_t value, uint32_t alignment)
{
    if (alignment == 0)
    {
        return value;
    }

    const uint32_t mask = alignment - 1u;
    if (value > (std::numeric_limits<uint32_t>::max() - mask))
    {
        return std::numeric_limits<uint32_t>::max();
    }
    return (value + mask) & ~mask;
}

bool PS2Runtime::isGuestHeapAlignmentValid(uint32_t alignment)
{
    return alignment != 0u && (alignment & (alignment - 1u)) == 0u;
}

uint32_t PS2Runtime::normalizeGuestHeapAlignment(uint32_t alignment)
{
    if (!isGuestHeapAlignmentValid(alignment))
    {
        return kGuestHeapDefaultAlignment;
    }
    return std::max(alignment, kGuestHeapDefaultAlignment);
}

uint32_t PS2Runtime::clampGuestHeapBase(uint32_t guestBase) const
{
    uint32_t normalized = guestBase;
    if (normalized >= PS2_RAM_SIZE)
    {
        normalized &= PS2_RAM_MASK;
    }
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit(), PS2_RAM_SIZE);
    return std::min(normalized, hardLimit);
}

uint32_t PS2Runtime::clampGuestHeapLimit(uint32_t guestLimit) const
{
    const uint32_t hardLimit = std::min(kGuestHeapHardLimit(), PS2_RAM_SIZE);
    if (guestLimit == 0u || guestLimit > hardLimit)
    {
        return hardLimit;
    }
    return guestLimit;
}

void PS2Runtime::resetGuestHeapLocked(uint32_t guestBase, uint32_t guestLimit)
{
    uint32_t base = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    uint32_t limit = clampGuestHeapLimit(guestLimit);
    if (base == 0u)
    {
        const uint32_t fallbackBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
        base = alignGuestHeapValue(clampGuestHeapBase(fallbackBase), kGuestHeapDefaultAlignment);
    }

    if (limit <= base)
    {
        base = alignGuestHeapValue(clampGuestHeapBase(m_guestHeapSuggestedBase), kGuestHeapDefaultAlignment);
        limit = clampGuestHeapLimit(0u);
    }

    if (limit <= base)
    {
        base = 0u;
        limit = 0u;
    }

    m_guestHeapBlocks.clear();
    if (limit > base)
    {
        m_guestHeapBlocks.push_back({base, limit - base, true});
    }

    m_guestHeapBase = base;
    m_guestHeapEnd = base;
    m_guestHeapLimit = limit;
    m_guestHeapConfigured = true;
}

void PS2Runtime::ensureGuestHeapInitializedLocked()
{
    if (m_guestHeapConfigured)
    {
        return;
    }

    const uint32_t suggested = (m_guestHeapSuggestedBase == 0u) ? kGuestHeapDefaultBase : m_guestHeapSuggestedBase;
    resetGuestHeapLocked(suggested, clampGuestHeapLimit(0u));
}

int32_t PS2Runtime::findGuestHeapBlockIndexLocked(uint32_t guestAddr) const
{
    const uint32_t normalizedAddr = guestAddr & PS2_RAM_MASK;
    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock &block = m_guestHeapBlocks[i];
        if (!block.free && block.addr == normalizedAddr)
        {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint32_t PS2Runtime::allocateGuestBlockLocked(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    if (size > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    for (size_t i = 0; i < m_guestHeapBlocks.size(); ++i)
    {
        const GuestHeapBlock block = m_guestHeapBlocks[i];
        if (!block.free)
        {
            continue;
        }

        const uint64_t blockStart = block.addr;
        const uint64_t blockEnd = blockStart + static_cast<uint64_t>(block.size);
        const uint32_t alignedAddr = alignGuestHeapValue(block.addr, normalizedAlignment);
        if (alignedAddr < block.addr)
        {
            continue;
        }

        const uint64_t alignedStart = alignedAddr;
        if (alignedStart > blockEnd)
        {
            continue;
        }

        const uint64_t allocEnd = alignedStart + static_cast<uint64_t>(allocSize);
        if (allocEnd > blockEnd)
        {
            continue;
        }

        const uint32_t prefixSize = static_cast<uint32_t>(alignedStart - blockStart);
        const uint32_t suffixSize = static_cast<uint32_t>(blockEnd - allocEnd);

        std::vector<GuestHeapBlock> replacement;
        replacement.reserve(3);
        if (prefixSize > 0u)
        {
            replacement.push_back({block.addr, prefixSize, true});
        }
        replacement.push_back({alignedAddr, allocSize, false});
        if (suffixSize > 0u)
        {
            replacement.push_back({static_cast<uint32_t>(allocEnd), suffixSize, true});
        }

        m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
        m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i),
                                 replacement.begin(),
                                 replacement.end());

        m_guestHeapEnd = std::max(m_guestHeapEnd, static_cast<uint32_t>(allocEnd));
        return alignedAddr;
    }

    return 0u;
}

void PS2Runtime::coalesceGuestHeapLocked()
{
    if (m_guestHeapBlocks.empty())
    {
        return;
    }

    size_t i = 1;
    while (i < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &prev = m_guestHeapBlocks[i - 1];
        GuestHeapBlock &curr = m_guestHeapBlocks[i];
        const uint64_t prevEnd = static_cast<uint64_t>(prev.addr) + static_cast<uint64_t>(prev.size);
        if (prev.free && curr.free && prevEnd == curr.addr)
        {
            prev.size += curr.size;
            m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void PS2Runtime::freeGuestBlockLocked(uint32_t guestAddr)
{
    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return;
    }

    m_guestHeapBlocks[static_cast<size_t>(index)].free = true;
    coalesceGuestHeapLocked();
}

void PS2Runtime::configureGuestHeap(uint32_t guestBase, uint32_t guestLimit)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    uint32_t normalizedBase = alignGuestHeapValue(clampGuestHeapBase(guestBase), kGuestHeapDefaultAlignment);
    if (normalizedBase == 0u)
    {
        normalizedBase = (m_guestHeapSuggestedBase != 0u) ? m_guestHeapSuggestedBase : kGuestHeapDefaultBase;
    }
    m_guestHeapSuggestedBase = normalizedBase;
    resetGuestHeapLocked(normalizedBase, guestLimit);
}

uint32_t PS2Runtime::guestMalloc(uint32_t size, uint32_t alignment)
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    return allocateGuestBlockLocked(size, alignment);
}

uint32_t PS2Runtime::guestCalloc(uint32_t count, uint32_t size, uint32_t alignment)
{
    if (count == 0u || size == 0u)
    {
        return 0u;
    }
    if (count > (std::numeric_limits<uint32_t>::max() / size))
    {
        return 0u;
    }

    const uint32_t totalSize = count * size;
    const uint32_t guestAddr = guestMalloc(totalSize, alignment);
    if (guestAddr != 0u)
    {
        uint8_t *rdram = m_memory.getRDRAM();
        if (rdram)
        {
            uint32_t physAddr = guestAddr & PS2_RAM_MASK;
            if (physAddr + totalSize <= PS2_RAM_SIZE)
                std::memset(rdram + physAddr, 0, totalSize);
        }
    }

    return guestAddr;
}

uint32_t PS2Runtime::guestRealloc(uint32_t guestAddr, uint32_t newSize, uint32_t alignment)
{
    if (guestAddr == 0u)
    {
        return guestMalloc(newSize, alignment);
    }
    if (newSize == 0u)
    {
        guestFree(guestAddr);
        return 0u;
    }

    if (newSize > (std::numeric_limits<uint32_t>::max() - (kGuestHeapDefaultAlignment - 1u)))
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t requestedSize = alignGuestHeapValue(newSize, kGuestHeapDefaultAlignment);

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();

    const int32_t index = findGuestHeapBlockIndexLocked(guestAddr);
    if (index < 0)
    {
        return 0u;
    }

    const size_t blockIndex = static_cast<size_t>(index);
    const uint32_t oldAddr = m_guestHeapBlocks[blockIndex].addr;
    const uint32_t oldSize = m_guestHeapBlocks[blockIndex].size;

    if (requestedSize <= oldSize)
    {
        if (requestedSize < oldSize)
        {
            const uint32_t tailAddr = oldAddr + requestedSize;
            const uint32_t tailSize = oldSize - requestedSize;
            m_guestHeapBlocks[blockIndex].size = requestedSize;
            m_guestHeapBlocks.insert(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u),
                                     GuestHeapBlock{tailAddr, tailSize, true});
            coalesceGuestHeapLocked();
        }
        return oldAddr;
    }

    if (blockIndex + 1u < m_guestHeapBlocks.size())
    {
        GuestHeapBlock &next = m_guestHeapBlocks[blockIndex + 1u];
        const uint64_t blockEnd = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].addr) +
                                  static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size);
        if (next.free && blockEnd == next.addr)
        {
            const uint64_t combined = static_cast<uint64_t>(m_guestHeapBlocks[blockIndex].size) +
                                      static_cast<uint64_t>(next.size);
            if (combined >= requestedSize)
            {
                const uint32_t extraNeeded = requestedSize - m_guestHeapBlocks[blockIndex].size;
                m_guestHeapBlocks[blockIndex].size = requestedSize;
                if (next.size == extraNeeded)
                {
                    m_guestHeapBlocks.erase(m_guestHeapBlocks.begin() + static_cast<std::ptrdiff_t>(blockIndex + 1u));
                }
                else
                {
                    next.addr += extraNeeded;
                    next.size -= extraNeeded;
                }
                m_guestHeapEnd = std::max(m_guestHeapEnd, oldAddr + requestedSize);
                return oldAddr;
            }
        }
    }

    const uint32_t newAddr = allocateGuestBlockLocked(newSize, normalizedAlignment);
    if (newAddr == 0u)
    {
        return 0u;
    }

    uint8_t *rdram = m_memory.getRDRAM();
    if (rdram)
    {
        const uint32_t copyBytes = std::min(oldSize, newSize);
        uint32_t dstPhys = newAddr & PS2_RAM_MASK;
        uint32_t srcPhys = oldAddr & PS2_RAM_MASK;
        if (dstPhys + copyBytes <= PS2_RAM_SIZE && srcPhys + copyBytes <= PS2_RAM_SIZE)
            std::memmove(rdram + dstPhys, rdram + srcPhys, copyBytes);
    }

    freeGuestBlockLocked(oldAddr);
    return newAddr;
}

void PS2Runtime::guestFree(uint32_t guestAddr)
{
    if (guestAddr == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    ensureGuestHeapInitializedLocked();
    freeGuestBlockLocked(guestAddr);
}

uint32_t PS2Runtime::guestHeapBase() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapBase : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapEnd() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapEnd : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::guestHeapLimit() const
{
    std::lock_guard<std::mutex> lock(m_guestHeapMutex);
    return m_guestHeapConfigured ? m_guestHeapLimit : m_guestHeapSuggestedBase;
}

uint32_t PS2Runtime::reserveAsyncCallbackStack(uint32_t size, uint32_t alignment)
{
    if (size == 0u)
    {
        return 0u;
    }

    const uint32_t normalizedAlignment = normalizeGuestHeapAlignment(alignment);
    const uint32_t allocSize = alignGuestHeapValue(size, kGuestHeapDefaultAlignment);
    if (allocSize == 0u)
    {
        return 0u;
    }

    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    uint32_t top = m_asyncCallbackStackTop;
    if (top > PS2_RAM_SIZE)
    {
        top = PS2_RAM_SIZE;
    }
    top &= ~(kGuestHeapDefaultAlignment - 1u);

    if (top <= allocSize)
    {
        return 0u;
    }

    uint32_t base = top - allocSize;
    base &= ~(normalizedAlignment - 1u);
    if (base < m_asyncCallbackStackFloor || base >= top)
    {
        std::cerr << "[runtime] async callback stack area exhausted: need 0x" << std::hex << allocSize
                  << " below 0x" << top << ", floor 0x" << m_asyncCallbackStackFloor << std::dec << std::endl;
        return 0u;
    }
    // Hard check: a callback stack must never cover the fixed RPC/TLS/boot pools.
    const uint32_t poolsBase = ps2_guest_layout::poolsBase();
    const uint32_t poolsEnd = poolsBase + ps2_guest_layout::kPoolsBytes;
    if (base < poolsEnd && top > poolsBase)
    {
        std::cerr << "[runtime] refusing async callback stack 0x" << std::hex << base << "-0x" << top
                  << ": it overlaps the RPC/TLS/boot pools 0x" << poolsBase << "-0x" << poolsEnd << std::dec << std::endl;
        return 0u;
    }

    m_asyncCallbackStackTop = base;
    return top - 0x10u;
}

void PS2Runtime::excludeAsyncCallbackStackRange(uint32_t base, uint32_t end)
{
    std::lock_guard<std::mutex> lock(m_asyncCallbackStackMutex);
    if (end <= m_asyncCallbackStackFloor || base >= m_asyncCallbackStackTop)
    {
        return;
    }
    if (base < m_asyncCallbackStackFloor)
    {
        std::cerr << "[runtime] stack range 0x" << std::hex << base << "-0x" << end
                  << " covers the async callback stack area starting at 0x" << m_asyncCallbackStackFloor
                  << std::dec << "; callbacks may corrupt it" << std::endl;
        return;
    }
    m_asyncCallbackStackTop = base & ~(kGuestHeapDefaultAlignment - 1u);
}

namespace
{
    // The scratchpad at its usual address, 0x70000000 (16 KB): plain memory, but above main RAM. Generated code goes there
    // directly (Ps2ScratchpadAt in ps2_runtime_macros.h); only its 32-bit stores and the runtime's own code still come
    // through Load / Store. Null: anything else, for the general way below, and everything while the EE profile is on.
    inline uint8_t *scratchpadAt(PS2Memory &memory, uint32_t vaddr, uint32_t bytes)
    {
        static_assert(PS2_SCRATCHPAD_BASE == 0x70000000u && PS2_SCRATCHPAD_SIZE == 0x4000u);
        return (vaddr & (~0x3FFFu | (bytes - 1u))) == PS2_SCRATCHPAD_BASE && !g_eeProfile ? memory.getScratchpad() + (vaddr & 0x3FFFu) : nullptr;
    }
}

uint8_t PS2Runtime::Load8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    if (const uint8_t *at = scratchpadAt(m_memory, vaddr, 1u))
    {
        uint8_t value;
        std::memcpy(&value, at, sizeof(value));
        return value;
    }
    EeMemProfileScope eeProfile(vaddr, false);
    try
    {
        return m_memory.read8(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint16_t PS2Runtime::Load16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    if (const uint8_t *at = scratchpadAt(m_memory, vaddr, 2u))
    {
        uint16_t value;
        std::memcpy(&value, at, sizeof(value));
        return value;
    }
    EeMemProfileScope eeProfile(vaddr, false);
    try
    {
        return m_memory.read16(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint32_t PS2Runtime::Load32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    if (const uint8_t *at = scratchpadAt(m_memory, vaddr, 4u))
    {
        uint32_t value;
        std::memcpy(&value, at, sizeof(value));
        return value;
    }
    EeMemProfileScope eeProfile(vaddr, false);
    try
    {
        return m_memory.read32(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

uint64_t PS2Runtime::Load64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    if (const uint8_t *at = scratchpadAt(m_memory, vaddr, 8u))
    {
        uint64_t value;
        std::memcpy(&value, at, sizeof(value));
        return value;
    }
    EeMemProfileScope eeProfile(vaddr, false);
    try
    {
        return m_memory.read64(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return 0;
    }
}

__m128i PS2Runtime::Load128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr)
{
    if (const uint8_t *at = scratchpadAt(m_memory, vaddr, 16u))
    {
        __m128i value;
        std::memcpy(&value, at, sizeof(value));
        return value;
    }
    EeMemProfileScope eeProfile(vaddr, false);
    try
    {
        return m_memory.read128(vaddr);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_LOAD);
        return _mm_setzero_si128();
    }
}

void PS2Runtime::Store8(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint8_t value)
{
    ps2TraceGuestWrite(rdram, vaddr,1u, value, 0u, "WRITE8", ctx);
    if (uint8_t *at = scratchpadAt(m_memory, vaddr, 1u))
    {
        std::memcpy(at, &value, sizeof(value));
        return;
    }
    EeMemProfileScope eeProfile(vaddr, true);
    try
    {
        m_memory.write8(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store16(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint16_t value)
{
    ps2TraceGuestWrite(rdram, vaddr,2u, value, 0u, "WRITE16", ctx);
    if (uint8_t *at = scratchpadAt(m_memory, vaddr, 2u))
    {
        std::memcpy(at, &value, sizeof(value));
        return;
    }
    EeMemProfileScope eeProfile(vaddr, true);
    try
    {
        m_memory.write16(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store32(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint32_t value)
{
    ps2TraceGuestWrite(rdram, vaddr,4u, value, 0u, "WRITE32", ctx);
    if (uint8_t *at = scratchpadAt(m_memory, vaddr, 4u))
    {
        std::memcpy(at, &value, sizeof(value));
        drainCompletedDmacHandlers(rdram);
        return;
    }
    EeMemProfileScope eeProfile(vaddr, true);
    try
    {
        m_memory.write32(vaddr, value);
        drainCompletedDmacHandlers(rdram);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store64(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, uint64_t value)
{
    ps2TraceGuestWrite(rdram, vaddr,8u, value, 0u, "WRITE64", ctx);
    if (uint8_t *at = scratchpadAt(m_memory, vaddr, 8u))
    {
        std::memcpy(at, &value, sizeof(value));
        return;
    }
    EeMemProfileScope eeProfile(vaddr, true);
    try
    {
        m_memory.write64(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::Store128(uint8_t *rdram, R5900Context *ctx, uint32_t vaddr, __m128i value)
{
    alignas(16) uint64_t _parts[2];
    _mm_storeu_si128(reinterpret_cast<__m128i *>(_parts), value);
    EeMemProfileScope eeProfile(vaddr, true);
    ps2TraceGuestWrite(rdram, vaddr,16u, _parts[0], _parts[1], "WRITE128", ctx);
    if (uint8_t *at = scratchpadAt(m_memory, vaddr, 16u))
    {
        std::memcpy(at, &value, sizeof(value));
        return;
    }
    try
    {
        m_memory.write128(vaddr, value);
    }
    catch (const std::exception &)
    {
        SignalException(ctx, EXCEPTION_ADDRESS_ERROR_STORE);
    }
}

void PS2Runtime::kickGifDmaChainFromMMIO(uint8_t *rdram,
                                         R5900Context *ctx,
                                         uint32_t dPcrValue,
                                         uint32_t dStatValue,
                                         uint32_t tadr,
                                         uint32_t chcr)
{
    constexpr uint32_t D_PCR = 0x1000E020u;
    constexpr uint32_t D_STAT = 0x1000E010u;
    constexpr uint32_t GIF_TADR = 0x1000A030u;
    constexpr uint32_t GIF_CHCR = 0x1000A000u;

    EeMemProfileScope eeProfile(GIF_CHCR, true);
    ps2TraceGuestWrite(rdram, D_PCR, 4u, dPcrValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_PCR, dPcrValue);
    ps2TraceGuestWrite(rdram, D_STAT, 4u, dStatValue, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(D_STAT, dStatValue);
    ps2TraceGuestWrite(rdram, GIF_TADR, 4u, tadr, 0u, "WRITE32", ctx);
    m_memory.writeIORegister(GIF_TADR, tadr);
    ps2TraceGuestWrite(rdram, GIF_CHCR, 4u, chcr, 0u, "WRITE32", ctx);
    if (m_memory.tryProcessNativeGifImageUploadChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    if (m_memory.tryProcessNativeGifPackedChain(m_gs, tadr, chcr))
    {
        drainCompletedDmacHandlers(rdram);
        return;
    }
    m_memory.writeIORegister(GIF_CHCR, chcr);
    m_memory.processPendingTransfers();
    drainCompletedDmacHandlers(rdram);
}

void PS2Runtime::requestStop()
{
    m_stopRequested.store(true, std::memory_order_relaxed);
    if (m_eeScheduler)
    {
        m_eeScheduler->requestStop();
    }
}

bool PS2Runtime::isStopRequested() const
{
    return m_stopRequested.load(std::memory_order_relaxed);
}

EeScheduler &PS2Runtime::eeScheduler()
{
    return *m_eeScheduler;
}

const EeScheduler &PS2Runtime::eeScheduler() const
{
    return *m_eeScheduler;
}

void PS2Runtime::postEeEvent(EeEvent event)
{
    m_eeScheduler->postEvent(event);
}

bool PS2Runtime::eeCheckpointDue(uint32_t cycles) noexcept
{
    // Generated code returns to the scheduler when this is true (loop back-edges).
    const bool due = m_eeScheduler->checkpointDue(cycles);
    if (due)
    {
        ps2x_unwind::g_guestUnwinding = true;
        if (g_unwindStats)
            noteUnwind('l', 0u, 0u);
    }
    return due;
}

[[noreturn]] void PS2Runtime::eeWaitVSyncTicks(uint32_t ticks, uint32_t resumePc)
{
    const uint64_t currentTick = m_eeScheduler->currentVSyncTick();
    const uint64_t waitTicks = std::max<uint64_t>(1u, ticks);
    m_eeScheduler->waitVSync(currentTick + waitTicks - 1u,
                             0,
                             [resumePc](R5900Context &context)
                             {
                                 context.pc = resumePc;
                             });
}

void PS2Runtime::addEeExitHandler(int threadId, uint32_t function, uint32_t argument)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers[threadId].push_back({function, argument});
}

std::vector<PS2Runtime::EeExitHandlerRegistration> PS2Runtime::takeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    auto it = m_eeExitHandlers.find(threadId);
    if (it == m_eeExitHandlers.end())
    {
        return {};
    }
    auto handlers = std::move(it->second);
    m_eeExitHandlers.erase(it);
    return handlers;
}

void PS2Runtime::removeEeExitHandlers(int threadId)
{
    std::lock_guard lock(m_eeKernelStateMutex);
    m_eeExitHandlers.erase(threadId);
}

bool PS2Runtime::findEeSyscallOverride(uint32_t syscallNumber, uint32_t &handler) const
{
    std::lock_guard lock(m_eeKernelStateMutex);
    const auto it = m_eeSyscallOverrides.find(syscallNumber);
    if (it == m_eeSyscallOverrides.end())
    {
        return false;
    }
    handler = it->second;
    return true;
}

void PS2Runtime::setEeSyscallOverride(uint8_t *rdram, uint32_t syscallNumber, uint32_t handler)
{
    constexpr uint32_t kTableBase = 0x80011F80u & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
    const int64_t address = static_cast<int64_t>(kTableBase) + offset;

    std::lock_guard lock(m_eeKernelStateMutex);
    if (handler == 0u)
    {
        m_eeSyscallOverrides.erase(syscallNumber);
    }
    else
    {
        m_eeSyscallOverrides[syscallNumber] = handler;
    }
    if (!rdram || address < 0 || address + 4 > kMirrorLimit)
    {
        return;
    }
    const uint32_t guestAddress = static_cast<uint32_t>(address);
    std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
    if (handler == 0u)
    {
        m_eeSyscallMirrorAddresses.erase(guestAddress);
    }
    else
    {
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::initializeEeKernelState(uint8_t *rdram)
{
    if (!rdram)
    {
        return;
    }
    constexpr uint32_t kTableGuestBase = 0x80011F80u;
    constexpr uint32_t kTableBase = kTableGuestBase & 0x1FFFFFFFu;
    constexpr uint32_t kMirrorLimit = 0x00080000u;
    constexpr uint32_t kProbeBase = 0x000002F0u;

    std::lock_guard lock(m_eeKernelStateMutex);
    for (const uint32_t address : m_eeSyscallMirrorAddresses)
    {
        const uint32_t zero = 0u;
        std::memcpy(rdram + address, &zero, sizeof(zero));
    }
    m_eeSyscallMirrorAddresses.clear();
    const uint32_t high = kTableGuestBase >> 16;
    const uint32_t low = kTableGuestBase & 0xFFFFu;
    std::memcpy(rdram + kProbeBase, &high, sizeof(high));
    std::memcpy(rdram + kProbeBase + 8u, &low, sizeof(low));
    m_eeSyscallMirrorAddresses.insert(kProbeBase);
    m_eeSyscallMirrorAddresses.insert(kProbeBase + 8u);

    for (const auto &[syscallNumber, handler] : m_eeSyscallOverrides)
    {
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(syscallNumber)) * 4;
        const int64_t address = static_cast<int64_t>(kTableBase) + offset;
        if (address < 0 || address + 4 > kMirrorLimit)
        {
            continue;
        }
        const uint32_t guestAddress = static_cast<uint32_t>(address);
        std::memcpy(rdram + guestAddress, &handler, sizeof(handler));
        m_eeSyscallMirrorAddresses.insert(guestAddress);
    }
}

void PS2Runtime::HandleIntegerOverflow(R5900Context *ctx)
{
    raiseCop0Exception(ctx, EXCEPTION_INTEGER_OVERFLOW);
}

void PS2Runtime::run()
{
    m_stopRequested.store(false, std::memory_order_relaxed);
    ps2_stubs::resetSifState();
    resetIop();
    ps2_stubs::resetAudioStubState();
    ps2_stubs::resetMpegStubState();
    initializeEeKernelState(m_memory.getRDRAM());
    m_cpuContext.r[4] = _mm_setzero_si128();
    m_cpuContext.r[5] = _mm_setzero_si128();
    m_cpuContext.r[29] = _mm_set_epi64x(0, static_cast<int64_t>(PS2_RAM_SIZE - 0x10u));
    m_debugPc.store(m_cpuContext.pc, std::memory_order_relaxed);
    m_debugRa.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)), std::memory_order_relaxed);
    m_debugSp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[29], 0)), std::memory_order_relaxed);
    m_debugGp.store(static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[28], 0)), std::memory_order_relaxed);

    RUNTIME_LOG("Starting execution at address 0x" << std::hex << m_cpuContext.pc << std::dec);

    // A blank image to use as a framebuffer
    Image blank = GenImageColor(FB_WIDTH, FB_HEIGHT, BLANK);
    Texture2D frameTex = LoadTextureFromImage(blank);
    UnloadImage(blank);
    setFrameFilter(frameTex);

    ps2x::present::FsrUpscaler upscaler;

    std::atomic<bool> gameThreadFinished{false};

    // Rasterize on a GS thread so the EE keeps running while primitives are drawn; PS2X_GS_ASYNC=0 keeps
    // drawing on the game thread.
    // PS2X_GS_BACKEND=gpu draws with the OpenGL backend instead (its own thread; see docs/gs_gpu_design.md), falling
    // back to the CPU backend when it cannot start.
    {
        const char *backendSetting = std::getenv("PS2X_GS_BACKEND");
        const char *asyncSetting = std::getenv("PS2X_GS_ASYNC");
        std::unique_ptr<GSGpuBackend> gpu;
        if (backendSetting && std::strcmp(backendSetting, "gpu") == 0)
        {
            gpu = GSGpuBackend::Create();
            if (!gpu)
                std::cerr << "[gs] PS2X_GS_BACKEND=gpu: the OpenGL backend could not start, using the CPU backend" << std::endl;
        }
        if (gpu)
        {
            gpu->SetDisplayRegisters(ps2vif1async::displayRegisters(&m_memory, &m_memory.gs()));
            m_gs.setRasterBackend(std::move(gpu));
        }
        else if (!asyncSetting || asyncSetting[0] != '0')
        {
            auto backend = std::make_unique<GSCpuBackend>();
            backend->SetAsync(true);
            // PS2X_VU1_ASYNC_VBLANK=lag: the backend follows the display registers in GS-stream order (a shadow).
            backend->SetDisplayRegisters(ps2vif1async::displayRegisters(&m_memory, &m_memory.gs()));
            m_gs.setRasterBackend(std::move(backend));
        }
    }

    std::thread gameThread([&]()
                           {
        ThreadNaming::SetCurrentThreadName("GameThread");
        ps2x_cores::claim(ps2x_cores::Role::Game);
        try
        {
            m_eeScheduler->reset(m_memory.getRDRAM(), m_cpuContext);
            m_eeScheduler->run();
            uint32_t pc = m_debugPc.load(std::memory_order_relaxed);
            RUNTIME_LOG("Game thread returned. PC=0x" << std::hex << pc
                      << " RA=0x" << static_cast<uint32_t>(_mm_extract_epi32(m_cpuContext.r[31], 0)) << std::dec << std::endl);
        }
        catch (const std::exception &e)
        {
            std::cerr << "Error during program execution: " << e.what() << std::endl;
        }
        catch (...)
        {
            std::cerr << "Error during program execution: unknown exception" << std::endl;
        }
        gameThreadFinished.store(true, std::memory_order_release); });

    uint64_t tick = 0;
    int windowRate = 0; // ps2x_framepace::setWindowRate; 0 = the 60 set in initialize()
    while (!isStopRequested() && !gameThreadFinished.load(std::memory_order_acquire))
    {
        if (const int wanted = ps2x_framepace::windowRate(); wanted != windowRate)
        {
            windowRate = wanted;
            const int monitorRate = std::max(60, GetMonitorRefreshRate(GetCurrentMonitor())); // more could not be seen
            SetTargetFPS(wanted == 0 ? 60 : wanted < 0 ? monitorRate : std::min(wanted, monitorRate));
        }
        PS2_IF_AGRESSIVE_LOGS({
            tick++;
            if ((tick % 120) == 0)
            {
                uint64_t curDma = m_memory.dmaStartCount();
                uint64_t curGif = m_memory.gifCopyCount();
                uint64_t curGs = m_memory.gsWriteCount();
                uint64_t curVif = m_memory.vifWriteCount();
                const GSRegisters &gs = m_memory.gs();
                const uint32_t dbgPc = m_debugPc.load(std::memory_order_relaxed);
                const uint32_t dbgRa = m_debugRa.load(std::memory_order_relaxed);
                const uint32_t dbgSp = m_debugSp.load(std::memory_order_relaxed);
                const uint32_t dbgGp = m_debugGp.load(std::memory_order_relaxed);
                const auto eeSnapshot = m_eeScheduler->snapshot();

                RUNTIME_LOG("[run:tick] tick=" << tick
                                               << " pc=0x" << std::hex << dbgPc
                                               << " ra=0x" << dbgRa
                                               << " sp=0x" << dbgSp
                                               << " gp=0x" << dbgGp
                                               << " dispfb1=0x" << gs.dispfb1
                                               << " display1=0x" << gs.display1
                                               << std::dec
                                               << " activeThreads=" << eeSnapshot.threads.size()
                                               << " dma=" << curDma
                                               << " gif=" << curGif
                                               << " gsw=" << curGs
                                               << " vif=" << curVif
                                               << std::endl);

            }
        });
#if !defined(PLATFORM_VITA)
        // Started without a sound device (headset off): look again every 5 s, so sound starts when one appears.
        if (!IsAudioDeviceReady())
        {
            static double s_nextAudioTry = 5.0; // GetTime() counts from the window's start
            if (GetTime() >= s_nextAudioTry)
            {
                InitAudioDevice();
                m_audioBackend.setAudioReady(IsAudioDeviceReady());
                if (IsAudioDeviceReady())
                    std::cout << "[audio] sound device found" << std::endl;
                s_nextAudioTry = GetTime() + 5.0;
            }
        }
#endif
        // F11: borderless fullscreen on the window's monitor, and back. PS2X_FULLSCREEN=1 starts in it. (Not Alt+Enter:
        // Enter is the pad's Start.) The game image is scaled to the window size below, so nothing else changes.
        // g_ps2xFullscreen is the wanted state (F11 and game glue change it); the window follows it here.
        {
            static bool s_isFullscreen = false;
            if (IsKeyPressed(KEY_F11))
                g_ps2xFullscreen.store(g_ps2xFullscreen.load(std::memory_order_relaxed) ? 0 : 1, std::memory_order_relaxed);
            const bool want = g_ps2xFullscreen.load(std::memory_order_relaxed) != 0;
            if (want != s_isFullscreen)
            {
                s_isFullscreen = want;
                ToggleBorderlessWindowed();
                if (want) // raylib also makes it topmost, so Alt+Tab left the game in front of everything
                    ClearWindowState(FLAG_WINDOW_TOPMOST);
            }
            static uint32_t s_windowSize = 0u;
            const uint32_t size = g_ps2xWindowSize.load(std::memory_order_relaxed);
            if (!s_isFullscreen && size != s_windowSize)
            {
                s_windowSize = size;
                const int monitor = GetCurrentMonitor();
                // Room for the frame and the taskbar; a larger size is shrunk in its own shape.
                const float roomX = static_cast<float>(GetMonitorWidth(monitor)) - 20.0f;
                const float roomY = static_cast<float>(GetMonitorHeight(monitor)) - 90.0f;
                const float w = static_cast<float>(size >> 16), h = static_cast<float>(size & 0xFFFFu);
                if (w > 0.0f && h > 0.0f && roomX > 320.0f && roomY > 240.0f)
                {
                    const float fit = std::min({1.0f, roomX / w, roomY / h});
                    const int width = static_cast<int>(w * fit + 0.5f), height = static_cast<int>(h * fit + 0.5f);
                    if (IsWindowMaximized())
                        RestoreWindow();
                    SetWindowSize(width, height);
                    const Vector2 corner = GetMonitorPosition(monitor);
                    SetWindowPosition(static_cast<int>(corner.x) + (GetMonitorWidth(monitor) - width) / 2,
                                      static_cast<int>(corner.y) + 30 + std::max(0, (GetMonitorHeight(monitor) - 90 - height) / 2));
                }
            }
        }
        uint32_t presentWidth = FB_WIDTH;
        uint32_t presentHeight = DEFAULT_DISPLAY_HEIGHT;
        UploadFrame(frameTex, this, presentWidth, presentHeight);

        BeginDrawing();
        ClearBackground(BLACK);
        const float srcWidth = static_cast<float>(std::max<uint32_t>(1u, presentWidth));
        const float srcHeight = static_cast<float>(std::max<uint32_t>(1u, presentHeight));
        const float screenWidth = static_cast<float>(GetScreenWidth());
        const float screenHeight = static_cast<float>(GetScreenHeight());
        // Display aspect: the PS2 shows its 640x448 frame on a 4:3 TV, so pixels are not square.
        // PS2X_ASPECT=4:3, 16:9, or "pixel" (square pixels, the old behaviour) forces one. Unset: 4:3, or 16:9 while
        // the game reports its own widescreen option on (g_ps2xGameWidescreen, set by game glue; -1 = no signal).
        static const float s_aspect = []() -> float {
            const char *a = std::getenv("PS2X_ASPECT");
            if (a == nullptr || *a == '\0')
                return -1.0f; // follow the game
            if (std::strcmp(a, "4:3") == 0)
                return 4.0f / 3.0f;
            if (std::strcmp(a, "16:9") == 0)
                return 16.0f / 9.0f;
            return 0.0f; // pixel
        }();
        // A game in letterbox widescreen (glue sets g_ps2xGameWidescreen=1 and the bar height in rows) is shown
        // without its bars: the inner picture at its true shape (4:3 * full height / inner height).
        float cropRows = 0.0f;
        float wantAspect = s_aspect;
        if (s_aspect < 0.0f)
        {
            wantAspect = 4.0f / 3.0f;
            const int rows = g_ps2xLetterboxRows.load(std::memory_order_relaxed);
            if (g_ps2xGameWidescreen.load(std::memory_order_relaxed) == 1 && rows > 0 && rows * 4 < std::min(static_cast<int>(srcHeight), FB_HEIGHT))
            {
                cropRows = static_cast<float>(rows) * srcHeight / 448.0f;
                wantAspect = (4.0f / 3.0f) * srcHeight / (srcHeight - 2.0f * cropRows);
            }
            else if (g_ps2xGameWidescreen.load(std::memory_order_relaxed) == 1 && rows == 0)
            {
                wantAspect = 16.0f / 9.0f; // anamorphic widescreen (e.g. a widescreen patch): the full frame, no bars
            }
        }
        const float srcAspect = (wantAspect > 0.0f) ? wantAspect : (srcWidth / srcHeight);
        const float dstHeight = std::min(screenHeight, screenWidth / srcAspect);
        const float dstWidth = dstHeight * srcAspect;
        const Rectangle srcRect{0.0f, cropRows, srcWidth, srcHeight - 2.0f * cropRows};
        const Rectangle dstRect{
            (screenWidth - dstWidth) * 0.5f,
            (screenHeight - dstHeight) * 0.5f,
            dstWidth,
            dstHeight};
        // Anti-aliasing (g_ps2xAntiAlias): FXAA in the scaling draw. The shader is built on first use. If it does not
        // compile, raylib hands back its default shader, which has no "texelSize": then the frame is drawn without it.
        static Shader s_fxaa{};
        static int s_fxaaTexelLoc = -1;
        static bool s_fxaaTried = false;
        const bool fxaa = g_ps2xAntiAlias.load(std::memory_order_relaxed) != 0;
        if (fxaa && !s_fxaaTried)
        {
            s_fxaaTried = true;
            s_fxaa = LoadShaderFromMemory(nullptr, kFxaaFs);
            s_fxaaTexelLoc = IsShaderValid(s_fxaa) ? GetShaderLocation(s_fxaa, "texelSize") : -1;
            std::cout << "[run] anti-aliasing (FXAA) " << (s_fxaaTexelLoc >= 0 ? "ready" : "shader did not compile; drawing without it")
                      << std::endl;
        }
        const bool fxaaReady = fxaa && s_fxaaTexelLoc >= 0;
        if (fxaaReady)
        {
            const float texel[2] = {1.0f / static_cast<float>(std::max(1, frameTex.width)),
                                    1.0f / static_cast<float>(std::max(1, frameTex.height))};
            SetShaderValue(s_fxaa, s_fxaaTexelLoc, texel, SHADER_UNIFORM_VEC2);
        }
        // Upscaling (g_ps2xUpscale): with FSR the anti-aliasing runs first, at the picture's own size. The plain draw is
        // also what remains when the picture is not enlarged or a shader did not compile.
        const bool upscaled = g_ps2xUpscale.load(std::memory_order_relaxed) == 1 &&
                              upscaler.draw(frameTex, srcRect, dstRect, fxaaReady ? &s_fxaa : nullptr, fsrSharpness());
        if (!upscaled)
        {
            if (fxaaReady)
                BeginShaderMode(s_fxaa);
            DrawTexturePro(frameTex, srcRect, dstRect, Vector2{0.0f, 0.0f}, 0.0f, WHITE);
            if (fxaaReady)
                EndShaderMode();
        }
        if (const ps2x::overlay::Fn overlay = ps2x::overlay::callback())
        {
            overlay(*this, dstRect.x, dstRect.y, dstRect.width, dstRect.height);
        }
        if (m_debugUiInitialized && m_debugUiDrawCallback)
        {
            m_debugUiDrawCallback(*this, m_debugUiUserData);
        }
        EndDrawing();
        ps2x::input::onHostFrame(); // mouse lock/look, cursor hide while the pad is active
        {
            // PS2X_SCREENSHOT_EVERY=<seconds>: save the presented window to <cwd>\screens\shot_NNNNN.png.
            static const char *s_every = std::getenv("PS2X_SCREENSHOT_EVERY");
            if (s_every != nullptr)
            {
                static const double s_period = std::max(0.5, std::atof(s_every));
                static double s_next = GetTime() + s_period;
                static int s_index = 0;
                if (GetTime() >= s_next)
                {
                    s_next = GetTime() + s_period;
                    std::error_code ec;
                    std::filesystem::create_directories("screens", ec);
                    char name[64];
                    // PS2X_SCREENSHOT_LIVE=1: overwrite one file (live.png in the run dir) for an outside driver.
                    static const bool s_live = std::getenv("PS2X_SCREENSHOT_LIVE") != nullptr;
                    if (s_live)
                        std::snprintf(name, sizeof(name), "live.png");
                    else
                        std::snprintf(name, sizeof(name), "screens/shot_%05d.png", s_index++);
                    TakeScreenshot(name);
                }
            }
        }

        if (WindowShouldClose())
        {
            RUNTIME_LOG("[run] window close requested, breaking out of loop");
            requestStop();
            break;
        }
    }

    requestStop();
    ps2x::input::stopVibration();
    if (!ps2_process::waitForGame(gameThreadFinished))
    {
        // The game hangs. Without this the window stays, or the process without a window, until it is ended by hand.
        std::cerr << "[run] the game did not stop after closing (PC=0x" << std::hex << m_debugPc.load(std::memory_order_relaxed)
                  << std::dec << "), ending the process" << std::endl;
        ps2_process::endNow(3);
    }
    if (gameThread.joinable())
    {
        gameThread.join();
    }

    if (m_debugUiInitialized && m_debugUiShutdownCallback)
    {
        m_debugUiShutdownCallback(*this, m_debugUiUserData);
        m_debugUiInitialized = false;
    }
    upscaler.unload();
    UnloadTexture(frameTex);
    CloseWindow();

    RUNTIME_LOG("[run] exiting loop");
}
