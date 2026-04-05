/*
 * FMV Player for Metal Gear Solid ZMOVIE.STR files
 *
 * Implements:
 *   - STR demuxer (MGS-specific sector format)
 *   - PS1 MDEC decoder (MPEG-1 style VLC + IDCT + YCbCr->RGB)
 *   - SDL2 video playback at 15fps
 *
 * MDEC decoder based on PCSX-Redux mdec.cc by Gabriele Gorla / PCSX team (GPL2+)
 */

#include "fmv.h"
#include "sdl_state.h"
#include "codec.h"

#include <SDL.h>

#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <chrono>

// ═══════════════════════════════════════════════════════════════════════════
//  Constants
// ═══════════════════════════════════════════════════════════════════════════

static const int SECTOR_SIZE      = 2048;
static const int SECTOR_HEADER    = 32;    // 0x20 bytes of header per sector
static const int SECTOR_PAYLOAD   = SECTOR_SIZE - SECTOR_HEADER;  // 2016
static const uint16_t STR_MAGIC   = 0x0160;
static const uint16_t MDEC_CHUNK  = 0x8001;

// ═══════════════════════════════════════════════════════════════════════════
//  STR Demuxer
// ═══════════════════════════════════════════════════════════════════════════

bool isZmovieStr(const std::vector<uint8_t> &data) {
    if (data.size() < SECTOR_SIZE) return false;
    uint32_t tablenum;
    memcpy(&tablenum, data.data(), 4);
    if (tablenum == 0 || tablenum > 8) return false;
    // Check first movie entry has sane values
    uint16_t id, frames;
    int32_t pos;
    memcpy(&id, data.data() + 4, 2);
    memcpy(&frames, data.data() + 6, 2);
    memcpy(&pos, data.data() + 8, 4);
    if (frames == 0 || frames > 10000) return false;
    if (pos < 1 || pos > 100000) return false;
    // Check that sector at startSector has STR_MAGIC
    size_t off = (size_t)pos * SECTOR_SIZE;
    if (off + SECTOR_SIZE > data.size()) return false;
    uint16_t magic;
    memcpy(&magic, data.data() + off, 2);
    return magic == STR_MAGIC;
}

std::vector<FmvMovie> parseFmvToc(const std::vector<uint8_t> &data) {
    std::vector<FmvMovie> movies;
    if (data.size() < SECTOR_SIZE) return movies;

    uint32_t tablenum;
    memcpy(&tablenum, data.data(), 4);
    if (tablenum > 8) return movies;

    for (uint32_t i = 0; i < tablenum; i++) {
        size_t off = 4 + i * 8;
        FmvMovie m;
        memcpy(&m.id, data.data() + off, 2);
        memcpy(&m.frameCount, data.data() + off + 2, 2);
        memcpy(&m.startSector, data.data() + off + 4, 4);
        movies.push_back(m);
    }
    return movies;
}

std::vector<FmvFrame> extractFmvFrames(const std::vector<uint8_t> &data,
                                       const FmvMovie &movie) {
    std::vector<FmvFrame> frames;
    if (data.empty()) return frames;

    size_t totalSectors = data.size() / SECTOR_SIZE;
    size_t sector = (size_t)movie.startSector;

    // We build frames indexed by frame number (1-based in the file)
    // Use a map-like approach: collect data per frame index
    struct FrameBuilder {
        std::vector<uint8_t> data;
        int width = 0, height = 0;
        int frameSize = 0;  // expected total bytes from header
        int frameIndex = 0;
    };

    std::vector<FrameBuilder> builders;
    builders.resize(movie.frameCount + 1);  // 1-based indexing

    while (sector < totalSectors) {
        const uint8_t *sec = data.data() + sector * SECTOR_SIZE;

        // Skip padding sectors (first byte 0x0C)
        if (sec[0] == 0x0C) {
            sector++;
            continue;
        }

        uint16_t magic, chunk, channel, stype;
        uint32_t frameIdx, frameSize;
        memcpy(&magic, sec + 0, 2);
        memcpy(&chunk, sec + 2, 2);
        memcpy(&channel, sec + 4, 2);
        memcpy(&stype, sec + 6, 2);
        memcpy(&frameIdx, sec + 8, 4);
        memcpy(&frameSize, sec + 12, 4);

        if (magic != STR_MAGIC) {
            sector++;
            continue;
        }

        // Skip non-MDEC sectors (metadata, audio, etc.)
        if (chunk != MDEC_CHUNK) {
            sector++;
            continue;
        }

        // frameIdx is 1-based
        if (frameIdx == 0 || frameIdx > movie.frameCount) {
            // We have gone past this movie's frames, stop
            if (frameIdx > movie.frameCount) break;
            sector++;
            continue;
        }

        auto &fb = builders[frameIdx];
        if (fb.frameIndex == 0) {
            fb.frameIndex = (int)frameIdx;
            fb.frameSize = (int)frameSize;
            // Width/height from sub-header at offset 0x10
            uint16_t w, h;
            memcpy(&w, sec + 0x10, 2);
            memcpy(&h, sec + 0x12, 2);
            fb.width = w;
            fb.height = h;
        }

        // Append payload (offset 0x20, 2016 bytes)
        const uint8_t *payload = sec + SECTOR_HEADER;
        int bytesToCopy = SECTOR_PAYLOAD;
        // Don't exceed the declared frame size
        int currentSize = (int)fb.data.size();
        if (currentSize + bytesToCopy > fb.frameSize) {
            bytesToCopy = fb.frameSize - currentSize;
        }
        if (bytesToCopy > 0) {
            fb.data.insert(fb.data.end(), payload, payload + bytesToCopy);
        }

        sector++;
    }

    // Convert builders to output frames (in order)
    for (int i = 1; i <= (int)movie.frameCount; i++) {
        auto &fb = builders[i];
        if (fb.data.empty()) continue;
        FmvFrame f;
        f.mdecData = std::move(fb.data);
        f.width = fb.width;
        f.height = fb.height;
        f.frameIndex = fb.frameIndex;
        frames.push_back(std::move(f));
    }

    return frames;
}

