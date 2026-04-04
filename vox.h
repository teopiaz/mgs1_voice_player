#ifndef VOX_H
#define VOX_H

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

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
    AnimSleep = 1, CharaName = 2, CharaTrack = 4,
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

struct LipsResult {
    std::vector<TrackChange> trackChanges;
    std::vector<LipKeyframe> lipFrames;
};

// ── VAG converter declarations ──
std::vector<uint8_t> vagToWav(const std::vector<uint8_t> &vag);
std::vector<uint8_t> monoVagToWav(const std::vector<uint8_t> &vagData, const std::string &name, int channels, int sampleRate);
std::vector<uint8_t> stereoVagToWav(const std::vector<uint8_t> &left, const std::vector<uint8_t> &right, const std::string &name, int channels, int sampleRate);

// ── VOX parser declarations ──
bool parseVoxBuffer(const std::vector<uint8_t> &data, const std::string &name, VoxData &vox);
bool parseVoxFile(const std::string &path, VoxData &vox);

// ── Archive scanner declarations ──
bool isVoxFormat(const std::vector<uint8_t> &data);
BankEntry scanBank(const std::vector<uint8_t> &data, size_t bankStart, size_t bankEnd);
std::vector<BankEntry> scanArchive(const std::vector<uint8_t> &data);

// ── Utility ──
int getMSTime(int time, int sampleRate);
std::string resolveCharaName(uint16_t chara);

// ── Search ──
std::vector<int> searchBanks(const std::vector<BankEntry> &banks, const std::string &query);

#endif // VOX_H
