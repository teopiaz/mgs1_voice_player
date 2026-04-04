#include "face.h"
#include "radio.h"
#include "stb_image.h"

#include <SDL.h>
#include <cstdio>
#include <fstream>
#include <set>
#include <unistd.h>

// ── Global definitions ──

std::map<std::string, FaceImage> g_faces;
std::string g_facesDir;
std::vector<GameFace> g_gameFaces;
std::map<uint16_t, std::string> g_faceMapping;
std::map<std::string, uint16_t> g_primaryFace;
std::string g_faceDatPath;
std::vector<FaceGroup> g_faceGroups;

std::map<uint16_t, SDL_Texture*> g_mouthOpenTextures;
std::map<uint16_t, SDL_Texture*> g_mouthClosedTextures;
std::map<uint16_t, SDL_Texture*> g_eyeBlinkTextures;
std::map<uint16_t, MouthOverlayInfo> g_mouthOverlayInfo;
std::map<uint16_t, MouthOverlayInfo> g_eyeOverlayInfo;
std::map<std::string, uint16_t> g_activeFaceCode;

// ── Face mapping (hardcoded) ──

void initFaceMapping() {
    struct { uint16_t code; const char *name; bool primary; } mappings[] = {
        {0x0b7e,"SNAKE",false},{0x0d84,"SNAKE",false},{0x1c7e,"SNAKE",false},
        {0x2089,"SNAKE",false},{0x2272,"SNAKE",false},{0x3078,"SNAKE",false},
        {0x3108,"SNAKE",false},{0x36b4,"SNAKE",false},{0x3e2d,"SNAKE",false},
        {0x7228,"SNAKE",false},{0xa2ca,"SNAKE",false},{0xae23,"SNAKE",false},
        {0xbc7b,"SNAKE",false},{0xc265,"SNAKE",false},{0xda69,"SNAKE",false},
        {0xe6eb,"SNAKE",false},{0xf73b,"SNAKE",true},
        {0x1a37,"CAMPBELL",false},{0x3320,"CAMPBELL",true},{0x5e56,"CAMPBELL",false},
        {0x7a11,"CAMPBELL",false},{0xa472,"CAMPBELL",false},{0xa927,"CAMPBELL",false},
        {0xae0c,"CAMPBELL",false},{0xbb69,"CAMPBELL",false},
        {0x21f3,"NAOMI",true},{0x25a1,"NAOMI",false},{0x68e4,"NAOMI",false},
        {0x6f74,"NAOMI",false},{0x7c87,"NAOMI",false},{0x9cdf,"NAOMI",false},
        {0xb176,"NAOMI",false},{0xb96e,"NAOMI",false},{0xde08,"NAOMI",false},
        {0xf0ef,"NAOMI",false},{0xf1aa,"NAOMI",false},{0xfd17,"NAOMI",false},
        {0x1091,"MEYLING",false},{0x2c6a,"MEYLING",false},{0x5347,"MEYLING",true},
        {0x6244,"MEYLING",false},{0x7e7d,"MEYLING",false},{0xc60f,"MEYLING",false},
        {0xce33,"MEYLING",false},{0xdcf4,"MEYLING",false},{0xfe9f,"MEYLING",false},
        {0x158d,"NASTASHA",true},{0x1e41,"NASTASHA",false},{0x40c3,"NASTASHA",false},
        {0x9079,"NASTASHA",false},
        {0x284a,"OTACON",false},{0x3069,"OTACON",false},{0x74a7,"OTACON",false},
        {0x9c70,"OTACON",false},{0xad5d,"OTACON",true},{0xec59,"OTACON",false},
        {0x0cc2,"MERYL",false},{0x1162,"MERYL",false},{0x39c3,"MERYL",true},
        {0x64f9,"MERYL",false},{0xb4af,"MERYL",false},
        {0x17ad,"MILLER",false},{0x9cc0,"MILLER",true},{0xd6ef,"MILLER",false},
        {0x6a21,"MILLER",false},
        {0x124a,"WOLF",false},{0x3d63,"WOLF",false},{0x6899,"WOLF",false},
        {0xa83c,"WOLF",false},{0xb84f,"WOLF",true},
        {0x80d8,"LIQUID",true},{0x99c1,"LIQUID",false},
        {0x93f9,"JIMHOUSEMA",true},{0xbf2f,"JIMHOUSEMA",false},
    };
    g_faceMapping.clear();
    g_primaryFace.clear();
    for (auto &m : mappings) {
        g_faceMapping[m.code] = m.name;
        if (m.primary || g_primaryFace.find(m.name) == g_primaryFace.end())
            g_primaryFace[m.name] = m.code;
    }
}

