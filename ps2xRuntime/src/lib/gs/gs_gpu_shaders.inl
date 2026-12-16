// GLSL sources of the GPU GS backend (included by gs_gpu_backend.cpp only).
//
// Local memory is one 4 MiB shader storage buffer of 32-bit words (binding 0). Every format's swizzle is
// a per-page pixel table (binding 1, generated on the CPU from the same block/column tables the CPU backend
// uses), so texture sampling, CLUT loads, render-target loads and render-target write-back all address the
// guest layout exactly like ps2_gs_memory.cpp does.

static const char *kGlslCommon = R"GLSL(
#version 450 core
layout(std430, binding = 0) buffer VramBuf { uint vram[]; };
layout(std430, binding = 1) readonly buffer SwzBuf { uint swz[]; };

uint layoutOf(uint psm)
{
    switch (psm)
    {
    case 48u: case 49u: return 1u;
    case 2u: return 2u;
    case 10u: return 3u;
    case 50u: return 4u;
    case 58u: return 5u;
    case 19u: return 6u;
    case 20u: return 7u;
    default: return 0u;
    }
}
uint unpackedBits(uint psm)
{
    switch (psm)
    {
    case 2u: case 10u: case 50u: case 58u: return 16u;
    case 19u: return 8u;
    case 20u: return 4u;
    default: return 32u;
    }
}
uint packedBits(uint psm)
{
    switch (psm)
    {
    case 1u: case 49u: return 24u;
    case 2u: case 10u: case 50u: case 58u: return 16u;
    case 19u: case 27u: return 8u;
    case 20u: case 36u: case 44u: return 4u;
    default: return 32u;
    }
}
uint bitOffsetOf(uint psm)
{
    return (psm == 27u || psm == 36u) ? 24u : (psm == 44u ? 28u : 0u);
}
const uint kPageW[8] = uint[8](64u, 64u, 64u, 64u, 64u, 64u, 128u, 128u);
const uint kPageH[8] = uint[8](32u, 32u, 64u, 64u, 64u, 64u, 64u, 128u);
const uint kSwzOff[8] = uint[8](0u, 2048u, 4096u, 8192u, 12288u, 16384u, 20480u, 28672u);

uint bitAddress(uint psm, uint bp, uint bw, uint x, uint y)
{
    uint l = layoutOf(psm);
    uint pw = kPageW[l];
    uint ph = kPageH[l];
    uint ppp = pw * ph;
    uint page = bp / 32u + (y / ph) * ((bw * 64u) / pw) + x / pw;
    uint pix = page * ppp + (bp % 32u) * (ppp / 32u) + swz[kSwzOff[l] + (y % ph) * pw + (x % pw)];
    return pix * unpackedBits(psm) + bitOffsetOf(psm);
}
uint readPixel(uint psm, uint bp, uint bw, uint x, uint y)
{
    uint b = bitAddress(psm, bp, bw, x, y);
    uint w = vram[(b >> 5u) & 0xFFFFFu] >> (b & 31u);
    uint n = packedBits(psm);
    return n == 32u ? w : (w & ((1u << n) - 1u));
}
void writePixel(uint psm, uint bp, uint bw, uint x, uint y, uint value)
{
    uint b = bitAddress(psm, bp, bw, x, y);
    uint wi = (b >> 5u) & 0xFFFFFu;
    uint n = packedBits(psm);
    if (n == 32u)
    {
        vram[wi] = value;
        return;
    }
    uint sh = b & 31u;
    uint m = ((1u << n) - 1u) << sh;
    atomicAnd(vram[wi], ~m);
    atomicOr(vram[wi], (value << sh) & m);
}
)GLSL";

static const char *kDrawVs = R"GLSL(
#version 450 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in float aDepth;
layout(location = 2) in uvec4 aColor;
layout(location = 3) in vec3 aTex;
layout(location = 4) in uint aMisc;
uniform vec2 uScale;
noperspective out vec4 vColor;
noperspective out vec3 vTex;
noperspective out float vFog;
flat out uint vParam;
void main()
{
    vColor = vec4(aColor);
    vTex = aTex;
    vFog = float(aMisc & 0xFFu);
    vParam = aMisc >> 8u;
    gl_Position = vec4(aPos.x * uScale.x - 1.0, aPos.y * uScale.y - 1.0, aDepth, 1.0);
}
)GLSL";

