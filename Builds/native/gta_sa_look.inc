// gta_sa_look.inc - the fresher look (F8): the finished picture goes through three small shaders of our own.
//
//   1. light   a quarter of the size: what shines (lamps, neon, the sky around the sun), without the hud
//   2. shafts  the same size: that light drawn away from the sun, when the sun is in the picture
//   3. look    full size: gentle sharpening, a tone curve that opens dark corners and keeps bright skies, colours that follow the
//              clock and the weather of the game, the glow, the shafts and, if wanted, snow
// The radar and the figures at the top right keep the colours the game gave them. Nothing of any PC mod is in here.
// The game thread only copies a few numbers per frame (watch()); all the work is done on the graphics card.
// PS2X_GTA_MODS_LOOK: unset or 0 = off, no pass at all; 1 look, 2 look + snow.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace gta_sa_look
{
struct View // written by the game thread, read by the window thread; a torn mix of two frames does no harm
{
    std::atomic<float> shape{1.7778f}, hour{12.0f}, sunX{0}, sunY{0}, sunSeen{0}, yaw{0}, pitch{0}, fov{80.0f};
    std::atomic<int> weather{0}, inside{0}, paused{0};
};
inline View &view()
{
    static View v;
    return v;
}

inline const char *const kVs = R"glsl(#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
uniform mat4 mvp;
uniform sampler2D texture0;
uniform vec4 radar; // middle and size of the radar in the picture (0 to 1, from the top left), height / width of the picture
out vec2 uv;
flat out float disc;
void main()
{
    uv = vertexTexCoord;
    gl_Position = mvp * vec4(vertexPosition, 1.0);
    // The radar has a black ring and is brighter inside. Without it (scenes, hud off) its place is picture like the rest.
    float ring = 0.0, inside = 0.0;
    for (int i = 0; i < 20; ++i)
    {
        float a = 0.314159 * float(i) + 0.16;
        vec2 o = vec2(cos(a), -sin(a));
        vec3 c = textureLod(texture0, vec2(radar.x, 1.0 - radar.y) + o * radar.z * vec2(radar.w, 1.0) * 0.955, 1.0).rgb;
        ring += step(max(c.r, max(c.g, c.b)), 0.13);
        c = textureLod(texture0, vec2(radar.x, 1.0 - radar.y) + o * radar.z * vec2(radar.w, 1.0) * 0.6, 2.0).rgb;
        inside += step(0.16, max(c.r, max(c.g, c.b)));
    }
    disc = step(9.5, ring) * step(4.5, inside); // markers may hide half of the ring;
}
)glsl";

