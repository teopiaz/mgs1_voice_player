/*
 * MGS1 Voice Player - Standalone (no Qt)
 * Plays .vox/.dmo files and browses VOX.DAT archives from Metal Gear Solid.
 *
 * Based on:
 * - https://github.com/metalgeardev/MGS1/blob/master/unDemoVox.rb by SecaProject
 * - https://github.com/ColdSauce/psxsdk/blob/master/tools/vag2wav.c
 */

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#include "font.h"

#include <SDL.h>

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <thread>
#include <chrono>
#include <atomic>
#include <csignal>
#include <map>
#include <termios.h>
#include <unistd.h>
#include <sys/ioctl.h>

// ── SDL2 globals ──

static bool g_noSDL = false; // --no-sdl flag

// ── Face image data ──

struct FaceImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels; // RGB
};

static std::map<std::string, FaceImage> g_faces;
static std::string g_facesDir;

static bool loadFace(const std::string &name) {
    std::string path = g_facesDir + "/" + name + ".png";
    int w, h, channels;
    unsigned char *data = stbi_load(path.c_str(), &w, &h, &channels, 3);
    if (!data) return false;
    FaceImage img;
    img.width = w;
    img.height = h;
    img.pixels.assign(data, data + w * h * 3);
    stbi_image_free(data);
    g_faces[name] = std::move(img);
    return true;
}

static void loadAllFaces() {
    const char *names[] = {
        "SNAKE", "CAMPBELL", "NAOMI", "MEYLING", "NASTASHA",
        "OTACON", "MERYL", "NINJA", "MILLER", "WOLF",
        "NOISY", "JIMHOUSEMA", "LIQUID", nullptr
    };
    int loaded = 0;
    for (int i = 0; names[i]; i++) {
        if (loadFace(names[i])) loaded++;
    }
    if (loaded > 0)
        fprintf(stderr, "Loaded %d face images from %s\n", loaded, g_facesDir.c_str());
}

static std::string findFacesDir(const std::string &inputPath) {
    // Try several locations relative to the input file or binary
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        dir + "/../mgs_voice_player/data/faces",
        dir + "/data/faces",
        dir + "/faces",
        "data/faces",
        "../mgs_voice_player/data/faces",
    };
    for (auto &c : candidates) {
        std::string test = c + "/SNAKE.png";
        if (access(test.c_str(), R_OK) == 0)
            return c;
    }
    return "";
}

// ── Terminal face renderer ──

static int getTermWidth() {
    struct winsize w;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col > 0)
        return w.ws_col;
    return 80;
}

// Render faces side-by-side into terminal using half-block characters.
// Returns a string buffer with ANSI escape codes, plus the number of lines used.
static std::string renderFaces(const std::vector<std::string> &charas,
                               int activeIndex,
                               int scanlineY,
                               int &outLines) {
    if (charas.empty() || g_faces.empty()) {
        outLines = 0;
        return "";
    }

    std::vector<const FaceImage*> faceImgs;
    std::vector<std::string> faceNames;
    for (auto &name : charas) {
        auto it = g_faces.find(name);
        if (it != g_faces.end()) {
            faceImgs.push_back(&it->second);
            faceNames.push_back(name);
        }
    }
    if (faceImgs.empty()) { outLines = 0; return ""; }

    int termW = getTermWidth();
    int numFaces = faceImgs.size();
    int srcW = faceImgs[0]->width;   // 52
    int srcH = faceImgs[0]->height;  // 89

    int gap = 2;
    int availW = termW - (numFaces - 1) * gap;
    int faceW = std::min(srcW, availW / numFaces);
    int faceH = (int)((double)faceW / srcW * srcH);
    if (faceH % 2 != 0) faceH++;
    int charRows = faceH / 2;

    if (charRows > 30) {
        charRows = 30;
        faceH = charRows * 2;
        faceW = (int)((double)faceH / srcH * srcW);
    }

    int totalW = numFaces * faceW + (numFaces - 1) * gap;
    int leftPad = std::max(0, (termW - totalW) / 2);

    std::string buf;
    buf.reserve(charRows * totalW * 40);

    for (int row = 0; row < charRows; row++) {
        for (int p = 0; p < leftPad; p++) buf += ' ';

        for (int fi = 0; fi < numFaces; fi++) {
            if (fi > 0) {
                buf += "\033[0m";
                for (int g = 0; g < gap; g++) buf += ' ';
            }

            auto *face = faceImgs[fi];
            bool isActive = (fi + 1 == activeIndex);
            int topPixelRow = row * 2;
            int botPixelRow = row * 2 + 1;

            for (int col = 0; col < faceW; col++) {
                int sx = col * srcW / faceW;
                int syTop = topPixelRow * srcH / faceH;
                int syBot = botPixelRow * srcH / faceH;
                sx = std::min(sx, srcW - 1);
                syTop = std::min(syTop, srcH - 1);
                syBot = std::min(syBot, srcH - 1);

                auto getPixel = [&](int px, int py) -> std::tuple<int,int,int> {
                    int idx = (py * srcW + px) * 3;
                    return {face->pixels[idx], face->pixels[idx+1], face->pixels[idx+2]};
                };

                auto [rT, gT, bT] = getPixel(sx, syTop);
                auto [rB, gB, bB] = getPixel(sx, syBot);

                if (isActive) {
                    int lT = (rT * 30 + gT * 59 + bT * 11) / 100;
                    int lB = (rB * 30 + gB * 59 + bB * 11) / 100;

                    // Scanline effect: 3 bands with gradient falloff
                    // Each band has a bright leading edge that fades
                    // Stagger per-face so adjacent faces don't align
                    int bandH = std::max(2, faceH / 8);
                    int stagger = (fi % 2) * (faceH / 3);
                    auto scanIntensity = [&](int py) -> double {
                        for (int b = 0; b < 3; b++) {
                            int bandY = (scanlineY + stagger + b * faceH / 3) % faceH;
                            int dist = py - bandY;
                            if (dist < 0) dist += faceH; // wrap
                            if (dist < bandH) {
                                // Gradient: bright at leading edge, fades out
                                return 0.35 * (1.0 - (double)dist / bandH);
                            }
                        }
                        return 0.0;
                    };
                    double sT = scanIntensity(topPixelRow);
                    double sB = scanIntensity(botPixelRow);

                    // CRT-style horizontal line dimming (every other row slightly darker)
                    double crtT = (topPixelRow % 2 == 0) ? 1.0 : 0.92;
                    double crtB = (botPixelRow % 2 == 0) ? 1.0 : 0.92;

                    // Active: green codec tint (#adffd6) + scanline glow
                    rT = std::min(255, (int)(lT * 0.68 * crtT + sT * 80));
                    gT = std::min(255, (int)(lT * 1.0  * crtT + sT * 110));
                    bT = std::min(255, (int)(lT * 0.84 * crtT + sT * 55));
                    rB = std::min(255, (int)(lB * 0.68 * crtB + sB * 80));
                    gB = std::min(255, (int)(lB * 1.0  * crtB + sB * 110));
                    bB = std::min(255, (int)(lB * 0.84 * crtB + sB * 55));
                } else {
                    // Inactive: dim gray with subtle CRT lines
                    int lT = (rT * 30 + gT * 59 + bT * 11) / 100;
                    int lB = (rB * 30 + gB * 59 + bB * 11) / 100;
                    double crtT = (topPixelRow % 2 == 0) ? 0.5 : 0.44;
                    double crtB = (botPixelRow % 2 == 0) ? 0.5 : 0.44;
                    rT = gT = bT = (int)(lT * crtT);
                    rB = gB = bB = (int)(lB * crtB);
                }

                char esc[64];
                snprintf(esc, sizeof(esc),
                    "\033[38;2;%d;%d;%dm\033[48;2;%d;%d;%dm\xe2\x96\x80",
                    rT, gT, bT, rB, gB, bB);
                buf += esc;
            }
        }
        buf += "\033[0m\n";
    }

    // Character names
    for (int p = 0; p < leftPad; p++) buf += ' ';
    for (int fi = 0; fi < numFaces; fi++) {
        if (fi > 0) {
            for (int g = 0; g < gap; g++) buf += ' ';
        }
        bool isActive = (fi + 1 == activeIndex);
        std::string label = faceNames[fi];
        int pad = (faceW - (int)label.length()) / 2;
        if (pad < 0) pad = 0;

        buf += isActive ? "\033[1;32m" : "\033[90m";
        for (int p = 0; p < pad; p++) buf += ' ';
        buf += label;
        int remaining = faceW - pad - (int)label.length();
        for (int p = 0; p < remaining; p++) buf += ' ';
        buf += "\033[0m";
    }
    buf += "\n";

    outLines = charRows + 1;
    return buf;
}

// ── Byte access helpers ──

#define GetChar(data, offset)  ((unsigned char)(data)[offset])
#define GetShort(data, offset) (*(unsigned short*)&(data)[offset])
#define GetInt(data, offset)   (*(unsigned int*)&(data)[offset])
#define GetStr(data, offset)   ((const char*)&(data)[offset])
#define GetHighNibble(byte)    ((byte >> 4) & 0xF)
#define GetLowNibble(byte)     ((byte >> 0) & 0xF)

static inline uint16_t fromBigEndian16(uint16_t v) {
    return (v >> 8) | (v << 8);
}

// ── VOX format enums ──

enum VoxCodes {
    Sound = 1, Lang1Header, Lang1Captions, Lang2Header,
    Demo, Lang2Captions, Unk, Init = 16, End = 240
};

enum AnimCodes {
    Sleep = 1, CharaName = 2, CharaTrack = 4,
    AnimEyes = 8, AnimLips1 = 9, AnimLips2 = 10,
    AnimLips3 = 11, AnimLips4 = 12
};

