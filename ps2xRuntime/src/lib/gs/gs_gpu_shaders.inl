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
uint bitAddress(uint psm, uint bp, uint bw, uint x, uint y)
{
    // Page sizes are powers of two (64 x 32, 64 x 64, 128 x 64, 128 x 128): shifts, since a GPU divides slowly.
    uint l = layoutOf(psm);
    uint sx = l >= 6u ? 7u : 6u;
    uint sy = l < 2u ? 5u : (l == 7u ? 7u : 6u);
    uint swzOff = l < 2u ? l * 2048u : (l == 7u ? 28672u : (l - 1u) * 4096u);
    uint page = (bp >> 5u) + (y >> sy) * ((bw << 6u) >> sx) + (x >> sx);
    uint pix = (page << (sx + sy)) + ((bp & 31u) << (sx + sy - 5u)) + swz[swzOff + ((y & ((1u << sy) - 1u)) << sx) + (x & ((1u << sx) - 1u))];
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

// Per-draw parameters (std430, 96 bytes). Field layout must match DrawParams in gs_gpu_backend.cpp.
//  p0: tbp0, tbw, tex psm, texW | texH << 16
//  p1: flags, minU | maxU << 16, minV | maxV << 16, TEST (low 16 bits)
//  p2: TEXA (ta0 | ta1 << 8 | aem << 16), CLUT (slot | cpsm << 16 | csm << 22 | csa << 23), fog colour, output control
//  p3: DIMX low, DIMX high, colour mask, alpha
//  p4: LOD control (bit0 LOD on, bit1 LCM, bits2-4 max level, bit5 mipmap linear, bit6 MMAG linear, bit7 MMIN
//      linear, bits8-9 L), K as float bits, level 1, level 2   (level n = tbp | tbw << 14)
//  p5: levels 3-6
// RES (kDrawFsBody, kLoadFsBody, kFlushCsBody): render-target pixels per GS pixel and axis, a #define put in front of the
// body (see resDefine in gs_gpu_backend.cpp). RES 1 compiles exactly the text without the scaled parts.
// RES > 1: forScale() in gs_gpu_backend.cpp puts DEEP (the copy to the displayed 16-bit buffer keeps 8 bits per colour) and
// from16() (what a 16-bit target's pixel holds, 5 bits per colour) in front of the text.
// RES > 1 and p1.x bit 12: the texture is a render target, sampled at its own resolution (uDirect); then
//  p2.y: its rows in GS pixels | its width / 64 << 12 | 16-bit target << 31
// RES > 1 and p1.x bit 13: a resized UV sprite; the drawn pixels left of and above its first GS pixel's centre hold the
//  texture's first texel, where the position is just below 0 and would wrap.
static const char *kDrawFsBody = R"GLSL(
layout(std430, binding = 2) readonly buffer ClutBuf { uint clut[]; };
struct Params { uvec4 p0; uvec4 p1; uvec4 p2; uvec4 p3; uvec4 p4; uvec4 p5; };
layout(std430, binding = 3) readonly buffer ParamBuf { Params params[]; };
layout(binding = 1) uniform sampler2D uFrame;
#if RES > 1
layout(binding = 2) uniform sampler2D uDirect;
#endif
uniform uint uPass;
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
uvec4 fetchTexelAt(uint bp, uint bw, int u, int v, Params P)
{
    return convertTexel(readPixel(P.p0.z, bp, bw, uint(u), uint(v)), P);
}
#if RES > 1
// Wraps a render-target pixel coordinate in GS texels, keeping the position inside the texel; a clamped coordinate
// takes the outermost pixel of the edge texel.
int wrapDirect(int h, int size, uint mode, uint mn, uint mx)
{
    int c = h >= 0 ? h / RES : -((RES - 1 - h) / RES);
    int fr = h - c * RES;
    int w = wrapCoord(c, size, mode, mn, mx);
    if (mode == 1u || mode == 2u)
        fr = w > c ? 0 : (w < c ? RES - 1 : fr);
    return w * RES + fr;
}
// sampleTexture and sampleTextureLod in one, for RES > 1: the same LOD rules and filter, but as a loop with a single texel
// fetch (see sampleTexture).
// Direct source (p1.x bit 12): coordinates are its own pixels; pixels outside it come from local memory.
uvec4 sampleScaled(vec2 tc, float q, Params P)
{
    uint f = P.p1.x;
    uint lc = P.p4.x;
    bool direct = ((f >> 12u) & 1u) != 0u;
    bool linear = ((f >> 4u) & 1u) != 0u;
    uint lvl = 0u;
    int weight = 0;
    if ((lc & 1u) != 0u)
    {
        uint maxLevel = (lc >> 2u) & 7u;
        float k = uintBitsToFloat(P.p4.y);
        float aq = abs(q) > 1.0e-8 ? abs(q) : 1.0;
        float lod = ((lc >> 1u) & 1u) != 0u ? k : k - log2(aq) * float(1u << ((lc >> 8u) & 3u));
        bool minify = lod > 0.0;
        linear = ((lc >> (minify ? 7u : 6u)) & 1u) != 0u;
        if (minify && maxLevel != 0u)
        {
            bool blendLevels = ((lc >> 5u) & 1u) != 0u;
            lvl = min(uint(min(blendLevels ? lod : floor(lod + 0.5), 7.0)), maxLevel);
            if (blendLevels && lvl < maxLevel)
                weight = int((lod - float(lvl)) * 256.0);
        }
    }
    uint psm = P.p0.z;
    uint wrapU = f & 3u, wrapV = (f >> 2u) & 3u;
    int levels = weight > 0 ? 2 : 1;
    int taps = linear ? 4 : 1;
    ivec4 result = ivec4(0);
    for (int i = 0; i < levels; ++i)
    {
        uint l = lvl + uint(i);
        uint packed = l == 0u ? 0u : (l < 3u ? P.p4[l + 1u] : P.p5[l - 3u]);
        uint bp = l == 0u ? P.p0.x : packed & 0x3FFFu;
        uint bw = l == 0u ? P.p0.y : max((packed >> 14u) & 0x3Fu, 1u);
        int W = max(int(P.p0.w & 0xFFFFu) >> l, 1), H = max(int(P.p0.w >> 16u) >> l, 1);
        uint minU = (P.p1.y & 0xFFFFu) >> l, maxU = (P.p1.y >> 16u) >> l;
        uint minV = (P.p1.z & 0xFFFFu) >> l, maxV = (P.p1.z >> 16u) >> l;
        vec2 at = tc * (direct ? float(RES) : 1.0 / float(1u << l)) - (linear ? 0.5 : 0.0);
        if (((f >> 13u) & 1u) != 0u)
            at = max(at, vec2(0.0));
        vec2 c0 = floor(at);
        vec2 fr = at - c0;
        vec4 sum = vec4(0.0);
        for (int n = 0; n < taps; ++n)
        {
            ivec2 o = ivec2(n & 1, n >> 1);
            ivec2 c = ivec2(c0) + o;
            uint raw;
            uvec2 g;
            bool inside = false;
            if (direct)
            {
                c = ivec2(wrapDirect(c.x, W, wrapU, minU, maxU), wrapDirect(c.y, H, wrapV, minV, maxV));
                // A filtered sample on the target's last column or row: its outer neighbour is not in the target. It is
                // the edge pixel again, not what local memory holds there (old pictures: a line along the screen's edge).
                ivec2 past = ivec2(int((P.p2.y >> 12u) & 0x3Fu) * 64, int(P.p2.y & 0xFFFu)) * RES;
                c -= ivec2(equal(c, past)) * o;
                g = uvec2(c) / uint(RES);
                inside = g.y < (P.p2.y & 0xFFFu) && g.x < ((P.p2.y >> 12u) & 0x3Fu) * 64u;
            }
            else
                g = uvec2(wrapCoord(c.x, W, wrapU, minU, maxU), wrapCoord(c.y, H, wrapV, minV, maxV));
            if (inside)
            {
                vec4 t = clamp(texelFetch(uDirect, c, 0), 0.0, 1.0);
                bool sixteen = (P.p2.y >> 31u) != 0u;
                uvec4 b = sixteen ? from16(t) : uvec4(round(t * 255.0));
                raw = sixteen ? b.r | (b.g << 5u) | (b.b << 10u) | (b.a << 15u) : b.r | (b.g << 8u) | (b.b << 16u) | (b.a << 24u);
                if (packedBits(psm) == 24u)
                    raw &= 0xFFFFFFu;
            }
            else
                raw = readPixel(psm, bp, bw, g.x, g.y);
            vec4 t = vec4(convertTexel(raw, P));
            sum += linear ? t * ((o.x != 0 ? fr.x : 1.0 - fr.x) * (o.y != 0 ? fr.y : 1.0 - fr.y)) : t;
        }
        ivec4 r = ivec4(clamp(floor(sum + 0.5), 0.0, 255.0));
        result = i == 0 ? r : (result + (((r - result) * weight) >> 8)) & 0xFF;
    }
    return uvec4(result);
}
#else
// PS2 GS LOD: LOD = K (LCM 1), or K - log2(|Q|) * 2^L (LCM 0); <= 0 magnifies with MMAG, > 0 minifies with MMIN
// and, while mipmapping, picks levels (NEAREST rounds, LINEAR blends floor and floor + 1 by the fraction).
// Same rules as GSCpuBackend::TextureLod / SampleTextureLod. Without LOD (p4.x bit 0 clear): level 0, filter from p1.x.
// A loop with one texel fetch in the text. Written out for every level and texel there were some 65 copies of the fetch, and
// without its cache the driver (AMD, 12-23) needed 17 s to link that, and 20 s and more again at the first draw with each new
// blend state and target format.
uvec4 sampleTexture(vec2 tc, float q, Params P)
{
    uint f = P.p1.x;
    uint lc = P.p4.x;
    bool linear = ((f >> 4u) & 1u) != 0u;
    uint lvl = 0u;
    int weight = 0;
    if ((lc & 1u) != 0u)
    {
        uint maxLevel = (lc >> 2u) & 7u;
        float k = uintBitsToFloat(P.p4.y);
        float aq = abs(q) > 1.0e-8 ? abs(q) : 1.0;
        float lod = ((lc >> 1u) & 1u) != 0u ? k : k - log2(aq) * float(1u << ((lc >> 8u) & 3u));
        bool minify = lod > 0.0;
        linear = ((lc >> (minify ? 7u : 6u)) & 1u) != 0u;
        if (minify && maxLevel != 0u)
        {
            bool blendLevels = ((lc >> 5u) & 1u) != 0u;
            float level = blendLevels ? lod : floor(lod + 0.5);
            lvl = level >= float(maxLevel) ? maxLevel : uint(level);
            if (blendLevels && lvl < maxLevel)
                weight = int((lod - float(lvl)) * 256.0);
        }
    }
    uint wrapU = f & 3u, wrapV = (f >> 2u) & 3u;
    int levels = weight > 0 ? 2 : 1;
    int taps = linear ? 4 : 1;
    ivec4 result = ivec4(0);
    for (int i = 0; i < levels; ++i)
    {
        // Level: base pointer, buffer width, size, REGION_CLAMP bounds shifted by the level.
        uint l = lvl + uint(i);
        uint bp = P.p0.x, bw = P.p0.y;
        int W = int(P.p0.w & 0xFFFFu), H = int(P.p0.w >> 16u);
        uint minU = P.p1.y & 0xFFFFu, maxU = P.p1.y >> 16u, minV = P.p1.z & 0xFFFFu, maxV = P.p1.z >> 16u;
        vec2 at = tc;
        if (l != 0u)
        {
            uint packed = l == 1u ? P.p4.z : l == 2u ? P.p4.w : l == 3u ? P.p5.x : l == 4u ? P.p5.y : l == 5u ? P.p5.z : P.p5.w;
            bp = packed & 0x3FFFu;
            bw = max((packed >> 14u) & 0x3Fu, 1u);
            W = max(W >> l, 1);
            H = max(H >> l, 1);
            minU >>= l;
            maxU >>= l;
            minV >>= l;
            maxV >>= l;
            at = tc * (1.0 / float(1u << l));
        }
        vec2 s = at - 0.5;
        vec2 c0 = floor(s);
        vec2 fr = s - c0;
        ivec2 c = linear ? ivec2(c0) : ivec2(at);
        vec4 left = vec4(0.0), top = vec4(0.0);
        for (int n = 0; n < taps; ++n) // left, right of the upper row, then of the lower one
        {
            vec4 t = vec4(fetchTexelAt(bp, bw, wrapCoord(c.x + (n & 1), W, wrapU, minU, maxU), wrapCoord(c.y + (n >> 1), H, wrapV, minV, maxV), P));
            if ((n & 1) == 0)
                left = t;
            else
            {
                t = left + (t - left) * fr.x;
                if (n == 1)
                    top = t;
                else
                    left = clamp(floor(top + (t - top) * fr.y + 0.5), 0.0, 255.0);
            }
        }
        ivec4 r = ivec4(left);
        result = i == 0 ? r : (result + (((r - result) * weight) >> 8)) & 0xFF;
    }
    return uvec4(result);
}
#endif
)GLSL"
    // (two literals: MSVC takes at most 16,380 characters in one)
    R"GLSL(bool alphaTest(uint test, uint a)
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
#if RES > 1
        // A direct source has finer pixels than the 1/16 texel steps of UV, and so has a resized sprite: keep the exact position.
        if (((f >> 12u) & 3u) != 0u && (mode == 1u || mode == 2u))
            tc = mode == 1u ? vTex.xy / 16.0 : vTex.xy;