// ═══════════════════════════════════════════════════════════════════════════
//  MDEC Decoder (standalone, derived from PCSX-Redux)
// ═══════════════════════════════════════════════════════════════════════════

static const int DSIZE  = 8;
static const int DSIZE2 = DSIZE * DSIZE;  // 64

#define AAN_CONST_BITS 12
#define AAN_PRESCALE_BITS 16
#define AAN_CONST_SIZE 24
#define AAN_CONST_SCALE (AAN_CONST_SIZE - AAN_CONST_BITS)
#define AAN_PRESCALE_SIZE 20
#define AAN_PRESCALE_SCALE (AAN_PRESCALE_SIZE - AAN_PRESCALE_BITS)
#define AAN_EXTRA 12

#define MDEC_SCALE(x, n) ((x) >> (n))
#define MDEC_SCALER(x, n) (((x) + ((1 << (n)) >> 1)) >> (n))
#define MDEC_MULS(var, c) (MDEC_SCALE((var) * (c), AAN_CONST_BITS))

#define FIX_1_082392200 MDEC_SCALER(18159528, AAN_CONST_SCALE)
#define FIX_1_414213562 MDEC_SCALER(23726566, AAN_CONST_SCALE)
#define FIX_1_847759065 MDEC_SCALER(31000253, AAN_CONST_SCALE)
#define FIX_2_613125930 MDEC_SCALER(43840978, AAN_CONST_SCALE)

static const int zscan[DSIZE2] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static const int aanscales[DSIZE2] = {
    1048576, 1454417, 1370031, 1232995, 1048576, 823861,  567485, 289301,
    1454417, 2017334, 1900287, 1710213, 1454417, 1142728, 787125, 401273,
    1370031, 1900287, 1790031, 1610986, 1370031, 1076426, 741455, 377991,
    1232995, 1710213, 1610986, 1449849, 1232995, 968758,  667292, 340183,
    1048576, 1454417, 1370031, 1232995, 1048576, 823861,  567485, 289301,
    823861,  1142728, 1076426, 968758,  823861,  647303,  445870, 227303,
    567485,  787125,  741455,  667292,  567485,  445870,  307121, 156569,
    289301,  401273,  377991,  340183,  289301,  227303,  156569, 79818
};