// ── Data structures ──

struct Caption {
    int timeMs;
    int durationMs;
    std::string text;
};

struct TrackChange {
    int index;
    int timeMs;
    int durationMs;
};

struct VoxData {
    int sampleRate = 0;
    int channels = 0;
    std::string fileName;
    std::vector<uint8_t> wavData;
    std::vector<Caption> captionsLang1;
    std::vector<Caption> captionsLang2;
    std::vector<TrackChange> trackChangesLang1;
    std::vector<TrackChange> trackChangesLang2;
    std::vector<std::string> charas;
};

// Entry in a VOX.DAT archive index
struct BankEntry {
    size_t offset;
    size_t size;
    int sampleRate;
    int channels;
    std::vector<std::string> charas;
    int numCaptionsLang1;
    int numCaptionsLang2;
    std::string firstCaption;         // first caption text for preview
    std::vector<std::string> allCaptions; // all captions for search
};

// ── VAG to WAV converter ──

struct VagHeader {
    char     magic[4];
    uint32_t version;
    uint32_t reserved;
    uint32_t dataSize;
    uint32_t sampleRate;
    char     reserved2[10];
    uint16_t channels;
    char     name[16];
    uint32_t reserved3[4];
};

static void writeLE16(std::vector<uint8_t> &out, uint16_t v) {
    out.push_back(v & 0xff);
    out.push_back((v >> 8) & 0xff);
}

static void writeLE32(std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(v & 0xff);
    out.push_back((v >> 8) & 0xff);
    out.push_back((v >> 16) & 0xff);
    out.push_back((v >> 24) & 0xff);
}

static void writeLE32At(std::vector<uint8_t> &out, size_t pos, uint32_t v) {
    out[pos]   = v & 0xff;
    out[pos+1] = (v >> 8) & 0xff;
    out[pos+2] = (v >> 16) & 0xff;
    out[pos+3] = (v >> 24) & 0xff;
}

static std::vector<uint8_t> vagToWav(const std::vector<uint8_t> &vag) {
    double f[5][2] = {
        { 0.0, 0.0 },
        { 60.0 / 64.0,  0.0 },
        { 115.0 / 64.0, -52.0 / 64.0 },
        { 98.0 / 64.0,  -55.0 / 64.0 },
        { 122.0 / 64.0, -60.0 / 64.0 }
    };

    if (vag.size() < 48 || memcmp(vag.data(), "VAGp", 4) != 0) {
        fprintf(stderr, "Not VAG format\n");
        return {};
    }

    uint32_t dataSize = (vag[12] << 24) | (vag[13] << 16) | (vag[14] << 8) | vag[15];
    uint32_t sampFreq = (vag[16] << 24) | (vag[17] << 16) | (vag[18] << 8) | vag[19];

    std::vector<uint8_t> pcm;
    pcm.push_back('R'); pcm.push_back('I'); pcm.push_back('F'); pcm.push_back('F');
    writeLE32(pcm, 0);
    pcm.push_back('W'); pcm.push_back('A'); pcm.push_back('V'); pcm.push_back('E');
    pcm.push_back('f'); pcm.push_back('m'); pcm.push_back('t'); pcm.push_back(' ');
    writeLE32(pcm, 16);
    writeLE16(pcm, 1);
    writeLE16(pcm, 1);
    writeLE32(pcm, sampFreq);
    writeLE32(pcm, sampFreq * 2);
    writeLE16(pcm, 2);
    writeLE16(pcm, 16);
    pcm.push_back('d'); pcm.push_back('a'); pcm.push_back('t'); pcm.push_back('a');
    writeLE32(pcm, 0);

    double s_1 = 0.0, s_2 = 0.0;
    double samples[28];
    size_t offset = 64;

    while (offset < (dataSize + 48) && offset + 1 < vag.size()) {
        int predict_nr = vag[offset++];
        int shift_factor = predict_nr & 0xf;
        predict_nr >>= 4;
        int flags = vag[offset++];
        if (flags == 7) break;

        for (int i = 0; i < 28 && offset < vag.size(); i += 2) {
            int d = vag[offset++];
            int s = (d & 0xf) << 12;
            if (s & 0x8000) s |= 0xffff0000;
            samples[i] = (double)(s >> shift_factor);
            s = (d & 0xf0) << 8;
            if (s & 0x8000) s |= 0xffff0000;
            samples[i+1] = (double)(s >> shift_factor);
        }

        for (int i = 0; i < 28; i++) {
            samples[i] = samples[i] + s_1 * f[predict_nr][0] + s_2 * f[predict_nr][1];
            s_2 = s_1;
            s_1 = samples[i];
            int d = (int)(samples[i] + 0.5);
            pcm.push_back(d & 0xff);
            pcm.push_back((d >> 8) & 0xff);
        }
    }

    uint32_t sz = pcm.size();
    writeLE32At(pcm, 4, sz - 8);
    writeLE32At(pcm, 40, sz - 44);
    return pcm;
}

static std::vector<uint8_t> buildVag(const std::vector<uint8_t> &vagData, const std::string &name, int channels, int sampleRate) {
    VagHeader hdr = {};
    memcpy(hdr.magic, "VAGp", 4);
    uint32_t ver = 3;
    hdr.version = __builtin_bswap32(ver);
    uint32_t ds = (uint32_t)vagData.size();
    hdr.dataSize = __builtin_bswap32(ds);
    uint32_t sr = (uint32_t)sampleRate;
    hdr.sampleRate = __builtin_bswap32(sr);
    hdr.channels = channels;
    std::string n = name;
    if (n.length() > 15) n = n.substr(0, 15);
    strncpy(hdr.name, n.c_str(), 16);

    std::vector<uint8_t> vag((uint8_t*)&hdr, (uint8_t*)&hdr + sizeof(hdr));
    vag.insert(vag.end(), vagData.begin(), vagData.end());
    return vag;
}

static std::vector<uint8_t> monoVagToWav(const std::vector<uint8_t> &vagData, const std::string &name, int channels, int sampleRate) {
    auto vag = buildVag(vagData, name, channels, sampleRate);
    return vagToWav(vag);
}

static std::vector<uint8_t> mergeMonoToStereo(const std::vector<uint8_t> &leftWav, const std::vector<uint8_t> &rightWav, int sampleRate) {
    if (leftWav.size() < 44 || rightWav.size() < 44) return {};

    std::vector<uint8_t> leftData(leftWav.begin() + 44, leftWav.end());
    std::vector<uint8_t> rightData(rightWav.begin() + 44, rightWav.end());

    if (leftData.size() != rightData.size()) {
        fprintf(stderr, "Mono WAV files must have the same sample count.\n");
        return {};
    }

    uint32_t dataSize = leftData.size() * 2;
    uint32_t byteRate = sampleRate * 2 * 16 / 8;

    std::vector<uint8_t> wav;
    wav.push_back('R'); wav.push_back('I'); wav.push_back('F'); wav.push_back('F');
    writeLE32(wav, dataSize + 36);
    wav.push_back('W'); wav.push_back('A'); wav.push_back('V'); wav.push_back('E');
    wav.push_back('f'); wav.push_back('m'); wav.push_back('t'); wav.push_back(' ');
    writeLE32(wav, 16);
    writeLE16(wav, 1);
    writeLE16(wav, 2);
    writeLE32(wav, sampleRate);
    writeLE32(wav, byteRate);
    writeLE16(wav, 4);
    writeLE16(wav, 16);
    wav.push_back('d'); wav.push_back('a'); wav.push_back('t'); wav.push_back('a');
    writeLE32(wav, dataSize);

    for (size_t i = 0; i < leftData.size(); i += 2) {
        wav.push_back(leftData[i]);
        wav.push_back(leftData[i+1]);
        wav.push_back(rightData[i]);
        wav.push_back(rightData[i+1]);
    }
    return wav;
}

static std::vector<uint8_t> stereoVagToWav(const std::vector<uint8_t> &left, const std::vector<uint8_t> &right, const std::string &name, int channels, int sampleRate) {
    auto wavLeft = monoVagToWav(left, name, channels, sampleRate);
    auto wavRight = monoVagToWav(right, name, channels, sampleRate);
    return mergeMonoToStereo(wavLeft, wavRight, sampleRate);
}

// ── VOX parser ──

static int getMSTime(int time, int sampleRate) {
    if (sampleRate == 22050) return (int)(time * 40.5);
    return time * 42;
}

static std::string resolveCharaName(uint16_t chara) {
    switch (chara) {
    case 0x21ca: return "SNAKE";
    case 0x33af: return "NASTASHA";
    case 0x3d2c: return "OTACON";
    case 0x6588: return "CAMPBELL";
    case 0x6c22: return "MILLER";
    case 0x7982: return "NINJA";
    case 0x896:
    case 0x7c90: return "NOISY";
    case 0x9475: return "NAOMI";
    case 0x95f2: return "MERYL";
    case 0x962c: return "WOLF";
    case 0xd78a: return "MEYLING";
    case 0xfb95: return "JIMHOUSEMA";
    default: return "UNK";
    }
}

