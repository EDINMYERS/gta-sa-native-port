// VU1 HLE: RenderWare PS2 world pipeline "worldA" (see ps2_vu1_hle.cpp for how it is identified).

#include "ps2_vu1_hle_impl.h"

namespace ps2vu
{
namespace hle
{
    Result runWorldA(Ctx &ctx, uint32_t entryPc, bool mscal)
    {
        (void)ctx;
        (void)entryPc;
        (void)mscal;
        return Result::Decline;
    }
}
}