inline const char *const kLightFs = R"glsl(#version 330
in vec2 uv;
flat in float disc;
uniform sampler2D texture0;
uniform vec4 radar;
uniform vec3 sun;    // place in the picture (0 to 1, from the bottom left), strength
uniform float night;
uniform float shape; // width / height
out vec4 result;
float brightest(vec3 c) { return max(c.r, max(c.g, c.b)); }
void main()
{
    vec2 d = vec2(1.0) / vec2(textureSize(texture0, 0));
    vec3 c = 0.25 * (textureLod(texture0, uv + d * vec2(1.0, 1.0), 1.0).rgb + textureLod(texture0, uv + d * vec2(-1.0, 1.0), 1.0).rgb +
                     textureLod(texture0, uv + d * vec2(1.0, -1.0), 1.0).rgb + textureLod(texture0, uv + d * vec2(-1.0, -1.0), 1.0).rgb);
    // What shines is much brighter than the picture around it. A bright sky or a white wall as a whole is not.
    vec3 wide = 0.5 * (textureLod(texture0, uv, 6.0).rgb + textureLod(texture0, uv, 8.0).rgb);
    float l = mix(dot(c, vec3(0.2126, 0.7152, 0.0722)), brightest(c), 0.25 + 0.75 * night);
    float near = mix(dot(wide, vec3(0.2126, 0.7152, 0.0722)), brightest(wide), night);
    float limit = mix(max(0.84, near + 0.30), max(0.46, near * 1.2 + 0.16), night);
    float over = max(l - limit, 0.0) / (1.0 - limit + 0.05);
    vec3 glow = c * over * (0.6 + 0.4 * over);
    glow = max(mix(vec3(dot(glow, vec3(0.3, 0.6, 0.1))), glow, 1.35), 0.0); // neon keeps its colour
    vec2 top = vec2(uv.x, 1.0 - uv.y);
    float hud = disc * (1.0 - smoothstep(1.0, 1.25, length((top - radar.xy) / vec2(radar.w, 1.0)) / radar.z));
    hud = max(hud, smoothstep(0.80, 0.82, top.x) * (1.0 - smoothstep(0.24, 0.27, top.y)));                               // money, weapon, clock
    hud = max(hud, 0.8 * smoothstep(0.76, 0.79, top.y) * smoothstep(0.17, 0.2, top.x) * (1.0 - smoothstep(0.80, 0.83, top.x))); // subtitles
    vec2 away = (uv - sun.xy) * vec2(shape, 1.0);
    float sky = sun.z * smoothstep(0.55, 0.95, l) * exp(-dot(away, away) * 9.0);
    result = vec4(glow, sky) * (1.0 - hud);
}
)glsl";

inline const char *const kShaftFs = R"glsl(#version 330
in vec2 uv;
uniform sampler2D texture0;
uniform vec3 sun;
out vec4 result;
void main()
{
    const int kSteps = 40;
    vec2 way = (sun.xy - uv) * 0.92 / float(kSteps);
    float start = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec2 p = uv + way * start;
    float sum = 0.0, weight = 1.0, all = 0.0;
    for (int i = 0; i < kSteps; ++i, p += way)
    {
        sum += textureLod(texture0, p, 1.0).a * weight;
        all += weight;
        weight *= 0.985;
    }
    result = vec4(sum / all);
}
)glsl";

inline const char *const kLookFs = R"glsl(#version 330
in vec2 uv;
flat in float disc;
uniform sampler2D texture0; // the picture, with all its smaller sizes
uniform sampler2D lights;
uniform sampler2D shafts;
uniform vec2 size;
uniform vec4 radar;
uniform vec3 darkTint, lightTint, sunColor;
uniform vec4 grade;         // colours, contrast, lift of the dark, strength of the glow
uniform float exposure;
uniform vec4 snow;          // strength, seconds, camera to the side and up (radians)
uniform float horizon;      // its height in the picture, from the bottom
uniform float effect;       // 0 = the picture as it is (pause menu)
out vec4 finalColor;