static std::vector<TrackChange> readLips(const std::vector<uint8_t> &data, int i, int &trackDuration, int sampleRate, std::vector<std::string> &charas) {
    auto lipsData = GetShort(data, i + 12);
    int lastTrackStartTime = 0;
    std::vector<TrackChange> trackChanges;
    int currentTrack = 1;

    for (int j = i + lipsData + 4; ; j++) {
        if ((size_t)j >= data.size()) break;
        int type = GetChar(data, j);
        auto code = GetHighNibble(type);
        if (code == 0) break;
        auto value = GetLowNibble(type);

        switch (code) {
        case AnimCodes::Sleep: {
            if ((size_t)(j+1) >= data.size()) goto lips_end;
            auto time = GetChar(data, j + 1);
            j++;
            trackDuration += time;
        } break;
        case AnimCodes::CharaName: {
            if ((size_t)(j+2) >= data.size()) goto lips_end;
            auto chara = fromBigEndian16(GetShort(data, j + 1));
            std::string name = resolveCharaName(chara);
            j += 2;
            if (name != "UNK") {
                if (std::find(charas.begin(), charas.end(), name) == charas.end())
                    charas.push_back(name);
            }
        } break;
        case AnimCodes::CharaTrack: {
            if (lastTrackStartTime == trackDuration && !trackChanges.empty())
                trackChanges.pop_back();
            trackChanges.push_back({
                currentTrack,
                getMSTime(lastTrackStartTime, sampleRate) - 500,
                getMSTime(trackDuration - lastTrackStartTime, sampleRate)
            });
            lastTrackStartTime = trackDuration;
            currentTrack = value;
        } break;
        case AnimCodes::AnimEyes:
        case AnimCodes::AnimLips1:
        case AnimCodes::AnimLips2:
        case AnimCodes::AnimLips3:
        case AnimCodes::AnimLips4:
            trackDuration += value;
            break;
        default:
            break;
        }
    }
lips_end:
    trackChanges.push_back({
        currentTrack,
        getMSTime(lastTrackStartTime, sampleRate) - 500,
        getMSTime(trackDuration - lastTrackStartTime, sampleRate)
    });
    return trackChanges;
}

static std::vector<Caption> readCaptions(const std::vector<uint8_t> &data, int i, int sampleRate) {
    std::vector<Caption> captions;
    auto captionsData = GetShort(data, i + 14);

    for (int j = i + captionsData + 4; ; ) {
        if ((size_t)(j + 16) >= data.size()) break;
        int captionSize = GetInt(data, j);
        int captionTime = GetInt(data, j + 4);
        int captionDuration = GetInt(data, j + 8);
        std::string captionText(GetStr(data, j + 16));
        decodeMgsString(captionText);

        captions.push_back({
            getMSTime(captionTime, sampleRate),
            getMSTime(captionDuration, sampleRate),
            captionText
        });

        if (captionSize == 0) break;
        j += captionSize;
    }
    return captions;
}

// Parse a single vox bank from a byte buffer
static bool parseVoxBuffer(const std::vector<uint8_t> &data, const std::string &name, VoxData &vox) {
    vox.fileName = name;
    std::vector<uint8_t> vagData, vagData2;
    std::vector<TrackChange> voiceTrackChanges, radioTrackChanges;
    std::vector<Caption> voiceCaptions, radioCaptions;
    int trackDuration = 0;

    for (size_t i = 0; i < data.size(); ) {
        if (i + 2 >= data.size()) break;
        auto code = GetChar(data, i);
        auto size = GetShort(data, i + 1);
        if (size == 0) break;
        switch (code) {
        case VoxCodes::Sound:
            if ((int)size - (int)i > 8192) {
                fprintf(stderr, "Error: Unexpected vag block size at offset %zx\n", i);
                return false;
            }
            if (vox.channels < 2) {
                if (i + size <= data.size())
                    vagData.insert(vagData.end(), data.begin() + i + 4, data.begin() + i + size);
            } else {
                if (i + 4 + (size - 4) / 2 <= data.size())
                    vagData.insert(vagData.end(), data.begin() + i + 4, data.begin() + i + 4 + (size - 4) / 2);
                if (i + 4 + 4096 + (size - 4) / 2 <= data.size())
                    vagData2.insert(vagData2.end(), data.begin() + i + 4 + 4096, data.begin() + i + 4 + 4096 + (size - 4) / 2);
            }
            break;
        case VoxCodes::Lang1Header:
            if (i + 12 < data.size()) {
                switch (GetChar(data, i + 10)) {
                case 8:  vox.sampleRate = 22050; break;
                case 12: vox.sampleRate = 32000; break;
                case 16: vox.sampleRate = 44100; break;
                default: return false;
                }
                vox.channels = GetChar(data, i + 12);
            }
            break;
        case VoxCodes::Lang1Captions: {
            auto tc = readLips(data, i, trackDuration, vox.sampleRate, vox.charas);
            voiceTrackChanges.insert(voiceTrackChanges.end(), tc.begin(), tc.end());
            auto caps = readCaptions(data, i, vox.sampleRate);
            voiceCaptions.insert(voiceCaptions.end(), caps.begin(), caps.end());
        } break;
        case VoxCodes::Lang2Captions: {
            auto tc = readLips(data, i, trackDuration, vox.sampleRate, vox.charas);
            radioTrackChanges.insert(radioTrackChanges.end(), tc.begin(), tc.end());
            auto caps = readCaptions(data, i, vox.sampleRate);
            radioCaptions.insert(radioCaptions.end(), caps.begin(), caps.end());
        } break;
        case VoxCodes::Lang2Header:
        case VoxCodes::Demo:
        case VoxCodes::Unk:
        case VoxCodes::Init:
            break;
        case VoxCodes::End:
            goto done;
        default:
            break;
        }
        i += size;
    }
done:
    vox.captionsLang1 = radioCaptions;
    vox.captionsLang2 = voiceCaptions;
    vox.trackChangesLang1 = radioTrackChanges;
    vox.trackChangesLang2 = voiceTrackChanges;

    std::string vagName = name;
    auto dot = vagName.find_last_of('.');
    if (dot != std::string::npos) vagName = vagName.substr(0, dot);
    if (vagName.length() > 11) vagName = vagName.substr(0, 11);
    vagName += ".vag";

    if (vox.channels < 2) {
        vox.wavData = monoVagToWav(vagData, vagName, vox.channels, vox.sampleRate);
    } else {
        vox.wavData = stereoVagToWav(vagData, vagData2, vagName, vox.channels, vox.sampleRate);
    }

    return !vox.wavData.empty();
}

static bool parseVoxFile(const std::string &path, VoxData &vox) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        fprintf(stderr, "Failed to open: %s\n", path.c_str());
        return false;
    }
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
    file.close();

    auto slash = path.find_last_of("/\\");
    std::string name = (slash != std::string::npos) ? path.substr(slash + 1) : path;
    return parseVoxBuffer(data, name, vox);
}

// ── VOX.DAT archive scanner ──

// Quick-scan a bank to extract metadata without building WAV
static BankEntry scanBank(const std::vector<uint8_t> &data, size_t bankStart, size_t bankEnd) {
    BankEntry entry;
    entry.offset = bankStart;
    entry.size = bankEnd - bankStart;
    entry.sampleRate = 0;
    entry.channels = 0;
    entry.numCaptionsLang1 = 0;
    entry.numCaptionsLang2 = 0;

    for (size_t i = bankStart; i < bankEnd; ) {
        if (i + 2 >= data.size()) break;
        auto code = GetChar(data, i);
        auto size = GetShort(data, i + 1);
        if (size == 0) break;

        switch (code) {
        case VoxCodes::Lang1Header:
            if (i + 12 < data.size()) {
                switch (GetChar(data, i + 10)) {
                case 8:  entry.sampleRate = 22050; break;
                case 12: entry.sampleRate = 32000; break;
                case 16: entry.sampleRate = 44100; break;
                }
                entry.channels = GetChar(data, i + 12);
            }
            break;
        case VoxCodes::Lang1Captions:
        case VoxCodes::Lang2Captions: {
            // Scan for character names in lip data
            if (i + 14 < data.size() && entry.sampleRate > 0) {
                auto lipsData = GetShort(data, i + 12);
                for (size_t j = i + lipsData + 4; j < i + size && j < data.size(); j++) {
                    int type = GetChar(data, j);
                    auto c = GetHighNibble(type);
                    if (c == 0) break;
                    if (c == AnimCodes::Sleep) { j++; continue; }
                    if (c == AnimCodes::CharaName && j + 2 < data.size()) {
                        auto chara = fromBigEndian16(GetShort(data, j + 1));
                        std::string name = resolveCharaName(chara);
                        if (name != "UNK" && std::find(entry.charas.begin(), entry.charas.end(), name) == entry.charas.end())
                            entry.charas.push_back(name);
                        j += 2;
                        continue;
                    }
                }
                // Decode captions
                auto captionsData = GetShort(data, i + 14);
                int count = 0;
                for (size_t j = i + captionsData + 4; j + 16 < data.size(); ) {
                    int captionSize = GetInt(data, j);
                    std::string text(GetStr(data, j + 16));
                    decodeMgsString(text);
                    if (!text.empty()) {
                        entry.allCaptions.push_back(text);
                        if (entry.firstCaption.empty())
                            entry.firstCaption = text;
                    }
                    count++;
                    if (captionSize == 0) break;
                    j += captionSize;
                }
                if (code == VoxCodes::Lang1Captions)
                    entry.numCaptionsLang2 = count;
                else
                    entry.numCaptionsLang1 = count;
            }
        } break;
        case VoxCodes::End:
            return entry;
        default:
            break;
        }
        i += size;
    }
    return entry;
}

static bool isVoxFormat(const std::vector<uint8_t> &data) {
    // VOX/DEMO archives start with Init block: code=0x10, size=0x0008
    if (data.size() < 8) return false;
    return GetChar(data, 0) == VoxCodes::Init &&
           GetShort(data, 1) == 8;
}

