#ifndef PS2_VU1_HLE_IMPL_H
#define PS2_VU1_HLE_IMPL_H

// Internal: helpers shared by the VU1 HLE program implementations (ps2_vu1_hle_*.cpp). See ps2_vu1_hle.h.
//
// Float operations reproduce the fast engine's micro-mode arithmetic exactly (ps2_vu1_fast_impl.h:
// execFmacBody / fmacExact, MAX/MINI, ITOF, FTOI, DIV): operands normalized (denormal -> 0, inf/NaN ->
// +-max), one round-toward-zero float operation per step (the caller runs with FE_TOWARDZERO, as the
// engines do), and the exact-result rules (zero/underflow -> +-0, overflow -> +-max) with their MAC and
// status flags. Callers apply the instruction's dest mask.

#include "../ps2_vif1_async.h"
#include "ps2_vu1_fast_impl.h"
#include "ps2_vu1_hle.h"

#include <algorithm>
#include <cfenv>
#include <cstring>
#include <memory>

namespace ps2vu
{
namespace hle
{
    using namespace ps2vu::fastimpl;

    enum class Result
    {
        Done,     // run finished natively
        Decline,  // nothing was modified: run it on the engine
        Rollback, // state may have been modified: restore it and run it on the engine
        Continue, // stopped at s.pc with empty pipelines, everything live there exact: the engine runs the rest
    };

    // Flags of one FMAC operation (what its FlagEntry would hold).
    struct FmacFlags
    {
        uint32_t mac = 0;
        uint32_t status = 0; // Z S U O (bits 0-3)
        uint32_t extraSticky = 0;
    };

    // PATH1 packets of one run, [u32 size, 12 bytes unused][bytes]... Not cleared when it grows. On the VIF1/VU1 stage of
    // PS2X_VU1_ASYNC=2 they lie where the GS stage reads them (ps2vif1async::packetRoom), else in memory of its own.
    class KickBuffer
    {
    public:
        static constexpr size_t kHead = 16u; // keeps the packets 16-byte aligned

        void begin()
        {
            m_size = 0u;
            m_place = ps2vif1async::packetRoom(kRoom, m_capacity);
            m_shared = m_place != nullptr;
            if (!m_shared)
            {
                m_place = m_own.get();
                m_capacity = m_ownCapacity;
            }
        }
        // After the packets were submitted: the memory is the GS stage's now.
        void submitted()
        {
            if (m_shared && m_size != 0u)
                ps2vif1async::packetsUsed(m_size);
            m_size = 0u;
        }

        // Room for `bytes` more; returns where they go.
        uint8_t *add(size_t bytes)
        {
            const size_t start = m_size;
            m_size += bytes;
            if (m_size > m_capacity)
                grow(start);
            return m_place + start;
        }
        void clear() { m_size = 0u; }
        size_t size() const { return m_size; }
        const uint8_t *data() const { return m_place; }

    private:
        static constexpr size_t kRoom = 32768u; // a run rarely has more

        void grow(size_t keep)
        {
            const size_t wanted = m_size + m_size / 2u + 65536u;
            if (m_shared)
            {
                uint8_t *larger = ps2vif1async::packetRoom(wanted, m_capacity);
                if (keep != 0u)
                    std::memcpy(larger, m_place, keep);
                m_place = larger;
                return;
            }
            std::unique_ptr<uint8_t[]> larger(new uint8_t[wanted]);
            if (keep != 0u)
                std::memcpy(larger.get(), m_place, keep);
            m_own = std::move(larger);
            m_ownCapacity = m_capacity = wanted;
            m_place = m_own.get();
        }

        std::unique_ptr<uint8_t[]> m_own;
        size_t m_ownCapacity = 0u;
        uint8_t *m_place = nullptr;
        size_t m_size = 0u, m_capacity = 0u;
        bool m_shared = false;
    };

    // The data memory as it was before a run: each block of it is copied at the first write to it (a whole copy for each of
    // the 90000 runs a second in a busy street took 5 % of the VU1 thread). Every write must go through Ctx::store, Ctx::isw
    // or be announced with Ctx::willWrite.
    class DataUndo
    {
    public:
        static constexpr uint32_t kSize = 0x4000u, kBlock = 512u; // 32 blocks

