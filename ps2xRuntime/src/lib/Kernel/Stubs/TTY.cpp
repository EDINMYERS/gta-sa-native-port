#include "Common.h"
#include "TTY.h"
#include "ps2_log.h"

namespace ps2_stubs
{
    void scePrintf(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        uint32_t format_addr = getRegU32(ctx, 4);
        const std::string formatOwned = readPs2CStringBounded(rdram, runtime, format_addr, 1024);
        if (format_addr == 0)
            return;
        std::string rendered = formatPs2StringWithArgs(rdram, ctx, runtime, formatOwned.c_str(), 1);
        if (rendered.size() > 2048)
            rendered.resize(2048);
        PS2_IF_AGRESSIVE_LOGS({
            const std::string logLine = sanitizeForLog(rendered);
            uint32_t count = 0;
            {
                std::lock_guard<std::mutex> lock(g_printfLogMutex);
                count = ++g_printfLogCount;
            }
            if (count <= kMaxPrintfLogs)
            {
                RUNTIME_LOG("PS2 scePrintf: " << logLine);
                RUNTIME_LOG(std::flush);
            }
            else if (count == kMaxPrintfLogs + 1)
            {
                std::cerr << "PS2 printf logging suppressed after " << kMaxPrintfLogs << " lines" << std::endl;
            }
        });
    }

    // libkernel's TTY sits on a DECI2 socket to the debug host. There is no
    // DECI2 host here, so the TTY is the host log: init succeeds, writes are
    // logged and report every byte written, reads see no input.
    namespace
    {
        void logTtyStubOnce(std::atomic<bool> &flag, const char *name, R5900Context *ctx)
        {
            if (!flag.exchange(true, std::memory_order_relaxed))
            {
                std::cerr << "[tty] " << name << " handled by the host log stub (no DECI2 host), RA=0x"
                          << std::hex << getRegU32(ctx, 31) << std::dec << std::endl;
            }
        }
    }

    void sceResetttyinit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)rdram;
        (void)runtime;
        static std::atomic<bool> s_logged{false};
        logTtyStubOnce(s_logged, "sceResetttyinit", ctx);
        setReturnS32(ctx, 0);
    }

    void sceTtyHandler(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // DECI2 event handler (event, param, opt): nothing ever posts events.
        (void)rdram;
        (void)runtime;
        static std::atomic<bool> s_logged{false};
        logTtyStubOnce(s_logged, "sceTtyHandler", ctx);
        setReturnS32(ctx, 0);
    }

    void sceTtyInit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // Returns nonzero on success, 0 when sceDeci2Open fails.
        (void)rdram;
        (void)runtime;
        static std::atomic<bool> s_logged{false};
        logTtyStubOnce(s_logged, "sceTtyInit", ctx);
        setReturnS32(ctx, 1);
    }

    void sceTtyRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // sceTtyRead(buf, len): no host input, 0 bytes read.
        (void)rdram;
        (void)runtime;
        static std::atomic<bool> s_logged{false};
        logTtyStubOnce(s_logged, "sceTtyRead", ctx);
        setReturnS32(ctx, 0);
    }

    void sceTtyWrite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // sceTtyWrite(buf, len): returns the number of bytes written.
        const uint32_t bufAddr = getRegU32(ctx, 4);
        const int32_t len = static_cast<int32_t>(getRegU32(ctx, 5));
        if (len <= 0)
        {
            setReturnS32(ctx, 0);
            return;
        }

        constexpr uint32_t kMaxTtyLogBytes = 1024u;
        constexpr uint32_t kMaxTtyLogLines = 256u;
        static std::atomic<uint32_t> s_lines{0u};
        const uint32_t line = s_lines.fetch_add(1u, std::memory_order_relaxed);
        if (line < kMaxTtyLogLines)
        {
            std::string text;
            const uint32_t take = std::min<uint32_t>(static_cast<uint32_t>(len), kMaxTtyLogBytes);
            text.reserve(take);
            for (uint32_t i = 0; i < take; ++i)
            {
                uint8_t byte = 0u;
                if (!tryReadByteFromGuest(rdram, runtime, bufAddr + i, byte))
                    break;
                text.push_back(static_cast<char>(byte));
            }
            std::cerr << "[tty] " << sanitizeForLog(text) << std::endl;
        }
        else if (line == kMaxTtyLogLines)
        {
            std::cerr << "[tty] further sceTtyWrite output suppressed" << std::endl;
        }

        setReturnS32(ctx, len);
    }
}