static std::vector<BankEntry> scanArchive(const std::vector<uint8_t> &data) {
    if (!isVoxFormat(data)) {
        fprintf(stderr, "Error: Not a VOX-format archive.\n");
        fprintf(stderr, "Only VOX.DAT and DEMO.DAT are supported. RADIO.DAT uses a different format.\n");
        return {};
    }
    std::vector<BankEntry> banks;
    size_t bankStart = 0;

    for (size_t i = 0; i < data.size(); ) {
        if (i + 2 >= data.size()) break;
        auto code = GetChar(data, i);
        auto size = GetShort(data, i + 1);
        if (size == 0) break;

        if (code == VoxCodes::Init) {
            // New bank starts at first Init after sector alignment
            uint32_t ready = (i + 7 < data.size()) ? GetInt(data, i + 4) : 0;
            if (ready == 1 || ready == 5) { // ready=1 (VOX audio), ready=5 (DEMO)
                bankStart = i;
            }
        }

        if (code == VoxCodes::End) {
            banks.push_back(scanBank(data, bankStart, i + size));
            i += size;
            // Sector-align to 2048
            if (i % 2048 != 0)
                i += 2048 - (i % 2048);
            bankStart = i;
        } else {
            i += size;
        }
    }
    return banks;
}

// ── Export helpers ──

static bool exportWav(const VoxData &vox, const std::string &path) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)vox.wavData.data(), vox.wavData.size());
    return true;
}

static std::string msToTimestamp(int ms) {
    int hours = ms / 3600000;
    int minutes = (ms % 3600000) / 60000;
    int seconds = (ms % 60000) / 1000;
    int millis = ms % 1000;
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d,%03d", hours, minutes, seconds, millis);
    return buf;
}

static bool exportSrt(const VoxData &vox, const std::string &path) {
    auto &captions = vox.captionsLang2;
    std::ofstream f(path);
    if (!f) return false;
    for (size_t i = 0; i < captions.size(); i++) {
        f << (i + 1) << "\n";
        f << msToTimestamp(captions[i].timeMs) << " --> " << msToTimestamp(captions[i].timeMs + captions[i].durationMs) << "\n";
        f << captions[i].text << "\n\n";
    }
    return true;
}

// ── SDL2 Codec Screen ──

