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
#include <set>
#include <unistd.h>

// ── Face image data ──

struct FaceImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels; // RGB
};

static std::map<std::string, FaceImage> g_faces;
static std::string g_facesDir;

// ── FACE.DAT structures ──

struct FaceSprite {
    int x, y, width, height;
    std::vector<uint8_t> pixels; // RGB
};

struct GameFace {
    uint16_t code;        // face hash from FACE.DAT
    FaceImage base;       // 52x89 base face
    FaceSprite mouth0;    // closed mouth sprite
    FaceSprite mouth1;    // open mouth sprite
    FaceSprite eyes0;     // open eyes
    FaceSprite eyes1;     // blink eyes
    std::string mappedName; // character name (from mapping file)
};

static std::vector<GameFace> g_gameFaces; // flat list (all groups, deduped for mapping UI)
static std::map<uint16_t, std::string> g_faceMapping; // code -> character name
static std::map<std::string, uint16_t> g_primaryFace; // character name -> primary face code
static std::string g_faceDatPath;

// Face groups for per-conversation face selection
struct FaceGroup {
    std::vector<GameFace> faces;             // extracted faces with pixel data
    std::vector<uint16_t> allCodes;          // ALL face codes in this group (for matching)
    std::set<std::string> charNames;
};
static std::vector<FaceGroup> g_faceGroups;

// Mouth/eye overlay textures (keyed by FACE.DAT face code for per-conversation variants)
static std::map<uint16_t, SDL_Texture*> g_mouthOpenTextures;   // mouth[1] = wide open
static std::map<uint16_t, SDL_Texture*> g_mouthClosedTextures; // mouth[0] = slight open
static std::map<uint16_t, SDL_Texture*> g_eyeBlinkTextures;    // eyes[1] = blink
struct OverlayInfo { int x, y, width, height; };
static std::map<uint16_t, OverlayInfo> g_mouthOverlayInfo;
static std::map<uint16_t, OverlayInfo> g_eyeOverlayInfo;
// Track which face code was used for each character name
static std::map<std::string, uint16_t> g_activeFaceCode;

static void decodeFacePalette(const uint8_t *data, uint8_t rgb[256][3]) {
    for (int i = 0; i < 256; i++) {
        uint16_t c = data[i*2] | (data[i*2+1] << 8);
        rgb[i][0] = (uint8_t)(( c        & 0x1F) * 8);
        rgb[i][1] = (uint8_t)(((c >>  5)  & 0x1F) * 8);
        rgb[i][2] = (uint8_t)(((c >> 10)  & 0x1F) * 8);
    }
}

static FaceSprite decodeFaceSprite(const uint8_t *data, const uint8_t pal[256][3]) {
    FaceSprite sp;
    sp.x = data[0];
    sp.y = data[1];
    sp.width = data[2];
    sp.height = data[3];
    int npx = sp.width * sp.height;
    sp.pixels.resize(npx * 3);
    for (int i = 0; i < npx; i++) {
        uint8_t idx = data[4 + i];
        sp.pixels[i*3+0] = pal[idx][0];
        sp.pixels[i*3+1] = pal[idx][1];
        sp.pixels[i*3+2] = pal[idx][2];
    }
    return sp;
}

static FaceImage spriteToFaceImage(const FaceSprite &sp) {
    FaceImage img;
    img.width = sp.width;
    img.height = sp.height;
    img.pixels = sp.pixels;
    return img;
}

static void parseFaceDat(const std::vector<uint8_t> &data) {
    g_gameFaces.clear();
    g_faceGroups.clear();
    size_t pos = 0;
    size_t fileSize = data.size();
    std::map<uint16_t, bool> seen;

    while (pos + 4 <= fileSize) {
        size_t groupStart = pos;
        uint32_t faceCount = *(const uint32_t*)&data[pos];
        if (faceCount == 0 || faceCount > 200 || pos + 4 + faceCount * 12 > fileSize) break;

        // Read face headers
        struct FH { uint16_t animType; uint16_t code; uint32_t size; uint32_t animOff; };
        std::vector<FH> headers(faceCount);
        for (uint32_t i = 0; i < faceCount; i++) {
            size_t off = pos + 4 + i * 12;
            headers[i].animType = *(const uint16_t*)&data[off];
            headers[i].code     = *(const uint16_t*)&data[off+2];
            headers[i].size     = *(const uint32_t*)&data[off+4];
            headers[i].animOff  = *(const uint32_t*)&data[off+8];
        }

        size_t animBase = groupStart + 4; // base for anim_offset
        FaceGroup currentGroup;

        for (uint32_t i = 0; i < faceCount; i++) {
            auto &fh = headers[i];
            if (fh.animType != 0) continue; // skip full-anim faces
            // Track all face codes for group character matching
            currentGroup.allCodes.push_back(fh.code);
            if (seen.count(fh.code)) continue;

            size_t dataStart = animBase + fh.animOff;
            if (dataStart + 32 > fileSize) continue;

            // Read 8 uint32 pointers
            uint32_t ptrs[8];
            for (int p = 0; p < 8; p++)
                ptrs[p] = *(const uint32_t*)&data[dataStart + p*4];

            // Check if simple face: ptr[0] == 32 means palette is right after the 8 pointers
            if (ptrs[0] != 32) continue;

            size_t palOff = dataStart + ptrs[0];
            if (palOff + 512 > fileSize) continue;

            uint8_t pal[256][3];
            decodeFacePalette(&data[palOff], pal);

            // Decode base face (ptr[1])
            size_t baseOff = dataStart + ptrs[1];
            if (baseOff + 4 > fileSize) continue;
            int bw = data[baseOff+2], bh = data[baseOff+3];
            if (bw != 52 || bh != 89) continue; // must be standard face size
            if (baseOff + 4 + bw*bh > fileSize) continue;

            GameFace gf;
            gf.code = fh.code;
            FaceSprite baseSp = decodeFaceSprite(&data[baseOff], pal);
            gf.base = spriteToFaceImage(baseSp);

            // Decode eyes0 (ptr[2]) - open
            if (ptrs[2] != 0) {
                size_t off = dataStart + ptrs[2];
                if (off + 4 <= fileSize) {
                    int sw = data[off+2], sh = data[off+3];
                    if (off + 4 + sw*sh <= fileSize)
                        gf.eyes0 = decodeFaceSprite(&data[off], pal);
                }
            }
            // Decode eyes1 (ptr[3]) - blink
            if (ptrs[3] != 0) {
                size_t off = dataStart + ptrs[3];
                if (off + 4 <= fileSize) {
                    int sw = data[off+2], sh = data[off+3];
                    if (off + 4 + sw*sh <= fileSize)
                        gf.eyes1 = decodeFaceSprite(&data[off], pal);
                }
            }
            // Decode mouth0 (ptr[5]) - closed
            if (ptrs[5] != 0) {
                size_t off = dataStart + ptrs[5];
                if (off + 4 <= fileSize) {
                    int sw = data[off+2], sh = data[off+3];
                    if (off + 4 + sw*sh <= fileSize)
                        gf.mouth0 = decodeFaceSprite(&data[off], pal);
                }
            }
            // Decode mouth1 (ptr[6]) - open
            if (ptrs[6] != 0) {
                size_t off = dataStart + ptrs[6];
                if (off + 4 <= fileSize) {
                    int sw = data[off+2], sh = data[off+3];
                    if (off + 4 + sw*sh <= fileSize)
                        gf.mouth1 = decodeFaceSprite(&data[off], pal);
                }
            }

            // Add to current group (always, even if seen before in another group)
            currentGroup.faces.push_back(gf);

            // Add to flat list only if not seen (for mapping UI)
            if (!seen[fh.code]) {
                seen[fh.code] = true;
                g_gameFaces.push_back(std::move(gf));
            }
        }

        g_faceGroups.push_back(std::move(currentGroup));

        // Advance to next group: end = groupStart + 4 + last.animOff + last.size, aligned to 2048
        auto &last = headers[faceCount - 1];
        size_t groupEnd = animBase + last.animOff + last.size;
        if (groupEnd % 2048 != 0)
            groupEnd += 2048 - (groupEnd % 2048);
        if (groupEnd <= pos) break; // no progress
        pos = groupEnd;
    }

    fprintf(stderr, "FACE.DAT: extracted %zu faces in %zu groups\n",
            g_gameFaces.size(), g_faceGroups.size());
}

static bool parseFaceDatFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
    f.close();
    if (data.size() < 16) return false;
    parseFaceDat(data);
    return !g_gameFaces.empty();
}

// ── Face mapping file ──

