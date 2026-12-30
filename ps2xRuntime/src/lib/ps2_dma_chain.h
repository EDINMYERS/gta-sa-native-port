#pragma once
// The VIF1 DMA chain walk of ps2_memory.cpp when a worker runs VIF1 (ps2_vif1_async.h). Runtime-private.
//
// A busy GTA frame sends 5.7 MB in one chain of 23,000 tags. The worker used to get it when the last tag was copied; with a
// ChainFeed it reads the buffer while the EE thread still fills it. The bytes are the same and in the same order, and the walk
// is complete before the game goes on, so nothing the game does next can change them.
// PS2X_DMA_FEED=0: the chain is gathered completely first, as before.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace ps2dma
{
    // One chain on its way from the EE thread (append, finish) to the worker (waitFor).
    class ChainFeed
    {
    public:
        // Room for `bytes`; the block of an earlier chain when one is large enough.
        void open(size_t bytes)
        {
            if (m_capacity < bytes)
            {
                m_block.reset(new uint8_t[bytes]); // not cleared
                m_capacity = bytes;
            }
            m_used = m_published = 0u;
            m_data.store(m_block.get(), std::memory_order_relaxed);
            m_filled.store(0u, std::memory_order_relaxed);
            m_complete.store(false, std::memory_order_release);
        }
        size_t size() const { return m_used; }
        // Where the next `bytes` go; the caller writes them and calls advance().
        uint8_t *room(size_t bytes)
        {
            if (m_capacity - m_used < bytes) [[unlikely]]
                grow(bytes);
            return m_block.get() + m_used;
        }
        void advance(size_t bytes)
        {
            m_used += bytes;
            if (m_used - m_published >= kPublishBytes)
                publish();
        }
        void append(const uint8_t *data, size_t bytes)
        {
            std::memcpy(room(bytes), data, bytes);
            advance(bytes);
        }
        void finish()
        {
            publish();
            m_complete.store(true, std::memory_order_release);
        }

        // Worker: waits until `needed` bytes are there or no more will come. Returns how many there are; the data may have moved.
        size_t waitFor(size_t needed, const uint8_t *&data)
        {
            size_t filled = m_filled.load(std::memory_order_acquire);
            for (uint32_t spins = 0u; filled < needed; ++spins)
            {
                const bool complete = m_complete.load(std::memory_order_acquire);
                filled = m_filled.load(std::memory_order_acquire);
                if (complete)
                    break;
                if (spins < 4096u)
                    _mm_pause();
                else
                    std::this_thread::yield();
            }
            data = m_data.load(std::memory_order_acquire);
            return filled;
        }
        // Worker, when done with the chain.
        void release() { m_old.clear(); }

    private:
        static constexpr size_t kPublishBytes = 2048u;

        void publish()
        {
            m_published = m_used;
            m_filled.store(m_used, std::memory_order_release);
        }
        // The worker may be reading the old block: it stays until the chain is done.
        void grow(size_t bytes)
        {
            const size_t capacity = m_used + bytes + m_capacity;
            std::unique_ptr<uint8_t[]> block(new uint8_t[capacity]);
            std::memcpy(block.get(), m_block.get(), m_used);
            m_old.push_back(std::move(m_block));
            m_block = std::move(block);
            m_capacity = capacity;
            m_data.store(m_block.get(), std::memory_order_release); // before any `filled` that is only true for the new block
        }

        std::unique_ptr<uint8_t[]> m_block;
        std::vector<std::unique_ptr<uint8_t[]>> m_old;
        size_t m_capacity = 0u, m_used = 0u, m_published = 0u; // EE thread
        std::atomic<const uint8_t *> m_data{nullptr};
        std::atomic<bool> m_complete{true};
        alignas(64) std::atomic<size_t> m_filled{0u};
    };

    // Feeds that are not in use. At most kMax exist; take() returns nullptr when all are on their way.
    class ChainFeedPool
    {
    public:
        ChainFeed *take()
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_free.empty())
            {
                if (m_all.size() >= kMax)
                    return nullptr;
                m_all.push_back(std::make_unique<ChainFeed>());
                return m_all.back().get();
            }
            ChainFeed *feed = m_free.back(); // the last one used: most likely still in the cache
            m_free.pop_back();
            return feed;
        }
        void give(ChainFeed *feed)
        {
            feed->release();
            std::lock_guard<std::mutex> lock(m_mutex);
            m_free.push_back(feed);
        }

    private:
        static constexpr size_t kMax = 8u;
        std::mutex m_mutex;
        std::vector<std::unique_ptr<ChainFeed>> m_all;
        std::vector<ChainFeed *> m_free;
    };

    // The feed of the transfer PS2Memory::processVIF1Data is called for next on this thread; it takes it from here.
    inline thread_local ChainFeed *t_vif1Feed = nullptr;

    struct ChainState
    {
        uint32_t tagAddr, asr0, asr1, asp;
        uint32_t lastTagUpper, madrAfter;
        int tags;
        bool ended;
    };

    // The offset in main RAM of an address in its first window or the uncached one; anything else is left to the caller.
    inline bool plainOffset(uint32_t address, uint32_t ramSize, uint32_t &offset)
    {
        offset = address >= 0x20000000u && address < 0x40000000u ? address & (ramSize - 1u) : address;
        return offset < ramSize;
    }

    inline void copyQuadwords(uint8_t *to, const uint8_t *from, uint32_t qwc)
    {
        for (; qwc >= 4u; qwc -= 4u, to += 64, from += 64)
        {
            const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(from));
            const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(from + 16));
            const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i *>(from + 32));
            const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i *>(from + 48));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to), a);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to + 16), b);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to + 32), c);
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to + 48), d);
        }
        for (; qwc != 0u; --qwc, to += 16, from += 16)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(to), _mm_loadu_si128(reinterpret_cast<const __m128i *>(from)));
    }

    // Walks the chain as long as tags and data lie in main RAM and nothing special is asked for. It stops, with nothing of that
    // tag done, at a tag the general loop has to look at (scratchpad, REFS with its stall control, a bad address, the limits),
    // or with `ended` behind the last one.
    inline void walkPlain(const uint8_t *ram, uint32_t ramSize, bool sendTagHalf, bool tieEnabled, int maxTags, size_t maxBytes,
                          ChainState &s, ChainFeed &out)
    {
        while (s.tags < maxTags && out.size() < maxBytes)
        {
            uint32_t tagOffset;
            if (!plainOffset(s.tagAddr, ramSize, tagOffset) || tagOffset > ramSize - 16u)
                return;
            uint64_t tag;
            std::memcpy(&tag, ram + tagOffset, sizeof(tag));
            const uint32_t qwc = static_cast<uint32_t>(tag & 0xFFFFu), id = static_cast<uint32_t>(tag >> 28u) & 7u;
            const uint32_t raw = static_cast<uint32_t>(tag >> 32u);
            if ((raw >> 31u) != 0u || id == 4u) // an address with the SPR bit, or REFS
                return;
            const uint32_t behind = s.tagAddr + 16u;
            const uint32_t data = id == 0u || id == 3u ? raw : behind;
            uint32_t dataOffset = 0u;
            if (qwc != 0u && (!plainOffset(data, ramSize, dataOffset) || ramSize - dataOffset < qwc * 16u))
                return;

            bool end = false;
            switch (id)
            {
            case 0u: // REFE
                end = true;
                [[fallthrough]];
            case 3u: // REF
                s.tagAddr = behind;
                break;
            case 1u: // CNT
                s.tagAddr = behind + qwc * 16u;
                break;
            case 2u: // NEXT
                s.tagAddr = raw;
                break;
            case 5u: // CALL
                if (s.asp == 0u)
                {
                    s.asr0 = behind + qwc * 16u;
                    s.asp = 1u;
                }
                else if (s.asp == 1u)
                {
                    s.asr1 = behind + qwc * 16u;
                    s.asp = 2u;
                }
                s.tagAddr = raw;
                break;
            case 6u: // RET
                if (s.asp == 2u)
                {
                    s.tagAddr = s.asr1;
                    s.asp = 1u;
                }
                else if (s.asp == 1u)
                {
                    s.tagAddr = s.asr0;
                    s.asp = 0u;
                }
                else
                    end = true;
                break;
            default: // END
                end = true;
                break;
            }

            // The next tag lies anywhere in RAM: on its way while this one is copied. (RAM is a power of two; any address in it will do.)
            _mm_prefetch(reinterpret_cast<const char *>(ram + (s.tagAddr & (ramSize - 1u))), _MM_HINT_T0);
            const size_t bytes = qwc * 16u + (sendTagHalf ? 8u : 0u);
            uint8_t *to = out.room(bytes);
            if (sendTagHalf)
            {
                std::memcpy(to, ram + tagOffset + 8u, 8u);
                to += 8;
            }
            copyQuadwords(to, ram + dataOffset, qwc);
            out.advance(bytes);

            ++s.tags;
            s.lastTagUpper = static_cast<uint32_t>(tag >> 16u) & 0xFFFFu;
            s.madrAfter = data + qwc * 16u;
            if (end || (tieEnabled && ((tag >> 31u) & 1u) != 0u))
            {
                s.ended = true;
                return;
            }
        }
    }
}