// Classic 8x8 bitmap font (CP437-style, printable ASCII 0x20-0x7E)
static const uint8_t g_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, // '!'
    {0x6C,0x6C,0x00,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, // '#'
    {0x18,0x7E,0xC0,0x7C,0x06,0xFC,0x18,0x00}, // '$'
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, // '%'
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, // '&'
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, // '''
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, // '('
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, // ')'
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, // '*'
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // ','
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // '.'
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, // '/'
    {0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00}, // '0'
    {0x18,0x38,0x78,0x18,0x18,0x18,0x7E,0x00}, // '1'
    {0x7C,0xC6,0x06,0x1C,0x30,0x66,0xFE,0x00}, // '2'
    {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, // '3'
    {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x1E,0x00}, // '4'
    {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, // '5'
    {0x38,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, // '6'
    {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00}, // '7'
    {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, // '8'
    {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, // '9'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, // ':'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, // ';'
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, // '<'
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, // '='
    {0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00}, // '>'
    {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, // '?'
    {0x7C,0xC6,0xDE,0xDE,0xDC,0xC0,0x7C,0x00}, // '@'
    {0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, // 'A'
    {0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0x00}, // 'B'
    {0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0x00}, // 'C'
    {0xF8,0x6C,0x66,0x66,0x66,0x6C,0xF8,0x00}, // 'D'
    {0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0x00}, // 'E'
    {0xFE,0x62,0x68,0x78,0x68,0x60,0xF0,0x00}, // 'F'
    {0x3C,0x66,0xC0,0xC0,0xCE,0x66,0x3E,0x00}, // 'G'
    {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, // 'H'
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'I'
    {0x1E,0x0C,0x0C,0x0C,0xCC,0xCC,0x78,0x00}, // 'J'
    {0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0x00}, // 'K'
    {0xF0,0x60,0x60,0x60,0x62,0x66,0xFE,0x00}, // 'L'
    {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, // 'M'
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, // 'N'
    {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, // 'O'
    {0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00}, // 'P'
    {0x7C,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x06}, // 'Q'
    {0xFC,0x66,0x66,0x7C,0x6C,0x66,0xE6,0x00}, // 'R'
    {0x7C,0xC6,0x60,0x38,0x0C,0xC6,0x7C,0x00}, // 'S'
    {0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'T'
    {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, // 'U'
    {0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00}, // 'V'
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, // 'W'
    {0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0x00}, // 'X'
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0x00}, // 'Y'
    {0xFE,0xC6,0x8C,0x18,0x32,0x66,0xFE,0x00}, // 'Z'
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, // '['
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, // '\'
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, // ']'
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, // '_'
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x78,0x0C,0x7C,0xCC,0x76,0x00}, // 'a'
    {0xE0,0x60,0x7C,0x66,0x66,0x66,0xDC,0x00}, // 'b'
    {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, // 'c'
    {0x1C,0x0C,0x7C,0xCC,0xCC,0xCC,0x76,0x00}, // 'd'
    {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, // 'e'
    {0x1C,0x36,0x30,0x78,0x30,0x30,0x78,0x00}, // 'f'
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x78}, // 'g'
    {0xE0,0x60,0x6C,0x76,0x66,0x66,0xE6,0x00}, // 'h'
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, // 'i'
    {0x06,0x00,0x0E,0x06,0x06,0x66,0x66,0x3C}, // 'j'
    {0xE0,0x60,0x66,0x6C,0x78,0x6C,0xE6,0x00}, // 'k'
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'l'
    {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, // 'm'
    {0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x00}, // 'n'
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, // 'o'
    {0x00,0x00,0xDC,0x66,0x66,0x7C,0x60,0xF0}, // 'p'
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x1E}, // 'q'
    {0x00,0x00,0xDC,0x76,0x60,0x60,0xF0,0x00}, // 'r'
    {0x00,0x00,0x7C,0xC0,0x7C,0x06,0xFC,0x00}, // 's'
    {0x30,0x30,0x7C,0x30,0x30,0x34,0x18,0x00}, // 't'
    {0x00,0x00,0xCC,0xCC,0xCC,0xCC,0x76,0x00}, // 'u'
    {0x00,0x00,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, // 'v'
    {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, // 'w'
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, // 'x'
    {0x00,0x00,0xC6,0xC6,0xCE,0x76,0x06,0x7C}, // 'y'
    {0x00,0x00,0xFC,0x98,0x30,0x64,0xFC,0x00}, // 'z'
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, // '{'
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // '|'
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, // '}'
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, // '~'
};

static void sdlDrawText(SDL_Renderer *r, int x, int y, const char *text, SDL_Color col, int scale = 2) {
    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    int cx = x, cy = y;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { cy += 8 * scale + 2; cx = x; continue; }
        int idx = *p - 0x20;
        if (idx < 0 || idx >= 95) idx = '?' - 0x20;
        for (int row = 0; row < 8; row++) {
            uint8_t bits = g_font8x8[idx][row];
            for (int col2 = 0; col2 < 8; col2++) {
                if (bits & (0x80 >> col2)) {
                    SDL_Rect px = {cx + col2 * scale, cy + row * scale, scale, scale};
                    SDL_RenderFillRect(r, &px);
                }
            }
        }
        cx += 8 * scale;
    }
}

static int sdlTextWidth(const char *text, int scale = 2) {
    int maxW = 0, w = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { if (w > maxW) maxW = w; w = 0; }
        else w += 8 * scale;
    }
    return w > maxW ? w : maxW;
}

// SDL2 codec screen renderer
// Helper: draw a thick double-border rectangle (like the original codec frames)
static void sdlDrawDoubleBorder(SDL_Renderer *r, int x, int y, int w, int h,
                                uint8_t rr, uint8_t gg, uint8_t bb) {
    // Outer border (3px)
    SDL_SetRenderDrawColor(r, rr, gg, bb, 255);
    for (int i = 0; i < 3; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
    // 2px gap (dark)
    SDL_SetRenderDrawColor(r, 10, 18, 10, 255);
    for (int i = 3; i < 5; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
    // Inner border (2px, slightly brighter)
    SDL_SetRenderDrawColor(r, rr + 20, gg + 20, bb + 20, 255);
    for (int i = 5; i < 7; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
}

static void sdlRenderCodecFrame(SDL_Renderer *renderer, SDL_Window *window,
                                const VoxData &vox,
                                const std::map<std::string, SDL_Texture*> &faceTextures,
                                int activeTrack, int posMs, int totalMs,
                                const std::string &caption, int scanlineY) {
    int winW, winH;
    SDL_GetWindowSize(window, &winW, &winH);

    // Margins (like the original's dark border area)
    int marginX = winW / 12;  // ~64px at 768
    int marginY = winH / 16;  // ~36px at 576

    // Dark background
    SDL_SetRenderDrawColor(renderer, 6, 12, 6, 255);
    SDL_RenderClear(renderer);

    // Codec panel occupies upper ~58% of window (faces + freq display)
    int codecH = (int)(winH * 0.58);

    // Face sizing: fill codec area height with some padding
    int facePadY = 12;
    int border = 7;
    int faceH = codecH - facePadY * 2 - border * 2;
    int faceW = (int)(faceH * 52.0 / 89.0); // maintain aspect ratio
    int framedW = faceW + border * 2;
    int framedH = faceH + border * 2;

    // Collect available faces (max 2 for codec layout)
    std::vector<std::string> faceNames;
    for (auto &name : vox.charas)
        if (faceTextures.count(name)) faceNames.push_back(name);

    // Center gap for frequency display
    int innerW = winW - marginX * 2;
    int centerGap = (faceNames.size() >= 2) ? innerW - framedW * 2 : 0;

    // Face positions
    int faceBaseX = marginX;
    int faceBaseY = marginY + facePadY;

    // Draw faces
    for (int fi = 0; fi < (int)faceNames.size() && fi < 2; fi++) {
        auto it = faceTextures.find(faceNames[fi]);
        if (it == faceTextures.end()) continue;

        bool isActive = (fi + 1 == activeTrack);
        int fx = (fi == 0) ? faceBaseX : faceBaseX + framedW + centerGap;
        int fy = faceBaseY;

        // Double-border frame
        uint8_t br = isActive ? 50 : 25, bg = isActive ? 130 : 55, bb = isActive ? 70 : 30;
        sdlDrawDoubleBorder(renderer, fx, fy, framedW, framedH, br, bg, bb);

        // Face fill background
        SDL_SetRenderDrawColor(renderer, 4, 10, 4, 255);
        SDL_Rect fillRect = {fx + border, fy + border, faceW, faceH};
        SDL_RenderFillRect(renderer, &fillRect);

        // Face texture
        SDL_Rect dst = {fx + border, fy + border, faceW, faceH};
        SDL_Texture *tex = it->second;
        if (isActive)
            SDL_SetTextureColorMod(tex, 140, 255, 190);
        else
            SDL_SetTextureColorMod(tex, 55, 65, 55);
        SDL_RenderCopy(renderer, tex, NULL, &dst);

        // Scanline sweep bands (active face only)
        if (isActive) {
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_ADD);
            int bandH = faceH / 7;
            int stagger = (fi % 2) * (faceH / 3);
            for (int b = 0; b < 3; b++) {
                int bandPos = (scanlineY * 3 + stagger + b * faceH / 3) % faceH;
                for (int dy = 0; dy < bandH; dy++) {
                    int alpha = (int)(30.0 * (1.0 - (double)dy / bandH));
                    SDL_SetRenderDrawColor(renderer, 40, 120, 60, alpha);
                    SDL_Rect line = {fx + border, fy + border + bandPos + dy, faceW, 1};
                    SDL_RenderFillRect(renderer, &line);
                }
            }
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        }

        // CRT scanlines
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, isActive ? 35 : 55);
        for (int y = 0; y < faceH; y += 2) {
            SDL_Rect line = {fx + border, fy + border + y, faceW, 1};
            SDL_RenderFillRect(renderer, &line);
        }
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    }

    // ── Frequency display panel (centered between faces) ──
    if (faceNames.size() >= 2 && centerGap > 40) {
        int freqX = faceBaseX + framedW + 12;
        int freqW = centerGap - 24;
        int freqCenterY = faceBaseY + framedH / 2;

        // "PTT" label
        int pttW = sdlTextWidth("PTT", 2);
        sdlDrawText(renderer, freqX + (freqW - pttW) / 2, freqCenterY - 55,
                    "PTT", {70, 140, 85, 255}, 2);

        // Frequency panel background (recessed look)
        int panH = 50;
        int panY = freqCenterY - panH / 2;
        SDL_SetRenderDrawColor(renderer, 8, 18, 10, 255);
        SDL_Rect freqBg = {freqX, panY, freqW, panH};
        SDL_RenderFillRect(renderer, &freqBg);
        // Inset border
        SDL_SetRenderDrawColor(renderer, 35, 80, 45, 255);
        SDL_RenderDrawRect(renderer, &freqBg);
        SDL_Rect freqBg2 = {freqX + 1, panY + 1, freqW - 2, panH - 2};
        SDL_SetRenderDrawColor(renderer, 20, 50, 28, 255);
        SDL_RenderDrawRect(renderer, &freqBg2);

        // Frequency number (time display, like 140.85)
        char freqStr[16];
        snprintf(freqStr, sizeof(freqStr), "%d.%02d", posMs / 60000, (posMs / 600) % 100);
        int freqTW = sdlTextWidth(freqStr, 3);
        sdlDrawText(renderer, freqX + (freqW - freqTW) / 2, panY + (panH - 24) / 2,
                    freqStr, {170, 240, 190, 255}, 3);

        // Left/right arrow indicators
        sdlDrawText(renderer, freqX + 6, panY + (panH - 16) / 2, "<", {50, 100, 60, 255}, 2);
        sdlDrawText(renderer, freqX + freqW - 22, panY + (panH - 16) / 2, ">", {50, 100, 60, 255}, 2);

        // "MEMORY" label
        int memW = sdlTextWidth("MEMORY", 2);
        sdlDrawText(renderer, freqX + (freqW - memW) / 2, freqCenterY + panH / 2 + 8,
                    "MEMORY", {55, 110, 65, 255}, 2);

        // Progress bar
        int barY = freqCenterY + panH / 2 + 30;
        SDL_SetRenderDrawColor(renderer, 20, 40, 25, 255);
        SDL_Rect barBg = {freqX + 4, barY, freqW - 8, 3};
        SDL_RenderFillRect(renderer, &barBg);
        int filled = totalMs > 0 ? (int)((double)posMs / totalMs * (freqW - 8)) : 0;
        SDL_SetRenderDrawColor(renderer, 70, 180, 100, 255);
        SDL_Rect barFill = {freqX + 4, barY, filled, 3};
        SDL_RenderFillRect(renderer, &barFill);
    }

    // ── Horizontal divider ──
    int dividerY = marginY + codecH;
    SDL_SetRenderDrawColor(renderer, 25, 50, 30, 255);
    SDL_Rect divider = {marginX, dividerY, innerW, 2};
    SDL_RenderFillRect(renderer, &divider);

    // ── Subtitle area (lower portion, left-aligned with padding) ──
    int textPadX = marginX + 20;
    int textY = dividerY + 24;
    int textAreaW = winW - textPadX * 2;

    if (!caption.empty()) {
        std::string displayText = caption;
        for (auto &c : displayText) if (c == '\n') c = ' ';

        // Word-wrap to fit text area
        int charW = 16; // 8px font * scale 2
        int maxChars = textAreaW / charW;
        std::string wrapped;
        int lineLen = 0;
        std::string word;
        for (size_t i = 0; i <= displayText.size(); i++) {
            char ch = (i < displayText.size()) ? displayText[i] : ' ';
            if (ch == ' ' || i == displayText.size()) {
                if (lineLen + (int)word.size() > maxChars && lineLen > 0) {
                    wrapped += '\n';
                    lineLen = 0;
                }
                if (lineLen > 0) { wrapped += ' '; lineLen++; }
                wrapped += word;
                lineLen += word.size();
                word.clear();
            } else {
                word += ch;
            }
        }

        sdlDrawText(renderer, textPadX, textY, wrapped.c_str(), {210, 230, 215, 255}, 2);
    }

    SDL_RenderPresent(renderer);
}

// ── Terminal playback ──

static std::atomic<bool> g_running{true};
static std::atomic<bool> g_stopPlayback{false};

static void signalHandler(int) {
    g_running = false;
    g_stopPlayback = true;
}

static bool playVox(VoxData &vox, bool useLang1, bool useLang2) {
    auto &captions = (useLang1 || (!useLang2 && vox.captionsLang1.size() >= vox.captionsLang2.size()))
                     ? vox.captionsLang1 : vox.captionsLang2;
    auto &trackChanges = (useLang1 || (!useLang2 && vox.captionsLang1.size() >= vox.captionsLang2.size()))
                         ? vox.trackChangesLang1 : vox.trackChangesLang2;

    // Init audio
    ma_decoder decoder;
    ma_decoder_config decoderConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_result result = ma_decoder_init_memory(vox.wavData.data(), vox.wavData.size(), &decoderConfig, &decoder);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to init audio decoder: %d\n", result);
        return false;
    }

    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_playback);
    deviceConfig.playback.format   = decoder.outputFormat;
    deviceConfig.playback.channels = decoder.outputChannels;
    deviceConfig.sampleRate        = decoder.outputSampleRate;
    deviceConfig.dataCallback      = [](ma_device *device, void *output, const void *, ma_uint32 frameCount) {
        ma_decoder *dec = (ma_decoder*)device->pUserData;
        ma_decoder_read_pcm_frames(dec, output, frameCount, NULL);
    };
    deviceConfig.pUserData = &decoder;

    ma_device device;
    result = ma_device_init(NULL, &deviceConfig, &device);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to init audio device: %d\n", result);
        ma_decoder_uninit(&decoder);
        return false;
    }

    result = ma_device_start(&device);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to start audio device: %d\n", result);
        ma_device_uninit(&device);
        ma_decoder_uninit(&decoder);
        return false;
    }

    ma_uint64 totalFrames;
    ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames);
    int totalMs = (int)((double)totalFrames / decoder.outputSampleRate * 1000);

    // ── SDL2 path ──
    bool useSDL = !g_noSDL && !g_faces.empty() && vox.charas.size() > 1;
    SDL_Window *sdlWin = nullptr;
    SDL_Renderer *sdlRen = nullptr;
    std::map<std::string, SDL_Texture*> faceTextures;

    if (useSDL) {
        if (SDL_Init(SDL_INIT_VIDEO) < 0) {
            fprintf(stderr, "SDL init failed: %s\n", SDL_GetError());
            useSDL = false;
        }
    }

    if (useSDL) {
        // Window size: 4:3 aspect ratio like the original
        int numFaces = 0;
        for (auto &n : vox.charas) if (g_faces.count(n)) numFaces++;
        int winW = 768;
        int winH = 576;
        (void)numFaces;

        sdlWin = SDL_CreateWindow("MGS1 Codec",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            winW, winH, SDL_WINDOW_SHOWN);
        if (!sdlWin) { fprintf(stderr, "SDL window failed: %s\n", SDL_GetError()); useSDL = false; }
    }

    if (useSDL) {
        sdlRen = SDL_CreateRenderer(sdlWin, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!sdlRen) { SDL_DestroyWindow(sdlWin); useSDL = false; }
    }

    if (useSDL) {
        // Create textures from loaded face pixel data
        for (auto &[name, img] : g_faces) {
            SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
                (void*)img.pixels.data(), img.width, img.height,
                24, img.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
            if (surf) {
                SDL_Texture *tex = SDL_CreateTextureFromSurface(sdlRen, surf);
                SDL_FreeSurface(surf);
                if (tex) {
                    SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
                    faceTextures[name] = tex;
                }
            }
        }
    }

    // ── Terminal fallback setup ──
    struct termios oldt = {}, newt;
    bool hasFaces = vox.charas.size() > 1 && !g_faces.empty();
    int faceLines = 0;
    int scanlineY = 0;

    if (!useSDL) {
        tcgetattr(STDIN_FILENO, &oldt);
        newt = oldt;
        newt.c_lflag &= ~(ICANON | ECHO);
        newt.c_cc[VMIN] = 0;
        newt.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &newt);
        printf("\033[?25l");
    }

    g_stopPlayback = false;
    std::string lastCaption;
    int lastActiveTrack = -1;

    while (g_running && !g_stopPlayback) {
        // ── Input ──
        if (useSDL) {
            SDL_Event ev;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) g_stopPlayback = true;
                if (ev.type == SDL_KEYDOWN) {
                    if (ev.key.keysym.sym == SDLK_q || ev.key.keysym.sym == SDLK_ESCAPE)
                        g_stopPlayback = true;
                }
            }
            if (g_stopPlayback) break;
        } else {
            char ch;
            if (read(STDIN_FILENO, &ch, 1) == 1) {
                if (ch == 'q' || ch == 'Q' || ch == 27) break;
            }
        }

        // ── Playback position ──
        ma_uint64 cursor;
        ma_decoder_get_cursor_in_pcm_frames(&decoder, &cursor);
        int posMs = (int)((double)cursor / decoder.outputSampleRate * 1000);
        if (posMs >= totalMs) break;

        // Find active track and caption
        int activeTrack = -1;
        for (auto &tc : trackChanges) {
            if (posMs >= tc.timeMs && posMs <= tc.timeMs + tc.durationMs) {
                activeTrack = tc.index;
                break;
            }
        }
        std::string caption;
        for (auto &c : captions) {
            if (posMs >= c.timeMs && posMs <= c.timeMs + c.durationMs) {
                caption = c.text;
                break;
            }
        }

        // ── Render ──
        if (useSDL) {
            sdlRenderCodecFrame(sdlRen, sdlWin, vox, faceTextures,
                                activeTrack, posMs, totalMs, caption, scanlineY);
            scanlineY += 2;
        } else {
            bool needRedraw = hasFaces;
            bool captionChanged = (caption != lastCaption || activeTrack != lastActiveTrack);
            if (needRedraw || captionChanged) {
                if (faceLines > 0 || !lastCaption.empty()) {
                    printf("\033[%dA", faceLines + 3);
                }
                if (hasFaces) {
                    int lines = 0;
                    std::string faceStr = renderFaces(vox.charas, activeTrack, scanlineY, lines);
                    faceLines = lines;
                    printf("%s", faceStr.c_str());
                    scanlineY += 2;
                }
                int barW = std::min(40, getTermWidth() - 20);
                int filled = totalMs > 0 ? (int)((double)posMs / totalMs * barW) : 0;
                printf("\n  \033[32m%d:%02d\033[0m ", posMs / 60000, (posMs % 60000) / 1000);
                printf("\033[90m[");
                for (int i = 0; i < barW; i++)
                    printf(i < filled ? "\033[32m━" : "\033[90m─");
                printf("\033[90m]\033[0m ");
                printf("\033[90m%d:%02d\033[0m\n", totalMs / 60000, (totalMs % 60000) / 1000);
                printf("\033[K");
                if (!caption.empty()) {
                    std::string speaker;
                    int idx = activeTrack - 1;
                    if (idx >= 0 && idx < (int)vox.charas.size())
                        speaker = vox.charas[idx];
                    if (!speaker.empty())
                        printf("  \033[1;32m[%s]\033[0m %s", speaker.c_str(), caption.c_str());
                    else
                        printf("  %s", caption.c_str());
                }
                printf("\n");
                fflush(stdout);
                lastCaption = caption;
                lastActiveTrack = activeTrack;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(33)); // ~30fps
    }

    // Cleanup
    if (useSDL) {
        for (auto &[name, tex] : faceTextures) SDL_DestroyTexture(tex);
        SDL_DestroyRenderer(sdlRen);
        SDL_DestroyWindow(sdlWin);
        SDL_Quit();
    } else {
        printf("\033[?25h\033[0m\n");
        tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
    }

    ma_device_uninit(&device);
    ma_decoder_uninit(&decoder);
    return true;
}

// ── Interactive archive browser ──

static void clearScreen() {
    printf("\033[2J\033[H");
}

// Search banks by query (case-insensitive substring match on charas + captions)
static std::vector<int> searchBanks(const std::vector<BankEntry> &banks, const std::string &query) {
    std::string q = query;
    std::transform(q.begin(), q.end(), q.begin(), ::tolower);
    std::vector<int> results;
    for (int i = 0; i < (int)banks.size(); i++) {
        auto &b = banks[i];
        bool match = false;
        // Search character names
        for (auto &name : b.charas) {
            std::string lower = name;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
            if (lower.find(q) != std::string::npos) { match = true; break; }
        }
        // Search captions
        if (!match) {
            for (auto &cap : b.allCaptions) {
                std::string lower = cap;
                std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                if (lower.find(q) != std::string::npos) { match = true; break; }
            }
        }
        if (match) results.push_back(i);
    }
    return results;
}

static void archiveBrowser(const std::string &path, const std::vector<uint8_t> &fileData,
                           const std::vector<BankEntry> &banks, bool useLang1, bool useLang2) {
    int selected = 0;
    int scrollOffset = 0;
    const int pageSize = 20;
    std::string searchQuery;
    std::vector<int> filteredIndices; // empty = show all
    int termW = getTermWidth();

    // Set terminal to raw mode
    struct termios oldt, newt;
    tcgetattr(STDIN_FILENO, &oldt);
    newt = oldt;
    newt.c_lflag &= ~(ICANON | ECHO);
    newt.c_cc[VMIN] = 1;
    newt.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &newt);

    auto getViewSize = [&]() -> int {
        return filteredIndices.empty() ? (int)banks.size() : (int)filteredIndices.size();
    };
    auto getBankIndex = [&](int viewIdx) -> int {
        return filteredIndices.empty() ? viewIdx : filteredIndices[viewIdx];
    };

    while (g_running) {
        clearScreen();
        int viewSize = getViewSize();
        if (searchQuery.empty()) {
            printf("MGS1 Voice Player - %s (%zu conversations)\n", path.c_str(), banks.size());
        } else {
            printf("MGS1 Voice Player - Search: \033[1;32m%s\033[0m (%d matches)\n",
                   searchQuery.c_str(), viewSize);
        }

        // Column layout with caption preview
        int previewW = std::max(0, termW - 44);
        printf("──────────────────────────────────────────────────────────────────────\n");
        printf("  %-6s  %-22s  %-*s\n", "Bank", "Characters", previewW, "Caption");
        printf("──────────────────────────────────────────────────────────────────────\n");

        int end = std::min(viewSize, scrollOffset + pageSize);
        for (int vi = scrollOffset; vi < end; vi++) {
            int bi = getBankIndex(vi);
            auto &b = banks[bi];
            std::string charaStr;
            for (size_t c = 0; c < b.charas.size(); c++) {
                if (c > 0) charaStr += ", ";
                charaStr += b.charas[c];
            }
            if ((int)charaStr.length() > 20) charaStr = charaStr.substr(0, 20) + "..";
            if (charaStr.empty()) charaStr = "-";

            std::string preview = b.firstCaption;
            // Strip newlines for display
            for (auto &c : preview) if (c == '\n') c = ' ';
            if ((int)preview.length() > previewW - 1)
                preview = preview.substr(0, previewW - 4) + "...";

            if (vi == selected)
                printf("\033[7m");

            printf("  %-6d  %-22s  %-*s\n", bi, charaStr.c_str(), previewW, preview.c_str());

            if (vi == selected)
                printf("\033[0m");
        }

        printf("──────────────────────────────────────────────────────────────────────\n");
        printf(" [Up/Down] Navigate  [Enter] Play  [/] Search  [g] Go to #  [q] Quit\n");
        if (viewSize > 0)
            printf(" Showing %d-%d of %d%s\n", scrollOffset, end - 1, viewSize,
                   searchQuery.empty() ? "" : "  [ESC] Clear search");
        else
            printf(" No results\n");

        char ch;
        if (read(STDIN_FILENO, &ch, 1) != 1) continue;

        if (ch == 'q' || ch == 'Q') {
            break;
        } else if (ch == '/' || ch == 'f' || ch == 'F') {
            // Search mode
            printf("\n Search: ");
            tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
            char buf[128];
            if (fgets(buf, sizeof(buf), stdin)) {
                std::string q(buf);
                while (!q.empty() && (q.back() == '\n' || q.back() == '\r')) q.pop_back();
                if (!q.empty()) {
                    searchQuery = q;
                    filteredIndices = searchBanks(banks, q);
                    selected = 0;
                    scrollOffset = 0;
                } else {
                    searchQuery.clear();
                    filteredIndices.clear();
                    selected = 0;
                    scrollOffset = 0;
                }
            }
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
        } else if (ch == '\n' || ch == '\r') {
            if (viewSize == 0) continue;
            int bi = getBankIndex(selected);
            auto &b = banks[bi];
            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                          fileData.begin() + b.offset + b.size);
            VoxData vox;
            char bankName[32];
            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bi);

            clearScreen();
            printf("Bank %d", bi);
            if (!b.charas.empty()) {
                printf(" - ");
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) printf(", ");
                    printf("%s", b.charas[c].c_str());
                }
            }
            printf("\n");

            if (parseVoxBuffer(bankData, bankName, vox)) {
                newt.c_cc[VMIN] = 0;
                newt.c_cc[VTIME] = 0;
                tcsetattr(STDIN_FILENO, TCSANOW, &newt);
                playVox(vox, useLang1, useLang2);
                newt.c_cc[VMIN] = 1;
                newt.c_cc[VTIME] = 0;
                tcsetattr(STDIN_FILENO, TCSANOW, &newt);
            } else {
                printf("  Failed to parse bank %d\n", bi);
                printf("  Press any key...\n");
                read(STDIN_FILENO, &ch, 1);
            }
        } else if (ch == 'g' || ch == 'G') {
            printf("\n Go to bank #: ");
            tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
            char buf[16];
            if (fgets(buf, sizeof(buf), stdin)) {
                int n = atoi(buf);
                if (n >= 0 && n < (int)banks.size()) {
                    searchQuery.clear();
                    filteredIndices.clear();
                    selected = n;
                    scrollOffset = std::max(0, selected - pageSize / 2);
                }
            }
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
        } else if (ch == 27) {
            char seq[2];
            if (read(STDIN_FILENO, &seq[0], 1) != 1) {
                // Plain ESC: clear search
                if (!searchQuery.empty()) {
                    searchQuery.clear();
                    filteredIndices.clear();
                    selected = 0;
                    scrollOffset = 0;
                }
                continue;
            }
            if (read(STDIN_FILENO, &seq[1], 1) != 1) continue;
            if (seq[0] == '[') {
                switch (seq[1]) {
                case 'A': // Up
                    if (selected > 0) selected--;
                    if (selected < scrollOffset) scrollOffset = selected;
                    break;
                case 'B': // Down
                    if (selected < viewSize - 1) selected++;
                    if (selected >= scrollOffset + pageSize)
                        scrollOffset = selected - pageSize + 1;
                    break;
                case '5': // Page Up
                    read(STDIN_FILENO, &ch, 1);
                    selected = std::max(0, selected - pageSize);
                    scrollOffset = std::max(0, scrollOffset - pageSize);
                    if (selected < scrollOffset) scrollOffset = selected;
                    break;
                case '6': // Page Down
                    read(STDIN_FILENO, &ch, 1);
                    selected = std::min(viewSize - 1, selected + pageSize);
                    if (selected >= scrollOffset + pageSize)
                        scrollOffset = selected - pageSize + 1;
                    break;
                }
            }
        } else if (ch == 'k' || ch == 'K') {
            if (selected > 0) selected--;
            if (selected < scrollOffset) scrollOffset = selected;
        } else if (ch == 'j' || ch == 'J') {
            if (selected < viewSize - 1) selected++;
            if (selected >= scrollOffset + pageSize)
                scrollOffset = selected - pageSize + 1;
        }
    }

    tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
    clearScreen();
}