// Per-draw parameters (std430, 64 bytes). Field layout must match DrawParams in gs_gpu_backend.cpp.
//  p0: tbp0, tbw, tex psm, texW | texH << 16
//  p1: flags, minU | maxU << 16, minV | maxV << 16, TEST (low 16 bits)
//  p2: TEXA (ta0 | ta1 << 8 | aem << 16), CLUT (slot | cpsm << 16 | csm << 22 | csa << 23), fog colour, output control
//  p3: reserved
static const char *kDrawFsBody = R"GLSL(
layout(std430, binding = 2) readonly buffer ClutBuf { uint clut[]; };
struct Params { uvec4 p0; uvec4 p1; uvec4 p2; uvec4 p3; };
layout(std430, binding = 3) readonly buffer ParamBuf { Params params[]; };
layout(binding = 1) uniform sampler2D uFrame;
uniform uint uPass;
uniform uint uRes; // internal resolution multiple (PS2X_GS_SCALE)
layout(binding = 2) uniform sampler2D uSrcRt; // upscaled: render target sampled directly (flags bit 12)
noperspective in vec4 vColor;
noperspective in vec3 vTex;
noperspective in float vFog;
flat in uint vParam;
layout(location = 0, index = 0) out vec4 oColor;
layout(location = 0, index = 1) out vec4 oFactor;

