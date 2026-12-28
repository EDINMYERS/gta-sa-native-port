// gta_sa_clouds.inc - the low clouds along the horizon show in every sunny weather.
//
// CClouds::Render (0x2EC370) draws twelve of them, always 800 m from the camera. The graphics program for sprites of a place in the
// world (0x5CBA50) drops everything behind the far plane, and that follows the weather: 455 m in sunny San Fierro, 800 m in Los
// Santos, 1,000 to 1,500 m elsewhere. So the PS2 game shows no clouds in San Fierro and hardly any in Los Santos. Here a cloud that
// lies too far is moved towards the camera and made smaller by the same factor: it covers the same pixels, and nothing drops it.
// (The clouds are drawn first and without a depth test, so everything else still covers them.)
// PS2X_GTA_CLOUDS=0: as on the PS2.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gta_sa_clouds
{
inline std::atomic<bool> s_on{true}; // the mod menu
namespace detail
{
    constexpr uint32_t kSprite = 0x003C45D0u;    // (const CVector &place a0, r, g, b, intensity, alpha, mode; width f12, height f13, angle f14)
    constexpr uint32_t kCloud = 0x002ED35Cu;     // where the call for a low cloud returns to
    constexpr uint32_t kViewMatrix = 0x006FF0A4u; // -> the camera's matrix, its place at +0x30
    constexpr uint32_t kSceneCamera = 0x0066CA7Cu; // -> RwCamera, its far plane at +0x84
    constexpr float kFurthest = 830.0f;          // 800 m and a little for their height
    inline PS2Runtime::RecompiledFunction s_sprite = nullptr;

    template <typename T>
    inline T rd(const uint8_t *m, uint32_t a)
    {
        T v;
        std::memcpy(&v, m + (a & 0x01FFFFFCu), sizeof(v));
        return v;
    }
    inline bool inRam(uint32_t p) { return p >= 0x00100000u && p < 0x01FFFF00u; }

    inline void sprite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (s_on.load(std::memory_order_relaxed) && ctx->pc == kSprite && getRegU32(ctx, 31) == kCloud)
        {
            const uint32_t place = getRegU32(ctx, 4) & 0x01FFFFFFu, matrix = rd<uint32_t>(rdram, kViewMatrix), camera = rd<uint32_t>(rdram, kSceneCamera);
            const float reach = inRam(camera) ? rd<float>(rdram, camera + 0x84u) : 0.0f, k = reach * 0.95f / kFurthest;
            if (inRam(matrix) && inRam(place) && k > 0.05f && k < 1.0f)
            {
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    const float eye = rd<float>(rdram, matrix + 0x30u + i * 4u), close = eye + (rd<float>(rdram, place + i * 4u) - eye) * k;
                    std::memcpy(rdram + place + i * 4u, &close, sizeof(close));
                }
                ctx->f[12] *= k;
                ctx->f[13] *= k;
            }
        }
        s_sprite(rdram, ctx, rt);
    }
}
inline void apply(PS2Runtime &runtime)
{
    using namespace detail;
    if (const char *v = std::getenv("PS2X_GTA_CLOUDS"); v != nullptr && *v == '0')
        return;
    s_sprite = runtime.hasFunction(kSprite) ? runtime.lookupFunction(kSprite) : nullptr;
    if (s_sprite == nullptr || !runtime.replaceFunction(kSprite, &sprite))
        std::fprintf(stderr, "[gta_sa:clouds] could not wrap 0x%x\n", kSprite);
}
} // namespace gta_sa_clouds
