#pragma once
// Upscaling of the finished picture to the window: AMD FidelityFX Super Resolution 1 (FSR 1), rewritten here for raylib's
// GLSL 330 inputs. Two passes: EASU (edge-adaptive 12-tap upscale) into a window-sized texture, then RCAS (sharpening)
// to the window. It needs the picture only; FSR 2/3 and DLSS need motion vectors, which a PS2 game does not provide.
//
// The algorithm is from ffx_fsr1.h, Copyright (c) 2021 Advanced Micro Devices, Inc., MIT License:
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
//   permit persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright
//   notice and this permission notice shall be included in all copies or substantial portions of the Software.
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS
//   OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace ps2x::present
{
    inline const char *const kEasuFs = R"glsl(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec2 texSize;
uniform vec4 bounds; // first and last texel that belong to the picture (x0, y0, x1, y1)
out vec4 finalColor;

vec3 texel(ivec2 p) { return texelFetch(texture0, clamp(p, ivec2(bounds.xy), ivec2(bounds.zw)), 0).rgb; }
float luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

void tap(inout vec3 sum, inout float weight, vec2 off, vec2 dir, vec2 len, float lob, float clp, vec3 c)
{
    vec2 v = vec2(dot(off, dir), dot(off, vec2(-dir.y, dir.x))) * len;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0;
    float wA = lob * d2 - 1.0;
    float w = (25.0 / 16.0 * wB * wB - (25.0 / 16.0 - 1.0)) * (wA * wA);
    sum += c * w;
    weight += w;
}

// Direction and edge strength around one of the four nearest texels: above, left, itself, right, below.
void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e)
{
    float dirX = d - b;
    float lenX = clamp(abs(dirX) / max(max(abs(d - c), abs(c - b)), 1e-5), 0.0, 1.0);
    float dirY = e - a;
    float lenY = clamp(abs(dirY) / max(max(abs(e - c), abs(c - a)), 1e-5), 0.0, 1.0);
    dir += vec2(dirX, dirY) * w;
    len += (lenX * lenX + lenY * lenY) * w;
}

void main()
{
    vec2 pp = fragTexCoord * texSize - 0.5;
    vec2 fp = floor(pp);
    pp -= fp;
    ivec2 o = ivec2(fp);
    //     b c
    //   e f g h
    //   i j k l
    //     n o
    vec3 b = texel(o + ivec2(0, -1)), c = texel(o + ivec2(1, -1));
    vec3 e = texel(o + ivec2(-1, 0)), f = texel(o), g = texel(o + ivec2(1, 0)), h = texel(o + ivec2(2, 0));
    vec3 i = texel(o + ivec2(-1, 1)), j = texel(o + ivec2(0, 1)), k = texel(o + ivec2(1, 1)), l = texel(o + ivec2(2, 1));
    vec3 n = texel(o + ivec2(0, 2)), q = texel(o + ivec2(1, 2));
    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);
    float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), qL = luma(q);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    edge(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    edge(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, qL);

    float dirR = dot(dir, dir);
    dir = dirR < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir / sqrt(dirR);
    len *= 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 sum = vec3(0.0);
    float weight = 0.0;
    tap(sum, weight, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, b);
    tap(sum, weight, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, c);
    tap(sum, weight, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, i);
    tap(sum, weight, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, j);
    tap(sum, weight, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, f);
    tap(sum, weight, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, e);
    tap(sum, weight, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, k);
    tap(sum, weight, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, l);
    tap(sum, weight, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, h);
    tap(sum, weight, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, g);
    tap(sum, weight, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, q);
    tap(sum, weight, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, n);

    // Stay within the four nearest texels: no ringing.
    vec3 lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
    finalColor = vec4(clamp(sum / weight, lo, hi), 1.0);
}
)glsl";

    inline const char *const kRcasFs = R"glsl(#version 330