uvec4 unpack32(uint v) { return uvec4(v & 0xFFu, (v >> 8u) & 0xFFu, (v >> 16u) & 0xFFu, v >> 24u); }
uvec4 expand16(uint v) { return uvec4((v & 0x1Fu) << 3u, ((v >> 5u) & 0x1Fu) << 3u, ((v >> 10u) & 0x1Fu) << 3u, ((v >> 15u) & 1u) << 7u); }
uvec4 applyTexa(uint psm, uvec4 c, uint texa)
{
    uint ta0 = texa & 0xFFu;
    uint ta1 = (texa >> 8u) & 0xFFu;
    bool aem = ((texa >> 16u) & 1u) != 0u;
    bool rgbZero = (c.r | c.g | c.b) == 0u;
    if (psm == 1u)
        c.a = (aem && rgbZero) ? 0u : ta0;
    else if (psm == 2u || psm == 10u)
        c.a = (c.a & 0x80u) != 0u ? ta1 : ((aem && rgbZero) ? 0u : ta0);
    return c;
}
uvec4 lookupClut(uint index, Params P)
{
    uint slot = P.p2.y & 0xFFFFu;
    uint cpsm = (P.p2.y >> 16u) & 0x3Fu;
    uint csm = (P.p2.y >> 22u) & 1u;
    uint csa = (P.p2.y >> 23u) & 0x1Fu;
    uint srcPsm = P.p0.z;
    bool sixteen = cpsm == 2u || cpsm == 10u;
    uint clutBase = (csa & (sixteen ? 0x1Fu : 0x0Fu)) << 4u;
    bool four = srcPsm == 20u || srcPsm == 36u || srcPsm == 44u;
    bool eight = srcPsm == 19u || srcPsm == 27u;
    uint si = four ? (index & 0xFu) : (index & 0xFFu);
    uint ci = (clutBase + si) & (sixteen ? 0x1FFu : 0xFFu);
    if (!sixteen && csm == 0u && eight)
        ci = min((si & 0xF0u) + clutBase, 240u) + (si & 0xFu);
    uint base = slot * 512u;
    if (cpsm == 0u)
        return unpack32(clut[base + ci] | (clut[base + ci + 256u] << 16u));
    if (cpsm == 1u)
        return applyTexa(1u, unpack32((clut[base + ci] | (clut[base + ci + 256u] << 16u)) & 0xFFFFFFu), P.p2.x);
    if (sixteen)
        return applyTexa(cpsm, expand16(clut[base + ci]), P.p2.x);
    return uvec4(0xFFu, 0u, 0xFFu, 0xFFu);
}
uvec4 convertTexel(uint raw, Params P)
{
    uint psm = P.p0.z;
    switch (psm)
    {
    case 19u: case 20u: case 27u: case 36u: case 44u:
        return lookupClut(raw, P);
    case 0u: case 48u:
        return unpack32(raw);
    case 1u: case 49u:
        return applyTexa(psm, unpack32(raw), P.p2.x);
    case 2u: case 10u: case 50u: case 58u:
        return applyTexa(psm, expand16(raw), P.p2.x);
    }
    return uvec4(0xFFu, 0u, 0xFFu, 0xFFu);
}
int wrapCoord(int c, int size, uint mode, uint mn, uint mx)
{
    if (mode == 0u) return c & (size - 1);
    if (mode == 1u) return clamp(c, 0, size - 1);
    if (mode == 2u) return min(max(c, int(mn)), int(mx));
    return int((uint(c) & mn) | mx);
}
uvec4 fetchTexel(int u, int v, Params P)
{
    return convertTexel(readPixel(P.p0.z, P.p0.x, P.p0.y, uint(u), uint(v)), P);
}
int hiWrap(int h, int size, uint mode, uint mn, uint mx)
{
    int n = int(uRes);
    int c = h >= 0 ? h / n : -((n - 1 - h) / n);
    return wrapCoord(c, size, mode, mn, mx) * n + (h - c * n);
}
// Texel of the directly sampled render target (P.p2.y: rows at the internal resolution | 16-bit target << 31),
// converted like the same bits read from local memory.
uvec4 fetchHi(int x, int y, Params P)
{
    int rows = int(P.p2.y & 0x7FFFFFFFu);
    ivec2 size = textureSize(uSrcRt, 0);
    vec4 t = clamp(texelFetch(uSrcRt, ivec2(clamp(x, 0, size.x - 1), clamp(y, 0, max(rows, 1) - 1)), 0), 0.0, 1.0);
    uint raw;
    if ((P.p2.y >> 31u) != 0u)
    {
        uvec4 c = uvec4(round(t * vec4(31.0, 31.0, 31.0, 1.0)));
        raw = c.r | (c.g << 5u) | (c.b << 10u) | (c.a << 15u);
    }
    else
    {
        uvec4 c = uvec4(round(t * 255.0));
        raw = c.r | (c.g << 8u) | (c.b << 16u) | (c.a << 24u);
    }
    return convertTexel(raw, P);
}
uvec4 sampleTexture(vec2 tc, Params P)
{
    int W = int(P.p0.w & 0xFFFFu);
    int H = int(P.p0.w >> 16u);
    uint f = P.p1.x;
    uint wrapU = f & 3u;
    uint wrapV = (f >> 2u) & 3u;
    bool linear = ((f >> 4u) & 1u) != 0u;
    uint minU = P.p1.y & 0xFFFFu, maxU = P.p1.y >> 16u;
    uint minV = P.p1.z & 0xFFFFu, maxV = P.p1.z >> 16u;
    if (((f >> 12u) & 1u) != 0u)
    {
        // Render target at the internal resolution: wrap in GS texels, keep the position inside the texel.
        float n = float(uRes);
        if (!linear)
            return fetchHi(hiWrap(int(floor(tc.x * n)), W, wrapU, minU, maxU), hiWrap(int(floor(tc.y * n)), H, wrapV, minV, maxV), P);
        vec2 hs = tc * n - 0.5;
        vec2 h0 = floor(hs);
        vec2 hf = hs - h0;
        int x0 = hiWrap(int(h0.x), W, wrapU, minU, maxU), x1 = hiWrap(int(h0.x) + 1, W, wrapU, minU, maxU);
        int y0 = hiWrap(int(h0.y), H, wrapV, minV, maxV), y1 = hiWrap(int(h0.y) + 1, H, wrapV, minV, maxV);
        vec4 a = vec4(fetchHi(x0, y0, P)), b = vec4(fetchHi(x1, y0, P));
        vec4 c = vec4(fetchHi(x0, y1, P)), d = vec4(fetchHi(x1, y1, P));
        vec4 top = a + (b - a) * hf.x;
        vec4 bottom = c + (d - c) * hf.x;
        return uvec4(clamp(floor(top + (bottom - top) * hf.y + 0.5), 0.0, 255.0));
    }
    if (!linear)
        return fetchTexel(wrapCoord(int(tc.x), W, wrapU, minU, maxU), wrapCoord(int(tc.y), H, wrapV, minV, maxV), P);
    vec2 s = tc - 0.5;
    vec2 c0 = floor(s);
    vec2 fr = s - c0;
    int u0 = wrapCoord(int(c0.x), W, wrapU, minU, maxU);
    int u1 = wrapCoord(int(c0.x) + 1, W, wrapU, minU, maxU);
    int v0 = wrapCoord(int(c0.y), H, wrapV, minV, maxV);
    int v1 = wrapCoord(int(c0.y) + 1, H, wrapV, minV, maxV);
    vec4 t00 = vec4(fetchTexel(u0, v0, P));
    vec4 t10 = vec4(fetchTexel(u1, v0, P));
    vec4 t01 = vec4(fetchTexel(u0, v1, P));
    vec4 t11 = vec4(fetchTexel(u1, v1, P));
    vec4 top = t00 + (t10 - t00) * fr.x;
    vec4 bottom = t01 + (t11 - t01) * fr.x;
    return uvec4(clamp(floor(top + (bottom - top) * fr.y + 0.5), 0.0, 255.0));
}
bool alphaTest(uint test, uint a)
{
    if ((test & 1u) == 0u)
        return true;
    uint aref = (test >> 4u) & 0xFFu;
    switch ((test >> 1u) & 7u)
    {
    case 0u: return false;
    case 1u: return true;
    case 2u: return a < aref;
    case 3u: return a <= aref;
    case 4u: return a == aref;
    case 5u: return a >= aref;
    case 6u: return a > aref;
    default: return a != aref;
    }
}
void main()
{
    Params P = params[vParam];
    uint f = P.p1.x;
    uvec4 vc = uvec4(clamp(floor(vColor + 0.001), 0.0, 255.0));
    uvec4 c = vc;
    if (((f >> 8u) & 1u) != 0u)
    {
        uint mode = (f >> 9u) & 3u;
        vec2 tc;
        if (mode == 0u)
        {
            float q = abs(vTex.z) > 1.0e-8 ? vTex.z : 1.0;
            tc = vec2(vTex.x / q * float(P.p0.w & 0xFFFFu), vTex.y / q * float(P.p0.w >> 16u));
        }
        else if (mode == 1u)
            tc = floor(vTex.xy) / 16.0;
        else if (mode == 2u)
            tc = floor(vTex.xy * 16.0 + 0.5) / 16.0;
        else
            tc = vTex.xy;
        uvec4 t = sampleTexture(tc, P);
        bool tcc = ((f >> 5u) & 1u) != 0u;
        uint tfx = (f >> 6u) & 3u;
        if (tfx == 0u)
        {
            c.rgb = min((t.rgb * vc.rgb) >> 7u, uvec3(255u));
            c.a = tcc ? min((t.a * vc.a) >> 7u, 255u) : vc.a;
        }
        else if (tfx == 1u)
        {
            c.rgb = t.rgb;
            c.a = tcc ? t.a : vc.a;
        }
        else
        {
            c.rgb = min(((t.rgb * vc.rgb) >> 7u) + vc.aaa, uvec3(255u));
            c.a = tcc ? (tfx == 2u ? min(t.a + vc.a, 255u) : t.a) : vc.a;
        }
    }
    if (((f >> 11u) & 1u) != 0u)
    {
        uint fog = uint(clamp(floor(vFog + 0.001), 0.0, 255.0));
        uvec3 fc = uvec3(P.p2.z & 0xFFu, (P.p2.z >> 8u) & 0xFFu, (P.p2.z >> 16u) & 0xFFu);
        c.rgb = ((fog * c.rgb) >> 8u) + (((255u - fog) * fc) >> 8u);
    }
    bool pass = alphaTest(P.p1.w, c.a);
    if ((uPass == 0u) != pass)
        discard;
    uint ctl = P.p2.w;
    uint scan = (ctl >> 9u) & 3u;
    if (scan != 0u && ((uint(gl_FragCoord.y) / uRes) & 1u) == scan - 1u)
        discard;
    bool abe = ((ctl >> 24u) & 1u) != 0u;
    uint fix = (ctl >> 16u) & 0xFFu;
    if (((ctl >> 26u) & 1u) != 0u)
    {
        // Exact GS pixel pipeline, reading the destination through a texture barrier.
        uint fpsm = ctl & 0x3Fu;
        bool f16 = ((ctl >> 25u) & 1u) != 0u;
        vec4 d = texelFetch(uFrame, ivec2(gl_FragCoord.xy), 0);
        uvec4 cd = f16 ? uvec4(round(d * vec4(31.0, 31.0, 31.0, 1.0))) * uvec4(8u, 8u, 8u, 128u) : uvec4(round(d * 255.0));
        uint rawDstA = cd.a;
        bool rgb24 = fpsm == 1u || fpsm == 49u;
        if (rgb24)
            cd.a = 0x80u;
        if (((ctl >> 29u) & 1u) != 0u && !rgb24 && ((cd.a >> 7u) & 1u) != ((ctl >> 30u) & 1u))
            discard;
        ivec3 res = ivec3(c.rgb);
        if (abe && !(((ctl >> 31u) & 1u) != 0u && (c.a & 0x80u) == 0u))
        {
            uint am = P.p3.w;
            ivec3 cs = ivec3(c.rgb), dd = ivec3(cd.rgb);
            uint sa = am & 3u, sbb = (am >> 2u) & 3u, sc = (am >> 4u) & 3u, sd = (am >> 6u) & 3u;
            ivec3 A = sa == 0u ? cs : (sa == 1u ? dd : ivec3(0));
            ivec3 B = sbb == 0u ? cs : (sbb == 1u ? dd : ivec3(0));
            ivec3 D = sd == 0u ? cs : (sd == 1u ? dd : ivec3(0));
            int C = sc == 0u ? int(c.a) : (sc == 1u ? int(cd.a) : int(fix));
            res = ((A - B) * C >> 7) + D;
        }
        if (((ctl >> 27u) & 1u) != 0u)
        {
            uvec2 q = (uvec2(gl_FragCoord.xy) / uRes) & 3u;
            uint word = q.y < 2u ? P.p3.x : P.p3.y;
            uint v = (word >> (((q.y & 1u) * 16u) + q.x * 4u)) & 7u;
            res += int(v) - ((v & 4u) != 0u ? 8 : 0);
        }
        if (((ctl >> 28u) & 1u) != 0u)
            res &= ivec3(0xFF);
        else
            res = clamp(res, ivec3(0), ivec3(255));
        uint outA2 = c.a | ((((ctl >> 8u) & 1u) != 0u) ? 0x80u : 0u);
        uint pixel = uint(res.r) | (uint(res.g) << 8u) | (uint(res.b) << 16u) | (outA2 << 24u);
        uint m = P.p3.z;
        if (m != 0u)
        {
            uint dpix = cd.r | (cd.g << 8u) | (cd.b << 16u) | (rawDstA << 24u);
            pixel = (pixel & ~m) | (dpix & m);
        }
        uvec4 o = uvec4(pixel & 0xFFu, (pixel >> 8u) & 0xFFu, (pixel >> 16u) & 0xFFu, pixel >> 24u);
        if (f16)
            oColor = vec4(vec3(o.rgb >> 3u) / 31.0, float(o.a >> 7u));
        else
            oColor = vec4(o) / 255.0;
        oFactor = vec4(1.0);
        return;
    }
    uint fsel = (ctl >> 12u) & 3u;
    uint F = fsel == 0u ? c.a : fix;
    uint sb = (ctl >> 14u) & 3u;
    uvec3 rgb = c.rgb;
    if (abe && sb == 1u)
        rgb = min(rgb + ((rgb * F) >> 7u), uvec3(255u));
    else if (abe && sb == 2u)
        rgb = uvec3(max(ivec3(rgb) - ivec3((rgb * F) >> 7u), ivec3(0)));
    uint outA = c.a | ((((ctl >> 8u) & 1u) != 0u) ? 0x80u : 0u);
    bool frame16 = ((ctl >> 25u) & 1u) != 0u;
    if (abe && sb == 3u)
        oColor = vec4(vec3(min(float(F) / 128.0, 1.0)), float(outA) / 255.0);
    else if (abe && ((ctl >> 7u) & 1u) != 0u)
        oColor = vec4(max(vec3(rgb) * min(float(F) / 128.0, 1.0) - 0.496, vec3(0.0)) / 255.0, float(outA) / 255.0);
    else if (frame16 && !(abe && sb == 0u))
        oColor = vec4(vec3(rgb >> 3u) / 31.0, float(outA >> 7u));
    else
        oColor = vec4(vec3(rgb), float(outA)) / 255.0;
    oFactor = vec4(min(float(F) / 128.0, 1.0));
}
)GLSL";