        void begin() { m_saved = 0u; }
        VU_INLINE void touch(const uint8_t *data, uint32_t byte)
        {
            const uint32_t block = byte / kBlock;
            if (!((m_saved >> block) & 1u))
                save(data, block);
        }
        void restore(uint8_t *data)
        {
            for (uint32_t block = 0; block < kSize / kBlock; ++block)
                if ((m_saved >> block) & 1u)
                    std::memcpy(data + block * kBlock, m_bytes + block * kBlock, kBlock);
            m_saved = 0u;
        }
        // Diagnostics: the blocks not saved are still as in `before`.
        bool complete(const uint8_t *data, const uint8_t *before) const
        {
            for (uint32_t block = 0; block < kSize / kBlock; ++block)
                if (!((m_saved >> block) & 1u) && std::memcmp(data + block * kBlock, before + block * kBlock, kBlock) != 0)
                    return false;
            return true;
        }

    private:
        VU_NOINLINE void save(const uint8_t *data, uint32_t block)
        {
            m_saved |= 1u << block;
            std::memcpy(m_bytes + block * kBlock, data + block * kBlock, kBlock);
        }

        uint32_t m_saved = 0u;
        alignas(64) uint8_t m_bytes[kSize];
    };

    struct Ctx
    {
        VU1State &s;
        uint8_t *data;
        uint32_t dataSize;
        KickBuffer &kicks; // PATH1 packets, submitted when the run succeeds
        DataUndo &undo;    // for a run that is given up
        uint64_t cycles = 0;          // estimate
        uint32_t stickyOr = 0;        // status sticky bits (Z S U O) accumulated by flag-tracked FMACs
        bool bulk = false;            // the loops of ps2_vu1_hle_bulk.h may be used
        bool bulkFailed = false;      // one of them met values it is not exact for: start the run over without them

        // Engine qword addressing (qaddr): (qword * 16) & (dataSize - 1).
        VU_INLINE uint32_t byteAddr(int32_t qword) const { return (static_cast<uint32_t>(qword) * 16u) & (dataSize - 1u); }
        VU_INLINE float *qf(int32_t qword) { return reinterpret_cast<float *>(data + byteAddr(qword)); }
        VU_INLINE uint32_t *qw(int32_t qword) { return reinterpret_cast<uint32_t *>(data + byteAddr(qword)); }
        // Before writes to data memory past store / isw: the qwords from qword on (no wrap).
        VU_INLINE void willWrite(int32_t qword, int32_t qwords)
        {
            const uint32_t end = static_cast<uint32_t>(qword + qwords) * 16u;
            for (uint32_t at = (static_cast<uint32_t>(qword) * 16u) & ~(DataUndo::kBlock - 1u); at < end; at += DataUndo::kBlock)
                undo.touch(data, at);
        }
        VU_INLINE __m128 load(int32_t qword) const { return _mm_loadu_ps(reinterpret_cast<const float *>(data + byteAddr(qword))); }
        // SQ with dest component mask (bit c = component c).
        VU_INLINE void store(int32_t qword, __m128 v, uint32_t compMask)
        {
            undo.touch(data, byteAddr(qword));
            float *p = qf(qword);
            if (compMask == 0xFu)
                _mm_storeu_ps(p, v);
            else
            {
                const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[compMask]));
                _mm_storeu_ps(p, _mm_or_ps(_mm_and_ps(m, v), _mm_andnot_ps(m, _mm_loadu_ps(p))));
            }
        }
        // ILW: int16 of component c.
        VU_INLINE int32_t ilw(int32_t qword, uint32_t c) const
        {
            uint32_t v;
            std::memcpy(&v, data + byteAddr(qword) + c * 4u, 4);
            return static_cast<int16_t>(v & 0xFFFFu);
        }
        // ISW: the 16-bit value zero-extended into the components of compMask.
        VU_INLINE void isw(int32_t qword, int32_t value, uint32_t compMask)
        {
            undo.touch(data, byteAddr(qword));
            const uint32_t v = static_cast<uint16_t>(value & 0xFFFF);
            uint32_t *p = qw(qword);
            for (uint32_t c = 0; c < 4u; ++c)
                if (compMask & (1u << c))
                    p[c] = v;
        }

