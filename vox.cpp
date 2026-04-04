#include "vox.h"
#include "font.h"

#include <cstdio>
#include <cmath>
#include <fstream>
#include <algorithm>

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

std::vector<uint8_t> vagToWav(const std::vector<uint8_t> &vag) {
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

std::vector<uint8_t> monoVagToWav(const std::vector<uint8_t> &vagData, const std::string &name, int channels, int sampleRate) {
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

std::vector<uint8_t> stereoVagToWav(const std::vector<uint8_t> &left, const std::vector<uint8_t> &right, const std::string &name, int channels, int sampleRate) {
    auto wavLeft = monoVagToWav(left, name, channels, sampleRate);
    auto wavRight = monoVagToWav(right, name, channels, sampleRate);
    return mergeMonoToStereo(wavLeft, wavRight, sampleRate);
}

// ── VOX parser ──

int getMSTime(int time, int sampleRate) {
    if (sampleRate == 22050) return (int)(time * 40.5);
    return time * 42;
}

std::string resolveCharaName(uint16_t chara) {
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
        case AnimCodes::AnimSleep: {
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
bool parseVoxBuffer(const std::vector<uint8_t> &data, const std::string &name, VoxData &vox) {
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

bool parseVoxFile(const std::string &path, VoxData &vox) {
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

BankEntry scanBank(const std::vector<uint8_t> &data, size_t bankStart, size_t bankEnd) {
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
                    if (c == AnimCodes::AnimSleep) { j++; continue; }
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

bool isVoxFormat(const std::vector<uint8_t> &data) {
    // VOX/DEMO archives start with Init block: code=0x10, size=0x0008
    if (data.size() < 8) return false;
    return GetChar(data, 0) == VoxCodes::Init &&
           GetShort(data, 1) == 8;
}

std::vector<BankEntry> scanArchive(const std::vector<uint8_t> &data) {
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

// ── Search ──

// Case-insensitive substring search without creating string copies
static bool containsCI(const std::string &haystack, const std::string &needle) {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    for (size_t i = 0; i <= haystack.size() - needle.size(); i++) {
        bool found = true;
        for (size_t j = 0; j < needle.size(); j++) {
            if (tolower((unsigned char)haystack[i+j]) != tolower((unsigned char)needle[j])) {
                found = false;
                break;
            }
        }
        if (found) return true;
    }
    return false;
}

std::vector<int> searchBanks(const std::vector<BankEntry> &banks, const std::string &query) {
    if (query.empty()) return {};
    std::vector<int> results;
    for (int i = 0; i < (int)banks.size(); i++) {
        auto &b = banks[i];
        bool match = false;
        for (auto &name : b.charas) {
            if (containsCI(name, query)) { match = true; break; }
        }
        if (!match) {
            for (auto &cap : b.allCaptions) {
                if (containsCI(cap, query)) { match = true; break; }
            }
        }
        if (match) results.push_back(i);
    }
    return results;
}