// Default PS1 quantization tables (from the standard)
static const uint8_t default_iq_y[64] = {
     2, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

static const uint8_t default_iq_uv[64] = {
     2, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83
};

// ── IDCT ──

static inline void fillcol(int *blk, int val) {
    blk[0 * DSIZE] = blk[1 * DSIZE] = blk[2 * DSIZE] = blk[3 * DSIZE] =
        blk[4 * DSIZE] = blk[5 * DSIZE] = blk[6 * DSIZE] = blk[7 * DSIZE] = val;
}

static inline void fillrow(int *blk, int val) {
    blk[0] = blk[1] = blk[2] = blk[3] = blk[4] = blk[5] = blk[6] = blk[7] = val;
}

static void mdecIdct(int *block, int used_col) {
    int tmp0, tmp1, tmp2, tmp3, tmp4, tmp5, tmp6, tmp7;
    int z5, z10, z11, z12, z13;
    int *ptr;

    if (used_col == -1) {
        int v = block[0];
        for (int i = 0; i < DSIZE2; i++) block[i] = v;
        return;
    }

    ptr = block;
    for (int i = 0; i < DSIZE; i++, ptr++) {
        if ((used_col & (1 << i)) == 0) {
            if (ptr[DSIZE * 0]) {
                fillcol(ptr, ptr[0]);
                used_col |= (1 << i);
            }
            continue;
        }

        z10 = ptr[DSIZE * 0] + ptr[DSIZE * 4];
        z11 = ptr[DSIZE * 0] - ptr[DSIZE * 4];
        z13 = ptr[DSIZE * 2] + ptr[DSIZE * 6];
        z12 = MDEC_MULS(ptr[DSIZE * 2] - ptr[DSIZE * 6], FIX_1_414213562) - z13;

        tmp0 = z10 + z13;
        tmp3 = z10 - z13;
        tmp1 = z11 + z12;
        tmp2 = z11 - z12;

        z13 = ptr[DSIZE * 3] + ptr[DSIZE * 5];
        z10 = ptr[DSIZE * 3] - ptr[DSIZE * 5];
        z11 = ptr[DSIZE * 1] + ptr[DSIZE * 7];
        z12 = ptr[DSIZE * 1] - ptr[DSIZE * 7];

        tmp7 = z11 + z13;
        z5 = (z12 - z10) * FIX_1_847759065;
        tmp6 = MDEC_SCALE(z10 * FIX_2_613125930 + z5, AAN_CONST_BITS) - tmp7;
        tmp5 = MDEC_MULS(z11 - z13, FIX_1_414213562) - tmp6;
        tmp4 = MDEC_SCALE(z12 * FIX_1_082392200 - z5, AAN_CONST_BITS) + tmp5;

        ptr[DSIZE * 0] = tmp0 + tmp7;
        ptr[DSIZE * 7] = tmp0 - tmp7;
        ptr[DSIZE * 1] = tmp1 + tmp6;
        ptr[DSIZE * 6] = tmp1 - tmp6;
        ptr[DSIZE * 2] = tmp2 + tmp5;
        ptr[DSIZE * 5] = tmp2 - tmp5;
        ptr[DSIZE * 4] = tmp3 + tmp4;
        ptr[DSIZE * 3] = tmp3 - tmp4;
    }

    ptr = block;
    if (used_col == 1) {
        for (int i = 0; i < DSIZE; i++)
            fillrow(block + DSIZE * i, block[DSIZE * i]);
    } else {
        for (int i = 0; i < DSIZE; i++, ptr += DSIZE) {
            z10 = ptr[0] + ptr[4];
            z11 = ptr[0] - ptr[4];
            z13 = ptr[2] + ptr[6];
            z12 = MDEC_MULS(ptr[2] - ptr[6], FIX_1_414213562) - z13;

            tmp0 = z10 + z13;
            tmp3 = z10 - z13;
            tmp1 = z11 + z12;
            tmp2 = z11 - z12;

            z13 = ptr[3] + ptr[5];
            z10 = ptr[3] - ptr[5];
            z11 = ptr[1] + ptr[7];
            z12 = ptr[1] - ptr[7];

            tmp7 = z11 + z13;
            z5 = (z12 - z10) * FIX_1_847759065;
            tmp6 = MDEC_SCALE(z10 * FIX_2_613125930 + z5, AAN_CONST_BITS) - tmp7;
            tmp5 = MDEC_MULS(z11 - z13, FIX_1_414213562) - tmp6;
            tmp4 = MDEC_SCALE(z12 * FIX_1_082392200 - z5, AAN_CONST_BITS) + tmp5;

            ptr[0] = tmp0 + tmp7;
            ptr[7] = tmp0 - tmp7;
            ptr[1] = tmp1 + tmp6;
            ptr[6] = tmp1 - tmp6;
            ptr[2] = tmp2 + tmp5;
            ptr[5] = tmp2 - tmp5;
            ptr[4] = tmp3 + tmp4;
            ptr[3] = tmp3 - tmp4;
        }
    }
}

// ── Quantization table init ──

static void iqtabInit(int *iqtab, const uint8_t *iq) {
    for (int i = 0; i < DSIZE2; i++) {
        iqtab[i] = iq[i] * MDEC_SCALER(aanscales[zscan[i]], AAN_PRESCALE_SCALE);
    }
}

// ── VLC Bitstream Reader ──
// PS1 STR v2: reads bits MSB-first within bytes, with 16-bit LE byte swapping

struct MdecBitReader {
    const uint8_t *data;
    int dataSize;
    int byteIdx;
    int bitIdx;  // 7=MSB, 0=LSB

    MdecBitReader(const uint8_t *d, int sz)
        : data(d), dataSize(sz), byteIdx(0), bitIdx(7) {}

    bool atEnd() const { return byteIdx >= dataSize; }

    int readBit() {
        int realIdx = byteIdx ^ 1;  // 16-bit LE byte swap
        int b = 0;
        if (realIdx >= 0 && realIdx < dataSize)
            b = (data[realIdx] >> bitIdx) & 1;
        bitIdx--;
        if (bitIdx < 0) {
            bitIdx = 7;
            byteIdx++;
        }
        return b;
    }

    int readBits(int n) {
        int val = 0;
        for (int i = 0; i < n; i++)
            val = (val << 1) | readBit();
        return val;
    }

    int readSignedBits(int n) {
        int val = readBits(n);
        if (val >= (1 << (n - 1)))
            val -= (1 << n);
        return val;
    }
};

// ── VLC Table (jpsxdec AC_VARIABLE_LENGTH_CODES_MPEG1) ──
// Each entry: code pattern, bit length, run, level
// Special: run=-1 = EOB, run=-2 = ESCAPE

struct VlcEntry {
    uint16_t code;
    uint8_t  bits;
    int8_t   run;
    int8_t   level;
};

static const VlcEntry vlcTable[] = {
    // 2-bit
    {0b10, 2, -1, 0},    // EOB
    {0b11, 2, 0, 1},
    // 3-bit
    {0b011, 3, 1, 1},
    // 4-bit
    {0b0100, 4, 0, 2},
    {0b0101, 4, 2, 1},
    // 5-bit
    {0b00101, 5, 0, 3},
    {0b00110, 5, 4, 1},
    {0b00111, 5, 3, 1},
    // 6-bit
    {0b000100, 6, 7, 1},
    {0b000101, 6, 6, 1},
    {0b000110, 6, 1, 2},
    {0b000111, 6, 5, 1},
    {0b000001, 6, -2, 0},  // ESCAPE
    // 7-bit
    {0b0000100, 7, 2, 2},
    {0b0000101, 7, 9, 1},
    {0b0000110, 7, 0, 4},
    {0b0000111, 7, 8, 1},
    // 8-bit
    {0b00100000, 8, 13, 1},
    {0b00100001, 8, 0, 6},
    {0b00100010, 8, 12, 1},
    {0b00100011, 8, 11, 1},
    {0b00100100, 8, 3, 2},
    {0b00100101, 8, 1, 3},
    {0b00100110, 8, 0, 5},
    {0b00100111, 8, 10, 1},
    // 10-bit
    {0b0000001000, 10, 16, 1},
    {0b0000001001, 10, 5, 2},
    {0b0000001010, 10, 0, 7},
    {0b0000001011, 10, 2, 3},
    {0b0000001100, 10, 1, 4},
    {0b0000001101, 10, 15, 1},
    {0b0000001110, 10, 14, 1},
    {0b0000001111, 10, 4, 2},
    // 12-bit
    {0b000000010000, 12, 0, 11},
    {0b000000010001, 12, 8, 2},
    {0b000000010010, 12, 4, 3},
    {0b000000010011, 12, 0, 10},
    {0b000000010100, 12, 2, 4},
    {0b000000010101, 12, 7, 2},
    {0b000000010110, 12, 21, 1},
    {0b000000010111, 12, 20, 1},
    {0b000000011000, 12, 0, 9},
    {0b000000011001, 12, 19, 1},
    {0b000000011010, 12, 18, 1},
    {0b000000011011, 12, 1, 5},
    {0b000000011100, 12, 3, 3},
    {0b000000011101, 12, 0, 8},
    {0b000000011110, 12, 6, 2},
    {0b000000011111, 12, 17, 1},
    // 13-bit
    {0b0000000010000, 13, 10, 2},
    {0b0000000010001, 13, 9, 2},
    {0b0000000010010, 13, 5, 3},
    {0b0000000010011, 13, 3, 4},
    {0b0000000010100, 13, 2, 5},
    {0b0000000010101, 13, 1, 7},
    {0b0000000010110, 13, 1, 6},
    {0b0000000010111, 13, 0, 15},
    {0b0000000011000, 13, 0, 14},
    {0b0000000011001, 13, 0, 13},
    {0b0000000011010, 13, 0, 12},
    {0b0000000011011, 13, 26, 1},
    {0b0000000011100, 13, 25, 1},
    {0b0000000011101, 13, 24, 1},
    {0b0000000011110, 13, 23, 1},
    {0b0000000011111, 13, 22, 1},
    // 14-bit
    {0b00000000010000, 14, 0, 31},
    {0b00000000010001, 14, 0, 30},
    {0b00000000010010, 14, 0, 29},
    {0b00000000010011, 14, 0, 28},
    {0b00000000010100, 14, 0, 27},
    {0b00000000010101, 14, 0, 26},
    {0b00000000010110, 14, 0, 25},
    {0b00000000010111, 14, 0, 24},
    {0b00000000011000, 14, 0, 23},
    {0b00000000011001, 14, 0, 22},
    {0b00000000011010, 14, 0, 21},
    {0b00000000011011, 14, 0, 20},
    {0b00000000011100, 14, 0, 19},
    {0b00000000011101, 14, 0, 18},
    {0b00000000011110, 14, 0, 17},
    {0b00000000011111, 14, 0, 16},
    // 15-bit
    {0b000000000010000, 15, 0, 40},
    {0b000000000010001, 15, 0, 39},
    {0b000000000010010, 15, 0, 38},
    {0b000000000010011, 15, 0, 37},
    {0b000000000010100, 15, 0, 36},
    {0b000000000010101, 15, 0, 35},
    {0b000000000010110, 15, 0, 34},
    {0b000000000010111, 15, 0, 33},
    {0b000000000011000, 15, 0, 32},
    {0b000000000011001, 15, 1, 14},
    {0b000000000011010, 15, 1, 13},
    {0b000000000011011, 15, 1, 12},
    {0b000000000011100, 15, 1, 11},
    {0b000000000011101, 15, 1, 10},
    {0b000000000011110, 15, 1, 9},
    {0b000000000011111, 15, 1, 8},
    // 16-bit
    {0b0000000000010000, 16, 1, 18},
    {0b0000000000010001, 16, 1, 17},
    {0b0000000000010010, 16, 1, 16},
    {0b0000000000010011, 16, 1, 15},
    {0b0000000000010100, 16, 6, 3},
    {0b0000000000010101, 16, 16, 2},
    {0b0000000000010110, 16, 15, 2},
    {0b0000000000010111, 16, 14, 2},
    {0b0000000000011000, 16, 13, 2},
    {0b0000000000011001, 16, 12, 2},
    {0b0000000000011010, 16, 11, 2},
    {0b0000000000011011, 16, 31, 1},
    {0b0000000000011100, 16, 30, 1},
    {0b0000000000011101, 16, 29, 1},
    {0b0000000000011110, 16, 28, 1},
    {0b0000000000011111, 16, 27, 1},
};

static const int VLC_TABLE_SIZE = sizeof(vlcTable) / sizeof(vlcTable[0]);

// Decode one AC VLC code. Returns true if a run-level pair was decoded.
// Sets run=-1 for EOB.
static bool decodeVlcAc(MdecBitReader &br, int &run, int &level) {
    int code = 0;
    for (int nbits = 1; nbits <= 16; nbits++) {
        code = (code << 1) | br.readBit();
        for (int t = 0; t < VLC_TABLE_SIZE; t++) {
            if (vlcTable[t].bits == nbits && vlcTable[t].code == code) {
                if (vlcTable[t].run == -1) {
                    // EOB
                    run = -1;
                    level = 0;
                    return true;
                }
                if (vlcTable[t].run == -2) {
                    // ESCAPE: 6-bit run + 10-bit signed level
                    run = br.readBits(6);
                    level = br.readSignedBits(10);
                    return true;
                }
                // Normal code + sign bit
                int sign = br.readBit();
                run = vlcTable[t].run;
                level = sign ? -vlcTable[t].level : vlcTable[t].level;
                return true;
            }
        }
    }
    // Failed to decode - skip a bit and signal error
    run = -1;
    level = 0;
    return false;
}

// ── VLC decode to 6 blocks (Cr, Cb, Y0, Y1, Y2, Y3) ──

static void vlc2blk(int *blk, MdecBitReader &br, int qscale,
                     const int *iq_y, const int *iq_uv) {
    memset(blk, 0, 6 * DSIZE2 * sizeof(int));
    const int *iqtab = iq_uv;

    for (int i = 0; i < 6; i++) {
        if (i == 2) iqtab = iq_y;
        if (br.atEnd()) return;

        // Read 10-bit signed DC coefficient
        int dc = br.readSignedBits(10);
        blk[0] = MDEC_SCALER(iqtab[0] * dc, AAN_EXTRA - 3);

        int k = 0;
        int used_col = 0;
        for (;;) {
            if (br.atEnd()) break;
            int run, level;
            if (!decodeVlcAc(br, run, level)) break;
            if (run == -1) break;  // EOB

            k += run + 1;
            if (k > 63) break;

            blk[zscan[k]] = MDEC_SCALER(level * iqtab[k] * qscale, AAN_EXTRA);
            used_col |= (zscan[k] > 7) ? 1 << (zscan[k] & 7) : 0;
        }

        if (k == 0) used_col = -1;
        mdecIdct(blk, used_col);
        blk += DSIZE2;
    }
}

// ── YCbCr to RGB24 conversion for one 16x16 macroblock ──

#define MULR(a) ((1434 * (a)))
#define MULB(a) ((1807 * (a)))
#define MULG2(a, b) ((-351 * (a) - 728 * (b)))
#define MULY(a) ((a) << 10)
#define SCALE8(c) MDEC_SCALER(c, 20)
#define CLAMP8(c) (((c) < -128) ? 0 : (((c) > (255 - 128)) ? 255 : ((c) + 128)))
#define CLAMP_SCALE8(a) (CLAMP8(SCALE8(a)))

// Decode one 16x16 macroblock from 6 IDCT blocks to a flat 16x16x3 RGB24 buffer.
// Block layout: blk[0..63]=Cr, blk[64..127]=Cb, blk[128..191]=Y0 (top-left),
// blk[192..255]=Y1 (top-right), blk[256..319]=Y2 (bottom-left), blk[320..383]=Y3 (bottom-right).
// Based on PCSX-Redux yuv2rgb24.

static inline void putquadrgb24(uint8_t *image, int *Yblk, int Cr, int Cb) {
    int R = MULR(Cr);
    int G = MULG2(Cb, Cr);
    int B = MULB(Cb);

    int Y = MULY(Yblk[0]);
    image[0 * 3 + 0] = CLAMP_SCALE8(Y + R);
    image[0 * 3 + 1] = CLAMP_SCALE8(Y + G);
    image[0 * 3 + 2] = CLAMP_SCALE8(Y + B);
    Y = MULY(Yblk[1]);
    image[1 * 3 + 0] = CLAMP_SCALE8(Y + R);
    image[1 * 3 + 1] = CLAMP_SCALE8(Y + G);
    image[1 * 3 + 2] = CLAMP_SCALE8(Y + B);
    Y = MULY(Yblk[8]);
    image[16 * 3 + 0] = CLAMP_SCALE8(Y + R);
    image[16 * 3 + 1] = CLAMP_SCALE8(Y + G);
    image[16 * 3 + 2] = CLAMP_SCALE8(Y + B);
    Y = MULY(Yblk[9]);
    image[17 * 3 + 0] = CLAMP_SCALE8(Y + R);
    image[17 * 3 + 1] = CLAMP_SCALE8(Y + G);
    image[17 * 3 + 2] = CLAMP_SCALE8(Y + B);
}

// Decode macroblock to flat 16x16 RGB24 buffer (stride = 16*3 = 48 bytes)
static void yuv2rgb24_flat(int *blk, uint8_t *image) {
    int *Yblk  = blk + DSIZE2 * 2;
    int *Crblk = blk;
    int *Cbblk = blk + DSIZE2;

    for (int y = 0; y < 16; y += 2, Crblk += 4, Cbblk += 4, Yblk += 8, image += 8 * 3 * 3) {
        if (y == 8) Yblk += DSIZE2;
        for (int x = 0; x < 4; x++, image += 6, Crblk++, Cbblk++, Yblk += 2) {
            putquadrgb24(image, Yblk, *Crblk, *Cbblk);
            putquadrgb24(image + 8 * 3, Yblk + DSIZE2, *(Crblk + 4), *(Cbblk + 4));
        }
    }
}

// ── Main MDEC decode function ──

bool decodeMdecFrame(const uint8_t *mdecData, int dataSize,
                     int width, int height,
                     std::vector<uint8_t> &outPixels) {
    if (dataSize < 8) return false;

    // BS header: uint16 nWords, uint16 magic (0x3800)
    uint16_t nWords, bsMagic;
    memcpy(&nWords, mdecData, 2);
    memcpy(&bsMagic, mdecData + 2, 2);

    if (bsMagic != 0x3800) {
        fprintf(stderr, "MDEC: bad magic 0x%04x (expected 0x3800)\n", bsMagic);
        return false;
    }

    // Frame header after BS header: uint16 qscale, uint16 version
    uint16_t qscale = 0, version = 0;
    memcpy(&qscale, mdecData + 4, 2);
    memcpy(&version, mdecData + 6, 2);

    // Prepare quantization tables
    int iq_y[DSIZE2], iq_uv[DSIZE2];
    iqtabInit(iq_y, default_iq_y);
    iqtabInit(iq_uv, default_iq_uv);

    // VLC bitstream starts at offset 8 (after BS header + frame header)
    MdecBitReader br(mdecData + 8, dataSize - 8);

    int mbW = (width + 15) / 16;
    int mbH = (height + 15) / 16;

    outPixels.resize(width * height * 3, 0);
    int stride = width * 3;

    int blk[6 * DSIZE2];

    // PS1 MDEC outputs macroblocks in column-major order
    // (16-pixel wide strips, top-to-bottom, then left-to-right)
    for (int mx = 0; mx < mbW; mx++) {
        for (int my = 0; my < mbH; my++) {
            if (br.atEnd()) goto done;
            vlc2blk(blk, br, qscale, iq_y, iq_uv);

            // Write 16x16 macroblock to output
            int px = mx * 16;
            int py = my * 16;
            // Decode macroblock to flat 16x16 buffer
            uint8_t mbuf[16 * 16 * 3];
            memset(mbuf, 0, sizeof(mbuf));
            yuv2rgb24_flat(blk, mbuf);

            // Copy to output image with proper stride
            int copyW = std::min(16, width - px);
            int copyH = std::min(16, height - py);
            for (int y = 0; y < copyH; y++) {
                memcpy(outPixels.data() + (py + y) * stride + px * 3,
                       mbuf + y * 16 * 3,
                       copyW * 3);
            }
        }
    }
done:
    return true;
}

// ═══════════════════════════════════════════════════════════════════════════
//  XA ADPCM Decoder  (derived from PCSX-Redux decode_xa.cc, GPL2+)
// ═══════════════════════════════════════════════════════════════════════════

static const double s_xa_k0[4] = { 0.0,     0.9375,   1.796875,  1.53125  };
static const double s_xa_k1[4] = { 0.0,     0.0,     -0.8125,   -0.859375 };
static const int    s_headtab[4] = { 0, 2, 8, 10 };  // byte offsets into group header

struct XaChanState { int32_t y0 = 0, y1 = 0; };

// Decode 28 4-bit ADPCM samples from 7 packed uint16_t words (nibble-per-sample).
// filter_range: bits 7:4 = filter id, bits 3:0 = range shift
// inc: 1=mono, 2=interleaved stereo
static void xaDecodeBlock(XaChanState &st, uint8_t filter_range,
                           const uint16_t *blockp, int16_t *destp, int inc) {
    static const int SH = 4, SHC = 10;
    int fid = (filter_range >> 4) & 3;
    int rng = filter_range & 0x0f;
    const int ik0 = (int)((-s_xa_k0[fid]) * (1 << SHC));
    const int ik1 = (int)((-s_xa_k1[fid]) * (1 << SHC));
    int32_t y0 = st.y0, y1 = st.y1;

    for (int i = 0; i < 7; i++) {
        uint16_t w = blockp[i];
        // Extract four nibbles, highest first (x[0] is first in time = lowest nibble)
        int32_t x[4];
        x[3] = (int16_t)( w         & 0xf000) >> rng;  x[3] <<= SH;
        x[2] = (int16_t)((w <<  4)  & 0xf000) >> rng;  x[2] <<= SH;
        x[1] = (int16_t)((w <<  8)  & 0xf000) >> rng;  x[1] <<= SH;
        x[0] = (int16_t)((w << 12)  & 0xf000) >> rng;  x[0] <<= SH;
        for (int n = 0; n < 4; n++) {
            x[n] -= (ik0 * y0 + ik1 * y1) >> SHC;
            y1 = y0;  y0 = x[n];
            x[n] = std::max(x[n], -(32768 << SH));
            x[n] = std::min(x[n],   32767 << SH);
            *destp = (int16_t)(x[n] >> SH);
            destp += inc;
        }
    }
    st.y0 = y0;  st.y1 = y1;
}

// Decode 2304 bytes (18 × 128) of XA ADPCM into 'out' (PCM int16, interleaved stereo).
// Only handles 4-bit ADPCM (levels B/C), which MGS uses.
static void xaDecodeSector(const uint8_t *data, uint8_t coding,
                            XaChanState &L, XaChanState &R,
                            std::vector<int16_t> &out) {
    if (((coding >> 4) & 1) != 0) return;   // skip 8-bit (level A, not used by MGS)
    bool stereo = (coding & 1) != 0;
    uint16_t blk[7];

    for (int j = 0; j < 18; j++) {
        const uint8_t *grp  = data + j * 128;
        const uint8_t *adata = grp + 16;  // audio payload after 16-byte header

        for (int i = 0; i < 4; i++) {     // 4 sub-blocks for 4-bit ADPCM
            int base = (int)out.size();
            out.resize(base + (stereo ? 56 : 28));
            int16_t *dst = out.data() + base;

            // Left / mono channel: low nibbles of bytes 0,4,8,12 across 7 rows
            const uint8_t *sdp = adata + i;
            for (int k = 0; k < 7; k++, sdp += 16)
                blk[k] = (uint16_t)(sdp[0] & 0x0f)
                        | ((uint16_t)(sdp[4]  & 0x0f) << 4)
                        | ((uint16_t)(sdp[8]  & 0x0f) << 8)
                        | ((uint16_t)(sdp[12] & 0x0f) << 12);
            xaDecodeBlock(L, grp[s_headtab[i] + 0], blk, dst + 0, stereo ? 2 : 1);

            if (stereo) {
                // Right channel: high nibbles
                sdp = adata + i;
                for (int k = 0; k < 7; k++, sdp += 16)
                    blk[k] = (uint16_t)(sdp[0] >> 4)
                            | ((uint16_t)(sdp[4]  >> 4) << 4)
                            | ((uint16_t)(sdp[8]  >> 4) << 8)
                            | ((uint16_t)(sdp[12] >> 4) << 12);
                xaDecodeBlock(R, grp[s_headtab[i] + 1], blk, dst + 1, 2);
            }
        }
    }
}

bool extractFmvAudio(DiscImage &disc, uint32_t strLba,
                     const FmvMovie &movie, uint32_t endSectorInStr,
                     FmvAudio &out) {
    out.pcm.clear();
    if (disc.sectorSize != 2352) return false;  // need raw BIN sectors

    XaChanState L, R;
    bool first = true;
    uint8_t subhdr[8];
    uint8_t adata[2304];

    for (uint32_t sec = (uint32_t)movie.startSector; sec < endSectorInStr; sec++) {
        uint32_t lba = strLba + sec;
        if (!discReadSectorRange(disc, lba, 16, subhdr, 8)) break;

        uint8_t submode = subhdr[2];
        uint8_t coding  = subhdr[3];
        if (!(submode & 0x04)) continue;   // not an audio sector

        if (!discReadSectorRange(disc, lba, 24, adata, 2304)) break;

        if (first) {
            out.freq     = (coding & 0x04) ? 18900 : 37800;
            out.channels = (coding & 0x01) ? 2 : 1;
            first = false;
        }
        xaDecodeSector(adata, coding, L, R, out.pcm);
    }
    return !out.pcm.empty();
}

// ═══════════════════════════════════════════════════════════════════════════
//  Listing
// ═══════════════════════════════════════════════════════════════════════════

void listFmvMovies(const std::vector<uint8_t> &data) {
    auto movies = parseFmvToc(data);
    if (movies.empty()) {
        printf("No movies found.\n");
        return;
    }
    printf("%-6s  %-8s  %-8s  %-10s  %s\n", "Index", "ID", "Frames", "Duration", "Sector");
    for (size_t i = 0; i < movies.size(); i++) {
        auto &m = movies[i];
        float dur = m.frameCount / 15.0f;
        int mins = (int)dur / 60;
        int secs = (int)dur % 60;
        printf("%-6zu  0x%04x    %-8d  %d:%02d        %d\n",
               i, m.id, m.frameCount, mins, secs, m.startSector);
    }
}

// ═══════════════════════════════════════════════════════════════════════════
//  SDL2 Playback
// ═══════════════════════════════════════════════════════════════════════════

void playFmv(const std::vector<uint8_t> &strData, int movieIndex,
             const FmvAudio *audio) {
    auto movies = parseFmvToc(strData);
    if (movies.empty()) {
        fprintf(stderr, "No movies found in STR data.\n");
        return;
    }
    if (movieIndex < 0 || movieIndex >= (int)movies.size()) {
        fprintf(stderr, "Movie index %d out of range (0-%zu).\n",
                movieIndex, movies.size() - 1);
        return;
    }

    auto &movie = movies[movieIndex];
    fprintf(stderr, "Extracting movie %d (id=0x%04x, %d frames)...\n",
            movieIndex, movie.id, movie.frameCount);

    auto frames = extractFmvFrames(strData, movie);
    if (frames.empty()) {
        fprintf(stderr, "No frames extracted.\n");
        return;
    }

    fprintf(stderr, "Extracted %zu frames (%dx%d).\n",
            frames.size(), frames[0].width, frames[0].height);

    int vidW = frames[0].width;
    int vidH = frames[0].height;

    // Decode first frame to verify
    std::vector<uint8_t> pixels;
    if (!decodeMdecFrame(frames[0].mdecData.data(), (int)frames[0].mdecData.size(),
                         vidW, vidH, pixels)) {
        fprintf(stderr, "Failed to decode first frame.\n");
        return;
    }
    fprintf(stderr, "MDEC decode OK. Starting playback...\n");

    // Create SDL texture for video
    SDL_Texture *tex = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGB24,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         vidW, vidH);
    if (!tex) {
        fprintf(stderr, "Failed to create SDL texture: %s\n", SDL_GetError());
        return;
    }

    // Open SDL audio device if audio was provided
    SDL_AudioDeviceID audioDev = 0;
    if (audio && !audio->pcm.empty()) {
        SDL_AudioSpec want = {}, got = {};
        want.freq     = audio->freq;
        want.format   = AUDIO_S16LSB;
        want.channels = (uint8_t)audio->channels;
        want.samples  = 4096;
        audioDev = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
        if (audioDev > 0) {
            SDL_QueueAudio(audioDev, audio->pcm.data(),
                           (uint32_t)(audio->pcm.size() * sizeof(int16_t)));
            SDL_PauseAudioDevice(audioDev, 0);
            fprintf(stderr, "Audio: %dHz %s, %.1fs\n",
                    audio->freq, audio->channels == 2 ? "stereo" : "mono",
                    (double)audio->pcm.size() / (audio->freq * audio->channels));
        } else {
            fprintf(stderr, "SDL audio open failed: %s\n", SDL_GetError());
        }
    }

    bool running = true;
    bool paused = false;
    int currentFrame = 0;
    const double frameDuration = 1000.0 / 15.0;  // 15fps

    auto startTime = std::chrono::steady_clock::now();
    double pauseAccum = 0.0;  // accumulated pause time in ms
    auto pauseStart = startTime;

    while (running) {
        // Handle events
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
            } else if (ev.type == SDL_KEYDOWN) {
                switch (ev.key.keysym.sym) {
                    case SDLK_ESCAPE:
                    case SDLK_q:
                        running = false;
                        break;
                    case SDLK_SPACE:
                        paused = !paused;
                        if (paused) {
                            pauseStart = std::chrono::steady_clock::now();
                        } else {
                            auto now = std::chrono::steady_clock::now();
                            pauseAccum += std::chrono::duration<double, std::milli>(
                                now - pauseStart).count();
                        }
                        if (audioDev > 0) SDL_PauseAudioDevice(audioDev, paused ? 1 : 0);
                        break;
                    case SDLK_LEFT:
                        // Seek backward 15 frames (1 second)
                        currentFrame = std::max(0, currentFrame - 15);
                        startTime = std::chrono::steady_clock::now();
                        pauseAccum = 0;
                        startTime -= std::chrono::milliseconds(
                            (int)(currentFrame * frameDuration));
                        if (audioDev > 0 && audio) {
                            int off = currentFrame * (audio->freq / 15) * audio->channels;
                            off = std::max(0, std::min(off, (int)audio->pcm.size()));
                            SDL_ClearQueuedAudio(audioDev);
                            SDL_QueueAudio(audioDev, audio->pcm.data() + off,
                                           (uint32_t)((audio->pcm.size() - off) * sizeof(int16_t)));
                        }
                        break;
                    case SDLK_RIGHT:
                        // Seek forward 15 frames
                        currentFrame = std::min((int)frames.size() - 1, currentFrame + 15);
                        startTime = std::chrono::steady_clock::now();
                        pauseAccum = 0;
                        startTime -= std::chrono::milliseconds(
                            (int)(currentFrame * frameDuration));
                        if (audioDev > 0 && audio) {
                            int off = currentFrame * (audio->freq / 15) * audio->channels;
                            off = std::max(0, std::min(off, (int)audio->pcm.size()));
                            SDL_ClearQueuedAudio(audioDev);
                            SDL_QueueAudio(audioDev, audio->pcm.data() + off,
                                           (uint32_t)((audio->pcm.size() - off) * sizeof(int16_t)));
                        }
                        break;
                    default:
                        break;
                }
            }
        }

        if (!running) break;

        if (paused) {
            SDL_Delay(16);
            continue;
        }

        // Determine which frame to show based on elapsed time
        auto now = std::chrono::steady_clock::now();
        double elapsedMs = std::chrono::duration<double, std::milli>(
            now - startTime).count() - pauseAccum;
        int targetFrame = (int)(elapsedMs / frameDuration);

        if (targetFrame >= (int)frames.size()) {
            // Movie finished
            running = false;
            break;
        }

        if (targetFrame > currentFrame) {
            currentFrame = targetFrame;
        }

        // Decode frame
        auto &f = frames[currentFrame];
        if (!decodeMdecFrame(f.mdecData.data(), (int)f.mdecData.size(),
                             f.width, f.height, pixels)) {
            currentFrame++;
            continue;
        }

        // Update texture
        SDL_UpdateTexture(tex, nullptr, pixels.data(), f.width * 3);

        // Render
        int winW, winH;
        SDL_GetWindowSize(g_window, &winW, &winH);

        // Calculate letterboxed destination rect
        float scaleX = (float)winW / vidW;
        float scaleY = (float)winH / vidH;
        float scale = std::min(scaleX, scaleY);
        int dstW = (int)(vidW * scale);
        int dstH = (int)(vidH * scale);
        int dstX = (winW - dstW) / 2;
        int dstY = (winH - dstH) / 2;

        SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
        SDL_RenderClear(g_renderer);

        SDL_Rect dst = {dstX, dstY, dstW, dstH};
        SDL_RenderCopy(g_renderer, tex, nullptr, &dst);

        // Draw overlay text
        char info[128];
        snprintf(info, sizeof(info), "Movie %d - Frame %d/%d%s",
                 movieIndex, currentFrame + 1, (int)frames.size(),
                 paused ? " [PAUSED]" : "");
        sdlDrawText(g_renderer, 8, winH - 24, info, {255, 255, 255, 200}, 2);

        // Controls hint
        sdlDrawText(g_renderer, 8, 8,
                    "Q/ESC:quit  SPACE:pause  LEFT/RIGHT:seek",
                    {180, 180, 180, 150}, 1);

        SDL_RenderPresent(g_renderer);

        // Frame pacing: sleep until next frame
        double nextFrameMs = (currentFrame + 1) * frameDuration;
        double sleepMs = nextFrameMs - elapsedMs;
        if (sleepMs > 1.0) {
            SDL_Delay((uint32_t)(sleepMs - 0.5));
        }
    }

    if (audioDev > 0) SDL_CloseAudioDevice(audioDev);
    SDL_DestroyTexture(tex);
    fprintf(stderr, "FMV playback ended.\n");
}