static void loadFaceMapping(const std::string &path) {
    g_faceMapping.clear();
    g_primaryFace.clear();
    std::ifstream f(path);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string hexStr = line.substr(0, eq);
        std::string name = line.substr(eq + 1);
        while (!name.empty() && (name.back() == '\r' || name.back() == '\n' || name.back() == ' '))
            name.pop_back();
        // Check for primary marker '*'
        bool isPrimary = false;
        if (!name.empty() && name.back() == '*') {
            isPrimary = true;
            name.pop_back();
        }
        uint16_t code = (uint16_t)strtoul(hexStr.c_str(), nullptr, 16);
        if (code != 0 && !name.empty()) {
            g_faceMapping[code] = name;
            if (isPrimary || g_primaryFace.find(name) == g_primaryFace.end())
                g_primaryFace[name] = code;
        }
    }
    fprintf(stderr, "Loaded %zu face mappings from %s\n", g_faceMapping.size(), path.c_str());
}

static void saveFaceMapping(const std::string &path) {
    std::ofstream f(path);
    if (!f) {
        fprintf(stderr, "Failed to save face mapping to %s\n", path.c_str());
        return;
    }
    for (auto &[code, name] : g_faceMapping) {
        char buf[32];
        snprintf(buf, sizeof(buf), "0x%04x", code);
        bool isPrimary = false;
        auto pi = g_primaryFace.find(name);
        if (pi != g_primaryFace.end() && pi->second == code) isPrimary = true;
        f << buf << "=" << name << (isPrimary ? "*" : "") << "\n";
    }
    fprintf(stderr, "Saved %zu face mappings to %s\n", g_faceMapping.size(), path.c_str());
}

static std::string findFaceMappingFile(const std::string &inputPath) {
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        "face_mapping.txt",
        "faces/face_mapping.txt",
        dir + "/face_mapping.txt",
        dir + "/faces/face_mapping.txt",
    };
    for (auto &c : candidates) {
        if (access(c.c_str(), R_OK) == 0) return c;
    }
    return "";
}

static std::string findFaceDat(const std::string &inputPath) {
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        dir + "/FACE.DAT",
        dir + "/../MGS/FACE.DAT",
        "data/disc1/MGS/FACE.DAT",
        dir + "/../../data/disc1/MGS/FACE.DAT",
    };
    for (auto &c : candidates) {
        if (access(c.c_str(), R_OK) == 0) return c;
    }
    return "";
}

// Apply face mapping: populate g_faces from g_gameFaces + g_faceMapping
static void applyFaceMapping() {
    // First pass: set mapped names on all game faces
    for (auto &gf : g_gameFaces) {
        auto it = g_faceMapping.find(gf.code);
        if (it != g_faceMapping.end())
            gf.mappedName = it->second;
    }
    // Second pass: populate g_faces, preferring primary face codes
    for (auto &gf : g_gameFaces) {
        if (gf.mappedName.empty()) continue;
        auto pi = g_primaryFace.find(gf.mappedName);
        bool isPrimary = (pi != g_primaryFace.end() && pi->second == gf.code);
        if (g_faces.find(gf.mappedName) == g_faces.end() || isPrimary) {
            g_faces[gf.mappedName] = gf.base;
            g_activeFaceCode[gf.mappedName] = gf.code;
        }
    }
}

// Select the best face group for a conversation's character set
// Updates g_faces and g_activeFaceCode with the group's face variants
static void selectFaceGroup(const std::vector<std::string> &charas) {
    if (g_faceGroups.empty() || g_faceMapping.empty()) return;

    // Build character name sets for each group (using the mapping)
    int bestGroup = -1;
    int bestScore = -1;
    int bestExtras = 9999;
    for (int gi = 0; gi < (int)g_faceGroups.size(); gi++) {
        std::set<std::string> groupChars;
        for (auto code : g_faceGroups[gi].allCodes) {
            auto it = g_faceMapping.find(code);
            if (it != g_faceMapping.end()) groupChars.insert(it->second);
        }
        // Score: count how many of the conversation's characters are in this group
        int score = 0;
        for (auto &c : charas) {
            if (groupChars.count(c)) score++;
        }
        // Extra characters in group not in conversation (fewer = tighter match)
        int extras = (int)groupChars.size() - score;
        // Prefer: most matched characters, then fewest extra characters
        if (score > bestScore || (score == bestScore && extras < bestExtras)) {
            bestScore = score;
            bestExtras = extras;
            bestGroup = gi;
        }
    }

    if (bestGroup < 0) return;

    // Update g_faces and g_activeFaceCode from the selected group.
    // For each character: use the primary face if it exists in this group,
    // otherwise use the first face with mouth sprites (a "talking" face).
    std::set<std::string> updated;
    // First pass: set primary faces
    for (auto &gf : g_faceGroups[bestGroup].faces) {
        auto it = g_faceMapping.find(gf.code);
        if (it == g_faceMapping.end()) continue;
        auto pi = g_primaryFace.find(it->second);
        if (pi != g_primaryFace.end() && pi->second == gf.code) {
            g_faces[it->second] = gf.base;
            g_activeFaceCode[it->second] = gf.code;
            updated.insert(it->second);
        }
    }
    // Second pass: fill in characters that weren't set by primary,
    // preferring faces with mouth sprites
    for (auto &gf : g_faceGroups[bestGroup].faces) {
        auto it = g_faceMapping.find(gf.code);
        if (it == g_faceMapping.end() || updated.count(it->second)) continue;
        bool hasMouth = gf.mouth0.width > 0 || gf.mouth1.width > 0;
        bool alreadySet = g_activeFaceCode.count(it->second) > 0;
        if (!alreadySet || hasMouth) {
            g_faces[it->second] = gf.base;
            g_activeFaceCode[it->second] = gf.code;
            if (hasMouth) updated.insert(it->second);
        }
    }
}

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
        "faces",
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

// ── SDL2 globals ──

static SDL_Window   *g_window   = nullptr;
static SDL_Renderer *g_renderer = nullptr;
static std::map<std::string, SDL_Texture*> g_faceTextures;