// ── PS1 Disc Image Reader (ISO9660) ──

static bool isDiscImage(const std::string &path) {
    std::string upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    auto ext = upper.substr(upper.find_last_of('.') + 1);
    return ext == "BIN" || ext == "ISO" || ext == "CUE" || ext == "IMG";
}

struct DiscImage {
    FILE *fp = nullptr;
    int sectorSize = 2352;
    int dataOffset = 24;   // Mode 2 Form 1
};

static bool discReadSector(DiscImage &disc, uint32_t lba, uint8_t *buf) {
    if (fseek(disc.fp, (long)lba * disc.sectorSize + disc.dataOffset, SEEK_SET) != 0)
        return false;
    return fread(buf, 1, 2048, disc.fp) == 2048;
}

static bool discDetectFormat(DiscImage &disc) {
    // Try to find ISO9660 PVD signature "CD001" at sector 16
    uint8_t buf[2048];
    // Try Mode 2 Form 1 (offset 24, sector 2352)
    disc.sectorSize = 2352; disc.dataOffset = 24;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    // Try Mode 1 (offset 16, sector 2352)
    disc.dataOffset = 16;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    // Try ISO (offset 0, sector 2048)
    disc.sectorSize = 2048; disc.dataOffset = 0;
    if (discReadSector(disc, 16, buf) && memcmp(buf + 1, "CD001", 5) == 0) return true;
    return false;
}

