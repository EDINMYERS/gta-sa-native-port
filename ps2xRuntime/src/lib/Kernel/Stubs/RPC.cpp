#include "Common.h"
#include "RPC.h"

namespace ps2_stubs
{
    namespace
    {
        // struct rpc_data (libkernel sifrpc), offsets checked against the
        // GTA SA copy of _sceRpcGetFPacket / _sceRpcGetFPacket2.
        constexpr uint32_t kRpcDataRdataTable = 20u;     // u8 *rdata_table
        constexpr uint32_t kRpcDataRdataTableLen = 24u;  // int rdata_table_len
        constexpr uint32_t kRpcDataClientTable = 28u;    // u8 *client_table
        constexpr uint32_t kRpcDataClientTableLen = 32u; // int client_table_len
        constexpr uint32_t kRpcDataRdataTableIdx = 36u;  // int rdata_table_idx
        constexpr uint32_t kRpcPacketBytes = 64u;

        bool readGuestU32(uint8_t *rdram, uint32_t addr, uint32_t &out)
        {
            const uint8_t *ptr = getConstMemPtr(rdram, addr);
            if (!ptr || (addr & 3u) != 0u)
                return false;
            std::memcpy(&out, ptr, sizeof(out));
            return true;
        }

        bool writeGuestU32(uint8_t *rdram, uint32_t addr, uint32_t value)
        {
            uint8_t *ptr = getMemPtr(rdram, addr);
            if (!ptr || (addr & 3u) != 0u)
                return false;
            std::memcpy(ptr, &value, sizeof(value));
            return true;
        }

        void logRpcPacketFailure(const char *name, uint32_t rpcData, R5900Context *ctx)
        {
            static std::atomic<uint32_t> s_logs{0u};
            if (s_logs.fetch_add(1u, std::memory_order_relaxed) < 8u)
            {
                std::cerr << "[sifrpc] " << name << ": bad rpc_data 0x" << std::hex << rpcData
                          << " (returning 0), RA=0x" << getRegU32(ctx, 31) << std::dec << std::endl;
            }
        }

        // _sceRpcGetFPacket: next slot of the rdata ring.
        //   idx = rd->rdata_table_idx % rd->rdata_table_len;
        //   rd->rdata_table_idx = idx + 1;
        //   return rd->rdata_table + idx * 64;
        uint32_t rpcGetFPacket(uint8_t *rdram, uint32_t rpcData, bool &ok)
        {
            uint32_t table = 0u;
            uint32_t tableLen = 0u;
            uint32_t tableIdx = 0u;
            ok = rpcData != 0u &&
                 readGuestU32(rdram, rpcData + kRpcDataRdataTable, table) &&
                 readGuestU32(rdram, rpcData + kRpcDataRdataTableLen, tableLen) &&
                 readGuestU32(rdram, rpcData + kRpcDataRdataTableIdx, tableIdx) &&
                 static_cast<int32_t>(tableLen) != 0;
            if (!ok)
                return 0u;

            // MIPS div/mfhi: signed remainder.
            const int32_t index = static_cast<int32_t>(tableIdx) % static_cast<int32_t>(tableLen);
            (void)writeGuestU32(rdram, rpcData + kRpcDataRdataTableIdx, static_cast<uint32_t>(index + 1));
            return table + (static_cast<uint32_t>(index) << 6u);
        }
    }

    void sceRpcFreePacket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        TODO_NAMED("sceRpcFreePacket", rdram, ctx, runtime);
    }

    void sceRpcGetFPacket(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        (void)runtime;
        const uint32_t rpcData = getRegU32(ctx, 4);
        bool ok = false;
        const uint32_t packet = rpcGetFPacket(rdram, rpcData, ok);
        if (!ok)
            logRpcPacketFailure("_sceRpcGetFPacket", rpcData, ctx);
        setReturnU32(ctx, packet);
    }

    void sceRpcGetFPacket2(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        // _sceRpcGetFPacket2(rd, rid): the client slot for a valid rid,
        // otherwise the next rdata ring slot.
        (void)runtime;
        const uint32_t rpcData = getRegU32(ctx, 4);
        const int32_t rid = static_cast<int32_t>(getRegU32(ctx, 5));

        uint32_t clientTable = 0u;
        uint32_t clientTableLen = 0u;
        if (rid >= 0 && rpcData != 0u &&
            readGuestU32(rdram, rpcData + kRpcDataClientTableLen, clientTableLen) &&
            rid < static_cast<int32_t>(clientTableLen) &&
            readGuestU32(rdram, rpcData + kRpcDataClientTable, clientTable))
        {
            setReturnU32(ctx, clientTable + (static_cast<uint32_t>(rid) * kRpcPacketBytes));
            return;
        }

        bool ok = false;
        const uint32_t packet = rpcGetFPacket(rdram, rpcData, ok);
        if (!ok)
            logRpcPacketFailure("_sceRpcGetFPacket2", rpcData, ctx);
        setReturnU32(ctx, packet);
    }
}