static void initSDL() {
    SDL_Init(SDL_INIT_VIDEO);
    g_window = SDL_CreateWindow("MGS1 Voice Player",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        768, 576, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    g_renderer = SDL_CreateRenderer(g_window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
}

static void initFaceTextures() {
    for (auto &[name, img] : g_faces) {
        SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
            (void*)img.pixels.data(), img.width, img.height,
            24, img.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
        if (surf) {
            SDL_Texture *tex = SDL_CreateTextureFromSurface(g_renderer, surf);
            SDL_FreeSurface(surf);
            if (tex) {
                SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
                g_faceTextures[name] = tex;
            }
        }
    }
}

// Create mouth overlay textures (call after SDL init and applyFaceMapping)
static SDL_Texture* createOverlayTexture(const FaceSprite &sp) {
    if (sp.width <= 0 || sp.height <= 0 ||
        (int)sp.pixels.size() < sp.width * sp.height * 3) return nullptr;
    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
        (void*)sp.pixels.data(), sp.width, sp.height,
        24, sp.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
    if (!surf) return nullptr;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(g_renderer, surf);
    SDL_FreeSurface(surf);
    if (tex) SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
    return tex;
}

static void initMouthTextures() {
    for (auto &gf : g_gameFaces) {
        if (gf.mappedName.empty()) continue;
        uint16_t code = gf.code;

        // Mouth open (mouth[1] = wide open)
        if (auto *tex = createOverlayTexture(gf.mouth1)) {
            g_mouthOpenTextures[code] = tex;
            g_mouthOverlayInfo[code] = {gf.mouth1.x, gf.mouth1.y,
                                         gf.mouth1.width, gf.mouth1.height};
        }
        // Mouth closed (mouth[0] = slight open)
        if (auto *tex = createOverlayTexture(gf.mouth0))
            g_mouthClosedTextures[code] = tex;

        // Eye blink (eyes[1])
        if (auto *tex = createOverlayTexture(gf.eyes1)) {
            g_eyeBlinkTextures[code] = tex;
            g_eyeOverlayInfo[code] = {gf.eyes1.x, gf.eyes1.y,
                                       gf.eyes1.width, gf.eyes1.height};
        }
    }
}

static void cleanupSDL() {
    for (auto &[name, tex] : g_faceTextures) SDL_DestroyTexture(tex);
    g_faceTextures.clear();
    for (auto &[name, tex] : g_mouthOpenTextures) SDL_DestroyTexture(tex);
    g_mouthOpenTextures.clear();
    for (auto &[name, tex] : g_mouthClosedTextures) SDL_DestroyTexture(tex);
    g_mouthClosedTextures.clear();
    for (auto &[name, tex] : g_eyeBlinkTextures) SDL_DestroyTexture(tex);
    g_eyeBlinkTextures.clear();
    if (g_renderer) SDL_DestroyRenderer(g_renderer);
    if (g_window) SDL_DestroyWindow(g_window);
    SDL_Quit();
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

struct LipKeyframe {
    int timeMs;
    int durationMs;
    int level;      // 0=closed, 1=mouth[0], 2=mouth[1] (from AnimLips codes)
    int trackIndex; // which character track (1-based)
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
    std::vector<LipKeyframe> lipFramesLang1;
    std::vector<LipKeyframe> lipFramesLang2;
    std::vector<std::string> charas;
};

// Entry in a VOX.DAT archive index
struct BankEntry {
    size_t offset;
    size_t size;
    int sampleRate;
    int channels;
    int durationSec;  // estimated duration in seconds
    std::vector<std::string> charas;
    int numCaptionsLang1;
    int numCaptionsLang2;
    std::string firstCaption;
    std::vector<std::string> allCaptions;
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

struct LipsResult {
    std::vector<TrackChange> trackChanges;
    std::vector<LipKeyframe> lipFrames;
};

static LipsResult readLips(const std::vector<uint8_t> &data, int i, int &trackDuration, int sampleRate, std::vector<std::string> &charas) {
    auto lipsData = GetShort(data, i + 12);
    int lastTrackStartTime = 0;
    LipsResult result;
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
            result.lipFrames.push_back({getMSTime(trackDuration, sampleRate),
                                        getMSTime(time, sampleRate), 0, currentTrack});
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
            if (lastTrackStartTime == trackDuration && !result.trackChanges.empty())
                result.trackChanges.pop_back();
            result.trackChanges.push_back({
                currentTrack,
                getMSTime(lastTrackStartTime, sampleRate) - 500,
                getMSTime(trackDuration - lastTrackStartTime, sampleRate)
            });
            lastTrackStartTime = trackDuration;
            currentTrack = value;
        } break;
        case AnimCodes::AnimEyes:
            result.lipFrames.push_back({getMSTime(trackDuration, sampleRate),
                                        getMSTime(value, sampleRate), 0, currentTrack});
            trackDuration += value;
            break;
        case AnimCodes::AnimLips1:
            result.lipFrames.push_back({getMSTime(trackDuration, sampleRate),
                                        getMSTime(value, sampleRate), 1, currentTrack});
            trackDuration += value;
            break;
        case AnimCodes::AnimLips2:
        case AnimCodes::AnimLips3:
        case AnimCodes::AnimLips4:
            result.lipFrames.push_back({getMSTime(trackDuration, sampleRate),
                                        getMSTime(value, sampleRate), 2, currentTrack});
            trackDuration += value;
            break;
        default:
            break;
        }
    }
lips_end:
    result.trackChanges.push_back({
        currentTrack,
        getMSTime(lastTrackStartTime, sampleRate) - 500,
        getMSTime(trackDuration - lastTrackStartTime, sampleRate)
    });
    return result;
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
    std::vector<LipKeyframe> voiceLipFrames, radioLipFrames;
    int voiceTrackDur = 0, radioTrackDur = 0;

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
            auto res = readLips(data, i, voiceTrackDur, vox.sampleRate, vox.charas);
            voiceTrackChanges.insert(voiceTrackChanges.end(), res.trackChanges.begin(), res.trackChanges.end());
            voiceLipFrames.insert(voiceLipFrames.end(), res.lipFrames.begin(), res.lipFrames.end());
            auto caps = readCaptions(data, i, vox.sampleRate);
            voiceCaptions.insert(voiceCaptions.end(), caps.begin(), caps.end());
        } break;
        case VoxCodes::Lang2Captions: {
            auto res = readLips(data, i, radioTrackDur, vox.sampleRate, vox.charas);
            radioTrackChanges.insert(radioTrackChanges.end(), res.trackChanges.begin(), res.trackChanges.end());
            radioLipFrames.insert(radioLipFrames.end(), res.lipFrames.begin(), res.lipFrames.end());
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
    vox.lipFramesLang1 = radioLipFrames;
    vox.lipFramesLang2 = voiceLipFrames;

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
    entry.durationSec = 0;
    entry.numCaptionsLang1 = 0;
    entry.numCaptionsLang2 = 0;
    int vagBytes = 0; // total VAG audio data bytes

    for (size_t i = bankStart; i < bankEnd; ) {
        if (i + 2 >= data.size()) break;
        auto code = GetChar(data, i);
        auto size = GetShort(data, i + 1);
        if (size == 0) break;

        switch (code) {
        case VoxCodes::Sound:
            vagBytes += size - 4; // subtract header
            break;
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
                        // Prefer ASCII/English captions for preview (skip if mostly non-ASCII)
                        if (entry.firstCaption.empty() || entry.firstCaption[0] == '\\') {
                            bool isAscii = true;
                            for (size_t ci = 0; ci < std::min(text.size(), (size_t)10); ci++)
                                if ((unsigned char)text[ci] > 127) { isAscii = false; break; }
                            if (isAscii || entry.firstCaption.empty())
                                entry.firstCaption = text;
                        }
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
        case VoxCodes::End: {
            // Estimate duration from VAG data: 16 bytes -> 28 samples
            if (entry.sampleRate > 0 && vagBytes > 0) {
                int samples = (vagBytes / 16) * 28;
                if (entry.channels >= 2) samples /= 2; // stereo: bytes contain both channels
                entry.durationSec = samples / entry.sampleRate;
            }
            return entry;
        }
        default:
            break;
        }
        i += size;
    }
    if (entry.sampleRate > 0 && vagBytes > 0) {
        int samples = (vagBytes / 16) * 28;
        if (entry.channels >= 2) samples /= 2;
        entry.durationSec = samples / entry.sampleRate;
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
                                const std::string &caption, int scanlineY,
                                int bankIndex = -1,
                                int mouthFrame = 0, bool eyeBlink = false,
                                float openAnim = 1.0f, bool paused = false) {
    int realW, realH;
    SDL_GetWindowSize(window, &realW, &realH);

    // Clear entire window to black (letterbox bars)
    SDL_RenderSetViewport(renderer, NULL);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    // Compute 4:3 viewport that fits within the window
    int viewW, viewH, viewX, viewY;
    if (realW * 3 > realH * 4) {
        // Window is wider than 4:3 — pillarbox
        viewH = realH;
        viewW = realH * 4 / 3;
    } else {
        // Window is taller than 4:3 — letterbox
        viewW = realW;
        viewH = realW * 3 / 4;
    }
    viewX = (realW - viewW) / 2;
    viewY = (realH - viewH) / 2;
    SDL_Rect viewport = {viewX, viewY, viewW, viewH};
    SDL_RenderSetViewport(renderer, &viewport);

    int winW = viewW, winH = viewH;

    // Margins (like the original's dark border area)
    int marginX = winW / 12;
    int marginY = winH / 16;

    // Dark background
    SDL_SetRenderDrawColor(renderer, 6, 12, 6, 255);
    SDL_Rect bgRect = {0, 0, winW, winH};
    SDL_RenderFillRect(renderer, &bgRect);

    // Codec panel occupies upper ~58% of window (faces + freq display)
    int codecH = (int)(winH * 0.58);

    // Face sizing: fill codec area height with some padding
    int facePadY = 12;
    int border = 7;
    int faceH = codecH - facePadY * 2 - border * 2;
    int faceW = (int)(faceH * 52.0 / 89.0); // maintain aspect ratio
    int framedW = faceW + border * 2;
    int framedH = faceH + border * 2;

    // Determine which two faces to show:
    // Right side = SNAKE (always), Left side = current speaker (or first non-SNAKE)
    std::string rightFace = "SNAKE";
    std::string leftFace;

    // Find the active speaker's name
    std::string activeSpeaker;
    if (activeTrack >= 1 && activeTrack <= (int)vox.charas.size())
        activeSpeaker = vox.charas[activeTrack - 1];

    if (!activeSpeaker.empty() && activeSpeaker != "SNAKE" && faceTextures.count(activeSpeaker))
        leftFace = activeSpeaker;

    // Fallback: first non-SNAKE character
    if (leftFace.empty()) {
        for (auto &name : vox.charas) {
            if (name != "SNAKE" && faceTextures.count(name)) {
                leftFace = name;
                break;
            }
        }
    }

    // If there's only SNAKE, show just one face
    bool hasTwoFaces = !leftFace.empty() && faceTextures.count(rightFace);
    bool leftIsActive = (leftFace == activeSpeaker);
    bool rightIsActive = (rightFace == activeSpeaker);

    // Build the two face slots: [0]=left, [1]=right
    struct FaceSlot { std::string name; bool active; };
    std::vector<FaceSlot> slots;
    if (hasTwoFaces) {
        slots.push_back({leftFace, leftIsActive});
        slots.push_back({rightFace, rightIsActive});
    } else if (faceTextures.count(rightFace)) {
        slots.push_back({rightFace, rightIsActive});
    } else if (!leftFace.empty()) {
        slots.push_back({leftFace, leftIsActive});
    }

    int numSlots = (int)slots.size();

    // Center gap for frequency display
    int innerW = winW - marginX * 2;
    int centerGap = (numSlots >= 2) ? innerW - framedW * 2 : 0;

    // Face positions
    int faceBaseX = marginX;
    int faceBaseY = marginY + facePadY;

    // Draw faces
    for (int fi = 0; fi < numSlots; fi++) {
        auto it = faceTextures.find(slots[fi].name);
        if (it == faceTextures.end()) continue;

        bool isActive = slots[fi].active;
        int fx = (fi == 0) ? faceBaseX : faceBaseX + framedW + centerGap;
        int fy = faceBaseY;

        // Codec open animation: clip face height, center vertically
        int visH = (int)(faceH * openAnim);
        if (visH < 1 && openAnim > 0) visH = 1;
        int visOffY = (faceH - visH) / 2;

        // Double-border frame (always full size for the border effect)
        uint8_t br = isActive ? 50 : 25, bg = isActive ? 130 : 55, bb = isActive ? 70 : 30;
        sdlDrawDoubleBorder(renderer, fx, fy, framedW, framedH, br, bg, bb);

        // Face fill background (full area, dark)
        SDL_SetRenderDrawColor(renderer, 4, 10, 4, 255);
        SDL_Rect fillRect = {fx + border, fy + border, faceW, faceH};
        SDL_RenderFillRect(renderer, &fillRect);

        if (visH <= 0) continue; // face not yet visible

        // Face texture (clipped to visible portion)
        // Source rect: vertical slice of the texture
        int srcY = (int)(visOffY * 89.0 / faceH);
        int srcH = (int)(visH * 89.0 / faceH);
        if (srcH < 1) srcH = 1;
        SDL_Rect src = {0, srcY, 52, srcH};
        SDL_Rect dst = {fx + border, fy + border + visOffY, faceW, visH};
        SDL_Texture *tex = it->second;
        if (isActive)
            SDL_SetTextureColorMod(tex, 140, 255, 190);
        else
            SDL_SetTextureColorMod(tex, 55, 65, 55);
        SDL_RenderCopy(renderer, tex, &src, &dst);

        // Look up the face code for this character (for per-variant mouth/eye sprites)
        uint16_t faceCode = 0;
        {
            auto fc = g_activeFaceCode.find(slots[fi].name);
            if (fc != g_activeFaceCode.end()) faceCode = fc->second;
        }

        // Mouth overlay (lip-sync): mouthFrame 0=base, 1=mouth[0], 2=mouth[1]
        if (faceCode > 0) {
            double faceScale = (double)faceH / 89.0;
            int activeMouth = isActive ? mouthFrame : 0;
            SDL_Texture *mtex = nullptr;
            if (activeMouth == 1) {
                auto it2 = g_mouthClosedTextures.find(faceCode);
                if (it2 != g_mouthClosedTextures.end()) mtex = it2->second;
            } else if (activeMouth >= 2) {
                auto it2 = g_mouthOpenTextures.find(faceCode);
                if (it2 != g_mouthOpenTextures.end()) mtex = it2->second;
            }
            if (mtex) {
                auto mi = g_mouthOverlayInfo.find(faceCode);
                if (mi != g_mouthOverlayInfo.end()) {
                    int mx = fx + border + (int)(mi->second.x * faceScale);
                    int my = fy + border + (int)(mi->second.y * faceScale);
                    int mw = (int)(mi->second.width * faceScale);
                    int mh = (int)(mi->second.height * faceScale);
                    if (isActive)
                        SDL_SetTextureColorMod(mtex, 140, 255, 190);
                    else
                        SDL_SetTextureColorMod(mtex, 55, 65, 55);
                    SDL_Rect mdst = {mx, my, mw, mh};
                    SDL_RenderCopy(renderer, mtex, NULL, &mdst);
                }
            }
        }

        // Eye blink overlay
        if (eyeBlink && isActive && faceCode > 0) {
            double faceScale = (double)faceH / 89.0;
            auto it2 = g_eyeBlinkTextures.find(faceCode);
            auto ei = g_eyeOverlayInfo.find(faceCode);
            if (it2 != g_eyeBlinkTextures.end() && ei != g_eyeOverlayInfo.end()) {
                int ex = fx + border + (int)(ei->second.x * faceScale);
                int ey = fy + border + (int)(ei->second.y * faceScale);
                int ew = (int)(ei->second.width * faceScale);
                int eh = (int)(ei->second.height * faceScale);
                SDL_Texture *etex = it2->second;
                SDL_SetTextureColorMod(etex, 140, 255, 190);
                SDL_Rect edst = {ex, ey, ew, eh};
                SDL_RenderCopy(renderer, etex, NULL, &edst);
            }
        }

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
    if (numSlots >= 2 && centerGap > 40) {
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

        // Codec frequency based on characters in conversation
        // Canonical MGS1 frequencies:
        // 140.85 = Campbell, 140.96 = Meyling, 141.12 = Otacon
        // 140.15 = Miller, 141.80 = Nastasha, 140.48 = Naomi
        // 141.52 = Deepthroat/Informer, 140.25 = Meryl
        auto getFreq = [&]() -> const char* {
            for (auto &name : vox.charas) {
                if (name == "CAMPBELL") return "140.85";
                if (name == "MEYLING") return "140.96";
                if (name == "OTACON") return "141.12";
                if (name == "MILLER") return "140.15";
                if (name == "NASTASHA") return "141.80";
                if (name == "NAOMI") return "140.48";
                if (name == "MERYL") return "140.25";
                if (name == "WOLF") return "140.48";
                if (name == "NINJA") return "140.85";
                if (name == "JIMHOUSEMA") return "141.52";
                if (name == "LIQUID") return "140.85";
            }
            return "140.85";
        };
        char freqStr[16];
        snprintf(freqStr, sizeof(freqStr), "%s", getFreq());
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

    // Bottom bar: progress + time + bank number
    {
        int barY = winH - 16;
        int barX = marginX;
        int barW = winW - marginX * 2;

        // Progress bar background
        SDL_SetRenderDrawColor(renderer, 20, 40, 25, 255);
        SDL_Rect barBg = {barX, barY, barW, 4};
        SDL_RenderFillRect(renderer, &barBg);

        // Progress bar fill
        int filled = totalMs > 0 ? (int)((double)posMs / totalMs * barW) : 0;
        SDL_SetRenderDrawColor(renderer, 70, 180, 100, 255);
        SDL_Rect barFill = {barX, barY, filled, 4};
        SDL_RenderFillRect(renderer, &barFill);

        // Time label (left)
        char timeBuf[32];
        snprintf(timeBuf, sizeof(timeBuf), "%d:%02d / %d:%02d",
                 posMs / 60000, (posMs / 1000) % 60,
                 totalMs / 60000, (totalMs / 1000) % 60);
        sdlDrawText(renderer, barX, barY - 12, timeBuf, {50, 100, 60, 255}, 1);

        // Pause indicator
        if (paused) {
            sdlDrawText(renderer, barX + barW / 2 - 24, barY - 12, "PAUSED", {200, 200, 80, 255}, 1);
        }

        // Bank number (right)
        if (bankIndex >= 0) {
            char bankLabel[32];
            snprintf(bankLabel, sizeof(bankLabel), "Bank %d", bankIndex);
            int labelW = sdlTextWidth(bankLabel, 1);
            sdlDrawText(renderer, barX + barW - labelW, barY - 12, bankLabel, {50, 100, 60, 255}, 1);
        }
    }

    SDL_RenderSetViewport(renderer, NULL);
    SDL_RenderPresent(renderer);
}

// ── Playback ──

static std::atomic<bool> g_running{true};
static std::atomic<bool> g_stopPlayback{false};

static void signalHandler(int) {
    g_running = false;
    g_stopPlayback = true;
}

// Returns: 0=finished naturally, 1=user quit, 2=user stopped (ESC/Q)
static int playVox(VoxData &vox, bool useLang1, bool useLang2, int bankIndex = -1) {
    bool pickLang1 = useLang1 || (!useLang2 && vox.captionsLang1.size() >= vox.captionsLang2.size());
    auto &captions = pickLang1 ? vox.captionsLang1 : vox.captionsLang2;
    auto &trackChanges = pickLang1 ? vox.trackChangesLang1 : vox.trackChangesLang2;
    auto &lipFrames = pickLang1 ? vox.lipFramesLang1 : vox.lipFramesLang2;

    // Select best face group for this conversation's characters and refresh textures
    if (!g_faceGroups.empty()) {
        selectFaceGroup(vox.charas);
        // Refresh SDL face textures with the new face images
        for (auto &[name, tex] : g_faceTextures) SDL_DestroyTexture(tex);
        g_faceTextures.clear();
        initFaceTextures();
        // Refresh mouth/eye overlay textures
        for (auto &[code, tex] : g_mouthOpenTextures) SDL_DestroyTexture(tex);
        g_mouthOpenTextures.clear();
        for (auto &[code, tex] : g_mouthClosedTextures) SDL_DestroyTexture(tex);
        g_mouthClosedTextures.clear();
        for (auto &[code, tex] : g_eyeBlinkTextures) SDL_DestroyTexture(tex);
        g_eyeBlinkTextures.clear();
        g_mouthOverlayInfo.clear();
        g_eyeOverlayInfo.clear();
        initMouthTextures();
    }

    // Init audio
    ma_decoder decoder;
    ma_decoder_config decoderConfig = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_result result = ma_decoder_init_memory(vox.wavData.data(), vox.wavData.size(), &decoderConfig, &decoder);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to init audio decoder: %d\n", result);
        return 1;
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
        return 1;
    }

    result = ma_device_start(&device);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "Failed to start audio device: %d\n", result);
        ma_device_uninit(&device);
        ma_decoder_uninit(&decoder);
        return 1;
    }

    ma_uint64 totalFrames;
    ma_decoder_get_length_in_pcm_frames(&decoder, &totalFrames);
    int totalMs = (int)((double)totalFrames / decoder.outputSampleRate * 1000);

    int scanlineY = 0;
    float openAnim = 0.0f; // 0=closed, 1=fully open
    bool paused = false;
    g_stopPlayback = false;
    int stableTrack = -1;     // debounced active track for face display
    int pendingTrack = -1;    // candidate track waiting to stabilize
    int pendingStartMs = 0;   // when the candidate track started
    const int debounceMs = 200;

    while (g_running && !g_stopPlayback) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) g_stopPlayback = true;
            if (ev.type == SDL_KEYDOWN) {
                auto sym = ev.key.keysym.sym;
                if (sym == SDLK_q || sym == SDLK_ESCAPE)
                    g_stopPlayback = true;
                else if (sym == SDLK_SPACE) {
                    paused = !paused;
                    if (paused)
                        ma_device_stop(&device);
                    else
                        ma_device_start(&device);
                }
                else if (sym == SDLK_RIGHT || sym == SDLK_n) {
                    // Skip to next caption, or skip to end if on last caption
                    ma_uint64 cur;
                    ma_decoder_get_cursor_in_pcm_frames(&decoder, &cur);
                    int nowMs = (int)((double)cur / decoder.outputSampleRate * 1000);
                    bool found = false;
                    for (auto &c : captions) {
                        if (c.timeMs > nowMs + 100) {
                            ma_uint64 target = (ma_uint64)((double)c.timeMs / 1000.0 * decoder.outputSampleRate);
                            ma_decoder_seek_to_pcm_frame(&decoder, target);
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        // Past last caption — skip to end to trigger auto-advance
                        ma_decoder_seek_to_pcm_frame(&decoder, totalFrames);
                    }
                } else if (sym == SDLK_LEFT) {
                    // Go back to previous caption
                    ma_uint64 cur;
                    ma_decoder_get_cursor_in_pcm_frames(&decoder, &cur);
                    int nowMs = (int)((double)cur / decoder.outputSampleRate * 1000);
                    int prevTime = 0;
                    for (auto &c : captions) {
                        if (c.timeMs >= nowMs - 200) break;
                        prevTime = c.timeMs;
                    }
                    ma_uint64 target = (ma_uint64)((double)prevTime / 1000.0 * decoder.outputSampleRate);
                    ma_decoder_seek_to_pcm_frame(&decoder, target);
                }
            }
        }
        if (g_stopPlayback) break;

        // Playback position
        ma_uint64 cursor;
        ma_decoder_get_cursor_in_pcm_frames(&decoder, &cursor);
        int posMs = (int)((double)cursor / decoder.outputSampleRate * 1000);
        if (posMs >= totalMs) break;

        // Find active track: last track change that started before current time
        int activeTrack = -1;
        for (auto &tc : trackChanges) {
            if (posMs >= tc.timeMs)
                activeTrack = tc.index;
        }

        // Debounce face switching: only switch if speaker holds for 200ms
        if (activeTrack != pendingTrack) {
            pendingTrack = activeTrack;
            pendingStartMs = posMs;
        }
        if (pendingTrack != stableTrack && posMs - pendingStartMs >= debounceMs) {
            stableTrack = pendingTrack;
        }

        std::string caption;
        for (auto &c : captions) {
            if (posMs >= c.timeMs && posMs <= c.timeMs + c.durationMs) {
                caption = c.text;
                break;
            }
        }

        // Look up current lip frame for the active speaker (0=closed, 1=mouth[0], 2=mouth[1])
        int mouthFrame = 0;
        for (auto &lk : lipFrames) {
            if (lk.trackIndex == activeTrack &&
                posMs >= lk.timeMs && posMs < lk.timeMs + lk.durationMs) {
                mouthFrame = lk.level;
                break;
            }
        }

        // Eye blink: periodic, 6-frame cycle (~200ms per cycle at 30fps)
        // Random blink every 2-5 seconds
        static int blinkTimer = 0;
        static int blinkFrame = 0;
        static int nextBlinkAt = 60 + rand() % 90; // frames until next blink
        bool eyeBlink = false;
        blinkTimer++;
        if (blinkFrame > 0) {
            blinkFrame++;
            // Blink lasts 6 frames: open→closed→closed→closed→closed→open
            eyeBlink = (blinkFrame >= 2 && blinkFrame <= 5);
            if (blinkFrame > 6) blinkFrame = 0;
        } else if (blinkTimer >= nextBlinkAt) {
            blinkFrame = 1;
            blinkTimer = 0;
            nextBlinkAt = 60 + rand() % 90;
        }

        // Codec open animation (~11 frames like original, ~0.36s at 30fps)
        if (openAnim < 1.0f) openAnim += 0.09f;
        if (openAnim > 1.0f) openAnim = 1.0f;

        sdlRenderCodecFrame(g_renderer, g_window, vox, g_faceTextures,
                            stableTrack, posMs, totalMs, caption, scanlineY, bankIndex,
                            mouthFrame, eyeBlink, openAnim, paused);
        scanlineY += 2;

        std::this_thread::sleep_for(std::chrono::milliseconds(33)); // ~30fps
    }

    bool userStopped = g_stopPlayback;
    ma_device_uninit(&device);
    ma_decoder_uninit(&decoder);
    return userStopped ? 2 : 0;
}