static const char *kFullscreenVs = R"GLSL(
#version 450 core
void main()
{
    vec2 p = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
)GLSL";

// Render-target load: guest memory -> texture. uRt = (psm, base block, fbw, kind 0 colour32 / 1 colour16 / 2 depth).
static const char *kLoadFsBody = R"GLSL(
uniform uint uRes;
uniform uvec4 uRt;
out vec4 oColor;
void main()
{
    uvec2 p = uvec2(gl_FragCoord.xy) / uRes;
    uint v = readPixel(uRt.x, uRt.y, uRt.z, p.x, p.y);
    if (uRt.w == 0u)
        oColor = vec4(float(v & 0xFFu), float((v >> 8u) & 0xFFu), float((v >> 16u) & 0xFFu), float(v >> 24u)) / 255.0;
    else if (uRt.w == 1u)
        oColor = vec4(vec3(float(v & 31u), float((v >> 5u) & 31u), float((v >> 10u) & 31u)) / 31.0, float((v >> 15u) & 1u));
    else
    {
        float scale = uRt.x == 48u ? 4294967296.0 : (uRt.x == 49u ? 16777216.0 : 65536.0);
        gl_FragDepth = float(v) / scale;
        oColor = vec4(0.0);
    }
}
)GLSL";

// Render-target write-back: texture -> guest memory.
static const char *kFlushCsBody = R"GLSL(
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uSrc;
uniform uvec4 uRt;
uniform uvec2 uSize;   // end of the rectangle (exclusive)
uniform uvec2 uOrigin; // start of the rectangle
uniform uint uRes;
void main()
{
    uvec2 p = gl_GlobalInvocationID.xy + uOrigin;
    if (p.x >= uSize.x || p.y >= uSize.y)
        return;
    vec4 t = clamp(texelFetch(uSrc, ivec2(p * uRes + (uRes - 1u) / 2u), 0), 0.0, 1.0); // one sample per GS pixel
    uint v;
    if (uRt.w == 0u)
    {
        uvec4 c = uvec4(round(t * 255.0));
        v = c.r | (c.g << 8u) | (c.b << 16u) | (c.a << 24u);
    }
    else if (uRt.w == 1u)
    {
        uvec4 c = uvec4(round(t * vec4(31.0, 31.0, 31.0, 1.0)));
        v = c.r | (c.g << 5u) | (c.b << 10u) | (c.a << 15u);
    }
    else
    {
        float scale = uRt.x == 48u ? 4294967296.0 : (uRt.x == 49u ? 16777216.0 : 65536.0);
        v = uint(min(round(t.r * scale), scale - 1.0));
    }
    writePixel(uRt.x, uRt.y, uRt.z, p.x, p.y, v);
}
)GLSL";

