#include "gs_test_support.h"

using namespace GSTest;

// TEX1 level of detail and mipmapping, DTHE/DIMX, COLCLAMP and SCANMSK in the CPU rasterizer.
namespace
{
    constexpr uint32_t kLevel0Color = 0x80000080u; // red 0x80
    constexpr uint32_t kLevel1Color = 0x80008000u; // green 0x80
    constexpr uint32_t kLevel2Color = 0x80800000u; // blue 0x80
    constexpr uint32_t kLevel1Base = 64u;
    constexpr uint32_t kLevel2Base = 96u;

    uint64_t tex1(bool lcm, uint32_t mxl, bool mmag, uint32_t mmin, uint32_t l, int k16)
    {
        return (lcm ? 1ull : 0ull) | (uint64_t(mxl & 7u) << 2) | (mmag ? 1ull << 5 : 0ull) | (uint64_t(mmin & 7u) << 6) |
               (uint64_t(l & 3u) << 19) | (uint64_t(static_cast<uint32_t>(k16) & 0xFFFu) << 32);
    }

    void fill(BackendFixture& f, uint32_t base, uint32_t size, uint32_t color)
    {
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x)
                f.backend.WriteVram(GS_PSM_CT32, base, 1u, x, y, color);
    }

    // An 8x8 CT32 texture (TBW 1) with a solid colour per level: 8x8, 4x4 and 2x2.
    GSTex0Reg mipTexture(BackendFixture& f)
    {
        GSTex0Reg tex = texture(GS_PSM_CT32, 32u);
        tex.tbw = 1;
        tex.tw = tex.th = 3;
        fill(f, 32u, 8u, kLevel0Color);
        fill(f, kLevel1Base, 4u, kLevel1Color);
        fill(f, kLevel2Base, 2u, kLevel2Color);
        return tex;
    }

    GSPrimitiveBatch mipSprite(const GSTex0Reg& tex, uint64_t tex1Reg, float q = 1.0f)
    {
        GSPrimitiveBatch batch = sprite(tex, 1, 1);
        batch.state.textureWidth = batch.state.textureHeight = 8;
        batch.state.context.tex1 = tex1Reg;
        batch.state.context.miptbp1 = uint64_t(kLevel1Base) | (1ull << 14) | (uint64_t(kLevel2Base) << 20) | (1ull << 34);
        batch.state.colclamp = 1;
        batch.state.context.scissor.x1 = batch.state.context.scissor.y1 = 63;
        for (auto& vertex : batch.vertices)
            vertex.q = q;
        return batch;
    }

    uint32_t drawAndRead(BackendFixture& f, const GSPrimitiveBatch& batch, uint32_t x = 0, uint32_t y = 0, uint8_t psm = GS_PSM_CT32)
    {
        f.backend.Submit(batch);
        return f.backend.ReadVram(psm, kOutputPage * 32u, 1u, x, y);
    }

    void mipNearestFixedLod()
    {
        BackendFixture f;
        const GSTex0Reg tex = mipTexture(f);
        // LCM=1: LOD = K. NEAREST_MIPMAP_NEAREST picks the level nearest K, clamped to MXL.
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 2, 0, -16))), kLevel0Color, "K=-1 magnifies level 0");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 2, 0, 6))), kLevel0Color, "K=0.375 rounds to level 0");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 2, 0, 16))), kLevel1Color, "K=1 selects level 1");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 2, 0, 24))), kLevel2Color, "K=1.5 rounds to level 2");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 2, 0, 80))), kLevel2Color, "K=5 clamps to MXL");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 1, false, 2, 0, 80))), kLevel1Color, "MXL=1 caps the level");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 1, 0, 32))), kLevel0Color, "non-mipmap MMIN samples level 0");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 0, false, 2, 0, 32))), kLevel0Color, "MXL=0 samples level 0");
    }

    void mipLodFromQ()
    {
        BackendFixture f;
        const GSTex0Reg tex = mipTexture(f);
        // LCM=0: LOD = (log2(1/Q) << L) + K.
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(false, 2, false, 2, 0, 0), 1.0f)), kLevel0Color, "Q=1 is level 0");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(false, 2, false, 2, 0, 0), 0.5f)), kLevel1Color, "Q=1/2 is level 1");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(false, 2, false, 2, 0, 0), 0.25f)), kLevel2Color, "Q=1/4 is level 2");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(false, 2, false, 2, 1, 0), 0.5f)), kLevel2Color, "L=1 doubles the LOD");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(false, 2, false, 2, 0, -16), 0.5f)), kLevel0Color, "K offsets the LOD");
    }

    void mipTriangleLodFromQ()
    {
        BackendFixture f;
        const GSTex0Reg tex = mipTexture(f);
        GSPrimitiveBatch batch = mipSprite(tex, tex1(false, 2, false, 2, 0, 0), 0.5f);
        batch.vertexCount = 3;
        batch.state.prim.type = GS_PRIM_TRIANGLE;
        batch.state.prim.fst = false;
        const float xs[3] = {0.0f, 4.0f, 0.0f};
        const float ys[3] = {0.0f, 0.0f, 4.0f};
        for (int i = 0; i < 3; ++i)
        {
            batch.vertices[i].x = xs[i];
            batch.vertices[i].y = ys[i];
            batch.vertices[i].s = 0.25f * 0.5f; // S/Q = 1/4 of the texture, inside every level
            batch.vertices[i].t = 0.25f * 0.5f;
        }
        expectEqual(drawAndRead(f, batch), kLevel1Color, "STQ triangle with Q=1/2 samples level 1");
    }

    void mipTrilinear()
    {
        BackendFixture f;
        const GSTex0Reg tex = mipTexture(f);
        // NEAREST_MIPMAP_LINEAR with K=0.5: half level 0, half level 1.
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 3, 0, 8))), 0x80004040u, "K=0.5 blends levels 0 and 1");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 3, 0, 16))), kLevel1Color, "K=1 is exactly level 1");
        expectEqual(drawAndRead(f, mipSprite(tex, tex1(true, 2, false, 3, 0, 40))), kLevel2Color, "K beyond MXL stays on the last level");
    }

    void mipAutoBase()
    {
        BackendFixture f;
        GSTex0Reg tex = texture(GS_PSM_CT32, 32u);
        tex.tbw = 1;
        tex.tw = tex.th = 3;
        fill(f, 32u, 8u, kLevel0Color);
        // MTBA: level 1 follows level 0 (64 x 8 x 4 bytes = 8 blocks), TBW 1.
        fill(f, 40u, 4u, kLevel1Color);
        GSPrimitiveBatch batch = mipSprite(tex, tex1(true, 1, false, 2, 0, 16) | (1ull << 9));
        batch.state.context.miptbp1 = 0u;
        expectEqual(drawAndRead(f, batch), kLevel1Color, "MTBA places level 1 after the base level");
    }

    void magMinFilterSplit()
    {
        BackendFixture f;
        GSTex0Reg tex = texture(GS_PSM_CT32, 32u);
        tex.tbw = 1;
        tex.tw = tex.th = 3;
        fill(f, 32u, 8u, 0x80000000u);
        for (uint32_t y = 0; y < 8u; ++y)
            f.backend.WriteVram(GS_PSM_CT32, 32u, 1u, 1u, y, 0x800000F0u);
        // Sampling at u=1 sits between texels 0 and 1 for a bilinear fetch.
        GSPrimitiveBatch magnified = mipSprite(tex, tex1(true, 0, false, 1, 0, -16));
        expectEqual(drawAndRead(f, magnified), 0x800000F0u, "LOD <= 0 uses MMAG (nearest)");
        GSPrimitiveBatch minified = mipSprite(tex, tex1(true, 0, false, 1, 0, 16));
        expectEqual(drawAndRead(f, minified), 0x80000078u, "LOD > 0 uses MMIN (linear)");
    }

    GSPrimitiveBatch flatSprite(uint8_t framePsm, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
    {
        GSPrimitiveBatch batch = sprite(texture(), 0, 0);
        batch.state.prim.tme = false;
        batch.state.context.frame.psm = framePsm;
        batch.state.colclamp = 1;
        batch.state.context.scissor.x1 = batch.state.context.scissor.y1 = 63;
        for (auto& vertex : batch.vertices)
        {
            vertex.r = r;
            vertex.g = g;
            vertex.b = b;
            vertex.a = a;
        }
        return batch;
    }

    void colclampWrap()
    {
        for (uint64_t clamp : {1ull, 0ull})
        {
            BackendFixture f;
            f.backend.WriteVram(GS_PSM_CT32, kOutputPage * 32u, 1u, 0, 0, 0x80C0C0C0u);
            GSPrimitiveBatch batch = flatSprite(GS_PSM_CT32, 0x80, 0x20, 0x40, 0x80);
            batch.state.prim.abe = true;
            // Cs * FIX/128 + Cd with FIX = 0x80.
            batch.state.context.alpha = 0u | (2u << 2) | (2u << 4) | (1u << 6) | (0x80ull << 32);
            batch.state.colclamp = clamp;
            const uint32_t expected = clamp ? 0x80FFE0FFu : 0x8000E040u;
            expectEqual(drawAndRead(f, batch), expected, clamp ? "COLCLAMP=1 saturates" : "COLCLAMP=0 wraps to 8 bits");
        }
    }

    void ditherCt16()
    {
        BackendFixture f;
        GSPrimitiveBatch batch = flatSprite(GS_PSM_CT16, 0x85, 0x85, 0x85, 0x80);
        batch.vertices[1].x = 2;
        batch.state.dthe = 1;
        // DIMX[0][0] = +3, DIMX[0][1] = -4.
        batch.state.dimx = 3ull | (4ull << 4);
        f.backend.Submit(batch);
        const uint32_t p0 = f.backend.ReadVram(GS_PSM_CT16, kOutputPage * 32u, 1u, 0, 0);
        const uint32_t p1 = f.backend.ReadVram(GS_PSM_CT16, kOutputPage * 32u, 1u, 1, 0);
        expectEqual(p0, 0x8000u | (0x11u << 10) | (0x11u << 5) | 0x11u, "+3 dither rounds 0x85 up to 5-bit 0x11");
        expectEqual(p1, 0x8000u | (0x10u << 10) | (0x10u << 5) | 0x10u, "-4 dither keeps 0x85 at 5-bit 0x10");

        BackendFixture g;
        GSPrimitiveBatch full = flatSprite(GS_PSM_CT32, 0x85, 0x85, 0x85, 0x80);
        full.state.dthe = 1;
        full.state.dimx = 3ull;
        expectEqual(drawAndRead(g, full), 0x80858585u, "32-bit frames are not dithered");
    }

    void scanmsk()
    {
        for (uint64_t msk : {0ull, 2ull, 3ull})
        {
            BackendFixture f;
            GSPrimitiveBatch batch = flatSprite(GS_PSM_CT32, 0x10, 0x20, 0x30, 0x80);
            batch.vertices[1].y = 2;
            batch.state.scanmsk = msk;
            f.backend.Submit(batch);
            const uint32_t row0 = f.backend.ReadVram(GS_PSM_CT32, kOutputPage * 32u, 1u, 0, 0);
            const uint32_t row1 = f.backend.ReadVram(GS_PSM_CT32, kOutputPage * 32u, 1u, 0, 1);
            expectEqual(row0, msk == 2u ? 0u : 0x80302010u, "even row");
            expectEqual(row1, msk == 3u ? 0u : 0x80302010u, "odd row");
        }
    }
}

int main(int argc, char** argv)
{
    return run(argc, argv, {
        {"mip_nearest_fixed_lod", mipNearestFixedLod}, {"mip_lod_from_q", mipLodFromQ},
        {"mip_triangle_lod_from_q", mipTriangleLodFromQ}, {"mip_trilinear", mipTrilinear},
        {"mip_auto_base", mipAutoBase}, {"mag_min_filter_split", magMinFilterSplit},
        {"colclamp_wrap", colclampWrap}, {"dither_ct16", ditherCt16}, {"scanmsk", scanmsk}
    });
}