struct IsoFile {
    uint32_t lba;
    uint32_t size;
};

static IsoFile discFindFile(DiscImage &disc, const std::string &targetPath) {
    uint8_t buf[2048];
    // Read PVD
    discReadSector(disc, 16, buf);
    uint32_t rootLba = *(uint32_t*)(buf + 156 + 2);
    uint32_t rootSize = *(uint32_t*)(buf + 156 + 10);

    // Split path into components (e.g. "MGS/VOX.DAT" → ["MGS", "VOX.DAT"])
    std::vector<std::string> parts;
    std::string part;
    for (char c : targetPath) {
        if (c == '/' || c == '\\') {
            if (!part.empty()) { parts.push_back(part); part.clear(); }
        } else {
            part += toupper(c);
        }
    }
    if (!part.empty()) parts.push_back(part);

    uint32_t dirLba = rootLba;
    uint32_t dirSize = rootSize;

    for (size_t pi = 0; pi < parts.size(); pi++) {
        bool isLast = (pi == parts.size() - 1);
        // Read directory
        std::vector<uint8_t> dirData;
        for (uint32_t s = 0; s < (dirSize + 2047) / 2048; s++) {
            discReadSector(disc, dirLba + s, buf);
            dirData.insert(dirData.end(), buf, buf + 2048);
        }

        bool found = false;
        for (size_t i = 0; i < dirSize; ) {
            uint8_t recLen = dirData[i];
            if (recLen == 0) { i = (i / 2048 + 1) * 2048; continue; }
            uint8_t nameLen = dirData[i + 32];
            std::string name((char*)&dirData[i + 33], nameLen);
            // Strip ";1" version suffix
            auto semi = name.find(';');
            if (semi != std::string::npos) name = name.substr(0, semi);
            // Uppercase for comparison
            std::string nameUpper = name;
            std::transform(nameUpper.begin(), nameUpper.end(), nameUpper.begin(), ::toupper);

            uint32_t fileLba = *(uint32_t*)&dirData[i + 2];
            uint32_t fileSize = *(uint32_t*)&dirData[i + 10];
            bool isDir = dirData[i + 25] & 2;

            if (nameUpper == parts[pi]) {
                if (isLast && !isDir) {
                    return {fileLba, fileSize};
                } else if (!isLast && isDir) {
                    dirLba = fileLba;
                    dirSize = fileSize;
                    found = true;
                    break;
                }
            }
            i += recLen;
        }
        if (!found && !isLast) return {0, 0};
    }
    return {0, 0};
}

static std::vector<uint8_t> discReadFile(DiscImage &disc, const IsoFile &file) {
    std::vector<uint8_t> data(file.size);
    uint8_t buf[2048];
    uint32_t sectors = (file.size + 2047) / 2048;
    for (uint32_t s = 0; s < sectors; s++) {
        discReadSector(disc, file.lba + s, buf);
        size_t copySize = std::min((size_t)2048, (size_t)(file.size - s * 2048));
        memcpy(data.data() + s * 2048, buf, copySize);
    }
    return data;
}

static std::string parseCueFile(const std::string &cuePath) {
    std::ifstream f(cuePath);
    std::string line;
    while (std::getline(f, line)) {
        // Look for: FILE "something.bin" BINARY
        auto pos = line.find("FILE");
        if (pos != std::string::npos) {
            auto q1 = line.find('"', pos);
            auto q2 = line.find('"', q1 + 1);
            if (q1 != std::string::npos && q2 != std::string::npos) {
                std::string binName = line.substr(q1 + 1, q2 - q1 - 1);
                // Make path relative to .cue directory
                auto dir = cuePath.substr(0, cuePath.find_last_of("/\\") + 1);
                return dir + binName;
            }
        }
    }
    return "";
}

// ── Main ──

static void printUsage(const char *prog) {
    printf("MGS1 Voice Player (standalone)\n\n");
    printf("Usage: %s <file.vox|file.dmo|VOX.DAT|DEMO.DAT> [options]\n\n", prog);
    printf("For .vox/.dmo files:\n");
    printf("  Plays the conversation directly.\n\n");
    printf("For VOX.DAT / DEMO.DAT archives:\n");
    printf("  Opens an interactive browser to select and play conversations.\n");
    printf("  (RADIO.DAT is not supported - different format)\n\n");
    printf("Options:\n");
    printf("  --lang1               Show lang1 captions (default: auto-select)\n");
    printf("  --lang2               Show lang2 captions\n");
    printf("  --bank <n>            Play bank #n directly (archive mode)\n");
    printf("  --list                List all banks (archive mode)\n");
    printf("  --faces <dir>         Path to face PNG directory\n");
    printf("  --export-wav <path>   Export audio to WAV file\n");
    printf("  --export-srt <path>   Export subtitles to SRT file\n");
    printf("  --no-play             Don't play audio (just export)\n");
    printf("  --no-sdl              Force terminal rendering (no SDL2 window)\n");
    printf("  --search <text>       Search conversations by caption text or character\n");
    printf("  --disc-file <path>    File to extract from disc image (default: MGS/VOX.DAT)\n");
    printf("  --info                Show file info only\n");
    printf("\nDisc images (.bin/.cue/.iso) are supported directly.\n");
}

