#ifndef PS2_VU1_AOT_GEN_H
#define PS2_VU1_AOT_GEN_H

// Internal: included by the generated VU1 AOT sources (see ps2_vu1_aot.h) and nothing else.
// Each helper is the code the trace engine's runVariant/runGroup/execPairTraced runs for one op.

#include "ps2_vu1_fast_impl.h"

namespace ps2vu
{
namespace aotgen
{
    using namespace ps2vu::fastimpl;
    using Impl = ps2vu::FastVu::Impl;
    using TVariant = Impl::TVariant;

    // dst lanes in compMask (bit c = component c) = src.
    VU_INLINE void blendC(float *dst, const float *src, uint32_t compMask)
    {
        const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[compMask]));
        _mm_store_ps(dst, _mm_or_ps(_mm_and_ps(m, _mm_load_ps(src)), _mm_andnot_ps(m, _mm_load_ps(dst))));
    }

    VU_INLINE void copyV(float *dst, const float *src) { _mm_store_ps(dst, _mm_load_ps(src)); }

    // TO_Q
    VU_INLINE void commitQ(Impl &im, uint32_t slot)
    {
        const Impl::Scalar &e = im.ts[slot];
        im.q = e.value;
        const uint32_t di = e.statusDi & 0x30u;
        im.status = (im.status & 0xFCFu) | di | (di << 6);
    }

    // TO_STORE (kickTo: base + aux - 1)
    inline void commitStore(Impl &im, uint32_t slot, uint64_t kickTo)
    {
        const Impl::StoreEntry &e = im.tst[slot];
        if (!e.ready)
            return;
        if (im.kickActive)
            im.catchUpKick(kickTo);
        if (im.data && e.address + 16u <= im.dataSize)
        {
            uint32_t old[4];
            std::memcpy(old, im.data + e.address, 16);
            for (uint32_t k = 0; k < 4u; ++k)
                if (e.lanes & laneBit(k))
                    old[k] = e.words[k];
            std::memcpy(im.data + e.address, old, 16);
        }
    }

    // End of every pair: VF0 and VI0 back to their constants.
    VU_INLINE void resetZero(Impl &im)
    {
        _mm_store_ps(im.vf[0], _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f));
        im.vi[0] = 0;
    }
}
}

#endif