// ── Search ──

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

// ── SDL archive browser ──

static void sdlBrowser(const std::string &title, const std::vector<uint8_t> &fileData,
                       const std::vector<BankEntry> &banks, bool useLang1, bool useLang2) {
    int selected = 0;
    int scrollOffset = 0;
    int pageSize = 35; // will be recalculated from window size
    std::string searchQuery;
    std::vector<int> filteredIndices; // empty = show all
    bool searching = false;

    auto getViewSize = [&]() -> int {
        return filteredIndices.empty() ? (int)banks.size() : (int)filteredIndices.size();
    };
    auto getBankIndex = [&](int viewIdx) -> int {
        return filteredIndices.empty() ? viewIdx : filteredIndices[viewIdx];
    };

    SDL_StartTextInput();

    while (g_running) {
        int viewSize = getViewSize();

        // ── Event handling ──
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                g_running = false;
                break;
            }
            if (searching) {
                if (ev.type == SDL_KEYDOWN) {
                    if (ev.key.keysym.sym == SDLK_ESCAPE) {
                        searching = false;
                        searchQuery.clear();
                        filteredIndices.clear();
                        selected = 0;
                        scrollOffset = 0;
                    } else if (ev.key.keysym.sym == SDLK_RETURN) {
                        searching = false;
                        if (!searchQuery.empty()) {
                            filteredIndices = searchBanks(banks, searchQuery);
                            selected = 0;
                            scrollOffset = 0;
                        }
                    } else if (ev.key.keysym.sym == SDLK_BACKSPACE) {
                        if (!searchQuery.empty()) {
                            searchQuery.pop_back();
                            if (searchQuery.empty()) {
                                filteredIndices.clear();
                            } else {
                                filteredIndices = searchBanks(banks, searchQuery);
                            }
                            selected = 0;
                            scrollOffset = 0;
                        }
                    }
                } else if (ev.type == SDL_TEXTINPUT) {
                    searchQuery += ev.text.text;
                    filteredIndices = searchBanks(banks, searchQuery);
                    selected = 0;
                    scrollOffset = 0;
                }
            } else {
                if (ev.type == SDL_KEYDOWN) {
                    auto sc = ev.key.keysym.scancode;
                    auto sym = ev.key.keysym.sym;
                    if (sym == SDLK_q) {
                        g_running = false;
                    } else if (sym == SDLK_SLASH) {
                        searching = true;
                        searchQuery.clear();
                        filteredIndices.clear();
                        selected = 0;
                        scrollOffset = 0;
                    } else if (sym == SDLK_ESCAPE) {
                        if (!searchQuery.empty()) {
                            searchQuery.clear();
                            filteredIndices.clear();
                            selected = 0;
                            scrollOffset = 0;
                        } else {
                            g_running = false;
                        }
                    } else if (sc == SDL_SCANCODE_UP || sym == SDLK_k) {
                        if (selected > 0) selected--;
                        if (selected < scrollOffset) scrollOffset = selected;
                    } else if (sc == SDL_SCANCODE_DOWN || sym == SDLK_j) {
                        if (selected < viewSize - 1) selected++;
                        if (selected >= scrollOffset + pageSize)
                            scrollOffset = selected - pageSize + 1;
                    } else if (sc == SDL_SCANCODE_PAGEUP || sc == SDL_SCANCODE_LEFT) {
                        selected = std::max(0, selected - pageSize);
                        scrollOffset = std::max(0, scrollOffset - pageSize);
                        if (selected < scrollOffset) scrollOffset = selected;
                    } else if (sc == SDL_SCANCODE_PAGEDOWN || sc == SDL_SCANCODE_RIGHT) {
                        selected = std::min(viewSize - 1, selected + pageSize);
                        if (selected >= scrollOffset + pageSize)
                            scrollOffset = selected - pageSize + 1;
                    } else if (sym == SDLK_HOME) {
                        selected = 0;
                        scrollOffset = 0;
                    } else if (sym == SDLK_END) {
                        selected = std::max(0, viewSize - 1);
                        scrollOffset = std::max(0, viewSize - pageSize);
                    } else if (sym == SDLK_RETURN) {
                        // Play from selected bank, auto-advance to next
                        while (viewSize > 0 && g_running) {
                            int bi = getBankIndex(selected);
                            auto &b = banks[bi];
                            std::vector<uint8_t> bankData(fileData.begin() + b.offset,
                                                          fileData.begin() + b.offset + b.size);
                            VoxData vox;
                            char bankName[32];
                            snprintf(bankName, sizeof(bankName), "bank_%d.vox", bi);

                            int ret = 1;
                            if (parseVoxBuffer(bankData, bankName, vox)) {
                                ret = playVox(vox, useLang1, useLang2, bi);
                            }
                            g_stopPlayback = false;
                            if (ret != 0) break; // user stopped or error
                            // Auto-advance to next bank
                            if (selected < viewSize - 1) {
                                selected++;
                                if (selected >= scrollOffset + pageSize)
                                    scrollOffset = selected - pageSize + 1;
                            } else {
                                break; // end of list
                            }
                        }
                    }
                }
            }
        }
        if (!g_running) break;

        // ── Render ──
        int winW, winH;
        SDL_GetWindowSize(g_window, &winW, &winH);

        SDL_SetRenderDrawColor(g_renderer, 6, 12, 6, 255);
        SDL_RenderClear(g_renderer);

        int marginX = 20;
        int marginY = 12;
        int titleScale = 2;
        int listScale = 1;
        int titleLineH = 8 * titleScale + 6;
        int listLineH = 8 * listScale + 5;  // 13px per row
        int listCharW = 8 * listScale;

        SDL_Color greenBright = {80, 200, 120, 255};
        SDL_Color greenDim    = {40, 100, 55, 255};
        SDL_Color greenActive = {100, 240, 150, 255};
        SDL_Color white       = {200, 220, 205, 255};
        SDL_Color dimGray     = {90, 105, 90, 255};

        // Title (larger)
        char titleBuf[256];
        if (searchQuery.empty()) {
            snprintf(titleBuf, sizeof(titleBuf), "MGS1 Voice Player -- %s (%zu conversations)",
                     title.c_str(), banks.size());
        } else {
            snprintf(titleBuf, sizeof(titleBuf), "Search: %s (%d matches)",
                     searchQuery.c_str(), viewSize);
        }
        sdlDrawText(g_renderer, marginX, marginY, titleBuf, greenBright, titleScale);

        // Divider
        int divY = marginY + titleLineH + 2;
        SDL_SetRenderDrawColor(g_renderer, 25, 60, 35, 255);
        SDL_Rect divider = {marginX, divY, winW - marginX * 2, 1};
        SDL_RenderFillRect(g_renderer, &divider);

        // Column layout (using list scale)
        int headerY = divY + 6;
        int colBank    = marginX;
        int colDur     = marginX + 6 * listCharW;
        int colChara   = marginX + 12 * listCharW;
        int colCaption = marginX + 34 * listCharW;
        int maxCharaChars = 20;
        int maxCaptionChars = (winW - colCaption - marginX) / listCharW;

        sdlDrawText(g_renderer, colBank, headerY, "BANK", greenDim, listScale);
        sdlDrawText(g_renderer, colDur, headerY, "TIME", greenDim, listScale);
        sdlDrawText(g_renderer, colChara, headerY, "CHARACTERS", greenDim, listScale);
        sdlDrawText(g_renderer, colCaption, headerY, "CAPTION", greenDim, listScale);

        // Separator line under header
        int sepY = headerY + 8 * listScale + 3;
        SDL_SetRenderDrawColor(g_renderer, 20, 45, 28, 255);
        SDL_Rect sep = {marginX, sepY, winW - marginX * 2, 1};
        SDL_RenderFillRect(g_renderer, &sep);

        // Calculate how many items fit
        int listY = sepY + 4;
        int footerH = 40;
        int availH = winH - listY - footerH;
        int visibleItems = std::max(1, availH / listLineH);
        pageSize = visibleItems;

        int end = std::min(viewSize, scrollOffset + visibleItems);

        for (int vi = scrollOffset; vi < end; vi++) {
            int bi = getBankIndex(vi);
            auto &b = banks[bi];
            int y = listY + (vi - scrollOffset) * listLineH;

            // Selected highlight
            if (vi == selected) {
                SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(g_renderer, 30, 100, 50, 100);
                SDL_Rect hlRect = {marginX - 2, y - 1, winW - marginX * 2 + 4, listLineH};
                SDL_RenderFillRect(g_renderer, &hlRect);
                SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_NONE);
            }

            SDL_Color textCol = (vi == selected) ? greenActive : white;
            SDL_Color capCol  = (vi == selected) ? greenBright : dimGray;

            // Bank number
            char numBuf[16];
            snprintf(numBuf, sizeof(numBuf), "%d", bi);
            sdlDrawText(g_renderer, colBank, y, numBuf, capCol, listScale);

            // Duration
            char durBuf[16];
            if (b.durationSec >= 60)
                snprintf(durBuf, sizeof(durBuf), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
            else
                snprintf(durBuf, sizeof(durBuf), "0:%02d", b.durationSec);
            sdlDrawText(g_renderer, colDur, y, durBuf, capCol, listScale);

            // Characters
            std::string charaStr;
            for (size_t c = 0; c < b.charas.size(); c++) {
                if (c > 0) charaStr += ", ";
                charaStr += b.charas[c];
            }
            if ((int)charaStr.length() > maxCharaChars)
                charaStr = charaStr.substr(0, maxCharaChars - 2) + "..";
            if (charaStr.empty()) charaStr = "-";
            sdlDrawText(g_renderer, colChara, y, charaStr.c_str(), textCol, listScale);

            // Caption preview - skip non-ASCII garbage
            std::string preview = b.firstCaption;
            for (auto &ch : preview) if (ch == '\n') ch = ' ';
            // Strip leading/trailing whitespace
            while (!preview.empty() && preview[0] == ' ') preview.erase(0, 1);
            if ((int)preview.length() > maxCaptionChars - 1)
                preview = preview.substr(0, maxCaptionChars - 3) + "...";
            sdlDrawText(g_renderer, colCaption, y, preview.c_str(), capCol, listScale);
        }

        // Footer divider
        int footerDivY = winH - footerH;
        SDL_SetRenderDrawColor(g_renderer, 25, 60, 35, 255);
        SDL_Rect footerDiv = {marginX, footerDivY, winW - marginX * 2, 1};
        SDL_RenderFillRect(g_renderer, &footerDiv);

        // Footer
        int footerY = footerDivY + 6;
        if (searching) {
            char searchBuf[256];
            snprintf(searchBuf, sizeof(searchBuf), "Search: %s_", searchQuery.c_str());
            sdlDrawText(g_renderer, marginX, footerY, searchBuf, greenActive, listScale);
            sdlDrawText(g_renderer, marginX, footerY + listLineH,
                        "Type to search   ENTER Confirm   ESC Cancel", dimGray, listScale);
        } else {
            sdlDrawText(g_renderer, marginX, footerY,
                        "UP/DOWN Navigate   ENTER Play   / Search   Q Quit", greenDim, listScale);
            if (viewSize > 0) {
                char posBuf[64];
                snprintf(posBuf, sizeof(posBuf), "%d-%d of %d",
                         scrollOffset + 1, end, viewSize);
                int posW = sdlTextWidth(posBuf, listScale);
                sdlDrawText(g_renderer, winW - marginX - posW, footerY, posBuf, dimGray, listScale);
            }
        }

        SDL_RenderPresent(g_renderer);
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }

    SDL_StopTextInput();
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