#endif
        // vTex.z carries the vertex Q in every mode (STQ divides by it; UV and sprite modes keep it for LOD).
#if RES > 1
        uvec4 t = sampleScaled(tc, vTex.z, P);
#else
        uvec4 t = sampleTexture(tc, vTex.z, P);
#endif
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
#if RES > 1
    if (scan != 0u && ((uint(gl_FragCoord.y) / uint(RES)) & 1u) == scan - 1u)
        discard;
#else
    if (scan != 0u && (uint(gl_FragCoord.y) & 1u) == scan - 1u)
        discard;
#endif
    bool abe = ((ctl >> 24u) & 1u) != 0u;
    uint fix = (ctl >> 16u) & 0xFFu;
    if (((ctl >> 26u) & 1u) != 0u)
    {
        // Exact GS pixel pipeline, reading the destination through a texture barrier.
        uint fpsm = ctl & 0x3Fu;
        bool f16 = ((ctl >> 25u) & 1u) != 0u;
        vec4 d = texelFetch(uFrame, ivec2(gl_FragCoord.xy), 0);
#if RES > 1
        uvec4 cd = f16 ? from16(d) * uvec4(8u, 8u, 8u, 128u) : uvec4(round(d * 255.0));
#else
        uvec4 cd = f16 ? uvec4(round(d * vec4(31.0, 31.0, 31.0, 1.0))) * uvec4(8u, 8u, 8u, 128u) : uvec4(round(d * 255.0));
#endif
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
#if RES > 1
        // At a larger size the 4 x 4 pattern is fine lines over every flat area, so the dithered copy keeps 8 bits instead.
        if (((ctl >> 27u) & 1u) != 0u && !DEEP)
#else
        if (((ctl >> 27u) & 1u) != 0u)
#endif
        {
            uvec2 q = uvec2(gl_FragCoord.xy) & 3u;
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
#if RES > 1
        // The mean of the PS2's 16 dithered values (matrix -4 .. 3, cut to 5 bits, shown as v * 255 / 31): the same brightness.
        if (f16 && DEEP && ((ctl >> 27u) & 1u) != 0u)
            oColor = vec4(round(clamp((vec3(o.rgb) - 4.0) * (255.0 / 248.0), 0.0, 255.0)) / 255.0, float(o.a >> 7u));
        else
#endif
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
uniform uvec4 uRt;
out vec4 oColor;
void main()
{
    uvec2 p = uvec2(gl_FragCoord.xy);
#if RES > 1
    p /= uint(RES);
#endif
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
void main()
{
    uvec2 p = gl_GlobalInvocationID.xy + uOrigin;
    if (p.x >= uSize.x || p.y >= uSize.y)
        return;
#if RES > 1
    // The value at the GS pixel's centre, not an average of its pixels: local memory then holds what RES 1 would have
    // written there. At an even RES the centre lies between four pixels: their mean for colours; depth and alpha (masks)
    // keep one pixel's value.
    ivec2 at = ivec2(p) * RES + (RES - 1) / 2;
    vec4 t = clamp(texelFetch(uSrc, at, 0), 0.0, 1.0);
    if ((RES & 1) == 0 && uRt.w != 2u)
        t.rgb = clamp((t.rgb + texelFetch(uSrc, at + ivec2(1, 0), 0).rgb + texelFetch(uSrc, at + ivec2(0, 1), 0).rgb + texelFetch(uSrc, at + 1, 0).rgb) * 0.25, 0.0, 1.0);
#else
    vec4 t = clamp(texelFetch(uSrc, ivec2(p), 0), 0.0, 1.0);
#endif
    uint v;
    if (uRt.w == 0u)
    {
        uvec4 c = uvec4(round(t * 255.0));
        v = c.r | (c.g << 8u) | (c.b << 16u) | (c.a << 24u);
    }
    else if (uRt.w == 1u)
    {
#if RES > 1
        uvec4 c = from16(t);
#else
        uvec4 c = uvec4(round(t * vec4(31.0, 31.0, 31.0, 1.0)));
#endif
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

// Presentation at the drawing resolution: the CRTC merge of GSCpuBackend::PresentFromLocalMemory, from the displayed
// buffers' render targets. uC1/uC2 = (DBX, DBY, 0 off / 1 32-bit / 2 24-bit / 3 16-bit, line doubling); uS1/uS2 = shown
// size in GS pixels; uMerge = (both circuits, factor from ALP, ALP, SLBG); uBack = BGCOLOR. Used with RES > 1 only.
static const char *kPresentFsBody = R"GLSL(
layout(binding = 0) uniform sampler2D uSrc1;
layout(binding = 1) uniform sampler2D uSrc2;
uniform uvec4 uC1, uC2, uMerge;
uniform uvec2 uS1, uS2;
uniform uint uBack;
uniform vec4 uShrink; // drawn pixels per output pixel (x, y) and the drawn size; x = 0: one to one
out vec4 oColor;
uvec4 circuit(sampler2D s, uvec4 c, uvec2 at)
{
    vec4 t = clamp(texelFetch(s, ivec2(c.xy * uint(RES) + uvec2(at.x, c.w != 0u ? at.y / 2u : at.y)), 0), 0.0, 1.0);
    if (c.z == 3u)
    {
        if (DEEP)
            return uvec4(uvec3(round(t.rgb * 255.0)), uint(round(t.a)) << 7u);
        uvec4 v = from16(t);
        return uvec4((v.rgb << 3u) | (v.rgb >> 2u), v.a << 7u);
    }
    uvec4 v = uvec4(round(t * 255.0));
    return uvec4(v.rgb, c.z == 2u ? 255u : v.a);
}
ivec3 picture(uvec2 at)
{
    ivec3 o;
    if (uMerge.x == 0u)
        o = ivec3((uC1.z != 0u ? circuit(uSrc1, uC1, at) : circuit(uSrc2, uC2, at)).rgb);
    else
    {
        o = ivec3(uBack & 0xFFu, (uBack >> 8u) & 0xFFu, (uBack >> 16u) & 0xFFu);
        if (uMerge.w == 0u && all(lessThan(at, uS2 * uint(RES))))
            o = ivec3(circuit(uSrc2, uC2, at).rgb);
        if (all(lessThan(at, uS1 * uint(RES))))
        {
            uvec4 c = circuit(uSrc1, uC1, at);
            int factor = int(uMerge.y != 0u ? uMerge.z : min(255u, c.a * 2u));
            ivec3 d = (ivec3(c.rgb) - o) * factor;
            o = clamp(o + sign(d) * (abs(d) / 255), ivec3(0), ivec3(255));
        }
    }
    return o;
}
void main()
{
    if (uShrink.x == 0.0)
    {
        oColor = vec4(vec3(picture(uvec2(gl_FragCoord.xy))) / 255.0, 1.0);
        return;
    }
    // Anti-aliasing: the mean of all drawn pixels under this one, each by the part of it that is covered.
    vec2 a = floor(gl_FragCoord.xy) * uShrink.xy, b = min(a + uShrink.xy, uShrink.zw);
    ivec2 first = ivec2(a), last = ivec2(ceil(b)) - 1;
    vec3 sum = vec3(0.0);
    for (int y = first.y; y <= last.y; ++y)
        for (int x = first.x; x <= last.x; ++x)
        {
            vec2 p = vec2(x, y), part = max(min(b, p + 1.0) - max(a, p), 0.0);
            sum += part.x * part.y * vec3(picture(uvec2(x, y)));
        }
    oColor = vec4(sum / ((b.x - a.x) * (b.y - a.y) * 255.0), 1.0);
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
