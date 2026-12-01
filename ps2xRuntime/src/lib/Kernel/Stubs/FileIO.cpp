#include "Common.h"
#include "FileIO.h"

namespace ps2_stubs
{
    void sceFsDbChk(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceFsDbChk", rdram, ctx, runtime);
    }

    void sceFsIntrSigSema(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceFsIntrSigSema", rdram, ctx, runtime);
    }

    void sceFsSemExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceFsSemExit", rdram, ctx, runtime);
    }

    void sceFsSemInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // libkernel _sceFsSemInit: if the file-service semaphore global is -1,
        // CreateSema({max_count = 1, init_count = 1}) and store the id there;
        // returns the id. The global's address is per game, so this stub keeps
        // its own id: one semaphore, created on first call, returned on every
        // call. The guest global stays -1, so _sceFsWaitS/_sceFsSigSema
        // operate on id -1 and get KE errors (no locking, no blocking).
        // Running the guest's own _sceFsSemInit (drop it from the stub list)
        // is the exact behaviour.
        static std::mutex s_mutex;
        static int32_t s_semaId = -1;

        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_semaId < 0)
        {
            // Build ee_sema_t in a frame below the caller's sp, as the guest
            // function does, and go through the CreateSema syscall.
            constexpr uint32_t kFrameBytes = 64u;
            const __m128i savedSp = ctx->r[29];
            const __m128i savedA0 = ctx->r[4];
            const uint32_t paramAddr = getRegU32(ctx, 29) - kFrameBytes;
            const uint32_t param[6] = {0u, 1u, 1u, 0u, 0u, 0u}; // count, max, init, wait_threads, attr, option
            if (writeGuestBytes(rdram, runtime, paramAddr, reinterpret_cast<const uint8_t *>(param), sizeof(param)))
            {
                SET_GPR_U32(ctx, 29, paramAddr);
                SET_GPR_U32(ctx, 4, paramAddr);
                ps2_syscalls::CreateSema(rdram, ctx, runtime);
                s_semaId = static_cast<int32_t>(getRegU32(ctx, 2));
                ctx->r[29] = savedSp;
                ctx->r[4] = savedA0;
            }
            std::cerr << "[sceFs] _sceFsSemInit stub: created file-service sema id=" << s_semaId
                      << " (guest global not updated), RA=0x" << std::hex << getRegU32(ctx, 31)
                      << std::dec << std::endl;
        }

        setReturnS32(ctx, s_semaId);
    }

    void sceFsSigSema(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceFsSigSema", rdram, ctx, runtime);
    }

    void close(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioClose(rdram, ctx, runtime);
    }

    void fstat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t statAddr = getRegU32(ctx, 5);
        if (uint8_t *statBuf = getMemPtr(rdram, statAddr))
        {
            std::memset(statBuf, 0, 128);
            setReturnS32(ctx, 0);
            return;
        }
        setReturnS32(ctx, -1);
    }

    void lseek(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioLseek(rdram, ctx, runtime);
    }

    void open(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioOpen(rdram, ctx, runtime);
    }

    void read(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioRead(rdram, ctx, runtime);
    }

    void sceClose(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioClose(rdram, ctx, runtime);
    }

    void sceFsInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceFsReset(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        setReturnS32(ctx, 0);
    }

    void sceIoctl(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const int32_t cmd = static_cast<int32_t>(getRegU32(ctx, 5));
        const uint32_t argAddr = getRegU32(ctx, 6);

        // HTCI wait paths poll sceIoctl(fd, 1, &state) and expect state to move
        // away from 1 once host-side I/O is no longer busy.
        if (cmd == 1 && argAddr != 0u)
        {
            uint8_t *argPtr = getMemPtr(rdram, argAddr);
            if (!argPtr)
            {
                setReturnS32(ctx, -1);
                return;
            }

            const uint32_t ready = 0u;
            std::memcpy(argPtr, &ready, sizeof(ready));
        }

        setReturnS32(ctx, 0);
    }

    void sceLseek(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioLseek(rdram, ctx, runtime);
    }

    void sceOpen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioOpen(rdram, ctx, runtime);
    }

    void sceRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioRead(rdram, ctx, runtime);
    }

    void sceWrite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioWrite(rdram, ctx, runtime);
    }

    void stat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        const uint32_t statAddr = getRegU32(ctx, 5);
        uint8_t *statBuf = getMemPtr(rdram, statAddr);
        if (!statBuf)
        {
            setReturnS32(ctx, -1);
            return;
        }

        // Minimal fake stat payload: zeroed structure indicates a valid, readable file.
        std::memset(statBuf, 0, 128);
        setReturnS32(ctx, 0);
    }

    void write(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        ps2_syscalls::fioWrite(rdram, ctx, runtime);
    }

    void cvFsSetDefDev(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int logCount = 0;
        if (logCount < 8)
        {
            RUNTIME_LOG("ps2_stub cvFsSetDefDev");
            ++logCount;
        }
        setReturnS32(ctx, 0);
    }
}