in vec2 fragTexCoord;
in vec4 fragColor;
uniform sampler2D texture0;
uniform vec2 texSize;
uniform float sharpness; // 1 = strongest, 0.5 = one stop less
out vec4 finalColor;
vec3 texel(ivec2 p) { return texelFetch(texture0, clamp(p, ivec2(0), ivec2(texSize) - 1), 0).rgb; }
void main()
{
    ivec2 p = ivec2(fragTexCoord * texSize);
    vec3 b = texel(p + ivec2(0, -1)), d = texel(p + ivec2(-1, 0)), e = texel(p), f = texel(p + ivec2(1, 0)), h = texel(p + ivec2(0, 1));
    vec3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));
    vec3 hitMin = min(mn, e) / max(4.0 * mx, 1e-5);
    vec3 hitMax = (1.0 - max(mx, e)) / min(4.0 * mn - 4.0, -1e-5);
    vec3 lobes = max(-hitMin, hitMax);
    float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * sharpness;
    finalColor = vec4(clamp((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 0.0, 1.0), 1.0);
}
)glsl";

    // All calls on the thread that owns the window's OpenGL context.
    class FsrUpscaler
    {
    public:
        // Draws `src` of `frame` to `dst` on the window. `pre` (optional) is a shader for a pass at the picture's own size
        // before scaling (anti-aliasing), already given its values. False: nothing drawn, use the plain draw (the shaders
        // did not compile, or the picture is not being enlarged).
        bool draw(const Texture2D &frame, const Rectangle &src, const Rectangle &dst, const Shader *pre, float sharpness)
        {
            const int outW = static_cast<int>(std::lround(dst.width)), outH = static_cast<int>(std::lround(dst.height));
            if (src.width < 1.0f || src.height < 1.0f || static_cast<float>(outW) < src.width || static_cast<float>(outH) < src.height)
                return false;
            if (!m_tried)
                build();
            if (!m_ready || !fit(m_out, outW, outH))
                return false;

            Texture2D source = frame;
            Rectangle area = src;
            bool flipped = false; // a render texture holds its first row at the bottom
            if (pre != nullptr)
            {
                const int w = static_cast<int>(std::lround(src.width)), h = static_cast<int>(std::lround(src.height));
                if (!fit(m_pre, w, h))
                    return false;
                BeginTextureMode(m_pre);
                BeginShaderMode(*pre);
                DrawTexturePro(frame, src, Rectangle{0, 0, static_cast<float>(w), static_cast<float>(h)}, Vector2{0, 0}, 0.0f, WHITE);
                EndShaderMode();
                EndTextureMode();
                source = m_pre.texture;
                area = Rectangle{0, 0, static_cast<float>(w), static_cast<float>(h)};
                flipped = true;
            }

            const float inSize[2] = {static_cast<float>(source.width), static_cast<float>(source.height)};
            const float bounds[4] = {std::floor(area.x), std::floor(area.y), std::ceil(area.x + area.width) - 1.0f,
                                     std::ceil(area.y + area.height) - 1.0f};
            BeginTextureMode(m_out);
            BeginShaderMode(m_easu);
            SetShaderValue(m_easu, m_easuSize, inSize, SHADER_UNIFORM_VEC2);
            SetShaderValue(m_easu, m_easuBounds, bounds, SHADER_UNIFORM_VEC4);
            const Rectangle from{area.x, area.y, area.width, flipped ? -area.height : area.height};
            DrawTexturePro(source, from, Rectangle{0, 0, static_cast<float>(outW), static_cast<float>(outH)}, Vector2{0, 0}, 0.0f, WHITE);
            EndShaderMode();
            EndTextureMode();

            const float outSize[2] = {static_cast<float>(outW), static_cast<float>(outH)};
            BeginShaderMode(m_rcas);
            SetShaderValue(m_rcas, m_rcasSize, outSize, SHADER_UNIFORM_VEC2);
            SetShaderValue(m_rcas, m_rcasSharp, &sharpness, SHADER_UNIFORM_FLOAT);
            DrawTexturePro(m_out.texture, Rectangle{0, 0, outSize[0], -outSize[1]},
                           Rectangle{std::floor(dst.x), std::floor(dst.y), outSize[0], outSize[1]}, Vector2{0, 0}, 0.0f, WHITE);
            EndShaderMode();
            return true;
        }

        void unload()
        {
            if (m_ready)
            {
                UnloadShader(m_easu);
                UnloadShader(m_rcas);
            }
            if (m_out.id != 0)
                UnloadRenderTexture(m_out);
            if (m_pre.id != 0)
                UnloadRenderTexture(m_pre);
            *this = FsrUpscaler{};
        }

    private:
        // raylib hands back its default shader when one does not compile; that has none of these uniforms.
        void build()
        {
            m_tried = true;
            m_easu = LoadShaderFromMemory(nullptr, kEasuFs);
            m_rcas = LoadShaderFromMemory(nullptr, kRcasFs);
            if (IsShaderValid(m_easu) && IsShaderValid(m_rcas))
            {
                m_easuSize = GetShaderLocation(m_easu, "texSize");
                m_easuBounds = GetShaderLocation(m_easu, "bounds");
                m_rcasSize = GetShaderLocation(m_rcas, "texSize");
                m_rcasSharp = GetShaderLocation(m_rcas, "sharpness");
                m_ready = m_easuSize >= 0 && m_easuBounds >= 0 && m_rcasSize >= 0 && m_rcasSharp >= 0;
            }
            std::cout << "[run] upscaling (FSR 1) " << (m_ready ? "ready" : "shader did not compile; drawing without it") << std::endl;
        }

        static bool fit(RenderTexture2D &target, int w, int h)
        {
            if (target.id != 0 && target.texture.width == w && target.texture.height == h)
                return true;
            if (target.id != 0)
                UnloadRenderTexture(target);
            target = LoadRenderTexture(w, h);
            return target.id != 0 && target.texture.id != 0;
        }

        Shader m_easu{}, m_rcas{};
        RenderTexture2D m_out{}, m_pre{};
        int m_easuSize = -1, m_easuBounds = -1, m_rcasSize = -1, m_rcasSharp = -1;
        bool m_tried = false, m_ready = false;
    };
}