// CLUT load into a new ring slot (copy of the previous slot, then the entries this load replaces).
// uA = (dst slot, src slot, cbp, cpsm), uB = (csm, csa, texture psm, cbw | cou << 8 | cov << 16).
static const char *kClutCsBody = R"GLSL(
layout(local_size_x = 512) in;
layout(std430, binding = 2) buffer ClutBuf { uint clut[]; };
uniform uvec4 uA;
uniform uvec4 uB;
void main()
{
    uint i = gl_LocalInvocationID.x;
    clut[uA.x * 512u + i] = clut[uA.y * 512u + i];
    memoryBarrierBuffer();
    barrier();
    uint cpsm = uA.w;
    uint psm = uB.z;
    uint csm = uB.x;
    uint csa = uB.y;
    bool four = psm == 20u || psm == 36u || psm == 44u;
    bool sixteen = cpsm == 2u || cpsm == 10u;
    uint count = four ? 16u : 256u;
    uint destBase = (csa & (sixteen ? 0x1Fu : 0x0Fu)) << 4u;
    bool suffix = csm == 0u && !sixteen && !four;
    uint first = suffix ? destBase : 0u;
    if (i < first || i >= count)
        return;
    uint sx;
    uint sy;
    uint sw = 1u;
    if (csm == 0u)
    {
        uint si = (i & ~0x18u) | ((i & 0x08u) << 1u) | ((i & 0x10u) >> 1u);
        sx = si & 0xFu;
        sy = si >> 4u;
    }
    else
    {
        uint cbw = uB.w & 0xFFu;
        sw = cbw != 0u ? cbw : 1u;
        sx = ((uB.w >> 8u) & 0xFFu) * 16u + i;
        sy = uB.w >> 16u;
    }
    uint raw = readPixel(cpsm, uA.z, sw, sx, sy);
    uint dest = (suffix ? i : destBase + i) & (sixteen ? 0x1FFu : 0xFFu);
    uint o = uA.x * 512u;
    clut[o + dest] = raw & 0xFFFFu;
    if (!sixteen)
        clut[o + dest + 256u] = raw >> 16u;
}
)GLSL";