static bool isArchive(const std::string &path) {
    // Check if filename ends with .DAT (case-insensitive)
    std::string upper = path;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::toupper);
    return upper.size() >= 4 && upper.substr(upper.size() - 4) == ".DAT";
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::string inputPath = argv[1];
    std::string exportWavPath, exportSrtPath;
    std::string facesDir;
    std::string discFile = "MGS/VOX.DAT";
    std::string searchQuery;
    bool useLang1 = false, useLang2 = false;
    bool noPlay = false, infoOnly = false;
    bool listBanks = false;
    int bankNum = -1;

    for (int i = 2; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--lang1") useLang1 = true;
        else if (arg == "--lang2") useLang2 = true;
        else if (arg == "--export-wav" && i + 1 < argc) exportWavPath = argv[++i];
        else if (arg == "--export-srt" && i + 1 < argc) exportSrtPath = argv[++i];
        else if (arg == "--faces" && i + 1 < argc) facesDir = argv[++i];
        else if (arg == "--disc-file" && i + 1 < argc) discFile = argv[++i];
        else if (arg == "--search" && i + 1 < argc) searchQuery = argv[++i];
        else if (arg == "--no-play") noPlay = true;
        else if (arg == "--no-sdl") g_noSDL = true;
        else if (arg == "--info") infoOnly = true;
        else if (arg == "--list") listBanks = true;
        else if (arg == "--bank" && i + 1 < argc) bankNum = atoi(argv[++i]);
        else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            printUsage(argv[0]);
            return 1;
        }
    }

    signal(SIGINT, signalHandler);

    // Load face images
    if (!facesDir.empty()) {
        g_facesDir = facesDir;
    } else {
        g_facesDir = findFacesDir(inputPath);
    }
    if (!g_facesDir.empty()) {
        loadAllFaces();
    }

    // ── Disc image mode ──
    if (isDiscImage(inputPath)) {
        std::string binPath = inputPath;
        // If .cue, extract .bin path
        std::string upperPath = inputPath;
        std::transform(upperPath.begin(), upperPath.end(), upperPath.begin(), ::toupper);
        if (upperPath.size() >= 4 && upperPath.substr(upperPath.size() - 4) == ".CUE") {
            binPath = parseCueFile(inputPath);
            if (binPath.empty()) {
                fprintf(stderr, "Failed to parse .cue file: %s\n", inputPath.c_str());
                return 1;
            }
        }

        DiscImage disc;
        disc.fp = fopen(binPath.c_str(), "rb");
        if (!disc.fp) {
            fprintf(stderr, "Failed to open disc image: %s\n", binPath.c_str());
            return 1;
        }

        if (!discDetectFormat(disc)) {
            fprintf(stderr, "Not a valid ISO9660 disc image: %s\n", binPath.c_str());
            fclose(disc.fp);
            return 1;
        }
        fprintf(stderr, "Disc image: %s (sector=%d, data offset=%d)\n",
                binPath.c_str(), disc.sectorSize, disc.dataOffset);

        auto file = discFindFile(disc, discFile);
        if (file.size == 0) {
            fprintf(stderr, "File not found on disc: %s\n", discFile.c_str());
            fclose(disc.fp);
            return 1;
        }
        fprintf(stderr, "Found %s: LBA=%u, size=%.1f MB\n",
                discFile.c_str(), file.lba, file.size / (1024.0 * 1024.0));

        fprintf(stderr, "Reading from disc...\n");
        auto fileData = discReadFile(disc, file);
        fclose(disc.fp);

        fprintf(stderr, "Scanning banks...\n");
        auto banks = scanArchive(fileData);
        fprintf(stderr, "Found %zu conversations\n", banks.size());

        if (banks.empty()) return 1;

        std::string archiveName = discFile;
        auto slash = archiveName.find_last_of("/\\");
        if (slash != std::string::npos) archiveName = archiveName.substr(slash + 1);

        if (listBanks) {
            printf("%-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                printf("%-6zu  %-6d  %-4d  %-40s  %d\n",
                       i, b.sampleRate, b.channels, charaStr.c_str(),
                       b.numCaptionsLang1 + b.numCaptionsLang2);
            }
            return 0;
        }

        if (bankNum >= 0) {
            if (bankNum >= (int)banks.size()) {
                fprintf(stderr, "Bank %d out of range (0-%zu)\n", bankNum, banks.size() - 1);
                return 1;
            }
            auto &b = banks[bankNum];
            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                          fileData.begin() + b.offset + b.size);
            VoxData vox;
            char bankName[32];
            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bankNum);
            if (!parseVoxBuffer(bankData, bankName, vox)) return 1;
            printf("Bank %d: %dHz / %s\n", bankNum, vox.sampleRate,
                   vox.channels < 2 ? "Mono" : "Stereo");
            if (!noPlay && !infoOnly) { clearScreen(); playVox(vox, useLang1, useLang2); }
            return 0;
        }

        archiveBrowser(archiveName, fileData, banks, useLang1, useLang2);
        return 0;
    }

    // ── Archive mode ──
    if (isArchive(inputPath)) {
        fprintf(stderr, "Loading archive: %s\n", inputPath.c_str());
        std::ifstream file(inputPath, std::ios::binary);
        if (!file) {
            fprintf(stderr, "Failed to open: %s\n", inputPath.c_str());
            return 1;
        }
        std::vector<uint8_t> fileData((std::istreambuf_iterator<char>(file)),
                                       std::istreambuf_iterator<char>());
        file.close();
        fprintf(stderr, "File size: %.1f MB\n", fileData.size() / (1024.0 * 1024.0));

        fprintf(stderr, "Scanning banks...\n");
        auto banks = scanArchive(fileData);
        fprintf(stderr, "Found %zu conversations\n", banks.size());

        if (banks.empty()) {
            fprintf(stderr, "No conversations found in archive.\n");
            return 1;
        }

        // --list mode
        if (listBanks) {
            printf("%-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                printf("%-6zu  %-6d  %-4d  %-40s  %d\n",
                       i, b.sampleRate, b.channels, charaStr.c_str(),
                       b.numCaptionsLang1 + b.numCaptionsLang2);
            }
            return 0;
        }

        // --search mode
        if (!searchQuery.empty() && bankNum < 0) {
            auto results = searchBanks(banks, searchQuery);
            printf("Search: \"%s\" - %zu matches\n\n", searchQuery.c_str(), results.size());
            printf("%-6s  %-22s  %s\n", "Bank", "Characters", "Caption");
            int termW2 = getTermWidth();
            int prevW = std::max(0, termW2 - 34);
            for (int bi : results) {
                auto &b = banks[bi];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if ((int)charaStr.length() > 20) charaStr = charaStr.substr(0, 20) + "..";
                if (charaStr.empty()) charaStr = "-";
                std::string preview = b.firstCaption;
                for (auto &c2 : preview) if (c2 == '\n') c2 = ' ';
                if ((int)preview.length() > prevW - 1)
                    preview = preview.substr(0, prevW - 4) + "...";
                printf("%-6d  %-22s  %s\n", bi, charaStr.c_str(), preview.c_str());
            }
            return 0;
        }

        // --bank N mode: play specific bank
        if (bankNum >= 0) {
            if (bankNum >= (int)banks.size()) {
                fprintf(stderr, "Bank %d out of range (0-%zu)\n", bankNum, banks.size() - 1);
                return 1;
            }
            auto &b = banks[bankNum];
            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                          fileData.begin() + b.offset + b.size);
            VoxData vox;
            char bankName[32];
            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bankNum);

            if (!parseVoxBuffer(bankData, bankName, vox)) {
                fprintf(stderr, "Failed to parse bank %d\n", bankNum);
                return 1;
            }

            printf("Bank %d: %dHz / %s\n", bankNum, vox.sampleRate,
                   vox.channels < 2 ? "Mono" : "Stereo");
            printf("Characters: ");
            for (size_t i = 0; i < vox.charas.size(); i++) {
                if (i > 0) printf(", ");
                printf("%s", vox.charas[i].c_str());
            }
            printf("\n");

            if (!exportWavPath.empty()) {
                if (exportWav(vox, exportWavPath))
                    printf("Exported WAV: %s\n", exportWavPath.c_str());
            }
            if (!exportSrtPath.empty()) {
                if (exportSrt(vox, exportSrtPath))
                    printf("Exported SRT: %s\n", exportSrtPath.c_str());
            }
            if (!noPlay && !infoOnly) {
                clearScreen();
                playVox(vox, useLang1, useLang2);
            }
            return 0;
        }

        // Interactive browser (default for archives)
        archiveBrowser(inputPath, fileData, banks, useLang1, useLang2);
        return 0;
    }

    // ── Single file mode ──
    VoxData vox;
    if (!parseVoxFile(inputPath, vox)) {
        return 1;
    }

    printf("File: %s\n", vox.fileName.c_str());
    printf("Format: %dHz / %s\n", vox.sampleRate, vox.channels < 2 ? "Mono" : "Stereo");
    printf("Characters: ");
    for (size_t i = 0; i < vox.charas.size(); i++) {
        if (i > 0) printf(", ");
        printf("%s", vox.charas[i].c_str());
    }
    printf("\n");
    printf("Captions Lang1: %zu, Lang2: %zu\n", vox.captionsLang1.size(), vox.captionsLang2.size());

    if (!exportWavPath.empty()) {
        if (exportWav(vox, exportWavPath))
            printf("Exported WAV: %s\n", exportWavPath.c_str());
        else
            fprintf(stderr, "Failed to export WAV\n");
    }
    if (!exportSrtPath.empty()) {
        if (exportSrt(vox, exportSrtPath))
            printf("Exported SRT: %s\n", exportSrtPath.c_str());
        else
            fprintf(stderr, "Failed to export SRT\n");
    }

    if (infoOnly || noPlay) return 0;

    clearScreen();
    playVox(vox, useLang1, useLang2);
    return 0;
}
