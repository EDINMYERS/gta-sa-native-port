#include "Common.h"
#include "Deci2.h"

namespace ps2_stubs
{
    // libkernel DECI2 client wrappers (they pack their arguments and call the
    // Deci2Call syscall). There is no DECI2 debug host, so every call fails
    // the way libkernel reports it: a negative return. sceDeci2Open failing
    // makes sceTtyInit and the other DECI2 users back off. Each name is
    // logged once instead of throwing.
    namespace
    {
        void failDeci2Call(const char *name, std::atomic<bool> &logged, R5900Context *ctx)
        {
            if (!logged.exchange(true, std::memory_order_relaxed))
            {
                std::cerr << "[deci2] " << name << " -> -1 (no DECI2 host), a0=0x" << std::hex
                          << getRegU32(ctx, 4) << " RA=0x" << getRegU32(ctx, 31) << std::dec << std::endl;
            }
            setReturnS32(ctx, -1);
        }
    }

#define PS2_DECI2_FAIL_STUB(name)                                              \
    void name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)          \
    {                                                                          \
        (void)rdram;                                                           \
        (void)runtime;                                                         \
        static std::atomic<bool> s_logged{false};                              \
        failDeci2Call(#name, s_logged, ctx);                                   \
    }

    PS2_DECI2_FAIL_STUB(sceDeci2Close)
    PS2_DECI2_FAIL_STUB(sceDeci2ExLock)
    PS2_DECI2_FAIL_STUB(sceDeci2ExRecv)
    PS2_DECI2_FAIL_STUB(sceDeci2ExReqSend)
    PS2_DECI2_FAIL_STUB(sceDeci2ExSend)
    PS2_DECI2_FAIL_STUB(sceDeci2ExUnLock)
    PS2_DECI2_FAIL_STUB(sceDeci2Open)
    PS2_DECI2_FAIL_STUB(sceDeci2Poll)
    PS2_DECI2_FAIL_STUB(sceDeci2ReqSend)

#undef PS2_DECI2_FAIL_STUB
}
