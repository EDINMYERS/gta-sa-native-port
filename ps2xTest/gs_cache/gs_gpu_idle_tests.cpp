#include "gs_test_support.h"
#include "runtime/gs/gs_gpu_backend.h"

#include <chrono>
#include <thread>

using namespace GSTest;

// The GPU renderer's own thread submits what it has recorded when no work arrives for 1.5 ms. That may happen anywhere in a
// batch, and must not change what the rest of the batch draws. Needs OpenGL 4.5; without it the tests pass without a check.
namespace
{
    constexpr uint32_t kGrassBase = 32u, kGlowBase = 1024u;

    void idle()
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    GSTex0Reg solidTexture(GSGpuBackend &gpu, uint32_t base, uint32_t color)
    {
        GSTex0Reg tex = texture(GS_PSM_CT32, base);
        tex.tbw = 1;
        tex.tw = tex.th = 3;
        for (uint32_t y = 0; y < 8u; ++y)
            for (uint32_t x = 0; x < 8u; ++x)
                gpu.WriteVram(GS_PSM_CT32, base, 1u, x, y, color);
        return tex;
    }

    // One pixel at (x, 0) of the output page; the scissor holds x 0..15.
    GSPrimitiveBatch pixelAt(const GSTex0Reg &tex, uint32_t x)
    {
        GSPrimitiveBatch batch = sprite(tex, 1, 1);
        batch.state.textureWidth = batch.state.textureHeight = 8;
        batch.state.context.scissor.x1 = 15;
        batch.vertices[0].x = static_cast<float>(x);
        batch.vertices[1].x = static_cast<float>(x + 1u);
        return batch;
    }

    uint32_t pixel(GSGpuBackend &gpu, uint32_t x)
    {
        return gpu.ReadVram(GS_PSM_CT32, kOutputPage * 32u, 1u, x, 0u);
    }

    // A pause while everything of the batch so far lay outside the picture (GTA SA: grass off the screen).
    void pauseAfterCulled()
    {
        std::vector<uint8_t> vram(kVramSize);
        auto gpu = GSGpuBackend::Create();
        if (!gpu)
        {
            std::cout << "SKIP no OpenGL 4.5\n";
            return;
        }
        gpu->Initialize(vram.data(), kVramSize);
        const GSTex0Reg grass = solidTexture(*gpu, kGrassBase, kRed), glow = solidTexture(*gpu, kGlowBase, kGreen);
        gpu->Submit(pixelAt(grass, 0u)); // makes the target, so that the next batch has nothing to record but its draws
        idle();
        gpu->Submit(pixelAt(grass, 40u)); // outside the scissor
        idle();
        gpu->Submit(pixelAt(grass, 4u));
        gpu->Submit(pixelAt(glow, 8u));
        expectEqual(pixel(*gpu, 0u), kRed, "before the pause");
        expectEqual(pixel(*gpu, 4u), kRed, "same batch after the pause keeps its texture");
        expectEqual(pixel(*gpu, 8u), kGreen, "the next batch");
    }

    // The same with a visible primitive before the pause.
    void pauseAfterVisible()
    {
        std::vector<uint8_t> vram(kVramSize);
        auto gpu = GSGpuBackend::Create();
        if (!gpu)
        {
            std::cout << "SKIP no OpenGL 4.5\n";
            return;
        }
        gpu->Initialize(vram.data(), kVramSize);
        const GSTex0Reg grass = solidTexture(*gpu, kGrassBase, kRed), glow = solidTexture(*gpu, kGlowBase, kGreen);
        gpu->Submit(pixelAt(grass, 0u));
        idle();
        gpu->Submit(pixelAt(grass, 4u));
        gpu->Submit(pixelAt(glow, 8u));
        expectEqual(pixel(*gpu, 0u), kRed, "before the pause");
        expectEqual(pixel(*gpu, 4u), kRed, "after the pause");
        expectEqual(pixel(*gpu, 8u), kGreen, "the next batch");
    }

    // A render target that needs more rows takes the pages of the one behind it, which goes back to memory first and leaves the
    // list of targets. `another`: a third one stands behind it in that list.
    void growOverNeighbour(bool another)
    {
        constexpr uint32_t kPage = 200u, kNextPage = 201u, kFarPage = 300u; // 64 x 32 pixels each
        std::vector<uint8_t> vram(kVramSize);
        auto gpu = GSGpuBackend::Create();
        if (!gpu)
        {
            std::cout << "SKIP no OpenGL 4.5\n";
            return;
        }
        gpu->Initialize(vram.data(), kVramSize);
        const GSTex0Reg red = solidTexture(*gpu, kGrassBase, kRed), green = solidTexture(*gpu, kGlowBase, kGreen), blue = solidTexture(*gpu, 2048u, kBlue);
        const auto draw = [&gpu](const GSTex0Reg &tex, uint32_t page, uint32_t y, uint32_t rows)
        {
            GSPrimitiveBatch batch = pixelAt(tex, 0u);
            batch.state.context.frame.fbp = page;
            batch.state.context.scissor.y1 = static_cast<decltype(batch.state.context.scissor.y1)>(rows - 1u);
            batch.vertices[0].y = static_cast<float>(y);
            batch.vertices[1].y = static_cast<float>(y + 1u);
            gpu->Submit(batch);
        };
        const auto read = [&gpu](uint32_t page, uint32_t y) { return gpu->ReadVram(GS_PSM_CT32, page * 32u, 1u, 0u, y); };
        draw(red, kNextPage, 0u, 32u);
        draw(green, kPage, 0u, 32u);
        if (another)
            draw(blue, kFarPage, 0u, 32u);
        draw(green, kPage, 40u, 64u);
        expectEqual(read(kPage, 40u), kGreen, "drawn after it has grown");
        expectEqual(read(kPage, 0u), kGreen, "drawn before");
        expectEqual(read(kPage, 32u), kRed, "taken over from the neighbour");
        if (another)
            expectEqual(read(kFarPage, 0u), kBlue, "the third target");
    }
    void grownTarget() { growOverNeighbour(false); }
    void grownTargetAndAnother() { growOverNeighbour(true); }
}

int main(int argc, char **argv)
{
    return run(argc, argv, {{"pause_after_culled", pauseAfterCulled}, {"pause_after_visible", pauseAfterVisible},
                            {"grown_target", grownTarget}, {"grown_target_and_another", grownTargetAndAnother}});
}
