# GS GPU backend (phase 1)

`PS2X_GS_BACKEND=gpu` replaces the software rasterizer (`GSCpuBackend`) with `GSGpuBackend`, an OpenGL 4.5
renderer. The default stays the CPU backend; if the GPU backend cannot start (no 4.5 core context, shader
compile failure, non-Windows build) the runtime logs it and falls back to the CPU backend.

Files:
- `ps2xRuntime/include/runtime/gs/gs_gpu_backend.h`: the class (not included by generated code).
- `ps2xRuntime/src/lib/gs/gs_gpu_backend.cpp`: GL loader, thread, coherence, batching.
- `ps2xRuntime/src/lib/gs/gs_gpu_shaders.inl`: GLSL (draw, render-target load/flush, CLUT load).
- `ps2xTest/gs_cache/gs_gpu_compare.cpp`: `ps2_gs_gpu_compare`, replays a PCSX2 GS dump through both backends.

## Why OpenGL 4.5

- The GS model needs three things from the API: arbitrary reads of guest VRAM in shaders (swizzled
  textures, CLUT), compute for VRAM write-back, and dual-source blending plus a frame read-back path for
  blend modes fixed-function blending cannot express. GL 4.5 has all of these (SSBOs, compute,
  `glTextureBarrier`, dual-source blending) with no extra dependency: `opengl32` ships with Windows,
  functions are loaded with `wglGetProcAddress`, and nothing has to be installed.
- The runtime presents through raylib, which is itself OpenGL. A GL backend can later present its texture
  directly (shared context), which Vulkan/D3D12 would need interop for.
- Vulkan or D3D12 would give lower driver overhead and explicit barriers. The backend's structure (a
  recorded op list executed at a kick, a single VRAM buffer, per-batch parameter records) maps one to one
  onto command buffers, so a port is mechanical if driver overhead ever dominates. At phase 1 numbers
  (tens of draws per frame per batch key, 2-3 k draws per frame) it does not.

## Interface

`GSGpuBackend` implements `GSRasterBackend` unchanged (gs_backend.h is included by generated code and was
not edited). The frontend still parses GIF packets and calls `Submit` once per primitive; the backend:

- runs a private WGL context on its own thread (hidden window). Public calls enqueue commands
  (`Submit`, `LoadClut`, `BeginTransfer`, `UploadImage`) and return; calls that need results
  (`ReadVram`, `SnapshotVram`, `ConsumeLocalToHostBytes`, `ClearFramebuffer`, `Present` without a capture)
  run synchronously on the GL thread (`runSync`).
- keeps the guest-visible VRAM image (`vram`, 4 MiB, the pointer passed to `Initialize`) authoritative for
  the CPU, and a mirror of it in a 4 MiB SSBO for the GPU.
- records an op list (Draw, Upload, RtFlush, RtLoad, ClutLoad) and executes it at a "kick" (queue idle
  for 1.5 ms, a sync point, or 4 M vertices). Consecutive primitives with identical state (`BatchKey`,
  compared with memcmp) extend the same draw.
- exposes `Stats` (draws, kicks, RT flushes/loads, pages moved, approximated blends) and `WaitIdle()`.

## VRAM coherence

Two page bitsets (8 KiB pages, 512 of them):
- `cpuDirty`: pages the CPU image changed (host-to-local transfers, `WriteVram`, local-to-local copies run
  by the CPU backend's code). Uploaded to the SSBO before the next draw that may read them.
- `gpuDirty`: pages a render-target flush wrote into the SSBO. Downloaded before any CPU read of them
  (`ReadVram`, local-to-host transfers, transfers whose source or destination overlaps, presentation).

Render targets (RTs) are GL textures keyed by (base page, width, format class): `RGBA8` for CT32/CT24,
`RGB5_A1` for CT16/CT16S, `DEPTH_COMPONENT32F` (value / 2^bits) for Z32/Z24/Z16/Z16S. They are
`fbw*64 x 1024`. On creation an RT is loaded from the SSBO by a fullscreen pass that unswizzles the
pages (`RtLoad`). Drawing marks the RT dirty and grows its dirty rectangle; a flush (`RtFlush`, compute,
swizzled write with atomics for 16-bit formats) writes only that rectangle back and marks its pages
`gpuDirty`.

When to flush:
- texture from render target: before a batch whose texture pages overlap a dirty RT. If the RT is the
  frame being drawn (feedback), each primitive flushes the previous one's rectangle (the GS reads what the
  previous primitive wrote).
- a CPU-side read or transfer touching RT pages (pages are then downloaded).
- a new RT overlapping an existing one: the old one is flushed and evicted, so RTs never alias.
- presentation: all colour RTs.

Frame and Z sharing memory: drawn without the depth buffer (counted in `unsupportedBlends`).

## Textures, CLUT, caching

Phase 1 has no texture cache: the fragment shader samples straight from the VRAM SSBO through per-format
swizzle tables (built from the same `ps2_gs_psm*.h` tables the CPU uses), applying TEXA, CLUT, wrap modes
(REPEAT, CLAMP, REGION_CLAMP, REGION_REPEAT), nearest or bilinear (at coordinate - 0.5, as the CPU) and
the TFX combine with the CPU backend's integer maths. A texture is therefore never stale: the only
requirement is that `cpuDirty` pages are uploaded before the draw, which batch setup does.