        // XGKICK with the whole packet copied now (the programs only kick buffers they do not write until the
        // next run). False on a packet the engines would stop on (tag past the 64 KiB kick buffer).
        bool kick(int32_t qword)
        {
            // dataSize is a multiple of 16 (tryRun), so a qword never wraps.
            const uint32_t source = (static_cast<uint32_t>(qword) * 16u) % dataSize;
            uint32_t off = 0;
            for (;;)
            {
                if (off > kKickBuffer - 16u)
                    return false;
                uint64_t tagLo;
                std::memcpy(&tagLo, data + (source + off) % dataSize, 8);
                const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
                const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
                uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
                if (nreg == 0u)
                    nreg = 16u;
                uint64_t tagBytes = 16u;
                if (format == 0u)
                    tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
                else if (format == 1u)
                    tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
                else
                    tagBytes += static_cast<uint64_t>(nloop) * 16u;
                if (tagBytes > kKickBuffer - off)
                    return false;
                off += static_cast<uint32_t>(tagBytes);
                if ((tagLo >> 15) & 1u)
                    break;
            }
            uint8_t *dst = kicks.add(KickBuffer::kHead + static_cast<size_t>(off));
            std::memcpy(dst, &off, 4);
            dst += KickBuffer::kHead;
            for (uint32_t src = source, left = off; left != 0u; src = 0u)
            {
                const uint32_t n = std::min(left, dataSize - src);
                std::memcpy(dst, data + src, n);
                dst += n;
                left -= n;
            }
            return true;
        }
    };

    // ---- float operations ----------------------------------------------------------------------------

    VU_INLINE __m128 bc(__m128 v, uint32_t c)
    {
        switch (c)
        {
        case 0: return _mm_shuffle_ps(v, v, 0x00);
        case 1: return _mm_shuffle_ps(v, v, 0x55);
        case 2: return _mm_shuffle_ps(v, v, 0xAA);
        default: return _mm_shuffle_ps(v, v, 0xFF);
        }
    }
    VU_INLINE __m128 ld(const float *v) { return _mm_loadu_ps(v); }
    VU_INLINE void st(float *v, __m128 x) { _mm_storeu_ps(v, x); }
    // dst lanes in compMask = src.
    VU_INLINE __m128 blend(__m128 dst, __m128 src, uint32_t compMask)
    {
        const __m128 m = _mm_load_ps(reinterpret_cast<const float *>(kCompMask[compMask]));
        return _mm_or_ps(_mm_and_ps(m, src), _mm_andnot_ps(m, dst));
    }
    VU_INLINE void wr(float *reg, __m128 v, uint32_t compMask) { _mm_storeu_ps(reg, blend(_mm_loadu_ps(reg), v, compMask)); }

    VU_NOINLINE inline __m128 fmacExactPath(uint32_t arith, __m128 left, __m128 right, __m128 a, __m128 r, uint32_t destC,
                                            bool product, FmacFlags *flags)
    {
        static_assert(kLongDoubleIsDouble, "VU1 HLE needs long double == double (as the fast engine's SSE exact path)");
        const bool cross = arith == AR_OPMSUB || arith == AR_OPMULA;
        uint32_t extraSticky = 0u;
        const __m128d slo = _mm_cvtps_pd(left), shi = _mm_cvtps_pd(_mm_movehl_ps(left, left));
        const __m128d tlo = _mm_cvtps_pd(right), thi = _mm_cvtps_pd(_mm_movehl_ps(right, right));
        __m128d elo, ehi;
        switch (arith)
        {
        case AR_ADD: elo = _mm_add_pd(slo, tlo); ehi = _mm_add_pd(shi, thi); break;
        case AR_SUB: elo = _mm_sub_pd(slo, tlo); ehi = _mm_sub_pd(shi, thi); break;
        case AR_MADD:
        case AR_MSUB:
        case AR_OPMSUB:
        {
            const __m128d alo = _mm_cvtps_pd(a), ahi = _mm_cvtps_pd(_mm_movehl_ps(a, a));
            const __m128d plo = _mm_mul_pd(slo, tlo), phi = _mm_mul_pd(shi, thi);
            if (arith == AR_MADD)
            {
                elo = _mm_add_pd(alo, plo);
                ehi = _mm_add_pd(ahi, phi);
            }
            else
            {
                elo = _mm_sub_pd(alo, plo);
                ehi = _mm_sub_pd(ahi, phi);
            }
            const ExactFlags pf = exactFlags(plo, phi);
            const uint32_t z = (pf.zero | pf.under) & destC, s = pf.sign & destC, u = pf.under & destC, o = pf.over & destC;
            extraSticky = statusFromFlags(z, s, u, o);
            break;
        }
        default: elo = _mm_mul_pd(slo, tlo); ehi = _mm_mul_pd(shi, thi); break;
        }
        if (cross)
            ehi = _mm_unpacklo_pd(ehi, _mm_setzero_pd());
        const ExactFlags ef = exactFlags(elo, ehi);
        const uint32_t zc = (ef.zero | ef.under) & destC;
        const uint32_t sc = ef.sign & destC;
        const uint32_t uc = ef.under & destC;
        const uint32_t oc = ef.over & destC;
        if ((zc | oc) != 0u)
            r = patchFmacLanes(r, zc, oc, ef.sign);
        if (flags)
        {
            flags->mac = kRev4[zc] | (static_cast<uint32_t>(kRev4[sc]) << 4) | (static_cast<uint32_t>(kRev4[uc]) << 8) |
                         (static_cast<uint32_t>(kRev4[oc]) << 12);
            flags->status = statusFromFlags(zc, sc, uc, oc);
            flags->extraSticky = product ? extraSticky : 0u;
        }
        (void)product;
        return r;
    }

    // One FMAC (execFmacBody), in plain round-toward-zero mode: s, t and a are the raw register values (t already broadcast for bc/q/i forms;
    // a = ACC for MADD/MSUB/OPMSUB). Returns all four lanes; flags (optional) for dest != 0. `product`:
    // MADD/MSUB/OPMSUB and the ACC forms MADDA/MSUBA (not OPMULA).
    template <uint32_t AR>
    VU_INLINE __m128 fmacChecked(__m128 s, __m128 t, __m128 a, uint32_t destC, FmacFlags *flags = nullptr)
    {
        constexpr bool usesAcc = AR == AR_MADD || AR == AR_MSUB || AR == AR_OPMSUB;
        constexpr bool cross = AR == AR_OPMSUB || AR == AR_OPMULA;
        constexpr bool product = AR == AR_MADD || AR == AR_MSUB || AR == AR_OPMSUB;
        const __m128 vs = normPs(s);
        const __m128 vt = normPs(t);
        const __m128 va = usesAcc ? normPs(a) : _mm_setzero_ps();
        __m128 left = vs, right = vt;
        if constexpr (cross)
        {
            left = _mm_shuffle_ps(vs, vs, _MM_SHUFFLE(3, 0, 2, 1));
            right = _mm_shuffle_ps(vt, vt, _MM_SHUFFLE(3, 1, 0, 2));
        }
        __m128 r;
        if constexpr (AR == AR_ADD) r = _mm_add_ps(vs, vt);
        else if constexpr (AR == AR_SUB) r = _mm_sub_ps(vs, vt);
        else if constexpr (AR == AR_MUL) r = _mm_mul_ps(vs, vt);
        else if constexpr (AR == AR_MADD) r = _mm_add_ps(va, _mm_mul_ps(vs, vt));
        else if constexpr (AR == AR_MSUB) r = _mm_sub_ps(va, _mm_mul_ps(vs, vt));
        else if constexpr (AR == AR_OPMSUB) r = _mm_sub_ps(va, _mm_mul_ps(left, right));
        else r = _mm_mul_ps(left, right); // OPMULA
        if constexpr (cross)
            r = _mm_castsi128_ps(_mm_and_si128(_mm_castps_si128(r), _mm_set_epi32(0, -1, -1, -1)));

        const __m128i expMask = _mm_set1_epi32(0x7F800000);
        const __m128i re = _mm_srli_epi32(_mm_and_si128(_mm_castps_si128(r), expMask), 23);
        const __m128i lo = _mm_set1_epi32(1), hi = _mm_set1_epi32(254);
        __m128i ok = _mm_and_si128(_mm_cmpgt_epi32(re, lo), _mm_cmplt_epi32(re, hi));
        __m128 prod = _mm_setzero_ps();
        if constexpr (product)
        {
            prod = _mm_mul_ps(left, right);
            const __m128i pe = _mm_srli_epi32(_mm_and_si128(_mm_castps_si128(prod), expMask), 23);
            ok = _mm_and_si128(ok, _mm_and_si128(_mm_cmpgt_epi32(pe, lo), _mm_cmplt_epi32(pe, hi)));
            ok = _mm_andnot_si128(_mm_cmpgt_epi32(pe, _mm_add_epi32(re, _mm_set1_epi32(19))), ok);
        }
        const uint32_t okMask = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(ok)));
        if ((okMask & destC) == destC)
        {
            if (flags)
            {
                const uint32_t sc = static_cast<uint32_t>(_mm_movemask_ps(r)) & destC;
                flags->mac = static_cast<uint32_t>(kRev4[sc]) << 4;
                flags->status = sc ? 2u : 0u;
                flags->extraSticky = (product && (static_cast<uint32_t>(_mm_movemask_ps(prod)) & destC)) ? 2u : 0u;
            }
            return r;
        }
        // Lanes the exponent check rejects but whose exact (double) result equals the float result r bit for bit:
        // a zero factor (MUL/OPMULA, the zero product of MADD/MSUB: a + +-0 == a, signed-zero rules agree with
        // double), x + (-x) / x - x (exactly 0 in both), and OPMULA's forced-zero lane 3. For these the exact path
        // keeps r and its flags reduce to: zero/sign of r, no under/overflow; product sticky: zero/sign of prod.
        static const bool s_fmacShortcut = [] { const char *e = std::getenv("PS2X_VU1_FMAC_SHORTCUT"); return !(e && e[0] == '0'); }();
        if constexpr (AR != AR_OPMSUB)
        if (s_fmacShortcut)
        {
            const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);
            const __m128i zero = _mm_setzero_si128();
            const __m128i ls = _mm_castps_si128(left), rs = _mm_castps_si128(right);
            uint32_t simple;
            if constexpr (AR == AR_ADD || AR == AR_SUB)
            {
                const __m128i bothZero = _mm_cmpeq_epi32(_mm_and_si128(_mm_or_si128(ls, rs), absMask), zero);
                const __m128i cancel = AR == AR_ADD
                                           ? _mm_cmpeq_epi32(_mm_xor_si128(ls, rs), _mm_set1_epi32(static_cast<int>(0x80000000u)))
                                           : _mm_cmpeq_epi32(ls, rs);
                simple = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(bothZero, cancel))));
            }
            else
            {
                const __m128i zf = _mm_or_si128(_mm_cmpeq_epi32(_mm_and_si128(ls, absMask), zero),
                                                _mm_cmpeq_epi32(_mm_and_si128(rs, absMask), zero));
                simple = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(zf)));
                if constexpr (cross)
                    simple |= 8u;
            }
            if ((~okMask & destC & ~simple & 0xFu) == 0u)
            {
                if (flags)
                {
                    const __m128i rb = _mm_castps_si128(r);
                    const uint32_t zc = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(
                                            _mm_cmpeq_epi32(_mm_and_si128(rb, absMask), zero)))) & destC;
                    const uint32_t sc = static_cast<uint32_t>(_mm_movemask_ps(r)) & destC;
                    flags->mac = kRev4[zc] | (static_cast<uint32_t>(kRev4[sc]) << 4);
                    flags->status = statusFromFlags(zc, sc, 0u, 0u);
                    uint32_t sticky = 0u;
                    if constexpr (product)
                    {
                        const __m128i pb = _mm_castps_si128(prod);
                        const uint32_t pz = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(
                                                _mm_cmpeq_epi32(_mm_and_si128(pb, absMask), zero)))) & destC;
                        const uint32_t ps = static_cast<uint32_t>(_mm_movemask_ps(prod)) & destC;
                        sticky = statusFromFlags(pz, ps, 0u, 0u);
                    }
                    flags->extraSticky = sticky;
                }
                return r;
            }
        }
        return fmacExactPath(AR, left, right, va, r, destC, product, flags);
    }

    // The same operation for runs with FTZ and DAZ on (RunMode below), where the host does nearly all of the VU's
    // rules by itself. With finite operands and rounding toward zero:
    //   - denormal operands read as +-0 (DAZ) and tiny results become +-0 with the sign of the exact result (FTZ);
    //   - an overflow gives +-FLT_MAX, never infinity.
    // So ADD, SUB, MUL and OPMULA are exact unless an operand was infinite or NaN, and then the result is too: one
    // check of the result, FLT_MAX included: there the value is right, but the overflow flag is missing.
    // MADD / MSUB / OPMSUB round twice (product, sum) while the engines patch the
    // result by the exact sum, so there the product must be 0 because a factor is, or in [2^-78, 2^127) (its rounding
    // error, at least 2^-126, then cannot turn a cancelled sum into an underflow), and the sum below 2^127.
    // Everything else goes through fmacChecked in the plain mode.
    template <uint32_t AR>
    VU_NOINLINE __m128 fmacPlain(__m128 s, __m128 t, __m128 a, uint32_t destC, FmacFlags *flags)
    {
        return fmacChecked<AR>(s, t, a, destC, flags);
    }
