// Host benchmark and conformance driver for Ps2Ipu.
//
// Demuxes the MPEG-2 video stream of a PS2 .PSS movie and decodes it through the IPU model the
// way Sony's libmpeg drives the hardware: headers via FDEC/IPU_TOP, macroblock headers via VDEC,
// coefficients via BDEC (RAW16 out), motion compensation on the "EE" (here: host code), and one
// CSC per displayed picture after sceIpuStopDMA/RestartDMA-style bitstream save/restore.
//
// Usage: ps2_ipu_bench <movie.pss> [--frames N] [--dump DIR] [--dump-every N] [--no-csc] [--idec]
//   --idec   decode I pictures with IDEC (RGB32 straight from the IPU) instead of BDEC+CSC.
// Prints decode fps and a per-command time breakdown; --dump writes PNG frames for inspection.

#include "runtime/ps2_ipu.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    double seconds(Clock::duration d) { return std::chrono::duration<double>(d).count(); }

    std::vector<uint8_t> readFile(const char *path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    // MPEG program stream: pack headers, system header, PES packets. Video is stream 0xE0.
    std::vector<uint8_t> demuxVideo(const std::vector<uint8_t> &file)
    {
        std::vector<uint8_t> es;
        size_t pos = 0;
        while (pos + 4 <= file.size())
        {
            if (file[pos] != 0 || file[pos + 1] != 0 || file[pos + 2] != 1)
            {
                ++pos;
                continue;
            }
            const uint8_t id = file[pos + 3];
            if (id == 0xBA)
            {
                if (pos + 14 > file.size())
                    break;
                if ((file[pos + 4] & 0xC0) == 0x40) // MPEG-2 pack header
                    pos += 14 + (file[pos + 13] & 7);
                else
                    pos += 12;
                continue;
            }
            if (id == 0xB9)
                break;
            if (id < 0xBB)
            {
                ++pos;
                continue;
            }
            if (pos + 6 > file.size())
                break;
            const size_t length = (static_cast<size_t>(file[pos + 4]) << 8) | file[pos + 5];
            const size_t end = std::min(file.size(), pos + 6 + length);
            if (id == 0xE0)
            {
                size_t payload = pos + 6;
                if ((file[payload] & 0xC0) == 0x80) // MPEG-2 PES header
                    payload += 3 + file[payload + 2];
                if (payload < end)
                    es.insert(es.end(), file.begin() + static_cast<std::ptrdiff_t>(payload), file.begin() + static_cast<std::ptrdiff_t>(end));
            }
            pos = end;
        }
        return es;
    }

    // Minimal PNG writer (stored deflate blocks) so frames can be eyeballed without extra libraries.
    uint32_t crc32(const uint8_t *data, size_t size, uint32_t crc = 0)
    {
        static uint32_t table[256];
        static bool init = false;
        if (!init)
        {
            for (uint32_t n = 0; n < 256; ++n)
            {
                uint32_t c = n;
                for (int k = 0; k < 8; ++k)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[n] = c;
            }
            init = true;
        }
        crc = ~crc;
        for (size_t i = 0; i < size; ++i)
            crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    void writePng(const std::string &path, int width, int height, const std::vector<uint8_t> &rgb)
    {
        std::vector<uint8_t> raw;
        for (int y = 0; y < height; ++y)
        {
            raw.push_back(0);
            raw.insert(raw.end(), rgb.begin() + static_cast<std::ptrdiff_t>(y * width * 3),
                       rgb.begin() + static_cast<std::ptrdiff_t>((y + 1) * width * 3));
        }
        std::vector<uint8_t> z = {0x78, 0x01};
        uint32_t a = 1, b = 0;
        for (uint8_t v : raw)
        {
            a = (a + v) % 65521u;
            b = (b + a) % 65521u;
        }
        for (size_t off = 0; off < raw.size() || off == 0; off += 65535)
        {
            const size_t n = std::min<size_t>(65535, raw.size() - off);
            z.push_back(off + n >= raw.size() ? 1 : 0);
            z.push_back(static_cast<uint8_t>(n));
            z.push_back(static_cast<uint8_t>(n >> 8));
            z.push_back(static_cast<uint8_t>(~n));
            z.push_back(static_cast<uint8_t>(~n >> 8));
            z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(off), raw.begin() + static_cast<std::ptrdiff_t>(off + n));
            if (off + n >= raw.size())
                break;
        }
        const uint32_t adler = (b << 16) | a;
        for (int s = 24; s >= 0; s -= 8)
            z.push_back(static_cast<uint8_t>(adler >> s));

        std::ofstream out(path, std::ios::binary);
        const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        out.write(reinterpret_cast<const char *>(sig), 8);
        auto chunk = [&](const char *type, const std::vector<uint8_t> &data)
        {
            const uint32_t len = static_cast<uint32_t>(data.size());
            const uint8_t lenBytes[4] = {static_cast<uint8_t>(len >> 24), static_cast<uint8_t>(len >> 16), static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len)};
            out.write(reinterpret_cast<const char *>(lenBytes), 4);
            std::vector<uint8_t> body(type, type + 4);
            body.insert(body.end(), data.begin(), data.end());
            out.write(reinterpret_cast<const char *>(body.data()), static_cast<std::streamsize>(body.size()));
            const uint32_t crc = crc32(body.data(), body.size());
            const uint8_t crcBytes[4] = {static_cast<uint8_t>(crc >> 24), static_cast<uint8_t>(crc >> 16), static_cast<uint8_t>(crc >> 8), static_cast<uint8_t>(crc)};
            out.write(reinterpret_cast<const char *>(crcBytes), 4);
        };
        std::vector<uint8_t> ihdr = {static_cast<uint8_t>(width >> 24), static_cast<uint8_t>(width >> 16), static_cast<uint8_t>(width >> 8), static_cast<uint8_t>(width),
                                     static_cast<uint8_t>(height >> 24), static_cast<uint8_t>(height >> 16), static_cast<uint8_t>(height >> 8), static_cast<uint8_t>(height),
                                     8, 2, 0, 0, 0};
        chunk("IHDR", ihdr);
        chunk("IDAT", z);
        chunk("IEND", {});
    }

    constexpr uint8_t kZigzag[64] = {
        0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
        12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
        35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
        58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    constexpr uint8_t kDefaultIntra[64] = {
        8, 16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37,
        19, 22, 26, 27, 29, 34, 34, 38, 22, 22, 26, 27, 29, 34, 37, 40,
        22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32, 35, 40, 48, 58,
        26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};

    enum Category
    {
        kCatBclr,
        kCatIdec,
        kCatBdec,
        kCatVdec,
        kCatFdec,
        kCatSetiq,
        kCatSetvq,
        kCatCsc,
        kCatPack,
        kCatSetth,
        kCatRegRead,
        kCatDrain,
        kCatCount
    };
    const char *kCategoryNames[kCatCount] = {"BCLR", "IDEC", "BDEC", "VDEC", "FDEC", "SETIQ", "SETVQ", "CSC", "PACK", "SETTH", "reg reads", "OUT drain"};

    struct Plane
    {
        int width = 0;
        int height = 0;
        std::vector<uint8_t> data;
        void resize(int w, int h)
        {
            width = w;
            height = h;
            data.assign(static_cast<size_t>(w) * h, 128);
        }
    };

    struct Frame
    {
        Plane y, cb, cr;
        void resize(int w, int h)
        {
            y.resize(w, h);
            cb.resize(w / 2, h / 2);
            cr.resize(w / 2, h / 2);
        }
    };

    struct EndOfStream
    {
    };

    class Driver
    {
    public:
        Ps2Ipu ipu;
        std::vector<uint8_t> es;
        size_t esCursor = 0; // quadwords already handed to the IPU
        bool auxMode = false;
        std::vector<uint8_t> aux;
        size_t auxCursor = 0;
        std::vector<uint8_t> out;

        double catTime[kCatCount] = {};
        uint64_t catCount[kCatCount] = {};

        Driver(std::vector<uint8_t> stream) : es(std::move(stream))
        {
            // Pad with a sequence end code and zeros so the decoder can always peek ahead.
            const uint8_t end[4] = {0, 0, 1, 0xB7};
            es.insert(es.end(), end, end + 4);
            es.resize((es.size() + 15) / 16 * 16 + 64, 0);
            ipu.setInputSource([this](uint8_t *destination, size_t maxQuadwords) -> size_t
                               {
                                   const std::vector<uint8_t> &source = auxMode ? aux : es;
                                   size_t &cursor = auxMode ? auxCursor : esCursor;
                                   const size_t n = std::min(maxQuadwords, source.size() / 16 - cursor);
                                   std::memcpy(destination, source.data() + cursor * 16, n * 16);
                                   cursor += n;
                                   return n; });
        }

        bool endOfStream() const { return !auxMode && esCursor * 16 >= es.size(); }

        void drain()
        {
            const auto t0 = Clock::now();
            // fromIPU moves one quadword at a time, like PS2Memory::serviceIpuDma.
            for (;;)
            {
                ipu.advance(1u << 20);
                if (ipu.outputBytes() < 16)
                    break;
                const size_t old = out.size();
                out.resize(old + 16);
                ipu.takeOutput(out.data() + old, 16);
            }
            catTime[kCatDrain] += seconds(Clock::now() - t0);
        }

        uint32_t command(uint32_t value)
        {
            const int cat = static_cast<int>(value >> 28);
            const auto t0 = Clock::now();
            ipu.writeRegister(Ps2Ipu::kRegCmd, value);
            const uint32_t result = ipu.readRegister(Ps2Ipu::kRegCmd);
            catTime[cat] += seconds(Clock::now() - t0);
            ++catCount[cat];
            drain();
            // A command still waiting for input once the stream is exhausted can never finish.
            if (endOfStream() && (ipu.readRegister(Ps2Ipu::kRegCtrl) & 0x80000000u) != 0u)
                throw EndOfStream{};
            return result;
        }

        uint32_t reg(uint32_t address)
        {
            const auto t0 = Clock::now();
            const uint32_t v = ipu.readRegister(address);
            catTime[kCatRegRead] += seconds(Clock::now() - t0);
            ++catCount[kCatRegRead];
            return v;
        }

        bool pending() { return (reg(Ps2Ipu::kRegCtrl) & 0x80000000u) != 0u; }
        uint32_t ctrl() { return reg(Ps2Ipu::kRegCtrl); }
        uint32_t top() { return reg(Ps2Ipu::kRegTop); }
        void skip(uint32_t count)
        {
            while (count > 0)
            {
                const uint32_t step = std::min(count, 32u);
                command(0x40000000u | step);
                count -= step;
            }
        }
        uint32_t bits(uint32_t count)
        {
            if (count == 0)
                return 0;
            const uint32_t value = top() >> (32 - count);
            skip(count);
            return value;
        }
        int32_t vdec(uint32_t table)
        {
            const uint32_t data = command(0x30000000u | (table << 26));
            if (ctrl() & (1u << 14))
                return INT32_MIN;
            return static_cast<int16_t>(data & 0xFFFF);
        }

        bool findStartCode(uint32_t &code)
        {
            const uint32_t bp = reg(Ps2Ipu::kRegBp) & 0x7Fu;
            skip((8 - bp % 8) % 8);
            while (!endOfStream() || (reg(Ps2Ipu::kRegBp) >> 8 & 0xF) != 0)
            {
                const uint32_t t = top();
                if ((t >> 8) == 1u)
                {
                    code = t & 0xFF;
                    return true;
                }
                skip(8);
            }
            return false;
        }

        // sceIpuStopDMA / sceIpuRestartDMA: remember the bit position, run other input, rewind.
        void runAux(const std::vector<uint8_t> &data, uint32_t cmd)
        {
            const uint32_t bpReg = reg(Ps2Ipu::kRegBp);
            const size_t savedBit = (esCursor - ((bpReg >> 8) & 0xF)) * 128 + (bpReg & 0x7F);
            command(0x00000000u); // BCLR
            auxMode = true;
            aux = data;
            auxCursor = 0;
            command(0x00000000u);
            command(cmd);
            auxMode = false;
            esCursor = savedBit / 128;
            command(static_cast<uint32_t>(savedBit % 128));
        }
    };

    struct PictureState
    {
        int type = 0;
        int fcode[2][2] = {{15, 15}, {15, 15}};
        int idp = 0;
        int structure = 3;
        bool fpfd = true;
        bool cmv = false;
        bool qst = false;
        bool ivf = false;
        bool alternateScan = false;
    };

    int clampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

    // Half-pel prediction with edge clamping; lineStep 2 + lineOffset selects a field of the reference.
    void predict(uint8_t *dst, int dstStride, const Plane &ref, int bx, int by, int w, int h, int mvx, int mvy,
                 int lineStep, int lineOffset, bool average)
    {
        const int ix = bx + (mvx >> 1);
        const int iy = by + (mvy >> 1);
        const int hx = mvx & 1;
        const int hy = mvy & 1;
        const int rows = ref.height / lineStep;
        auto sample = [&](int x, int y)
        {
            return static_cast<int>(ref.data[static_cast<size_t>(clampInt(y, 0, rows - 1) * lineStep + lineOffset) * ref.width + clampInt(x, 0, ref.width - 1)]);
        };
        for (int j = 0; j < h; ++j)
        {
            for (int i = 0; i < w; ++i)
            {
                const int a = sample(ix + i, iy + j);
                int v = a;
                if (hx && hy)
                    v = (a + sample(ix + i + 1, iy + j) + sample(ix + i, iy + j + 1) + sample(ix + i + 1, iy + j + 1) + 2) >> 2;
                else if (hx)
                    v = (a + sample(ix + i + 1, iy + j) + 1) >> 1;
                else if (hy)
                    v = (a + sample(ix + i, iy + j + 1) + 1) >> 1;
                uint8_t &d = dst[j * dstStride + i];
                d = static_cast<uint8_t>(average ? (d + v + 1) >> 1 : v);
            }
        }
    }

    struct Motion
    {
        int type = 2; // 1 field, 2 frame
        int mv[2][2][2] = {}; // [r][s][t]
        int fieldSelect[2][2] = {};
        int flags = 0;
    };

    class Decoder
    {
    public:
        Driver &d;
        bool useCsc = true;
        bool useIdec = false;
        int width = 0, height = 0, mbw = 0, mbh = 0;
        bool mpeg2 = false;
        PictureState pic;
        Frame refs[2];
        Frame current;
        bool haveRef[2] = {};
        int frames = 0;
        int displayed = 0;
        int unsupported = 0;
        int errors = 0;
        double hostTime = 0;
        std::string dumpDir;
        int dumpEvery = 30;
        int maxFrames = 0;
        bool intraMatrixDefault = true;
        std::vector<uint8_t> idecRgba;
        uint32_t outputCrc = 0;
        std::ofstream *saveRaw = nullptr;
        std::ifstream *compareRaw = nullptr;
        int compareMax = 0;
        uint64_t compareDiffering = 0;
        uint64_t compareBytes = 0;
        double compareSquared = 0;
        std::vector<uint8_t> lastRgba;

        explicit Decoder(Driver &driver) : d(driver) {}

        void loadDefaultIntra()
        {
            std::vector<uint8_t> m(64);
            for (int i = 0; i < 64; ++i)
                m[i] = kDefaultIntra[kZigzag[i]];
            d.runAux(m, 0x50000000u);
            intraMatrixDefault = true;
        }

        void sequenceHeader()
        {
            width = static_cast<int>(d.bits(12));
            height = static_cast<int>(d.bits(12));
            d.skip(4 + 4 + 18 + 1 + 10 + 1);
            mbw = (width + 15) / 16;
            mbh = (height + 15) / 16;
            for (Frame *f : {&refs[0], &refs[1], &current})
                if (f->y.width != mbw * 16 || f->y.height != mbh * 16)
                    f->resize(mbw * 16, mbh * 16);
            if (d.bits(1))
            {
                d.command(0x50000000u);
                intraMatrixDefault = false;
            }
            else if (!intraMatrixDefault)
                loadDefaultIntra();
            if (d.bits(1))
                d.command(0x58000000u);
        }

        void extension()
        {
            const uint32_t id = d.bits(4);
            if (id == 1)
                mpeg2 = true;
            else if (id == 8)
            {
                pic.fcode[0][0] = static_cast<int>(d.bits(4));
                pic.fcode[0][1] = static_cast<int>(d.bits(4));
                pic.fcode[1][0] = static_cast<int>(d.bits(4));
                pic.fcode[1][1] = static_cast<int>(d.bits(4));
                pic.idp = static_cast<int>(d.bits(2));
                pic.structure = static_cast<int>(d.bits(2));
                d.skip(1);
                pic.fpfd = d.bits(1) != 0;
                pic.cmv = d.bits(1) != 0;
                pic.qst = d.bits(1) != 0;
                pic.ivf = d.bits(1) != 0;
                pic.alternateScan = d.bits(1) != 0;
            }
            else if (id == 3)
            {
                if (d.bits(1))
                {
                    d.command(0x50000000u);
                    intraMatrixDefault = false;
                }
                if (d.bits(1))
                    d.command(0x58000000u);
            }
        }

        void pictureHeader()
        {
            d.skip(10);
            pic.type = static_cast<int>(d.bits(3));
        }

        void setCtrl()
        {
            const uint32_t value = (static_cast<uint32_t>(pic.idp) << 16) | (pic.alternateScan ? 1u << 20 : 0u) | (pic.ivf ? 1u << 21 : 0u) |
                                   (pic.qst ? 1u << 22 : 0u) | (mpeg2 ? 0u : 1u << 23) | (static_cast<uint32_t>(pic.type) << 24);
            d.ipu.writeRegister(Ps2Ipu::kRegCtrl, value);
        }

        int decodeVector(int fcode, int prediction)
        {
            const int code = d.vdec(2);
            if (code == INT32_MIN)
                throw 1;
            const int rsize = fcode - 1;
            const int f = 1 << rsize;
            int delta = code;
            if (f != 1 && code != 0)
            {
                const int residual = static_cast<int>(d.bits(static_cast<uint32_t>(rsize)));
                delta = ((std::abs(code) - 1) * f) + residual + 1;
                if (code < 0)
                    delta = -delta;
            }
            int v = prediction + delta;
            const int low = -16 * f, high = 16 * f - 1, range = 32 * f;
            if (v < low)
                v += range;
            if (v > high)
                v -= range;
            return v;
        }

        void motionVectors(int s, Motion &m, int pmv[2][2][2])
        {
            if (m.type == 2)
            {
                for (int t = 0; t < 2; ++t)
                {
                    const int v = decodeVector(pic.fcode[s][t], pmv[0][s][t]);
                    pmv[0][s][t] = pmv[1][s][t] = m.mv[0][s][t] = v;
                }
            }
            else if (m.type == 1)
            {
                for (int r = 0; r < 2; ++r)
                {
                    m.fieldSelect[r][s] = static_cast<int>(d.bits(1));
                    const int x = decodeVector(pic.fcode[s][0], pmv[r][s][0]);
                    const int y = decodeVector(pic.fcode[s][1], pmv[r][s][1] >> 1);
                    pmv[r][s][0] = m.mv[r][s][0] = x;
                    pmv[r][s][1] = y * 2;
                    m.mv[r][s][1] = y;
                }
            }
            else
                throw 2; // dual prime is not modelled by the benchmark's motion compensation
        }

        void predictMacroblock(int mbx, int mby, const Motion &m, uint8_t *py, uint8_t *pcb, uint8_t *pcr)
        {
            bool first = true;
            for (int s = 0; s < 2; ++s)
            {
                if (!(m.flags & (s == 0 ? 0x08 : 0x04)))
                    continue;
                // Forward predicts from the older reference in B pictures, the newest one in P pictures.
                const Frame &ref = (s == 0 && pic.type == 3) ? refs[0] : refs[1];
                const bool avg = !first;
                if (m.type == 2)
                {
                    const int mx = m.mv[0][s][0], my = m.mv[0][s][1];
                    predict(py, 16, ref.y, mbx * 16, mby * 16, 16, 16, mx, my, 1, 0, avg);
                    predict(pcb, 8, ref.cb, mbx * 8, mby * 8, 8, 8, mx / 2, my / 2, 1, 0, avg);
                    predict(pcr, 8, ref.cr, mbx * 8, mby * 8, 8, 8, mx / 2, my / 2, 1, 0, avg);
                }
                else
                {
                    for (int r = 0; r < 2; ++r)
                    {
                        const int mx = m.mv[r][s][0], my = m.mv[r][s][1], sel = m.fieldSelect[r][s];
                        predict(py + r * 16, 32, ref.y, mbx * 16, mby * 8, 16, 8, mx, my, 2, sel, avg);
                        predict(pcb + r * 8, 16, ref.cb, mbx * 8, mby * 4, 8, 4, mx / 2, my / 2, 2, sel, avg);
                        predict(pcr + r * 8, 16, ref.cr, mbx * 8, mby * 4, 8, 4, mx / 2, my / 2, 2, sel, avg);
                    }
                }
                first = false;
            }
        }

        void storeMacroblock(int mbx, int mby, const uint8_t *py, const uint8_t *pcb, const uint8_t *pcr, const int16_t *residual)
        {
            Frame &f = current;
            for (int j = 0; j < 16; ++j)
                for (int i = 0; i < 16; ++i)
                {
                    const int v = py[j * 16 + i] + (residual ? residual[j * 16 + i] : 0);
                    f.y.data[static_cast<size_t>(mby * 16 + j) * f.y.width + mbx * 16 + i] = static_cast<uint8_t>(clampInt(v, 0, 255));
                }
            for (int j = 0; j < 8; ++j)
                for (int i = 0; i < 8; ++i)
                {
                    const size_t o = static_cast<size_t>(mby * 8 + j) * f.cb.width + mbx * 8 + i;
                    f.cb.data[o] = static_cast<uint8_t>(clampInt(pcb[j * 8 + i] + (residual ? residual[256 + j * 8 + i] : 0), 0, 255));
                    f.cr.data[o] = static_cast<uint8_t>(clampInt(pcr[j * 8 + i] + (residual ? residual[320 + j * 8 + i] : 0), 0, 255));
                }
        }

        void slice(int row, bool &idecDone)
        {
            int qsc = static_cast<int>(d.bits(5));
            while (d.bits(1))
                d.skip(8);

            if (useIdec && pic.type == 1)
            {
                // IDEC wants the stream at macroblock_type of the first macroblock.
                int increment = 0;
                for (;;)
                {
                    const int v = d.vdec(0);
                    if (v == INT32_MIN)
                        throw 3;
                    if (v == 0x23)
                    {
                        increment += 33;
                        continue;
                    }
                    if (v == 0x22)
                        continue;
                    increment += v;
                    break;
                }
                const size_t before = d.out.size();
                d.command(0x10000000u | (static_cast<uint32_t>(qsc) << 16) | (!pic.fpfd ? 1u << 24 : 0u));
                if (d.ctrl() & (1u << 14))
                    ++errors;
                // Each macroblock comes out as 16x16 RGBA; place them from row * mbw + increment - 1.
                const size_t count = (d.out.size() - before) / 1024;
                int address = row * mbw + increment - 1;
                for (size_t k = 0; k < count && address < mbw * mbh; ++k, ++address)
                    std::memcpy(idecRgba.data() + static_cast<size_t>(address) * 1024, d.out.data() + before + k * 1024, 1024);
                d.out.resize(before);
                idecDone = true;
                return;
            }

            int pmv[2][2][2] = {};
            int address = row * mbw - 1;
            bool firstMb = true;
            bool previousIntra = false;
            Motion previous;
            alignas(16) uint8_t py[256], pcb[64], pcr[64];
            for (;;)
            {
                int increment = 0;
                for (;;)
                {
                    const int v = d.vdec(0);
                    if (v == INT32_MIN)
                        throw 3;
                    if (v == 0x23)
                    {
                        increment += 33;
                        continue;
                    }
                    if (v == 0x22)
                        continue;
                    increment += v;
                    break;
                }
                if (!firstMb)
                {
                    // Skipped macroblocks: P copies with a zero vector, B repeats the previous prediction.
                    for (int k = 1; k < increment; ++k)
                    {
                        const int skipAddress = address + k;
                        Motion skipMotion = previous;
                        if (pic.type == 2)
                        {
                            skipMotion = Motion{};
                            skipMotion.flags = 0x08;
                            std::memset(pmv, 0, sizeof(pmv));
                        }
                        const auto t0 = Clock::now();
                        predictMacroblock(skipAddress % mbw, skipAddress / mbw, skipMotion, py, pcb, pcr);
                        storeMacroblock(skipAddress % mbw, skipAddress / mbw, py, pcb, pcr, nullptr);
                        hostTime += seconds(Clock::now() - t0);
                        previousIntra = false;
                    }
                }
                address += firstMb ? increment : increment;
                firstMb = false;
                if (address >= mbw * mbh)
                    throw 4;

                const int flags = d.vdec(1);
                if (flags == INT32_MIN)
                    throw 5;
                Motion motion;
                motion.flags = flags;
                const bool intra = (flags & 0x01) != 0;
                if ((flags & 0x0C) && pic.structure == 3 && !pic.fpfd)
                    motion.type = static_cast<int>(d.bits(2));
                bool dct = false;
                if (pic.structure == 3 && !pic.fpfd && (flags & 0x03))
                    dct = d.bits(1) != 0;
                if (flags & 0x10)
                    qsc = static_cast<int>(d.bits(5));
                if (flags & 0x08)
                    motionVectors(0, motion, pmv);
                if (flags & 0x04)
                    motionVectors(1, motion, pmv);
                if (intra && pic.cmv)
                {
                    Motion dummy;
                    int scratch[2][2][2] = {};
                    motionVectors(0, dummy, scratch);
                    d.skip(1);
                }
                if (intra && !pic.cmv)
                    std::memset(pmv, 0, sizeof(pmv));
                if (pic.type == 2 && !intra && !(flags & 0x08))
                {
                    std::memset(pmv, 0, sizeof(pmv));
                    motion.flags |= 0x08;
                    motion.type = 2;
                }

                bool sliceEnd = false;
                const int16_t *residual = nullptr;
                alignas(16) int16_t raw[384];
                if (intra || (flags & 0x02))
                {
                    const size_t before = d.out.size();
                    const bool dcReset = intra && !previousIntra;
                    d.command(0x20000000u | (intra ? 1u << 27 : 0u) | (dcReset ? 1u << 26 : 0u) | (dct ? 1u << 25 : 0u) | (static_cast<uint32_t>(qsc) << 16));
                    const uint32_t c = d.ctrl();
                    if (d.out.size() - before != 768 || (c & (1u << 14)))
                    {
                        ++errors;
                        d.out.resize(before);
                        return;
                    }
                    std::memcpy(raw, d.out.data() + before, 768);
                    d.out.resize(before);
                    residual = raw;
                    sliceEnd = (c & (1u << 15)) != 0;
                }
                const auto t0 = Clock::now();
                if (intra)
                {
                    std::memset(py, 0, sizeof(py));
                    std::memset(pcb, 0, sizeof(pcb));
                    std::memset(pcr, 0, sizeof(pcr));
                }
                else
                    predictMacroblock(address % mbw, address / mbw, motion, py, pcb, pcr);
                storeMacroblock(address % mbw, address / mbw, py, pcb, pcr, residual);
                hostTime += seconds(Clock::now() - t0);
                previousIntra = intra;
                previous = motion;
                if (sliceEnd || (d.top() >> 9) == 0u)
                    return;
            }
        }

        void display(const Frame &f)
        {
            ++displayed;
            std::vector<uint8_t> rgba;
            if (useCsc)
            {
                // RAW8 macroblocks (Y 16x16, Cb 8x8, Cr 8x8) fed to CSC, 1023 at a time.
                std::vector<uint8_t> in(static_cast<size_t>(mbw) * mbh * 384);
                uint8_t *p = in.data();
                for (int my = 0; my < mbh; ++my)
                    for (int mx = 0; mx < mbw; ++mx)
                    {
                        for (int j = 0; j < 16; ++j, p += 16)
                            std::memcpy(p, &f.y.data[static_cast<size_t>(my * 16 + j) * f.y.width + mx * 16], 16);
                        for (int j = 0; j < 8; ++j, p += 8)
                            std::memcpy(p, &f.cb.data[static_cast<size_t>(my * 8 + j) * f.cb.width + mx * 8], 8);
                        for (int j = 0; j < 8; ++j, p += 8)
                            std::memcpy(p, &f.cr.data[static_cast<size_t>(my * 8 + j) * f.cr.width + mx * 8], 8);
                    }
                const size_t before = d.out.size();
                const int total = mbw * mbh;
                for (int done = 0; done < total;)
                {
                    const int n = std::min(1023, total - done);
                    std::vector<uint8_t> chunk(in.begin() + static_cast<std::ptrdiff_t>(done) * 384, in.begin() + static_cast<std::ptrdiff_t>(done + n) * 384);
                    d.runAux(chunk, 0x70000000u | static_cast<uint32_t>(n));
                    done += n;
                }
                rgba.assign(d.out.begin() + static_cast<std::ptrdiff_t>(before), d.out.end());
                outputCrc = crc32(rgba.data(), rgba.size(), outputCrc);
                if (saveRaw)
                    saveRaw->write(reinterpret_cast<const char *>(rgba.data()), static_cast<std::streamsize>(rgba.size()));
                if (compareRaw)
                {
                    std::vector<uint8_t> ref(rgba.size());
                    if (compareRaw->read(reinterpret_cast<char *>(ref.data()), static_cast<std::streamsize>(ref.size())))
                    {
                        for (size_t i = 0; i < rgba.size(); ++i)
                        {
                            const int diff = std::abs(static_cast<int>(rgba[i]) - ref[i]);
                            compareMax = std::max(compareMax, diff);
                            compareDiffering += diff != 0;
                            compareSquared += static_cast<double>(diff) * diff;
                        }
                        compareBytes += rgba.size();
                    }
                }
                d.out.resize(before);
            }
            if (!dumpDir.empty() && rgba.size() == static_cast<size_t>(mbw) * mbh * 1024 && (displayed - 1) % dumpEvery == 0)
                dumpRgba(rgba, displayed - 1);
        }

        void dumpRgba(const std::vector<uint8_t> &rgba, int index)
        {
            std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);
            int alphaZero = 0;
            for (int my = 0; my < mbh; ++my)
                for (int mx = 0; mx < mbw; ++mx)
                    for (int j = 0; j < 16; ++j)
                        for (int i = 0; i < 16; ++i)
                        {
                            const int x = mx * 16 + i, y = my * 16 + j;
                            const uint8_t *s = &rgba[(static_cast<size_t>(my * mbw + mx) * 256 + j * 16 + i) * 4];
                            alphaZero += s[3] == 0;
                            if (x < width && y < height)
                                std::memcpy(&rgb[(static_cast<size_t>(y) * width + x) * 3], s, 3);
                        }
            char name[64];
            std::snprintf(name, sizeof(name), "/frame_%04d.png", index);
            writePng(dumpDir + name, width, height, rgb);
            if (alphaZero)
                std::printf("frame %d: %d pixels with alpha 0\n", index, alphaZero);
        }

        void finishPicture()
        {
            ++frames;
            if (useIdec && pic.type == 1)
            {
                ++displayed;
                if (!dumpDir.empty() && (displayed - 1) % dumpEvery == 0)
                    dumpRgba(idecRgba, displayed - 1);
                return;
            }
            if (pic.type == 3)
                display(current);
            else
            {
                if (haveRef[1])
                    display(refs[1]);
                std::swap(refs[0], refs[1]);
                std::swap(refs[1], current);
                haveRef[0] = haveRef[1];
                haveRef[1] = true;
            }
        }

        void run()
        {
            loadDefaultIntra();
            uint32_t code = 0;
            bool inPicture = false;
            bool ctrlSet = false;
            bool skipPicture = false;
            for (;;)
            {
                try
                {
                    if (!d.findStartCode(code))
                        break;
                    d.skip(32);
                }
                catch (const EndOfStream &)
                {
                    break;
                }
                if (code >= 0x01 && code <= 0xAF)
                {
                    if (!inPicture || skipPicture)
                        continue;
                    if (!ctrlSet)
                    {
                        setCtrl();
                        ctrlSet = true;
                        if (pic.structure != 3)
                        {
                            ++unsupported;
                            skipPicture = true;
                            continue;
                        }
                    }
                    bool idecDone = false;
                    try
                    {
                        slice(static_cast<int>(code) - 1, idecDone);
                    }
                    catch (int)
                    {
                        ++errors;
                    }
                    catch (const EndOfStream &)
                    {
                        break;
                    }
                    continue;
                }
                if (inPicture && (code == 0x00 || code == 0xB3 || code == 0xB7 || code == 0xB8))
                {
                    finishPicture();
                    inPicture = false;
                    if (maxFrames && frames >= maxFrames)
                        break;
                }
                if (code == 0xB7)
                    break;
                switch (code)
                {
                case 0xB3:
                    sequenceHeader();
                    break;
                case 0xB5:
                    extension();
                    break;
                case 0x00:
                    pictureHeader();
                    inPicture = true;
                    ctrlSet = false;
                    skipPicture = false;
                    if (useIdec)
                        idecRgba.assign(static_cast<size_t>(mbw) * mbh * 1024, 0);
                    break;
                default:
                    break;
                }
            }
            if (inPicture)
                finishPicture();
        }
    };
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s movie.pss [--frames N] [--dump DIR] [--dump-every N] [--no-csc] [--idec]\n", argv[0]);
        return 2;
    }
    const std::vector<uint8_t> file = readFile(argv[1]);
    if (file.empty())
    {
        std::fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    const auto tDemux = Clock::now();
    std::vector<uint8_t> es = demuxVideo(file);
    std::printf("demux: %zu bytes of video ES from %zu bytes (%.1f ms)\n", es.size(), file.size(), seconds(Clock::now() - tDemux) * 1000.0);

    Driver driver(std::move(es));
    Decoder decoder(driver);
    for (int i = 2; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--frames" && i + 1 < argc)
            decoder.maxFrames = std::atoi(argv[++i]);
        else if (arg == "--dump" && i + 1 < argc)
        {
            decoder.dumpDir = argv[++i];
            std::filesystem::create_directories(decoder.dumpDir);
        }
        else if (arg == "--dump-every" && i + 1 < argc)
            decoder.dumpEvery = std::max(1, std::atoi(argv[++i]));
        else if (arg == "--no-csc")
            decoder.useCsc = false;
        else if (arg == "--save-raw" && i + 1 < argc)
            decoder.saveRaw = new std::ofstream(argv[++i], std::ios::binary);
        else if (arg == "--compare" && i + 1 < argc)
            decoder.compareRaw = new std::ifstream(argv[++i], std::ios::binary);
        else if (arg == "--idec")
            decoder.useIdec = true;
    }

    const auto t0 = Clock::now();
    decoder.run();
    const double total = seconds(Clock::now() - t0);

    double ipuTime = 0;
    for (int c = 0; c < kCatCount; ++c)
        ipuTime += driver.catTime[c];
    std::printf("picture %dx%d (%dx%d MBs), %s\n", decoder.width, decoder.height, decoder.mbw, decoder.mbh, decoder.mpeg2 ? "MPEG-2" : "MPEG-1");
    std::printf("decoded %d pictures, displayed %d, decode errors %d, unsupported pictures %d\n", decoder.frames, decoder.displayed, decoder.errors, decoder.unsupported);
    std::printf("output crc %08x\n", decoder.outputCrc);
    std::printf("wall %.3f s -> %.1f fps; IPU model %.3f s -> %.1f fps (host MC %.3f s)\n", total, decoder.frames / total, ipuTime,
                decoder.frames / ipuTime, decoder.hostTime);
    for (int c = 0; c < kCatCount; ++c)
    {
        if (!driver.catCount[c] && driver.catTime[c] == 0)
            continue;
        std::printf("  %-10s %10llu calls %9.3f s  %7.3f us/call  %5.1f%%\n", kCategoryNames[c], static_cast<unsigned long long>(driver.catCount[c]),
                    driver.catTime[c], driver.catCount[c] ? driver.catTime[c] * 1e6 / driver.catCount[c] : 0.0, 100.0 * driver.catTime[c] / ipuTime);
    }
    if (decoder.compareBytes)
    {
        const double mse = decoder.compareSquared / static_cast<double>(decoder.compareBytes);
        std::printf("compare: %llu bytes, %llu differ (%.4f%%), max diff %d, PSNR %.2f dB\n", static_cast<unsigned long long>(decoder.compareBytes),
                    static_cast<unsigned long long>(decoder.compareDiffering), 100.0 * decoder.compareDiffering / decoder.compareBytes, decoder.compareMax,
                    mse > 0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0);
    }
    delete decoder.saveRaw;
    delete decoder.compareRaw;
    return decoder.errors ? 3 : 0;
}
