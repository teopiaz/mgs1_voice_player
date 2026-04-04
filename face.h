#ifndef FACE_H
#define FACE_H

#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <set>

struct SDL_Texture;

// ── Face image data ──

struct FaceImage {
    int width = 0, height = 0;
    std::vector<uint8_t> pixels; // RGB
};

struct FaceSprite {
    int x = 0, y = 0, width = 0, height = 0;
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

// Face groups for per-conversation face selection
struct FaceGroup {
    std::vector<GameFace> faces;             // extracted faces with pixel data
    std::vector<uint16_t> allCodes;          // ALL face codes in this group (for matching)
    std::set<std::string> charNames;
};

struct MouthOverlayInfo { int x, y, width, height; };

// ── Global face data (defined in face.cpp) ──

extern std::map<std::string, FaceImage> g_faces;
extern std::vector<GameFace> g_gameFaces;
extern std::vector<FaceGroup> g_faceGroups;
extern std::map<uint16_t, std::string> g_faceMapping;
extern std::map<std::string, uint16_t> g_primaryFace;
extern std::map<std::string, uint16_t> g_activeFaceCode;
extern std::string g_faceDatPath;

extern std::map<uint16_t, SDL_Texture*> g_mouthOpenTextures;
extern std::map<uint16_t, SDL_Texture*> g_mouthClosedTextures;
extern std::map<uint16_t, SDL_Texture*> g_eyeBlinkTextures;
extern std::map<uint16_t, MouthOverlayInfo> g_mouthOverlayInfo;
extern std::map<uint16_t, MouthOverlayInfo> g_eyeOverlayInfo;

// ── Functions ──

void initFaceMapping();
void parseFaceDat(const std::vector<uint8_t> &data);
bool parseFaceDatFile(const std::string &path);
std::string findFaceDat(const std::string &inputPath);
void applyFaceMapping();
void selectFaceGroup(const std::vector<std::string> &charas, int bankIndex = -1);

// PNG face loading (requires stb_image)
bool loadFace(const std::string &name);
void loadAllFaces();
std::string findFacesDir(const std::string &inputPath);

// Global for PNG faces directory
extern std::string g_facesDir;

#endif // FACE_H