#if !defined(USE_SSE2NEON)
    inline constexpr bool kHostVuMode = true;
    inline constexpr uint32_t kCsrFtzDaz = 0x8040u;
    template <uint32_t AR>
    VU_NOINLINE __m128 fmacSlow(__m128 s, __m128 t, __m128 a, uint32_t destC, FmacFlags *flags)
    {
        const uint32_t csr = _mm_getcsr();
        _mm_setcsr(csr & ~kCsrFtzDaz);
        const __m128 r = fmacPlain<AR>(s, t, a, destC, flags);
        _mm_setcsr(csr);
        return r;
    }

    template <uint32_t AR>
    VU_INLINE __m128 fmac(__m128 s, __m128 t, __m128 a, uint32_t destC, FmacFlags *flags = nullptr)
    {
        constexpr bool cross = AR == AR_OPMSUB || AR == AR_OPMULA;
        constexpr bool product = AR == AR_MADD || AR == AR_MSUB || AR == AR_OPMSUB;
        const __m128i absMask = _mm_set1_epi32(0x7FFFFFFF);
        __m128 left = s, right = t;
        if constexpr (cross)
        {
            const __m128 xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
            left = _mm_and_ps(_mm_shuffle_ps(s, s, _MM_SHUFFLE(3, 0, 2, 1)), xyz);
            right = _mm_and_ps(_mm_shuffle_ps(t, t, _MM_SHUFFLE(3, 1, 0, 2)), xyz);
        }
        __m128 r, p = _mm_setzero_ps();
        uint32_t bad;
        if constexpr (!product)
        {
            if constexpr (AR == AR_ADD) r = _mm_add_ps(left, right);
            else if constexpr (AR == AR_SUB) r = _mm_sub_ps(left, right);
            else r = _mm_mul_ps(left, right);
            const __m128i ra = _mm_and_si128(_mm_castps_si128(r), absMask);
            bad = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(ra, _mm_set1_epi32(0x7F7FFFFE))))) & destC;
        }
        else
        {
            p = _mm_mul_ps(left, right);
            r = AR == AR_MADD ? _mm_add_ps(a, p) : _mm_sub_ps(a, p);
            if constexpr (cross)
                r = _mm_and_ps(r, _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0)));
            const __m128i ra = _mm_and_si128(_mm_castps_si128(r), absMask);
            const __m128i pa = _mm_and_si128(_mm_castps_si128(p), absMask);
            // pa in [2^-78, 2^127): shifted so that the range starts at INT_MIN.
            constexpr uint32_t kLow = (127u - 78u) << 23, kHigh = (127u + 127u) << 23;
            const __m128i ps = _mm_add_epi32(pa, _mm_set1_epi32(static_cast<int>(0x80000000u - kLow)));
            const __m128i pOk = _mm_cmplt_epi32(ps, _mm_set1_epi32(static_cast<int>(0x80000000u + (kHigh - kLow))));
            const __m128i rBig = _mm_cmpgt_epi32(ra, _mm_set1_epi32(static_cast<int>(kHigh - 1u)));
            bad = ~static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_andnot_si128(rBig, pOk)))) & destC;
            if constexpr (cross)
                bad &= 7u;
            if (bad)
            {
                // A zero product because of a zero factor is fine (r = a + +-0), unless r itself is out of range.
                const __m128 zero = _mm_setzero_ps();
                const __m128 zf = _mm_or_ps(_mm_cmpeq_ps(left, zero), _mm_cmpeq_ps(right, zero)); // DAZ: denormals too
                const __m128 zeroP = _mm_and_ps(zf, _mm_cmpeq_ps(p, zero));
                bad &= ~static_cast<uint32_t>(_mm_movemask_ps(_mm_andnot_ps(_mm_castsi128_ps(rBig), zeroP)));
            }
        }
        if (bad)
            return fmacSlow<AR>(s, t, a, destC, flags);
        if (flags)
        {
            const __m128 zero = _mm_setzero_ps();
            const uint32_t zc = static_cast<uint32_t>(_mm_movemask_ps(_mm_cmpeq_ps(r, zero))) & destC;
            const uint32_t sc = static_cast<uint32_t>(_mm_movemask_ps(r)) & destC;
            if (zc)
            {
                // Exactly zero, or an underflow (another flag) / a sum whose product had a rounding error?
                __m128 exact;
                if constexpr (AR == AR_ADD) exact = _mm_cmpeq_ps(left, _mm_xor_ps(right, _mm_set1_ps(-0.0f)));
                else if constexpr (AR == AR_SUB) exact = _mm_cmpeq_ps(left, right);
                else if constexpr (product) exact = _mm_cmpeq_ps(p, zero); // checked above: a factor is 0
                else exact = _mm_or_ps(_mm_cmpeq_ps(left, zero), _mm_cmpeq_ps(right, zero));
                if ((zc & ~static_cast<uint32_t>(_mm_movemask_ps(exact))) != 0u)
                    return fmacSlow<AR>(s, t, a, destC, flags);
            }
            flags->mac = kRev4[zc] | (static_cast<uint32_t>(kRev4[sc]) << 4);
            flags->status = statusFromFlags(zc, sc, 0u, 0u);
            uint32_t sticky = 0u;
            if constexpr (product)
            {
                const uint32_t pz = static_cast<uint32_t>(_mm_movemask_ps(_mm_cmpeq_ps(p, zero))) & destC;
                const uint32_t ps = static_cast<uint32_t>(_mm_movemask_ps(p)) & destC;
                sticky = statusFromFlags(pz, ps, 0u, 0u);
            }
            flags->extraSticky = sticky;
        }
        return r;
    }