CLUT: `LoadClut` follows CLD (including the CBP compare modes) and records a `ClutLoad` op: a compute
shader copies the previous slot and loads the entries (CSM1 with the bit 3/4 swap, CSM2, CSA offset) into
a new slot of a 1024 x 512-entry ring. Draws carry their slot index, so CLUT changes do not break batches'
correctness.

Later: a real texture cache (decode to GL textures by TBP/PSM/CLUT hash, invalidate by page) is phase 2,
needed with upscaling and to cut shader ALU; TEXFLUSH is currently a no-op, which is correct because
nothing is cached.

## Pixel pipeline mapping

- Coordinates: vertices go through XYOFFSET on the CPU side; triangles sample at pixel centres; sprites are
  truncated to integers with the CPU backend's span and UV rules, drawn as two triangles; lines and points
  at pixel centres. `glClipControl(LOWER_LEFT, ZERO_TO_ONE)` and `GL_DEPTH_CLAMP`.
- Scissor: `glScissor` (SCISSOR_x clipped to the RT).
- Depth: ZTST from TEST bits 17-18 (NEVER skips the batch, ALWAYS, GEQUAL, GREATER), `glDepthMask` from
  ZMSK. Z is written as z / 2^bits into a float depth buffer (exact for Z16/Z24, Z32 rounds to 24 bits of
  mantissa).
- Alpha test: in the shader (all ATST modes). AFAIL FB_ONLY / ZB_ONLY / RGB_ONLY run as a second pass with
  the test inverted and the matching colour/depth masks.
- FBMSK: whole bytes through `glColorMask`; partial bytes through the exact path.
- FBA, CT24 alpha, fog, SCANMSK (discard): in the shader.
- Alpha blending, `(A - B) * C >> 7 + D`:
  - the common modes map to GL blend equations with dual-source blending (factor As/128 or FIX/128 from
    the second output, `GL_DST_ALPHA` for Ad on 16-bit frames). `Cs*As + Cd*(1-As)` (ALPHA=0x44, GTA's
    usual mode) outputs a premultiplied source biased by just under half a step so the blender's rounding
    reproduces the GS floor.
  - the "exact path" handles what fixed function cannot: approximated modes (Ad on 32-bit frames, ...),
    COLCLAMP wrap, PABE, dithering (16-bit frames), DATE/DATM, FBMSK bits within a byte and blended 16-bit
    frames. The shader reads the destination with `texelFetch` from the RT bound as a texture, computes
    the GS formula in integers and writes the result; overlapping primitives within such a draw are split
    with `glTextureBarrier` between them (bounding-box test).
  - `PS2X_GS_GPU_EXACT=1` uses the exact path for every blended draw (bit-exact blending, about 5x the
    draw calls), `=0` never.

## Presentation

`Present` reuses the CPU backend's presentation code (PMODE, both circuits, DISPFB/DISPLAY, merge): the GPU
backend flushes all colour RTs, downloads the pages and passes a VRAM snapshot to a thread-local
`GSCpuBackend::Present`. With display registers set (`SetDisplayRegisters`, as the runtime does) the
snapshot is captured at each vsync in GS-stream order, like the CPU backend's async mode. Later: present
the RT texture directly from a shared context (no 4 MiB download per frame), needed for upscaling.

## Measurements (RX 6900 XT, `ps2_gs_gpu_compare`, 3 passes, warm frames)

| dump | worst PSNR vs CPU | pixels off by >16 | CPU ms/frame (1 thread) | GPU ms/frame | frontend only |
|---|---|---|---|---|---|
| airport.gs | 43.1 dB | 0.02% | 306 | 30 | 1.3 |
| lsdusk.gs | 46.7 dB | 0.01% | 380 | 21 | 0.8 |

With `PS2X_GS_GPU_EXACT=1`: airport 55.6 dB, 2% of pixels differ at all, 145 ms/frame. Remaining
default-mode differences are +-1 rounding (bilinear filtering and gouraud/UV interpolation in float vs the
CPU's fixed point). GPU time includes the per-vsync wait for the GPU and the VRAM capture for presentation.

## Phase 1 gaps

- Mipmapping / LOD (level 0 only), MXL/MIPTBP.
- As > 128 (factor clamped to 1 on the fixed-function path; exact path is correct).
- Frame and Z in the same memory (drawn without Z).
- Z32 precision (float depth, 24-bit mantissa).
- Presentation through a VRAM download; no upscaling (resolution multiplier needs presentation from the
  RT and a texture cache that understands scaled RTs).
- Non-Windows platforms (stubs; `Create()` returns null).
- No texture cache; draw-call count rises with texture-from-RT feedback (one flush per primitive).

## Later phases

1. In-game validation (lead), then make the GPU backend the default when it is.
2. Present the RT directly; resolution multiplier (RTs scaled, flush downsamples).
3. Texture cache with page-based invalidation; mipmaps.
4. PCSX2-style fixes as needed: channel shuffles, half-pixel offsets for upscaling, target conversions
   (32-bit RT read as 16-bit/8-bit textures without a round trip through VRAM).