// ── FACE.DAT parsing ──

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

void parseFaceDat(const std::vector<uint8_t> &data) {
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

bool parseFaceDatFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
    f.close();
    if (data.size() < 16) return false;
    parseFaceDat(data);
    return !g_gameFaces.empty();
}

std::string findFaceDat(const std::string &inputPath) {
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
void applyFaceMapping() {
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

// Apply exact face assignments from RADIO.DAT for a specific bank.
// Returns true if exact assignments were applied.
static bool applyRadioFaceAssignment(int bankIndex) {
    const BankFaceAssignment *assignment = getRadioFaceAssignment(bankIndex);
    if (!assignment) return false;

    bool applied = false;
    for (auto &[charaName, faceCode] : assignment->faces) {
        // Find the GameFace with this code in g_gameFaces
        for (auto &gf : g_gameFaces) {
            if (gf.code == faceCode) {
                g_faces[charaName] = gf.base;
                g_activeFaceCode[charaName] = gf.code;
                applied = true;
                break;
            }
        }
        // Also check face groups (some faces might only be in groups)
        if (!applied || g_activeFaceCode[charaName] != faceCode) {
            for (auto &group : g_faceGroups) {
                for (auto &gf : group.faces) {
                    if (gf.code == faceCode) {
                        g_faces[charaName] = gf.base;
                        g_activeFaceCode[charaName] = gf.code;
                        applied = true;
                        break;
                    }
                }
                if (g_activeFaceCode.count(charaName) && g_activeFaceCode[charaName] == faceCode)
                    break;
            }
        }
    }
    return applied;
}

// Select the best face group for a conversation's character set
void selectFaceGroup(const std::vector<std::string> &charas, int bankIndex) {
    // First, try exact face assignments from RADIO.DAT
    if (bankIndex >= 0 && applyRadioFaceAssignment(bankIndex)) {
        // Exact assignments applied. Fill in any missing characters
        // that weren't in the RADIO.DAT assignment using the heuristic.
        // Check if all characters have faces
        bool allMapped = true;
        for (auto &c : charas) {
            if (g_activeFaceCode.find(c) == g_activeFaceCode.end()) {
                allMapped = false;
                break;
            }
        }
        if (allMapped) return; // all done
        // Fall through to heuristic for remaining characters
    }

    if (g_faceGroups.empty() || g_faceMapping.empty()) return;

    int bestGroup = -1;
    int bestScore = -1;
    int bestExtras = 9999;
    for (int gi = 0; gi < (int)g_faceGroups.size(); gi++) {
        std::set<std::string> groupChars;
        for (auto code : g_faceGroups[gi].allCodes) {
            auto it = g_faceMapping.find(code);
            if (it != g_faceMapping.end()) groupChars.insert(it->second);
        }
        int score = 0;
        for (auto &c : charas) {
            if (groupChars.count(c)) score++;
        }
        int extras = (int)groupChars.size() - score;
        if (score > bestScore || (score == bestScore && extras < bestExtras)) {
            bestScore = score;
            bestExtras = extras;
            bestGroup = gi;
        }
    }

    if (bestGroup < 0) return;

    std::set<std::string> updated;
    // Preserve any characters already set by RADIO.DAT exact assignment
    for (auto &c : charas) {
        if (g_activeFaceCode.count(c)) updated.insert(c);
    }

    // First pass: set primary faces
    for (auto &gf : g_faceGroups[bestGroup].faces) {
        auto it = g_faceMapping.find(gf.code);
        if (it == g_faceMapping.end()) continue;
        if (updated.count(it->second)) continue; // already set by RADIO.DAT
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

// ── PNG face loading ──

bool loadFace(const std::string &name) {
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

void loadAllFaces() {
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

std::string findFacesDir(const std::string &inputPath) {
    auto dir = inputPath.substr(0, inputPath.find_last_of("/\\"));
    std::vector<std::string> candidates = {
        "faces",
    };
    for (auto &c : candidates) {
        std::string test = c + "/SNAKE.png";
        if (access(test.c_str(), R_OK) == 0)
            return c;
    }
    return "";
}