#else
    inline constexpr bool kHostVuMode = false;
    template <uint32_t AR>
    VU_INLINE __m128 fmac(__m128 s, __m128 t, __m128 a, uint32_t destC, FmacFlags *flags = nullptr)
    {
        return fmacChecked<AR>(s, t, a, destC, flags);
    }
#endif

    // Host float mode of a native run: round toward zero, FTZ and DAZ (see fmac). Restored when it goes out of scope;
    // the engines need the plain mode.
    class RunMode
    {
    public:
#if !defined(USE_SSE2NEON)
        // The control register itself: fesetround does the same in ten times the time, twice for each of the many short runs.
        RunMode() : m_csr(_mm_getcsr()) { _mm_setcsr(m_csr | kCsrFtzDaz | 0x6000u); }
        ~RunMode() { _mm_setcsr(m_csr); }
#else
        RunMode() : m_rounding(std::fegetround()) { std::fesetround(FE_TOWARDZERO); }
        ~RunMode()
        {
            if (m_rounding != -1)
                std::fesetround(m_rounding);
        }
#endif
        RunMode(const RunMode &) = delete;
        RunMode &operator=(const RunMode &) = delete;

    private:
#if !defined(USE_SSE2NEON)
        uint32_t m_csr;
#else
        int m_rounding;
#endif
    };

    // The ACC forms MADDA/MSUBA use product sticky flags; OPMULA does not (calculateFmacProductSticky).
    // fmac<AR_MADD>/<AR_MSUB> already do; fmac<AR_OPMULA> does not.

    VU_INLINE __m128 vmax(__m128 s, __m128 t) { return g_vuMaxMinRaw ? vuMaxRawPs(s, t) : _mm_max_ps(normPs(s), normPs(t)); }
    VU_INLINE __m128 vmin(__m128 s, __m128 t) { return g_vuMaxMinRaw ? vuMinRawPs(s, t) : _mm_min_ps(normPs(s), normPs(t)); }

    // ITOF0/4/12/15 (scale = 0, 4, 12, 15).
    VU_INLINE __m128 itof(__m128 v, uint32_t scale)
    {
        __m128 r = _mm_cvtepi32_ps(_mm_castps_si128(v));
        if (scale)
            r = _mm_div_ps(r, _mm_set1_ps(static_cast<float>(1u << scale)));
        return r;
    }

    // FTOI0/4/12/15: vuFloatToInt per lane. The scaled float is exact (power-of-two scale; overflow rounds
    // to FLT_MAX toward zero), and no float lies in [2^31 - 1, 2^31), so >= 2^31 saturates to INT_MAX;
    // cvttps already gives INT_MIN for <= -2^31.
    VU_INLINE __m128 ftoi(__m128 v, uint32_t scale)
    {
        __m128 f = normPs(v);
        if (scale)
            f = _mm_mul_ps(f, _mm_set1_ps(static_cast<float>(1u << scale)));
        const __m128i i = _mm_cvttps_epi32(f);
        const __m128 big = _mm_cmpge_ps(f, _mm_set1_ps(2147483648.0f));
        return _mm_or_ps(_mm_andnot_ps(big, _mm_castsi128_ps(i)), _mm_and_ps(big, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))));
    }

    // DIV Q, num, den (LK_DIV): result and the status D/I bits.
    VU_INLINE float vdiv(float numRaw, float denRaw, uint32_t *di = nullptr)
    {
        const float num = normalizeOperand(numRaw);
        const float den = normalizeOperand(denRaw);
        float result;
        uint32_t d = 0u;
        if (den == 0.0f)
        {
            d = num == 0.0f ? 0x10u : 0x20u;
            result = std::signbit(num) != std::signbit(den) ? -std::numeric_limits<float>::max() : std::numeric_limits<float>::max();
        }
        else
            result = num / den;
        if (di)
            *di = d;
        return normalizeResult(result);
    }

    VU_INLINE float lane(__m128 v, uint32_t c)
    {
        alignas(16) float t[4];
        _mm_store_ps(t, v);
        return t[c];
    }
    VU_INLINE int16_t vi16(int32_t v) { return static_cast<int16_t>(v); }

    // Program implementations.
    Result runWorldA(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runSkin(Ctx &ctx, uint32_t entryPc, bool mscal);
    void runSkinInit(Ctx &ctx);
    Result runBuildingDN(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runLitFX(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runLitFXPasses(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runLitPlain(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runPrelitEnv(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runSprites(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runGrass(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runSea(Ctx &ctx, uint32_t entryPc, bool mscal);
    Result runLitRW(Ctx &ctx, uint32_t entryPc, bool mscal);
}
}

#endif