float lum(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
float hash(vec2 p) { p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
vec3 around(sampler2D t, float level)
{
    vec2 o = 0.5 * exp2(level) / vec2(textureSize(t, 0));
    return 0.25 * (textureLod(t, uv + o, level).rgb + textureLod(t, uv - o, level).rgb + textureLod(t, uv + vec2(o.x, -o.y), level).rgb +
                   textureLod(t, uv + vec2(-o.x, o.y), level).rgb);
}
// Flakes in three depths. They hang in the world, not on the glass: the picture's turn moves them.
float flakes(vec2 p, float shape)
{
    float sum = 0.0;
    for (int i = 0; i < 3; ++i)
    {
        float n = float(i), cells = 9.0 + 9.0 * n;
        vec2 q = vec2(p.x * shape, p.y) * cells;
        q += vec2(snow.z, -snow.w) * cells * 0.95;
        q.y += snow.y * (3.4 + 0.9 * n);
        q.x += snow.y * (0.55 + 0.2 * n) + 0.35 * sin(snow.y * 0.7 + n * 2.1 + q.y * 0.35);
        vec2 cell = floor(q), at = fract(q) - 0.5;
        float r = hash(cell + 17.0 * n);
        vec2 middle = 0.6 * (vec2(r, fract(r * 57.31)) - 0.5);
        float radius = mix(0.035, 0.085, fract(r * 131.7)) * (1.0 - 0.12 * n);
        sum += step(0.42, fract(r * 31.9)) * smoothstep(radius, radius * 0.35, length(at - middle)) * (0.95 - 0.2 * n);
    }
    return min(sum, 1.0);
}
void main()
{
    vec2 d = 1.0 / size, top = vec2(uv.x, 1.0 - uv.y);
    vec3 raw = textureLod(texture0, uv, 0.0).rgb;

    // The hud: the radar as a disc; at the top right only its own colours (white, black, red, the green of the money).
    vec2 r = (top - radar.xy) / vec2(radar.w, 1.0);
    float hud = disc * (1.0 - smoothstep(0.985, 1.0, length(r) / radar.z));
    float box = smoothstep(0.80, 0.82, top.x) * (1.0 - smoothstep(0.955, 0.975, top.x)) * smoothstep(0.03, 0.05, top.y) * (1.0 - smoothstep(0.24, 0.27, top.y));
    if (box > 0.0)
    {
        float high = max(raw.r, max(raw.g, raw.b)), low = min(raw.r, min(raw.g, raw.b));
        float white = smoothstep(0.60, 0.72, low) * (1.0 - smoothstep(0.06, 0.12, high - low));
        float red = smoothstep(0.40, 0.55, raw.r - max(raw.g, raw.b)), green = 1.0 - smoothstep(0.03, 0.08, distance(raw, vec3(0.19, 0.38, 0.17)));
        hud = max(hud, box * max(white, max(red, green)));
    }

    vec3 up = textureLod(texture0, uv + vec2(0.0, d.y), 0.0).rgb, down = textureLod(texture0, uv - vec2(0.0, d.y), 0.0).rgb;
    vec3 left = textureLod(texture0, uv - vec2(d.x, 0.0), 0.0).rgb, right = textureLod(texture0, uv + vec2(d.x, 0.0), 0.0).rgb;
    vec3 low = min(raw, min(min(up, down), min(left, right))), high = max(raw, max(max(up, down), max(left, right)));
    vec3 c = clamp(raw + (0.50 - 0.3 * box) * (raw - 0.25 * (up + down + left + right)), low - 0.015, high + 0.015); // no bright seams
    c = max(c, 0.0);

    // Light of the surroundings: dark ones are opened, bright ones held back, so the details in both stay.
    float base = max(lum(mix(around(texture0, 5.0), around(texture0, 6.5), 0.5)), 0.004);
    float wanted = base * (1.0 + grade.z * exp(-base * 7.0)) / (1.0 + 0.16 * smoothstep(0.45, 0.95, base));
    c *= mix(exposure, 1.0, smoothstep(0.35, 0.90, max(raw.r, max(raw.g, raw.b)))) * wanted / base;

    // Depth: what is brighter than its near surroundings gets a little more, what is darker a little less.
    float close = lum(around(texture0, 3.0)), here = lum(raw);
    c *= clamp(pow((here + 0.04) / (close + 0.04), 0.22), 0.80, 1.25);

    // A film's curve: a soft foot, a steeper middle, a long shoulder. It works on the brightness, so colours do not tip over.
    float l = lum(c), p = pow(clamp(l, 0.0, 1.2), 1.25);
    float film = 2.384 * p / (p + 1.384);
    float curve = mix(l, film, grade.y);
    c *= curve / max(l, 0.0005);
    float peak = max(c.r, max(c.g, c.b));
    if (peak > 1.0) // too bright for the screen: darker, with a little less colour, not white
        c = mix(c / peak, vec3(min(curve, 1.0)), 0.18 * smoothstep(1.0, 1.2, peak));

    // Colours: pale ones gain more than strong ones. Then the light of the hour, one tint for the dark, one for the bright.
    float most = max(c.r, max(c.g, c.b)), least = min(c.r, min(c.g, c.b));
    c = max(mix(vec3(curve), c, 1.0 + grade.x * (1.0 - 0.75 * (most - least) / max(most, 0.02))), 0.0);
    c *= mix(darkTint, lightTint, smoothstep(0.04, 0.62, curve));

    if (snow.x > 0.0)
    {
        float g = lum(c), ground = smoothstep(horizon + 0.02, horizon - 0.22, uv.y);
        c = mix(c, vec3(g), snow.x * (0.38 + 0.42 * (1.0 - ground) * smoothstep(0.25, 0.6, g)));
        c = mix(c, vec3(0.86, 0.91, 1.0) * (0.30 + 0.95 * g), snow.x * ground * smoothstep(0.16, 0.50, g) * 0.72); // it lies where light falls
        c *= mix(vec3(1.0), vec3(0.93, 0.985, 1.07), snow.x);
        c += snow.x * flakes(uv, size.x / size.y) * vec3(0.72, 0.76, 0.82) * (0.25 + 0.75 * smoothstep(0.0, 0.4, base)) * (1.0 - 0.9 * box);
    }

    vec3 glow = vec3(0.0);
    glow += around(lights, 0.0) * 0.30;
    glow += around(lights, 1.0) * 0.34;
    glow += around(lights, 2.0) * 0.42;
    glow += around(lights, 3.0) * 0.50;
    glow += around(lights, 4.0) * 0.55;
    glow *= grade.w * (1.0 - 0.65 * smoothstep(0.55, 0.95, max(raw.r, max(raw.g, raw.b)))); // a lit sign stays readable
    c = 1.0 - (1.0 - min(c, 1.0)) * (1.0 - min(glow, 1.0));
    vec3 beams = sunColor * around(shafts, 0.0).r;
    c = 1.0 - (1.0 - min(c, 1.0)) * (1.0 - min(beams, 1.0));

    vec2 v = uv - 0.5;
    c *= 1.0 - 0.10 * smoothstep(0.20, 0.55, dot(v, v));
    c += (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0; // no steps in the sky
    finalColor = vec4(mix(raw, mix(c, raw, hud), effect), 1.0);
}
)glsl";

#if defined(_WIN32)
extern "C" __declspec(dllimport) void __stdcall glCopyTexSubImage2D(unsigned, int, int, int, int, int, int, int);
extern "C" __declspec(dllimport) void __stdcall glBindTexture(unsigned, unsigned);
#endif

struct Mood // what the three shaders get from the clock and the weather
{
    float dark[3], light[3], sun[3], colours, contrast, lift, glow, night, exposure;
};
inline float ramp(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline Mood moodOf(float hour, int weather, bool inside)
{
    const float night = 1.0f - ramp(5.2f, 6.6f, hour) * (1.0f - ramp(20.0f, 21.6f, hour));
    const float morning = ramp(5.4f, 6.6f, hour) * (1.0f - ramp(7.6f, 10.0f, hour));
    const float evening = ramp(16.8f, 19.2f, hour) * (1.0f - ramp(20.6f, 21.8f, hour));
    const float warm = std::max(morning * 0.85f, evening);
    float grey = 0.0f; // 1 = rain or fog
    switch (weather)
    {
    case 4: case 7: case 12: case 15: grey = 0.55f; break;
    case 8: case 9: case 16: grey = 1.0f; break;
    case 19: grey = 0.35f; break;
    default: break;
    }
    Mood m{};
    const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    static constexpr float kDayDark[3] = {0.94f, 0.985f, 1.09f}, kDayLight[3] = {1.035f, 1.0f, 0.955f};
    static constexpr float kWarmDark[3] = {0.92f, 0.95f, 1.20f}, kWarmLight[3] = {1.07f, 0.97f, 0.95f};
    static constexpr float kNightDark[3] = {0.89f, 0.97f, 1.18f}, kNightLight[3] = {1.02f, 1.0f, 0.985f};
    static constexpr float kGreyDark[3] = {0.97f, 0.97f, 1.09f}, kGreyLight[3] = {0.995f, 0.975f, 1.04f};
    static constexpr float kHouseDark[3] = {1.0f, 0.99f, 1.01f}, kHouseLight[3] = {1.02f, 1.0f, 0.97f};
    for (int i = 0; i < 3; ++i)
    {
        float dark = mix(mix(kDayDark[i], kWarmDark[i], warm), kGreyDark[i], grey * (1.0f - 0.5f * night));
        float light = mix(mix(kDayLight[i], kWarmLight[i], warm), kGreyLight[i], grey * 0.85f);
        m.dark[i] = inside ? kHouseDark[i] : mix(dark, kNightDark[i], night);
        m.light[i] = inside ? kHouseLight[i] : mix(light, kNightLight[i], night);
    }
    m.night = inside ? 0.35f : std::max(night, grey * 0.25f);
    m.colours = inside ? 0.16f : mix(0.36f, 0.16f, grey) - 0.16f * warm;
    m.contrast = inside ? 0.9f : mix(mix(1.0f, 0.85f, night), 1.15f, grey);
    m.exposure = inside ? 1.32f : mix(mix(1.30f, 1.24f, night), 1.22f, warm) + 0.06f * grey * (1.0f - night);
    m.lift = inside ? 0.70f : mix(0.55f, 1.0f, night);
    m.glow = inside ? 0.55f : mix(0.50f, 1.25f, night) + 0.15f * grey;
    static constexpr float kSunDay[3] = {1.0f, 0.95f, 0.82f}, kSunWarm[3] = {1.0f, 0.74f, 0.42f};
    for (int i = 0; i < 3; ++i)
        m.sun[i] = inside ? 0.0f : mix(kSunDay[i] * 0.45f, kSunWarm[i] * 0.70f, warm) * (1.0f - grey) * (1.0f - night);
    return m;
}

// Window thread: the picture in this rectangle of the window once more. snow: 0 to 1.
class Look
{
public:
    void draw(float x, float y, float w, float h, float snow)
    {
#if defined(_WIN32)
        if (!m_tried)
            build();
        const int iw = static_cast<int>(w + 0.5f), ih = static_cast<int>(h + 0.5f);
        if (!m_ready || iw < 64 || ih < 64 || !fit(iw, ih))
            return;
        const View &v = view();
        const float hour = v.hour.load(std::memory_order_relaxed);
        const bool paused = v.paused.load(std::memory_order_relaxed) != 0;
        const Mood target = moodOf(hour, v.weather.load(std::memory_order_relaxed), v.inside.load(std::memory_order_relaxed) != 0);
        // The weather changes in one step, the look in about two seconds. A jump of the clock (a scene, sleep) is followed at once.
        const float dt = std::min(GetFrameTime(), 0.1f), step = std::fabs(hour - m_hour) > 0.5f ? 1.0f : 1.0f - std::exp(-dt * 1.5f);
        m_hour = hour;
        float *now = reinterpret_cast<float *>(&m_mood);
        const float *want = reinterpret_cast<const float *>(&target);
        for (size_t i = 0; i < sizeof(Mood) / sizeof(float); ++i)
            now[i] += (want[i] - now[i]) * step;
        float sun[3] = {v.sunX.load(std::memory_order_relaxed), v.sunY.load(std::memory_order_relaxed), v.sunSeen.load(std::memory_order_relaxed)};
        if (paused || m_mood.sun[0] < 0.02f)
            sun[2] = 0.0f;

        rlDrawRenderBatchActive();
        glBindTexture(0x0DE1u, m_picture.id);
        glCopyTexSubImage2D(0x0DE1u, 0, 0, 0, static_cast<int>(x), GetRenderHeight() - static_cast<int>(y) - ih, iw, ih);
        glBindTexture(0x0DE1u, 0u);
        GenTextureMipmaps(&m_picture);
        rlDisableColorBlend();

        const Rectangle all{0, 0, static_cast<float>(m_picture.width), -static_cast<float>(m_picture.height)};
        const Rectangle small{0, 0, static_cast<float>(m_light.texture.width), static_cast<float>(m_light.texture.height)};
        const Rectangle smallUp{0, 0, small.width, -small.height};
        // Where the radar is depends on the shape of the picture; measured in pictures of both.
        const float shape = w / h, radar[4] = {shape > 1.55f ? 0.1005f : 0.1355f, 0.8500f, shape > 1.55f ? 0.0975f : 0.1010f, 1.0f / shape};
        BeginTextureMode(m_light);
        BeginShaderMode(m_lightFs);
        SetShaderValue(m_lightFs, m_at[0], radar, SHADER_UNIFORM_VEC4);
        SetShaderValue(m_lightFs, m_at[1], sun, SHADER_UNIFORM_VEC3);
        SetShaderValue(m_lightFs, m_at[2], &m_mood.night, SHADER_UNIFORM_FLOAT);
        SetShaderValue(m_lightFs, m_at[3], &shape, SHADER_UNIFORM_FLOAT);
        DrawTexturePro(m_picture, all, small, Vector2{0, 0}, 0.0f, WHITE);
        EndShaderMode();
        EndTextureMode();
        GenTextureMipmaps(&m_light.texture);

        BeginTextureMode(m_shaft);
        if (sun[2] > 0.0f)
        {
            BeginShaderMode(m_shaftFs);
            SetShaderValue(m_shaftFs, m_at[4], sun, SHADER_UNIFORM_VEC3);
            DrawTexturePro(m_light.texture, smallUp, small, Vector2{0, 0}, 0.0f, WHITE);
            EndShaderMode();
        }
        else
            ClearBackground(BLANK);
        EndTextureMode();
        rlDisableColorBlend();

        const float size[2] = {static_cast<float>(iw), static_cast<float>(ih)};
        const float grade[4] = {m_mood.colours, m_mood.contrast, m_mood.lift, m_mood.glow};
        const float snowing[4] = {paused || v.inside.load(std::memory_order_relaxed) != 0 ? 0.0f : snow, static_cast<float>(std::fmod(GetTime(), 3600.0)), v.yaw.load(std::memory_order_relaxed),
                                  v.pitch.load(std::memory_order_relaxed)};
        const float tall = std::tan(v.fov.load(std::memory_order_relaxed) * 0.00872665f) / shape;
        const float horizon = 0.5f - 0.5f * std::tan(std::clamp(snowing[3], -1.2f, 1.2f)) / std::max(tall, 0.1f), effect = paused ? 0.0f : 1.0f;
        BeginShaderMode(m_lookFs);
        SetShaderValue(m_lookFs, m_at[5], size, SHADER_UNIFORM_VEC2);
        SetShaderValue(m_lookFs, m_at[6], radar, SHADER_UNIFORM_VEC4);
        SetShaderValue(m_lookFs, m_at[7], m_mood.dark, SHADER_UNIFORM_VEC3);
        SetShaderValue(m_lookFs, m_at[8], m_mood.light, SHADER_UNIFORM_VEC3);
        SetShaderValue(m_lookFs, m_at[9], m_mood.sun, SHADER_UNIFORM_VEC3);
        SetShaderValue(m_lookFs, m_at[10], grade, SHADER_UNIFORM_VEC4);
        SetShaderValue(m_lookFs, m_at[11], snowing, SHADER_UNIFORM_VEC4);
        SetShaderValue(m_lookFs, m_at[12], &horizon, SHADER_UNIFORM_FLOAT);
        SetShaderValue(m_lookFs, m_at[13], &effect, SHADER_UNIFORM_FLOAT);
        SetShaderValue(m_lookFs, m_at[16], &m_mood.exposure, SHADER_UNIFORM_FLOAT);
        SetShaderValueTexture(m_lookFs, m_at[14], m_light.texture);
        SetShaderValueTexture(m_lookFs, m_at[15], m_shaft.texture);
        DrawTexturePro(m_picture, all, Rectangle{x, y, w, h}, Vector2{0, 0}, 0.0f, WHITE);
        rlDrawRenderBatchActive();
        rlEnableColorBlend();
        EndShaderMode();
#else
        (void)x, (void)y, (void)w, (void)h, (void)snow;
#endif
    }
    bool ready() const { return m_ready; }

private:
#if defined(_WIN32)
    void build()
    {
        m_tried = true;
        m_lightFs = LoadShaderFromMemory(kVs, kLightFs);
        m_shaftFs = LoadShaderFromMemory(kVs, kShaftFs);
        m_lookFs = LoadShaderFromMemory(kVs, kLookFs);
        const Shader *const from[17] = {&m_lightFs, &m_lightFs, &m_lightFs, &m_lightFs, &m_shaftFs, &m_lookFs, &m_lookFs, &m_lookFs,
                                        &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs, &m_lookFs};
        static const char *const kNames[17] = {"radar", "sun", "night", "shape", "sun", "size", "radar", "darkTint",
                                               "lightTint", "sunColor", "grade", "snow", "horizon", "effect", "lights", "shafts", "exposure"};
        m_ready = true;
        for (int i = 0; i < 17; ++i)
        {
            m_at[i] = GetShaderLocation(*from[i], kNames[i]);
            m_ready = m_ready && m_at[i] >= 0;
        }
        if (!m_ready)
            std::fprintf(stderr, "[look] the shaders do not compile here: off\n");
    }
    static RenderTexture2D target(int w, int h) // like LoadRenderTexture, but with 16 bits a colour and no depth
    {
        RenderTexture2D t{};
        t.id = rlLoadFramebuffer();
        t.texture = Texture2D{rlLoadTexture(nullptr, w, h, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16, 1), w, h, 1, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16};
        rlFramebufferAttach(t.id, t.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
        if (!rlFramebufferComplete(t.id))
            return {};
        SetTextureFilter(t.texture, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(t.texture, TEXTURE_WRAP_CLAMP);
        return t;
    }
    bool fit(int w, int h)
    {
        if (m_picture.width == w && m_picture.height == h)
            return m_light.id != 0 && m_shaft.id != 0;
        if (m_picture.id != 0)
            UnloadTexture(m_picture);
        if (m_light.id != 0)
            UnloadRenderTexture(m_light);
        if (m_shaft.id != 0)
            UnloadRenderTexture(m_shaft);
        const Image empty = GenImageColor(w, h, BLACK);
        m_picture = LoadTextureFromImage(empty);
        UnloadImage(empty);
        GenTextureMipmaps(&m_picture);
        SetTextureFilter(m_picture, TEXTURE_FILTER_TRILINEAR);
        SetTextureWrap(m_picture, TEXTURE_WRAP_CLAMP);
        m_light = target(w / 4, h / 4);
        m_shaft = target(w / 4, h / 4);
        if (m_light.id == 0 || m_shaft.id == 0)
        {
            std::fprintf(stderr, "[look] no room on the graphics card: off\n");
            return false;
        }
        GenTextureMipmaps(&m_light.texture);
        SetTextureFilter(m_light.texture, TEXTURE_FILTER_TRILINEAR);
        return true;
    }
    Shader m_lightFs{}, m_shaftFs{}, m_lookFs{};
    Texture2D m_picture{};
    RenderTexture2D m_light{}, m_shaft{};
    int m_at[17] = {};
    Mood m_mood{};
    float m_hour = -10.0f;
#endif
    bool m_tried = false, m_ready = false;
};
inline Look &look()
{
    static Look l;
    return l;
}

// Game thread, once per frame: the clock, the weather, the camera and the sun.
//   TheCamera 0x6FF090: +0x14 matrix (+0x10 ahead, +0x20 up), +0x59 active CCam, CCams at +0x174, 0x238 bytes each, +0xB4 field of view.
//   CTimeCycle::Update (0x278DB8) keeps the direction to the sun in 0x709F10[*0x66C164], 12 bytes each, as (0.7 + sin, -0.7, 0.2 - cos) of the hour.
inline void watch(const uint8_t *m)
{
    const float shape = view().shape.load(std::memory_order_relaxed);
    const auto word = [m](uint32_t a) { uint32_t v; std::memcpy(&v, m + (a & 0x01FFFFFFu), 4); return v; };
    const auto real = [m](uint32_t a) { float v; std::memcpy(&v, m + (a & 0x01FFFFFFu), 4); return v; };
    View &v = view();
    const auto set = [](auto &to, auto value) { to.store(value, std::memory_order_relaxed); };
    set(v.hour, static_cast<float>(m[0x66BF2Cu]) + static_cast<float>(m[0x66BF30u]) / 60.0f);
    int16_t weather;
    std::memcpy(&weather, m + 0x66C4A8u, 2);
    set(v.weather, static_cast<int>(weather));
    const uint32_t ped = word(0x70A160u);
    set(v.inside, ped >= 0x100000u && ped < 0x1FFF000u && m[ped + 0x2Fu] != 0 ? 1 : 0);
    set(v.paused, m[0x66C1BCu] != 0 ? 1 : 0);
    constexpr uint32_t kCamera = 0x6FF090u;
    const uint32_t matrix = word(kCamera + 0x14u);
    if (matrix < 0x100000u || matrix >= 0x1FFFF00u)
        return;
    const float ahead[3] = {real(matrix + 0x10u), real(matrix + 0x14u), real(matrix + 0x18u)}, up[3] = {real(matrix + 0x20u), real(matrix + 0x24u), real(matrix + 0x28u)};
    const float right[3] = {ahead[1] * up[2] - ahead[2] * up[1], ahead[2] * up[0] - ahead[0] * up[2], ahead[0] * up[1] - ahead[1] * up[0]};
    const float fov = std::clamp(real(kCamera + 0x174u + std::min<uint32_t>(m[kCamera + 0x59u], 2u) * 0x238u + 0xB4u), 10.0f, 130.0f);
    set(v.fov, fov);
    float yaw = std::atan2(ahead[0], ahead[1]);
    static float s_turned = 0.0f, s_last = 0.0f; // without the jump at south
    float by = yaw - s_last;
    by -= 6.2831853f * std::round(by / 6.2831853f);
    s_last = yaw;
    s_turned = std::fmod(s_turned + (std::isfinite(by) ? by : 0.0f), 628.31853f);
    set(v.yaw, s_turned);
    set(v.pitch, std::asin(std::clamp(ahead[2], -1.0f, 1.0f)));
    const uint32_t entry = 0x709F10u + 12u * (word(0x66C164u) & 15u);
    const float s[3] = {real(entry), real(entry + 4u), real(entry + 8u)};
    const auto dot = [&s](const float *a) { return a[0] * s[0] + a[1] * s[1] + a[2] * s[2]; };
    const float deep = dot(ahead), wide = std::tan(fov * 0.00872665f);
    float seen = 0.0f;
    if (deep > 0.15f && s[2] > 0.0f && std::isfinite(deep))
    {
        const float px = dot(right) / (deep * wide), py = dot(up) / (deep * wide) * shape; // -1 to 1 in the picture
        set(v.sunX, 0.5f + 0.5f * px);
        set(v.sunY, 0.5f + 0.5f * py);
        const float out = std::max({std::fabs(px), std::fabs(py), 0.0f});
        seen = std::clamp((1.35f - out) / 0.35f, 0.0f, 1.0f); // fades while it leaves the picture
    }
    set(v.sunSeen, seen);
}
} // namespace gta_sa_look