// ── Face mapper mode ──

static void sdlFaceMapper() {
    const char* charNames[] = {
        "SNAKE","CAMPBELL","NAOMI","MEYLING","NASTASHA",
        "OTACON","MERYL","NINJA","MILLER","WOLF",
        "NOISY","JIMHOUSEMA","LIQUID"
    };
    int numChars = 13;

    if (g_gameFaces.empty()) {
        fprintf(stderr, "No faces extracted from FACE.DAT\n");
        return;
    }

    // Create textures for all game faces
    struct FaceEntry {
        uint16_t code;
        SDL_Texture *tex;
        int w, h;
        std::string mappedName;
    };
    std::vector<FaceEntry> entries;
    for (auto &gf : g_gameFaces) {
        SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
            (void*)gf.base.pixels.data(), gf.base.width, gf.base.height,
            24, gf.base.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
        if (!surf) continue;
        SDL_Texture *tex = SDL_CreateTextureFromSurface(g_renderer, surf);
        SDL_FreeSurface(surf);
        if (!tex) continue;
        SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
        FaceEntry fe;
        fe.code = gf.code;
        fe.tex = tex;
        fe.w = gf.base.width;
        fe.h = gf.base.height;
        auto it = g_faceMapping.find(gf.code);
        if (it != g_faceMapping.end()) fe.mappedName = it->second;
        entries.push_back(fe);
    }

    int selectedFace = -1;
    int scrollPage = 0;

    bool running = true;
    while (running && g_running) {
        // Layout calculation (needed for both input and render)
        int winW, winH;
        SDL_GetWindowSize(g_window, &winW, &winH);
        int cols = 8;
        int pad = 8;
        int headerH = 20;
        int footerH = 60;
        int thumbW = (winW - pad * (cols + 1)) / cols;
        int thumbH = (int)(thumbW * 89.0 / 52.0);
        int cellH = thumbH + 22 + pad;
        int gridH = winH - headerH - footerH;
        int rows = std::max(1, gridH / cellH);
        int perPage = rows * cols;
        int totalPages = ((int)entries.size() + perPage - 1) / perPage;
        int pageStart = scrollPage * perPage;
        int pageEnd = std::min((int)entries.size(), pageStart + perPage);

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) { running = false; g_running = false; break; }
            if (ev.type == SDL_KEYDOWN) {
                auto sym = ev.key.keysym.sym;
                auto sc = ev.key.keysym.scancode;
                if (sym == SDLK_q) { running = false; break; }
                if (sym == SDLK_s) {
                    saveFaceMapping("face_mapping.txt");
                    fprintf(stderr, "Saved face_mapping.txt\n");
                }
                // Page navigation
                if (sc == SDL_SCANCODE_RIGHT || sc == SDL_SCANCODE_PAGEDOWN) {
                    if (scrollPage < totalPages - 1) scrollPage++;
                }
                if (sc == SDL_SCANCODE_LEFT || sc == SDL_SCANCODE_PAGEUP) {
                    if (scrollPage > 0) scrollPage--;
                }

                // Assign character
                int charIdx = -1;
                if (sym >= SDLK_1 && sym <= SDLK_9) charIdx = sym - SDLK_1;
                else if (sym == SDLK_0) charIdx = 9;
                else if (sym == SDLK_a) charIdx = 10;
                else if (sym == SDLK_b) charIdx = 11;
                else if (sym == SDLK_c) charIdx = 12;

                if (charIdx >= 0 && charIdx < numChars && selectedFace >= 0 && selectedFace < (int)entries.size()) {
                    uint16_t code = entries[selectedFace].code;
                    std::string name = charNames[charIdx];
                    g_faceMapping[code] = name;
                    entries[selectedFace].mappedName = name;
                    for (auto &gf : g_gameFaces) {
                        if (gf.code == code) { gf.mappedName = name; break; }
                    }
                    fprintf(stderr, "Mapped 0x%04x -> %s\n", code, name.c_str());
                }
                if (sym == SDLK_u && selectedFace >= 0 && selectedFace < (int)entries.size()) {
                    uint16_t code = entries[selectedFace].code;
                    g_faceMapping.erase(code);
                    entries[selectedFace].mappedName.clear();
                    for (auto &gf : g_gameFaces) {
                        if (gf.code == code) { gf.mappedName.clear(); break; }
                    }
                }
            }
            if (ev.type == SDL_MOUSEBUTTONDOWN) {
                int mx = ev.button.x, my = ev.button.y;
                bool isRightClick = (ev.button.button == SDL_BUTTON_RIGHT);
                for (int i = pageStart; i < pageEnd; i++) {
                    int vi = i - pageStart;
                    int col = vi % cols;
                    int row = vi / cols;
                    int fx = pad + col * (thumbW + pad);
                    int fy = headerH + row * cellH;
                    if (mx >= fx && mx < fx + thumbW && my >= fy && my < fy + thumbH) {
                        if (isRightClick && !entries[i].mappedName.empty()) {
                            // Right-click: set as primary face for this character
                            g_primaryFace[entries[i].mappedName] = entries[i].code;
                            fprintf(stderr, "Set 0x%04x as primary for %s\n",
                                    entries[i].code, entries[i].mappedName.c_str());
                        } else {
                            selectedFace = i;
                        }
                        break;
                    }
                }
            }
        }
        if (!running) break;

        // Render
        SDL_SetRenderDrawColor(g_renderer, 6, 12, 6, 255);
        SDL_RenderClear(g_renderer);

        // Title with page info
        char titleBuf[128];
        snprintf(titleBuf, sizeof(titleBuf),
                 "FACE MAPPER  --  Page %d/%d (%zu faces)  [Left/Right to page]",
                 scrollPage + 1, totalPages, entries.size());
        sdlDrawText(g_renderer, pad, 4, titleBuf, {80, 200, 120, 255}, 1);

        // Draw face grid (current page only)
        for (int i = pageStart; i < pageEnd; i++) {
            int vi = i - pageStart;
            int col = vi % cols;
            int row = vi / cols;
            int fx = pad + col * (thumbW + pad);
            int fy = headerH + row * cellH;

            // Selection highlight
            if (i == selectedFace) {
                SDL_SetRenderDrawColor(g_renderer, 50, 150, 80, 255);
                SDL_Rect sel = {fx - 2, fy - 2, thumbW + 4, thumbH + 4};
                SDL_RenderDrawRect(g_renderer, &sel);
                SDL_Rect sel2 = {fx - 1, fy - 1, thumbW + 2, thumbH + 2};
                SDL_RenderDrawRect(g_renderer, &sel2);
            }

            // Face texture
            SDL_Rect dst = {fx, fy, thumbW, thumbH};
            SDL_SetTextureColorMod(entries[i].tex, 140, 255, 190);
            SDL_RenderCopy(g_renderer, entries[i].tex, NULL, &dst);

            // Code label
            char codeBuf[16];
            snprintf(codeBuf, sizeof(codeBuf), "0x%04x", entries[i].code);
            sdlDrawText(g_renderer, fx, fy + thumbH + 2, codeBuf, {50, 100, 60, 255}, 1);

            // Mapped name + primary marker
            if (!entries[i].mappedName.empty()) {
                bool isPrimary = false;
                auto pi = g_primaryFace.find(entries[i].mappedName);
                if (pi != g_primaryFace.end() && pi->second == entries[i].code)
                    isPrimary = true;
                std::string label = entries[i].mappedName;
                if (isPrimary) label += " *";
                SDL_Color labelCol = isPrimary ? SDL_Color{255, 220, 50, 255} : SDL_Color{50, 220, 80, 255};
                sdlDrawText(g_renderer, fx, fy + thumbH + 12, label.c_str(), labelCol, 1);
            }
        }

        // Footer
        int helpY = winH - footerH + 4;
        SDL_SetRenderDrawColor(g_renderer, 25, 50, 30, 255);
        SDL_Rect divider = {pad, helpY - 6, winW - pad * 2, 1};
        SDL_RenderFillRect(g_renderer, &divider);

        sdlDrawText(g_renderer, pad, helpY,
                    "1=SNAKE 2=CAMPBELL 3=NAOMI 4=MEYLING 5=NASTASHA 6=OTACON 7=MERYL",
                    {60, 140, 80, 255}, 1);
        sdlDrawText(g_renderer, pad, helpY + 12,
                    "8=NINJA 9=MILLER 0=WOLF A=NOISY B=JIMHOUSEMA C=LIQUID",
                    {60, 140, 80, 255}, 1);
        sdlDrawText(g_renderer, pad, helpY + 28,
                    "Left-click+key=Assign  Right-click=Set primary (*)  S=Save  U=Unmap  Q=Quit",
                    {40, 100, 55, 255}, 1);

        char mappedBuf[64];
        int mappedCount = 0;
        for (auto &e : entries) if (!e.mappedName.empty()) mappedCount++;
        snprintf(mappedBuf, sizeof(mappedBuf), "%d/%zu mapped", mappedCount, entries.size());
        int mw = sdlTextWidth(mappedBuf, 1);
        sdlDrawText(g_renderer, winW - pad - mw, helpY + 28, mappedBuf, {50, 100, 60, 255}, 1);

        SDL_RenderPresent(g_renderer);
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }

    // Cleanup mapper textures
    for (auto &fe : entries) SDL_DestroyTexture(fe.tex);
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
    printf("  --search <text>       Search conversations by caption text or character\n");
    printf("  --disc-file <path>    File to extract from disc image (default: MGS/VOX.DAT)\n");
    printf("  --face-dat <path>     Path to FACE.DAT file\n");
    printf("  --map-faces           Open face mapping GUI (requires FACE.DAT)\n");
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
    std::string faceDatArg;
    bool useLang1 = false, useLang2 = false;
    bool noPlay = false, infoOnly = false;
    bool listBanks = false;
    bool mapFaces = false;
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
        else if (arg == "--face-dat" && i + 1 < argc) faceDatArg = argv[++i];
        else if (arg == "--map-faces") mapFaces = true;
        else if (arg == "--no-play") noPlay = true;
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

    // Load face images (PNG fallback)
    if (!facesDir.empty()) {
        g_facesDir = facesDir;
    } else {
        g_facesDir = findFacesDir(inputPath);
    }
    if (!g_facesDir.empty()) {
        loadAllFaces();
    }

    // Load FACE.DAT (from explicit path, filesystem, or disc image)
    if (!faceDatArg.empty()) {
        g_faceDatPath = faceDatArg;
    } else {
        g_faceDatPath = findFaceDat(inputPath);
    }
    if (!g_faceDatPath.empty()) {
        parseFaceDatFile(g_faceDatPath);
    }

    // If input is a disc image and FACE.DAT not yet loaded, extract from disc
    if (g_gameFaces.empty() && isDiscImage(inputPath)) {
        std::string binPath = inputPath;
        std::string upperPath = inputPath;
        std::transform(upperPath.begin(), upperPath.end(), upperPath.begin(), ::toupper);
        if (upperPath.size() >= 4 && upperPath.substr(upperPath.size() - 4) == ".CUE")
            binPath = parseCueFile(inputPath);
        if (!binPath.empty()) {
            DiscImage disc;
            disc.fp = fopen(binPath.c_str(), "rb");
            if (disc.fp && discDetectFormat(disc)) {
                auto faceDatFile = discFindFile(disc, "MGS/FACE.DAT");
                if (faceDatFile.size > 0) {
                    fprintf(stderr, "Loading FACE.DAT from disc...\n");
                    auto faceDatData = discReadFile(disc, faceDatFile);
                    parseFaceDat(faceDatData);
                }
                fclose(disc.fp);
            } else if (disc.fp) {
                fclose(disc.fp);
            }
        }
    }

    // Load face mapping
    {
        std::string mappingPath = findFaceMappingFile(inputPath);
        if (!mappingPath.empty()) loadFaceMapping(mappingPath);
    }

    // Apply mapping: FACE.DAT faces -> g_faces
    if (!g_gameFaces.empty() && !g_faceMapping.empty()) {
        applyFaceMapping();
    }

    // --map-faces mode
    if (mapFaces) {
        if (g_gameFaces.empty()) {
            fprintf(stderr, "No FACE.DAT loaded. Provide a disc image or use --face-dat <path>.\n");
            return 1;
        }
        initSDL();
        sdlFaceMapper();
        applyFaceMapping();
        cleanupSDL();
        return 0;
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

        // Try to load FACE.DAT from disc if not already loaded
        if (g_gameFaces.empty() && g_faceDatPath.empty()) {
            auto faceDatFile = discFindFile(disc, "MGS/FACE.DAT");
            if (faceDatFile.size > 0) {
                fprintf(stderr, "Found FACE.DAT on disc: LBA=%u, size=%.1f KB\n",
                        faceDatFile.lba, faceDatFile.size / 1024.0);
                auto faceDatData = discReadFile(disc, faceDatFile);
                parseFaceDat(faceDatData);
            }
        }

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
            printf("%-6s  %-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Time", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                char durStr[16];
                if (b.durationSec >= 60)
                    snprintf(durStr, sizeof(durStr), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
                else
                    snprintf(durStr, sizeof(durStr), "0:%02d", b.durationSec);
                printf("%-6zu  %-6s  %-6d  %-4d  %-40s  %d\n",
                       i, durStr, b.sampleRate, b.channels, charaStr.c_str(),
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
            if (!noPlay && !infoOnly) {
                initSDL(); initFaceTextures(); initMouthTextures();
                playVox(vox, useLang1, useLang2, bankNum);
                cleanupSDL();
            }
            return 0;
        }

        initSDL(); initFaceTextures(); initMouthTextures();
        sdlBrowser(archiveName, fileData, banks, useLang1, useLang2);
        cleanupSDL();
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
            printf("%-6s  %-6s  %-6s  %-4s  %-40s  %s\n", "Bank", "Time", "Rate", "Ch", "Characters", "Captions");
            for (size_t i = 0; i < banks.size(); i++) {
                auto &b = banks[i];
                std::string charaStr;
                for (size_t c = 0; c < b.charas.size(); c++) {
                    if (c > 0) charaStr += ", ";
                    charaStr += b.charas[c];
                }
                if (charaStr.empty()) charaStr = "-";
                char durStr[16];
                if (b.durationSec >= 60)
                    snprintf(durStr, sizeof(durStr), "%d:%02d", b.durationSec / 60, b.durationSec % 60);
                else
                    snprintf(durStr, sizeof(durStr), "0:%02d", b.durationSec);
                printf("%-6zu  %-6s  %-6d  %-4d  %-40s  %d\n",
                       i, durStr, b.sampleRate, b.channels, charaStr.c_str(),
                       b.numCaptionsLang1 + b.numCaptionsLang2);
            }
            return 0;
        }

        // --search mode (CLI output only)
        if (!searchQuery.empty() && bankNum < 0) {
            auto results = searchBanks(banks, searchQuery);
            printf("Search: \"%s\" - %zu matches\n\n", searchQuery.c_str(), results.size());
            printf("%-6s  %-22s  %s\n", "Bank", "Characters", "Caption");
            int prevW = 60;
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
                initSDL(); initFaceTextures(); initMouthTextures();
                playVox(vox, useLang1, useLang2, bankNum);
                cleanupSDL();
            }
            return 0;
        }

        // Interactive browser (default for archives)
        initSDL(); initFaceTextures(); initMouthTextures();
        std::string archiveName = inputPath;
        auto slash = archiveName.find_last_of("/\\");
        if (slash != std::string::npos) archiveName = archiveName.substr(slash + 1);
        sdlBrowser(archiveName, fileData, banks, useLang1, useLang2);
        cleanupSDL();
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

    initSDL();
    initFaceTextures();
    initMouthTextures();
    playVox(vox, useLang1, useLang2);
    cleanupSDL();
    return 0;
}
