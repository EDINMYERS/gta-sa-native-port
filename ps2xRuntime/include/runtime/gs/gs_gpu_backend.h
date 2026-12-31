#pragma once

// GPU (OpenGL 4.5) GS raster backend, selected with PS2X_GS_BACKEND=gpu. See docs/gs_gpu_design.md.
//
// Draws run on a private GL context owned by a backend thread; every GSRasterBackend call is queued to it in
// stream order. Guest local memory stays authoritative in the 4 MiB VRAM array the frontend owns: transfers,
// CLUT-independent reads and presentation go through an embedded GSCpuBackend on that array, while render
// targets live in GPU textures and are written back (swizzled) when anything reads the pages they cover.
// Not included by generated game code.

#include "runtime/gs/gs_backend.h"

#include <cstdint>
#include <memory>
#include <vector>

struct GSRegisters;

class GSGpuBackend final : public GSRasterBackend
{
public:
    // Creates the backend and its GL context; null (with a message on stderr) when OpenGL 4.5 is unavailable.
    static std::unique_ptr<GSGpuBackend> Create();
    ~GSGpuBackend() override;

    // As GSCpuBackend::SetDisplayRegisters: the frame shown is captured in stream order at each vblank.
    void SetDisplayRegisters(const GSRegisters *regs);

    // Executes everything queued, then waits for the GPU (glFinish). For timing and tests.
    void WaitIdle();

    void Initialize(uint8_t *vram, uint32_t vramSize) override;
    void Reset() override;

    void Submit(const GSPrimitiveBatch &batch) override;
    // The same as Submit for `primitives` primitives in a row, all drawn with `state`; `vertices` holds vertexCount for each.
    void SubmitRun(const GSDrawState &state, const GSVertex *vertices, uint32_t vertexCount, uint32_t primitives);
    // PS2X_GS_RUNS=2: a primitive the old way would have sent now. Compared with those of SubmitRun, not drawn.
    void ExpectPrimitive(const GSPrimitiveBatch &batch);
    void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override;

    void BeginTransfer(const GSTransferCommand &command) override;
    void UploadImage(const uint8_t *data, uint32_t sizeBytes) override;

    void Flush() override;
    void TextureFlush() override;
    void Sync(GSSyncReason reason) override;
    PresentationFrame Present(const GSPresentationRequest &request) override;

    bool ClearFramebuffer(const GSContext &context, uint32_t rgba) override;
    uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override;

    uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override;
    void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override;
    void SnapshotVram(std::vector<uint8_t> &out) const override;
    GSTransferSnapshot GetTransferSnapshot() const override;

    struct Stats
    {
        uint64_t primitives = 0;
        uint64_t drawCalls = 0;
        uint64_t kicks = 0;
        uint64_t rtFlushes = 0;
        uint64_t rtLoads = 0;
        uint64_t clutLoads = 0;
        uint64_t pagesUploaded = 0;
        uint64_t pagesDownloaded = 0;
        uint64_t unsupportedBlends = 0;
    };
    Stats GetStats() const;

    struct Impl;

private:
    GSGpuBackend();
    std::unique_ptr<Impl> m_impl;
};
