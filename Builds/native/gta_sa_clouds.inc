// gta_sa_clouds.inc - clouds in the sky of every sunny weather: the low ones along the horizon, and the cloud layer over the cities.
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
    // The game's cloud layer (0x2EF180): 28 pieces 160 to 190 m up, within 256 m of the camera, so from the street they show only when
    // one looks up steeply. In the same list the game draws 28 more of ours, with its colours, density and picture: for an eye that
    // moves a quarter as fast, put on a dome just before the far plane. So they stand low over the horizon and far away, and
    // buildings and hills cover them. The weather table leaves the layer out in the cities (density 0): in sunny weather it gets a
    // least density by day, that comes and goes with the light. Nights and bad weather stay as they are.
    constexpr uint32_t kTransform = 0x0036A410u;   // RwIm3DTransform(vertices a0, count a1, matrix, flags); 36 bytes a vertex: x y z, colour at +0xC, u v at +0x1C
    constexpr uint32_t kLayerCall = 0x002EFC60u;   // where the layer's call returns to
    constexpr uint32_t kLayerDensity = 0x007073D8u; // float, 0 to 255
    constexpr int32_t kIndices = -0x34B4, kIndexCount = 0x154, kVertexCount = 0x158, kWind = 0xEF0; // from gp
    constexpr uint32_t kPieces = 28;
    constexpr uint32_t kLayer = 0x002EF180u, kHour = 0x0066BF2Cu, kMinute = 0x0066BF30u, kWeatherNow = 0x0066C4A4u, kWeatherNext = 0x0066C4A8u; // int16 both
    inline PS2Runtime::RecompiledFunction s_transform = nullptr, s_layer = nullptr;

    inline bool sunny(uint32_t w) { return w <= 3u || w == 5u || w == 6u || w == 10u || w == 11u || (w >= 13u && w <= 18u && w != 15u && w != 16u); }
    inline float daylight(const uint8_t *m) // 0 at night and in bad weather, 1 by day and at dusk
    {
        if (!sunny(rd<uint32_t>(m, kWeatherNow) & 0xFFFFu) || !sunny(rd<uint32_t>(m, kWeatherNext) & 0xFFFFu))
            return 0.0f;
        const float hour = static_cast<float>(m[kHour]) + static_cast<float>(m[kMinute]) / 60.0f;
        return std::clamp(std::min(hour - 5.5f, 21.5f - hour), 0.0f, 1.0f);
    }
    inline void layer(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        if (ctx->pc == kLayer && s_on.load(std::memory_order_relaxed))
        {
            constexpr float most = 110.0f;
            const float dense = std::max(rd<float>(rdram, kLayerDensity), most * daylight(rdram)); // the game works it out again for every frame
            std::memcpy(rdram + kLayerDensity, &dense, sizeof(dense));
        }
        s_layer(rdram, ctx, rt);
    }

    inline void transform(uint8_t *rdram, R5900Context *ctx, PS2Runtime *rt)
    {
        const uint32_t at = getRegU32(ctx, 4), n = getRegU32(ctx, 5), gp = getRegU32(ctx, 28);
        const uint32_t matrix = rd<uint32_t>(rdram, kViewMatrix), camera = rd<uint32_t>(rdram, kSceneCamera);
        if (ctx->pc == kTransform && getRegU32(ctx, 31) == kLayerCall && s_on.load(std::memory_order_relaxed) && inRam(at) && inRam(matrix) && inRam(camera) && inRam(gp))
        {
            const uint32_t indices = rd<uint32_t>(rdram, gp + kIndices), used = rd<uint32_t>(rdram, gp + kIndexCount);
            constexpr float flat = 0.14f; // how low they stand
            const float dense = rd<float>(rdram, kLayerDensity) * daylight(rdram), reach = rd<float>(rdram, camera + 0x84u) * 0.9f, wind = rd<float>(rdram, gp + kWind);
            if (dense >= 1.0f && inRam(indices) && n >= 4u && n <= 4u * kPieces && used == n / 4u * 6u)
            {
                float eye[3];
                std::memcpy(eye, rdram + (matrix & 0x01FFFFFFu) + 0x30u, sizeof(eye));
                uint32_t low = 0, high = 0; // the game's colours: first corner, the others
                std::memcpy(&low, rdram + (at & 0x01FFFFFFu) + 0xCu, 4u);
                std::memcpy(&high, rdram + (at & 0x01FFFFFFu) + 36u + 0xCu, 4u);
                uint32_t vertices = n, seed = 0x5A17u;
                const auto dice = [&seed]() { seed = seed * 1103515245u + 12345u; return static_cast<float>((seed >> 16) & 0x7FFFu) / 32767.0f; };
                const auto near = [](float v) { return v - 512.0f * std::round(v / 512.0f); };
                for (uint32_t i = 0; i < kPieces; ++i)
                {
                    const float speed = 0.5f + dice(), x = near(512.0f * dice() + wind * speed - eye[0] * 0.25f), y = near(512.0f * dice() + wind * speed - eye[1] * 0.25f);
                    const float up = 160.0f + 30.0f * dice(), wide = 35.0f + 45.0f * dice(), deep = 25.0f + 30.0f * dice(), turn = 6.2831853f * dice();
                    const float away = std::sqrt(x * x + y * y) / 256.0f, strong = dense * 2.0f * std::clamp((1.0f - away) / 0.2f, 0.0f, 1.0f);
                    if (strong < 1.0f)
                        continue;
                    const uint32_t alpha = static_cast<uint32_t>(std::min(strong, 255.0f)) << 24;
                    for (uint32_t corner = 0; corner < 4u; ++corner)
                    {
                        const float a = (corner & 1u) ? wide : -wide, b = (corner & 2u) ? -deep : deep;
                        const float dx = x + a * std::cos(turn) - b * std::sin(turn), dy = y + a * std::sin(turn) + b * std::cos(turn), dz = up * flat;
                        const float k = reach / std::sqrt(dx * dx + dy * dy + dz * dz);
                        const float p[3] = {eye[0] + dx * k, eye[1] + dy * k, eye[2] + dz * k}, uv[2] = {(corner & 1u) ? 1.0f : 0.0f, (corner & 2u) ? 1.0f : 0.0f};
                        const uint32_t colour = ((corner == 0u ? low : high) & 0x00FFFFFFu) | alpha;
                        uint8_t *v = rdram + (at & 0x01FFFFFFu) + (vertices + corner) * 36u;
                        std::memcpy(v, p, sizeof(p));
                        std::memcpy(v + 0xC, &colour, 4u);
                        std::memcpy(v + 0x1C, uv, sizeof(uv));
                    }
                    const uint32_t b = vertices;
                    const uint16_t order[6] = {static_cast<uint16_t>(b + 2u), static_cast<uint16_t>(b + 1u), static_cast<uint16_t>(b), static_cast<uint16_t>(b + 2u), static_cast<uint16_t>(b + 3u), static_cast<uint16_t>(b + 1u)};
                    std::memcpy(rdram + (indices & 0x01FFFFFFu) + b / 4u * 12u, order, sizeof(order));
                    vertices += 4u;
                }
                const uint32_t count = vertices / 4u * 6u;
                std::memcpy(rdram + ((gp + kVertexCount) & 0x01FFFFFFu), &vertices, 4u);
                std::memcpy(rdram + ((gp + kIndexCount) & 0x01FFFFFFu), &count, 4u);
                ctx->r[5] = _mm_set_epi64x(0, static_cast<int64_t>(vertices));
            }
        }
        s_transform(rdram, ctx, rt);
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
    s_layer = runtime.hasFunction(kLayer) ? runtime.lookupFunction(kLayer) : nullptr;
    s_transform = runtime.hasFunction(kTransform) ? runtime.lookupFunction(kTransform) : nullptr;
    if (s_transform == nullptr || s_layer == nullptr || !runtime.replaceFunction(kLayer, &layer) || !runtime.replaceFunction(kTransform, &transform))
        std::fprintf(stderr, "[gta_sa:clouds] could not wrap 0x%x\n", kTransform);
}
} // namespace gta_sa_clouds
